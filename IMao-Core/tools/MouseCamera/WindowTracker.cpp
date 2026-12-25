#include "Runtime/WindowTracker.h"
#include "Runtime/FlightPitch.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_map>

namespace DirectionHud::Vision {
using namespace std::chrono_literals;
namespace {
constexpr double rad = CV_PI / 180., boom = 6.3;
constexpr int maxViews = 10;
using Time = Clock::time_point;
using V = cv::Vec3d;
using Pixel = cv::Point2d;
using Matrix = cv::Matx33d;
using State = cv::Vec<double, 5>;
using Cross = cv::Matx<double, 5, 3>;
double elapsed(Time a, Time b) {
    return std::chrono::duration<double>(a - b).count();
}
double median(std::vector<double>& a) {
    if (a.empty())
        return 0;
    auto m = a.begin() + a.size() / 2;
    std::nth_element(a.begin(), m, a.end());
    return *m;
}
struct Frame {
    Time at;
    Instrument instrument;
    std::optional<double> heading;
    struct Mark {
        unsigned id;
        cv::Point2f xy;
    };
    std::vector<Mark> marks;
};
struct Lens {
    State p{}, initial{}, weight{};
    double f{}, offset{};
    V right, down, front;
    double s{}, c{};
    void set() {
        double x = std::sin(p[0]), y = std::cos(p[0]);
        s = std::sin(p[1]);
        c = std::cos(p[1]);
        right = V(y, -x, 0);
        down = V(x * s, y * s, -c);
        front = V(x * c, y * c, s);
    }
    V pivot() const { return {p[2], p[3], p[4]}; }
    V center() const { return pivot() - offset * right - boom * front; }
    V project(V a) const { return {a.dot(right), a.dot(down), a.dot(front)}; }
    V ray(Pixel uv) const { return front + right * (uv.x / f) + down * (uv.y / f); }
};
struct Observation {
    int frame;
    Pixel uv;
};
struct Track {
    std::vector<Observation> samples;
    V origin, dir, basisX, basisY, point{};
    Matrix normal{}, inverse{};
    V gradient{}, step{};
    Cross mixed[maxViews];
    V direction() const { return dir + basisX * point[0] + basisY * point[1]; }
};
struct Problem {
    std::vector<Lens> lens;
    std::vector<Track> points;
    cv::Mat A, g, reduced, delta;
    // The fixed basis avoids unstable XYZ values on distant features. Inverse
    // depth zero is the limiting case of a point at infinity.
    void initialize() {
        const int n = int(lens.size()) * 5;
        A.create(n, n, CV_64F);
        g.create(n, 1, CV_64F);
        for (auto& track : points) {
            const auto& ref = track.samples.front();
            auto& first = lens[ref.frame];
            track.origin = first.center();
            track.dir = first.ray(ref.uv);
            track.basisX = first.right;
            track.basisY = first.down;
            double num = .015, den = 2.;
            for (const auto& [i, uv] : track.samples) {
                const auto& camera = lens[i];
                V a = camera.project(track.dir), b = camera.project(track.origin - camera.center());
                auto proj = [&](V d) { return Pixel(d[0], d[1]) - uv * (d[2] / camera.f); };
                auto u = proj(a), v = proj(b);
                num -= u.dot(v);
                den += v.dot(v);
            }
            track.point = {0, 0, std::clamp(num / den, .0005, .04)};
        }
    }

    double evaluate(double scale, bool jacobian) {
        double total = 0;
        const double sq = scale * scale;
        if (jacobian) {
            A.setTo(0);
            g.setTo(0);
        }
        for (int i = 0; i < int(lens.size()); ++i) {
            auto& l = lens[i];
            l.set();
            for (int r = 0; r < 5; ++r) {
                const double d = l.p[r] - l.initial[r], w = l.weight[r];
                total += d * d * w;
                if (jacobian) {
                    A.at<double>(5 * i + r, 5 * i + r) = w;
                    g.at<double>(5 * i + r) = d * w;
                }
            }
        }
        for (auto& t : points) {
            auto d = t.direction();
            double rho = t.point[2];
            total += 156.25 * rho * rho;
            if (jacobian) {
                t.normal = Matrix::zeros();
                t.normal(2, 2) = 156.25;
                t.gradient = V(0, 0, 156.25 * rho);
            }
            for (auto& [i, uv] : t.samples) {
                auto& l = lens[i];
                V b = t.origin - l.pivot(), v = d + rho * b;
                V a = l.project(v);
                double z = a[2] + boom * rho;
                const double inv = 1 / std::max(z, .12), x = (a[0] + l.offset * rho) * inv, y = a[1] * inv;
                const double ex = l.f * x - uv.x, ey = l.f * y - uv.y, e2 = ex * ex + ey * ey;
                total += sq * std::log1p(e2 / sq) + (z < .12 ? 100 : 0);
                if (!jacobian)
                    continue;
                auto& B = t.mixed[i];
                B = Cross::zeros();
                if (z < .12)
                    continue;
                const double w = 1 / (1 + e2 / sq), m = l.f * inv;
                V u = m * (l.right - x * l.front), q = m * (l.down - y * l.front);
                // Rotation about world up, followed by pitch in the local frame.
                double hx = -l.s * a[1] - l.c * a[2], hz = l.c * a[0];
                State cx(m * (hx - x * hz), m * x * a[1], -rho * u[0], -rho * u[1], -rho * u[2]);
                State cy(m * (l.s * a[0] - y * hz), m * (a[2] + y * a[1]), -rho * q[0], -rho * q[1],
                         -rho * q[2]);
                V px(u.dot(t.basisX), u.dot(t.basisY), u.dot(b) + m * (l.offset - x * boom));
                V py(q.dot(t.basisX), q.dot(t.basisY), q.dot(b) - m * y * boom);
                for (int r = 0; r < 5; ++r) {
                    double ax = w * cx[r], ay = w * cy[r];
                    double* p = A.ptr<double>(5 * i + r) + 5 * i;
                    g.at<double>(5 * i + r) += ax * ex + ay * ey;
                    for (int c = 0; c < 5; ++c)
                        p[c] += ax * cx[c] + ay * cy[c];
                    for (int c = 0; c < 3; ++c)
                        B(r, c) = ax * px[c] + ay * py[c];
                }
                for (int r = 0; r < 3; ++r) {
                    double ax = w * px[r], ay = w * py[r];
                    t.gradient[r] += ax * ex + ay * ey;
                    for (int c = 0; c < 3; ++c)
                        t.normal(r, c) += ax * px[c] + ay * py[c];
                }
            }
        }
        return total;
    }
    // Block elimination leaves at most 50 scalar unknowns for the dense solve.
    bool step(double damping) {
        A.copyTo(reduced);
        cv::Mat rhs = -g;
        for (int i = 0; i < A.rows; ++i)
            reduced.at<double>(i, i) *= 1 + damping;
        for (auto& t : points) {
            auto H = t.normal;
            for (int j = 0; j < 3; ++j)
                H(j, j) = H(j, j) * (1 + damping) + 1e-7;
            bool valid = false;
            t.inverse = H.inv(cv::DECOMP_LU, &valid);
            if (!valid)
                return false;
            for (auto& a : t.samples) {
                int i = a.frame;
                Cross Y = t.mixed[i] * t.inverse;
                State v = Y * t.gradient;
                for (int r = 0; r < 5; ++r)
                    rhs.at<double>(5 * i + r) += v[r];
                for (auto& b : t.samples) {
                    int j = b.frame;
                    if (j > i)
                        continue;
                    auto& B = t.mixed[j];
                    for (int r = 0; r < 5; ++r) {
                        double* p = reduced.ptr<double>(5 * i + r) + 5 * j;
                        for (int c = 0; c < 5; ++c)
                            p[c] -= Y(r, 0) * B(c, 0) + Y(r, 1) * B(c, 1) + Y(r, 2) * B(c, 2);
                    }
                }
            }
        }
        cv::completeSymm(reduced, true);
        if (!cv::solve(reduced, rhs, delta, cv::DECOMP_CHOLESKY) || !cv::checkRange(delta))
            return false;
        for (auto& t : points) {
            auto v = t.gradient;
            for (auto& a : t.samples) {
                int i = a.frame;
                const auto& B = t.mixed[i];
                const double* p = delta.ptr<double>(5 * i);
                for (int r = 0; r < 5; ++r)
                    for (int c = 0; c < 3; ++c)
                        v[c] += p[r] * B(r, c);
            }
            t.step = -(t.inverse * v);
        }
        return true;
    }
    bool solve() {
        initialize();
        double lm = .0001;
        std::vector<V> saved(points.size());
        for (double scale : {7., 2., .85}) {
            for (int it = 0; it < 5; ++it) {
                const double before = evaluate(scale, true);
                auto original = lens;
                for (size_t j = 0; j < points.size(); ++j)
                    saved[j] = points[j].point;
                double change = 0;
                for (int attempt = 0; attempt < 5; ++attempt) {
                    if (!step(lm)) {
                        lm *= 6;
                        continue;
                    }
                    for (int i = 0; i < int(lens.size()); ++i)
                        for (int r = 0; r < 5; ++r)
                            lens[i].p[r] += delta.at<double>(i * 5 + r);
                    for (auto& t : points) {
                        t.point += t.step;
                        t.point[2] = std::clamp(t.point[2], 0., .35);
                    }
                    double after = evaluate(scale, false);
                    if (after < before) {
                        change = before - after;
                        lm = std::max(1e-8, lm * .25);
                        break;
                    }
                    lens = original;
                    for (size_t j = 0; j < points.size(); ++j)
                        points[j].point = saved[j];
                    lm *= 6;
                }
                if (change < before * 1e-5 || change == 0)
                    break;
            }
        }
        evaluate(.85, true);
        return step(1e-10);
    }
    std::optional<WindowFit> read(Time at) {
        auto& c = lens.front();
        cv::Mat diag = cv::Mat::zeros(A.rows, 1, CV_64F), col;
        diag.at<double>(1) = 1.;
        if (!cv::solve(reduced, diag, col, cv::DECOMP_CHOLESKY) || !(col.at<double>(1) > 0))
            return {};
        std::vector<double> errors;
        double left = 1e4, right = -1e4, top = 1e4, bottom = -1e4;
        int longTracks = 0;
        for (auto& t : points) {
            if (t.samples.front().frame != 0)
                continue;
            int n = 0;
            double err = 1e6;
            for (auto& [i, uv] : t.samples) {
                const auto& l = lens[i];
                V a = l.project(t.direction() + t.point[2] * (t.origin - l.center()));
                if (a[2] < .15)
                    continue;
                double e = cv::norm(Pixel(a[0], a[1]) * (l.f / a[2]) - uv);
                if (i == 0)
                    err = e;
                if (e < 2)
                    ++n;
            }
            if (n < 3 || err >= 2)
                continue;
            const auto uv = t.samples.front().uv;
            errors.push_back(err);
            left = std::min(left, uv.x);
            right = std::max(right, uv.x);
            top = std::min(top, uv.y);
            bottom = std::max(bottom, uv.y);
            if (n >= 5)
                ++longTracks;
        }
        if (errors.size() < 12 || right - left < 160 || bottom - top < 50 || longTracks < 4)
            return {};
        WindowFit result{};
        result.at = at;
        result.pitch = c.p[1] / rad;
        result.heading = c.p[0] / rad;
        result.sigma = std::sqrt(col.at<double>(1)) / rad;
        result.count = int(errors.size());
        result.residual = median(errors);
        V change = c.pivot() - V(c.initial[2], c.initial[3], c.initial[4]);
        result.correction = {change[0], -change[1], change[2]};
        result.bias = (c.p[0] - c.initial[0]) / rad;
        for (auto& l : lens) {
            result.span = std::max(result.span, std::abs(std::remainder((l.p[0] - c.p[0]) / rad, 360.)));
            result.shift = std::max(result.shift, cv::norm(l.pivot() - c.pivot()));
        }
        if (!(std::abs(result.pitch) < 72 && result.sigma < 5 && std::abs(result.bias) < 10 &&
              cv::norm(change) < 4.))
            return {};
        return result;
    }
};

struct LocationAt {
    V xyz;
    Time at;
};
struct Fixes {
    std::deque<LocationAt> trail;
    bool add(Time now, const std::optional<Location>& q, Time at) {
        if (!q || at == Time{} || at > now || now - at > 400ms || (!trail.empty() && at <= trail.back().at))
            return false;
        const auto& p = *q;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return false;
        V v(p[0], -p[1], p[2] + .6);
        bool jumped = !trail.empty() && cv::norm(v - trail.back().xyz) > 10 + 60 * elapsed(at, trail.back().at);
        if (!trail.empty() && (at - trail.back().at > 450ms ||
                               cv::norm(v - trail.back().xyz) > 2.8 + 48 * elapsed(at, trail.back().at)))
            trail.clear();
        trail.push_back({v, at});
        while (at - trail.front().at > 2400ms || trail.size() > 70)
            trail.pop_front();
        return jumped;
    }
    std::optional<V> point(Time t) const {
        if (trail.size() < 3 || t < trail.front().at || t > trail.back().at + 200ms)
            return {};
        if (t > trail.back().at) {
            auto j = trail.size() - 2;
            while (j > 0 && trail.back().at - trail[j].at < 210ms)
                --j;
            double dt = elapsed(trail.back().at, trail[j].at);
            if (dt < .1)
                return {};
            auto rate = (trail.back().xyz - trail[j].xyz) * (1. / dt);
            auto v = velocity();
            // In stable travel a single unchanged or delayed integer readout
            // causes a sawtooth. Regress over several samples in that case.
            if (std::hypot(v[0], v[1]) > 18 && cv::norm(v - rate) < 7.5) {
                V intercept{};
                int n = 0;
                for (auto it = trail.rbegin(); it != trail.rend() && t - it->at < 440ms; ++it) {
                    intercept += it->xyz + v * elapsed(t, it->at);
                    ++n;
                }
                if (n >= 3 && cv::norm(intercept * (1. / n) - trail.back().xyz -
                                       rate * elapsed(t, trail.back().at)) < 1.8)
                    return intercept * (1. / n);
            }
            return trail.back().xyz + rate * elapsed(t, trail.back().at);
        }
        auto prev = trail.begin();
        for (auto it = prev + 1; it != trail.end(); ++it) {
            if (it->at >= t) {
                if (it->at - prev->at > 350ms)
                    return {};
                return prev->xyz + (it->xyz - prev->xyz) * (elapsed(t, prev->at) / elapsed(it->at, prev->at));
            }
            prev = it;
        }
        return {};
    }
    V velocity() const {
        if (trail.size() < 3)
            return {};
        auto& end = trail.back();
        double n = 0, a = 0, b = 0;
        V sum{}, cross{};
        for (auto& j : trail) {
            double dt = elapsed(j.at, end.at);
            if (dt < -.6)
                continue;
            ++n;
            a += dt;
            b += dt * dt;
            sum += j.xyz;
            cross += j.xyz * dt;
        }
        const double den = n * b - a * a;
        if (n < 3 || den < .04)
            return {};
        return (cross * n - sum * a) / den;
    }
};
constexpr int cropLeft = 210, cropTop = 60;
Pixel center(cv::Point2f xy) {
    return {xy.x + cropLeft - 639.5, xy.y + cropTop - 359.5};
}
template <typename Callback> void matches(const Frame& recent, const Frame& previous, Callback cb) {
    for (size_t i = 0, j = 0; i < recent.marks.size() && j < previous.marks.size();) {
        auto a = recent.marks[i], b = previous.marks[j];
        if (a.id < b.id)
            ++i;
        else if (a.id > b.id)
            ++j;
        else {
            cb(a.xy, b.xy);
            ++i;
            ++j;
        }
    }
}

double transport(const Frame& recent, const Frame& previous, double angle) {
    Lens a, b;
    a.p[0] = recent.heading.value_or(0) * rad;
    b.p[0] = previous.heading.value_or(0) * rad;
    a.p[1] = b.p[1] = angle * rad;
    a.set();
    b.set();
    a.f = 640 / std::tan(recent.instrument.Fov() * .5 * rad);
    b.f = 640 / std::tan(previous.instrument.Fov() * .5 * rad);
    std::vector<double> moves;
    matches(recent, previous, [&](auto x, auto y) {
        V r = b.project(a.ray(center(x)));
        if (r[2] > .2)
            moves.push_back(std::atan2(center(y).y, b.f) - std::atan2(r[1], r[2]));
    });
    if (moves.size() < 6)
        return angle;
    return std::clamp(angle + median(moves) / rad, -72., 62.);
}

// Paired contours at 1280x720. Each row gives the two columns on either
// side of a gauge edge. Search for the same vertical shift on both sides.
struct Edge {
    int light, dark;
};
constexpr Edge arcs[2][32] = {
    {{415, 409}, {414, 407}, {412, 410}, {410, 408}, {404, 406}, {407, 406}, {401, 403}, {400, 403},
     {399, 402}, {403, 400}, {402, 401}, {397, 398}, {401, 403}, {396, 399}, {396, 397}, {400, 398},
     {400, 392}, {400, 399}, {396, 398}, {399, 394}, {401, 398}, {397, 399}, {398, 401}, {403, 402},
     {404, 401}, {405, 402}, {406, 400}, {403, 406}, {404, 406}, {411, 409}, {412, 410}, {409, 412}},
    {{864, 870}, {865, 867}, {867, 869}, {869, 871}, {870, 872}, {872, 875}, {878, 876}, {879, 876},
     {880, 878}, {881, 879}, {877, 878}, {882, 880}, {878, 880}, {883, 882}, {879, 881}, {879, 882},
     {879, 882}, {879, 881}, {879, 880}, {883, 881}, {878, 881}, {882, 883}, {877, 880}, {876, 882},
     {875, 874}, {874, 880}, {873, 879}, {876, 870}, {875, 869}, {869, 875}, {867, 873}, {865, 872}}};
struct Peak {
    int x{}, y{};
    double score{};
};
Peak gauge(const cv::Mat& panel, int side, int lo, int hi) {
    Peak best{};
    for (int dy = lo; dy <= hi; ++dy) {
        int sum[17] = {};
        for (int i = 0; i < 32; ++i) {
            auto line = panel.ptr<uchar>(296 + 4 * i + dy - cropTop);
            auto [a, b] = arcs[side][i];
            for (int j = 0; j < 17; ++j)
                sum[j] +=
                    std::clamp(int(line[a - cropLeft - 8 + j]) - int(line[b - cropLeft - 8 + j]), -48, 48);
        }
        for (int j = 0; j < 17; ++j)
            if (sum[j] > best.score)
                best = {j - 8, dy, double(sum[j])};
    }
    return best;
}
} // namespace

Instrument ReadInstrument(const cv::Mat& panel) {
    Instrument out{};
    if (panel.type() != CV_8U || panel.size() != cv::Size(890, 384))
        return out;
    // The chevron on the left gauge travels outwards as the lens widens.
    static const float pattern[9][14] = {{26, 26, 23, 22, 21, 23, 22, 22, 20, 19, 23, 30, 34, 13},
                                         {24, 22, 18, 15, 11, 24, 55, 56, 35, 13, 16, 23, 32, 11},
                                         {-19, 13, 10, 2, -19, -37, 12, 20, -34, -24, 2, 12, 22, -9},
                                         {-23, 17, 57, 47, 36, -23, -44, -45, -33, 31, 47, 59, 33, -15},
                                         {-25, -25, 20, 48, 41, 29, -28, -39, 22, 40, 48, 32, -15, -16},
                                         {-20, -20, -18, 24, 43, 36, 26, 23, 35, 43, 34, -12, -17, -16},
                                         {-16, -21, -20, -19, 29, 42, 37, 36, 41, 36, -14, -18, -16, -13},
                                         {-12, -16, -19, -19, -17, 36, 50, 50, 43, -10, -19, -17, -13, -8},
                                         {-10, -12, -15, -18, -18, -6, 50, 58, 0, -19, -18, -14, -10, -6}};
    cv::Mat crop, blur, response;
    panel(cv::Rect(294 - cropLeft, 347 - cropTop, 140, 32)).convertTo(crop, CV_32F);
    cv::GaussianBlur(crop, blur, cv::Size(13, 13), 1.85);
    cv::matchTemplate((crop - blur), cv::Mat(9, 14, CV_32F, (void*)pattern), response, cv::TM_CCOEFF_NORMED);
    double best;
    cv::Point xy;
    cv::minMaxLoc(response.rowRange(9, 16), nullptr, &best, nullptr, &xy);
    if (best > .73) {
        double zoom = (403 - 294 - xy.x) / 85.;
        out.boost = zoom < .09 ? 0 : zoom > .91 ? 1 : zoom;
    } else {
        auto right = gauge(panel, 1, -116, 2);
        if (right.y <= -3 && right.score > 670) {
            auto left = gauge(panel, 0, right.y - 2, right.y + 2);
            if (left.score > 350 && std::abs(left.x - right.x) <= 7)
                out.depression = -45 + std::atan2(right.y, 236.) / rad;
        }
    }
    return out;
}
namespace {
bool usable(cv::Point2f p) {
    auto x = std::abs(p.x - 429.5);
    return p.x > 8 && p.x < 882 && p.y > 8 && p.y < 376 && !(p.y > 135 && x < 122) &&
           !(p.y > 190 && x > 202 && x < 355) && !(p.y < 116 && p.y > 48 && x > 190) &&
           !(p.y < 24 && x < 145) && !(p.y > 125 && p.y < 178 && x < 65) &&
           !(p.y > 279 && p.y < 333 && x > 335);
}

// Fit a differential camera rotation at the midpoint of each ray. A
// fourth degree of freedom allows radial motion (zoom / approach).
struct Spin {
    double tilt{}, turn{}, angle{}, spread{};
    int count{};
    double dilation{};
};
struct RayMotion {
    cv::Vec4d x, y;
    double u, v, left;
    double error(const cv::Vec4d& d) const {
        double a = x.dot(d) - u, b = y.dot(d) - v;
        return a * a + b * b;
    }
};
Spin rotate(const std::vector<PanPair>& pairs, double f) {
    constexpr int minimum = 8;
    if (pairs.size() < minimum)
        return {};
    std::vector<RayMotion> rows;
    rows.reserve(pairs.size());
    for (auto [a, b] : pairs) {
        const auto q = center((a + b) * .5f);
        double x = q.x / f, y = q.y / f;
        rows.push_back({{1 + x * x, x * y, -y, x}, {x * y, 1 + y * y, x, y}, b.x - a.x, b.y - a.y, q.x});
    }
    cv::RNG rng(235);
    cv::Vec4d motion{};
    double best = 0;
    for (int i = 0; i < 90; ++i) {
        auto& a = rows[rng.uniform(0, int(rows.size()))];
        auto& b = rows[rng.uniform(0, int(rows.size()))];
        if (std::abs(a.left - b.left) < 160)
            continue;
        cv::Matx44d m;
        for (int j = 0; j < 4; ++j) {
            m(0, j) = a.x[j];
            m(1, j) = a.y[j];
            m(2, j) = b.x[j];
            m(3, j) = b.y[j];
        }
        cv::Vec4d d(m.solve(cv::Vec4d(a.u, a.v, b.u, b.v)).val);
        double flow = std::hypot(d[0], d[1]);
        if (flow > 280 || std::abs(d[3]) > 110)
            continue;
        double score = 0, limit = 1.3 + .025 * flow;
        for (auto& r : rows)
            score += std::max(0., 1 - r.error(d) / (limit * limit));
        if (score > best) {
            motion = d;
            best = score;
        }
        if (best > rows.size() * .84)
            break;
    }
    if (best < 4.5)
        return {};
    double left = 0, right = 0;
    int n = 0;
    for (double cut : {1.8, 1., .72}) {
        cv::Matx44d m = cv::Matx44d::zeros();
        cv::Vec4d rhs{};
        const double scale = cut + .02 * std::hypot(motion[0], motion[1]);
        left = 1e4;
        right = -1e4;
        n = 0;
        for (auto& r : rows) {
            double w = 1. - r.error(motion) / (scale * scale);
            if (!(w > 0))
                continue;
            m += (r.x * r.x.t() + r.y * r.y.t()) * w;
            rhs += (r.u * r.x + r.v * r.y) * w;
            left = std::min(left, r.left);
            right = std::max(right, r.left);
            ++n;
        }
        if (n < minimum || right - left < 150)
            return {};
        motion = cv::Vec4d(m.solve(rhs, cv::DECOMP_CHOLESKY).val);
    }
    double t = std::copysign(std::hypot(motion[0], motion[2]), -motion[0]);
    double angle = std::atan2(motion[2] * (t < 0 ? -1 : 1), std::abs(motion[0])) / rad;
    return {motion[1] / (f * rad), t / (f * rad), angle + .5 * motion[1] / (f * rad), right - left, n, motion[3] / f};
}

struct Flow {
    unsigned next = 0;
    std::vector<cv::Mat> prev;
    std::vector<PanPair> pairs;
    std::vector<Frame::Mark> marks;
    void advance(const cv::Mat& src, bool replenish) {
        cv::Mat gray;
        cv::morphologyEx(src, gray, cv::MORPH_OPEN, cv::Mat());
        pairs.clear();
        std::vector<cv::Mat> current;
        cv::buildOpticalFlowPyramid(gray, current, {17, 17}, 4);
        std::vector<cv::Point2f> p, q, b;
        for (auto a : marks)
            p.push_back(a.xy);
        if (!p.empty()) {
            std::vector<uchar> ok, valid;
            std::vector<float> error, back;
            const cv::TermCriteria end(cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 15, .03);
            cv::calcOpticalFlowPyrLK(prev, current, p, q, ok, error, {17, 17}, 4, end, 0, 2e-6);
            cv::calcOpticalFlowPyrLK(current, prev, q, b, valid, back, {17, 17}, 4, end, 0, 2e-6);
            size_t count = 0;
            for (size_t i = 0; i < p.size(); ++i) {
                if (ok[i] && valid[i] && error[i] < 13 && cv::norm(p[i] - b[i]) < 1.2 && usable(q[i])) {
                    pairs.push_back({p[i], q[i]});
                    marks[count++] = {marks[i].id, q[i]};
                }
            }
            marks.resize(count);
        }
        if ((replenish && marks.size() < 205) || marks.size() < 95) {
            static const cv::Mat scenery = [] {
                cv::Mat a(384, 890, CV_8U);
                for (int y = 0; y < a.rows; ++y)
                    for (int x = 0; x < a.cols; ++x)
                        a.at<uchar>(y, x) = usable({float(x), float(y)}) ? 255 : 0;
                return a;
            }();
            cv::Mat mask = scenery.clone();
            for (auto a : marks)
                cv::circle(mask, a.xy, 19, cv::Scalar(0), -1);
            p.clear();
            cv::goodFeaturesToTrack(gray, p, 320, .0003, 16, mask, 5);
            for (auto x : p)
                if (usable(x)) {
                    marks.push_back({next++, x});
                    if (marks.size() >= 256)
                        break;
                }
        }
        prev = std::move(current);
    }
};

// The depth solve is informative under parallax. During a hover take the
// rotation/roll ratio instead. Keep the reference only while the image moves
// continuously; an idle solver must never turn its initial value into evidence.
struct Attitude {
    struct Vote {
        Time at;
        double angle;
    };
    std::deque<Vote> turns;
    Time last{}, confirmed{}, lastFlow{}, banked{}, lastBoost{}, manual{}, headingAt{}, lastSteep{};
    double pitch = -12, heading{}, yaw{}, boost = -1;
    int lastSupport{};

    void accept(Time now, double value, double gain, double limit, bool continuous = false) {
        if (!std::isfinite(value) || std::abs(value) > 70)
            return;
        if (confirmed == Time{} || (!continuous && now - confirmed > 7s))
            pitch = value;
        else
            pitch += std::clamp((value - pitch) * gain, -limit, limit);
        confirmed = now;
    }
    void track(Time at, const Spin& spin, const V& v, const Instrument& ui) {
        double speed = std::hypot(v[0], v[1]);
        const auto dt = std::clamp(elapsed(at, last), 0., .08);
        last = at;
        double dp = spin.tilt;
        if (!ui.Forward() && std::abs(dp) > .35)
            dp *= 1.06;
        if (std::abs(spin.turn) > .8 || std::abs(spin.tilt) > 1.75)
            banked = at;
        if (!ui.Forward() && (cv::norm(v) > 2 || spin.count < 88))
            dp = std::copysign(std::max(0., std::abs(dp) - .06), dp);
        pitch += dp;
        yaw += spin.turn;
        if (spin.count >= 9) {
            lastFlow = at;
            lastSupport = spin.count;
        }
        if (at - lastFlow > 235ms || !(std::abs(pitch) < 76)) {
            confirmed = {};
            turns.clear();
            pitch = -12;
        }
        while (!turns.empty() && at - turns.front().at > 380ms)
            turns.pop_front();
        for (auto& x : turns)
            x.angle += dp;
        if (at - manual < 2s || spin.count < 9 || std::abs(spin.turn) < .77 || std::abs(spin.angle) > 72 ||
            spin.spread < 170 || speed > 15)
            return;
        // The orbit arm attenuates apparent yaw more than roll. The factor
        // is close to one for distant objects; local parallax is fitted separately.
        double h = (heading + yaw) * rad;
        double right = v[0] * std::cos(h) - v[1] * std::sin(h);
        const double depth = std::clamp(125. - speed * 5, 62., 125.);
        double side =
            (at - headingAt <= 220ms) ? std::clamp(right * dt / (depth * spin.turn * rad), -.14, .14) : 0.;
        double angle =
            std::atan2((1. - boom / depth) * std::sin(spin.angle * rad), std::cos(spin.angle * rad) - side) /
            rad;
        if (std::abs(angle) > 71)
            return;
        turns.push_back({at, angle});
        if (turns.size() > 7)
            turns.pop_front();
        std::vector<double> votes;
        for (auto x : turns)
            votes.push_back(x.angle);
        if (votes.size() < 2)
            return;
        double mid = median(votes);
        if (votes.size() % 2 == 0)
            mid = .5 * (mid + *std::max_element(votes.begin(), votes.begin() + votes.size() / 2));
        int n =
            int(std::count_if(votes.begin(), votes.end(), [&](double q) { return std::abs(q - mid) < 3.5; }));
        if (n < 2 || std::abs(angle - mid) > 4.2)
            return;
        if (n == 2 && speed > 2 && (votes.size() > 3 || spin.count < 16 || std::abs(spin.turn) < 1.25))
            return;
        if (n == 2 && confirmed != Time{} && std::abs(pitch - mid) > 6)
            return;
        if (n < 3 && confirmed == Time{} && speed > 2 && (spin.spread < 400 || std::abs(spin.turn) < 1.8))
            return;

        if (std::abs(pitch - mid) > 7 && n >= 3 && at - confirmed > 400ms)
            confirmed = {};
        accept(at, mid, .42, 1.7);
    }
    void correct(Time now, double azimuth, const V& v, const Instrument& ui,
                 const std::optional<WindowFit>& fit, bool continuous = false) {
        double speed = std::hypot(v[0], v[1]);
        double miss = std::abs(std::remainder(azimuth - heading - yaw, 360.));
        yaw = 0;
        heading = azimuth;
        headingAt = now;
        if (now - manual < 2s)
            return;
        if (miss > 11 && now - lastFlow > 125ms)
            confirmed = {};
        if (now - confirmed > 1300ms && miss > 14)
            confirmed = {};
        if (ui.depression < 0) {
            confirmed = lastSteep = now;
            pitch = ui.depression;
            turns.clear();
            return;
        }
        if (now - lastSteep < 350ms && pitch < -49)
            confirmed = {};
        if (std::abs(v[2]) > 7 && speed < 14 && now - confirmed > 180ms) {
            confirmed = {};
            return;
        }
        double mismatch = std::abs(std::remainder(std::atan2(v[0], v[1]) / rad - azimuth, 360.));
        if (ui.Forward() && speed > 18) {
            double slope = std::atan2(v[2], speed) / rad;
            if (mismatch < 16 && speed > 21 && speed < 41 && std::abs(slope) < 45) {
                double q = fit && fit->aligned && fit->sigma < 1.15 ? fit->pitch : slope;
                if (now - banked > 450ms || confirmed == Time{} || std::abs(pitch - q) < 5)
                    accept(now, q, .24, .8);
            }
        } else if (fit && fit->count >= 23 && fit->sigma < 1.36 && (fit->span > 3 || fit->shift > 13) &&
                   std::abs(fit->bias) < 4.5) {
            if (std::abs(pitch - fit->pitch) > 6 && fit->sigma < .9 && now - confirmed > 400ms)
                confirmed = {};
            if (confirmed == Time{} || std::abs(pitch - fit->pitch) < 7)
                accept(now, fit->pitch, .32, 1., continuous);
        }
    }
};

double weight(double deviation) {
    return 1 / (deviation * deviation);
}
} // namespace

struct WindowTracker::Impl {
    std::deque<Frame> history;
    Flow flow;
    Fixes fixes;
    Time last{};
    Attitude state;
    AnchorAlignment adjustment{};
    Instrument instrument{};
    // The long baseline of a slow, stationary orbit can constrain tilt
    // even if no single inter-frame roll is large enough to resolve it.
    double orbit(Time at) {
        const auto& now = history.back();
        const auto xyz = fixes.point(at);
        if (!xyz || now.instrument.Forward() || now.instrument.depression < 0 || at - state.manual < 2s)
            return -999.;
        double quality = 0, value = 0;
        int tries = 0;
        for (auto it = history.rbegin() + 1; it != history.rend() && tries < 3; ++it) {
            if (at - it->at > 1100ms || it->instrument.Forward())
                break;
            auto position = fixes.point(it->at);
            if (!position || cv::norm(*xyz - *position) > 1.1)
                break;
            double yaw = std::remainder(*now.heading - *it->heading, 360.);
            if (std::abs(yaw) < 4 || std::abs(yaw) > 30)
                continue;
            std::vector<PanPair> pairs;
            matches(now, *it, [&](auto p, auto q) { pairs.push_back({q, p}); });
            if (pairs.size() < 23)
                continue;
            ++tries;
            auto fix = SolvePan(pairs, yaw);
            if (fix && fix->quality > quality && fix->inliers >= 24) {
                value = std::atan(.95 * std::tan(fix->pitch * rad)) / rad;
                quality = fix->quality;
            }
        }
        if (quality > 0 && (state.confirmed == Time{} || std::abs(value - state.pitch) < 5))
            state.accept(at, value, .28, .65);
        return quality > 0 ? value : -999.;
    }
    void align(const std::optional<WindowFit>& fit, Time measured, Time at) {
        if (fit && fit->sigma < 1.5 && std::abs(fit->bias) < 4.5 && fit->count >= 24) {
            auto& v = *fit;
            double strength = v.aligned ? .85 : .55;
            adjustment = {measured,
                            at,
                            strength * v.correction[0],
                            strength * v.correction[1],
                            strength * v.correction[2],
                            strength * v.bias};
        }
    }
    void project(PanResult& r, const std::optional<Location>& player, Time measured, Time at) const {
        r.pivot = instrument.Forward() ? AnchorPivot::Powered : AnchorPivot::Orbit;
        if (player && !fixes.trail.empty() && measured == fixes.trail.back().at) {
            if (auto current = fixes.point(at)) {
                auto d = *current - fixes.trail.back().xyz;
                const auto& a = adjustment;
                double strength = std::clamp(1. - elapsed(at, a.camera) / .15, 0., 1.);
                r.adjustment = {measured,
                                at,
                                d[0] + strength * a.east,
                                -d[1] + strength * a.south,
                                d[2] + strength * a.up,
                                strength * a.yaw};
            }
        }
    }
    std::optional<WindowFit> estimate(const std::function<void(const Problem&)>& observe = {}) {
        const auto& now = history.back();
        V velocity = fixes.velocity();
        double speed = std::hypot(velocity[0], velocity[1]);
        bool aligned =
            now.instrument.Forward() && speed > 14 &&
            std::abs(std::remainder(std::atan2(velocity[0], velocity[1]) / rad - *now.heading, 360.)) < 17;
        double angle = state.confirmed == Time{} ? -12. : state.pitch;
        if (aligned)
            angle = std::atan2(velocity[2], speed) / rad;
        if (std::abs(velocity[2]) > 7 && speed < 14)
            angle = -12;
        Problem p;
        std::vector<const Frame*> frames;
        constexpr int delay[maxViews] = {0, 75, 162, 285, 440, 650, 950, 1250, 1600, 1920};
        for (auto it = history.rbegin(); it != history.rend() && frames.size() < maxViews; ++it) {
            if (now.at - it->at < std::chrono::milliseconds(delay[frames.size()]))
                continue;
            auto fix = fixes.point(it->at);
            if (!fix)
                break;
            if (!frames.empty())
                angle = transport(*frames.back(), *it, angle);
            auto ui = it->instrument;
            if (ui.depression < 0)
                angle = ui.depression;
            Lens l;
            l.f = 640 / std::tan(.5 * ui.Fov() * rad);
            l.offset = ui.Offset();
            l.initial = l.p = State(*it->heading * rad, angle * rad, (*fix)[0], (*fix)[1], (*fix)[2]);
            l.weight = State(weight(.85 * rad),
                             weight((ui.depression < 0           ? .6
                                     : aligned && frames.empty() ? 1.3
                                                                 : 12) *
                                    rad),
                             weight(.48), weight(.48), weight(.45));
            l.set();
            p.lens.push_back(l);
            frames.push_back(&*it);
        }
        if (frames.size() < 5)
            return {};
        std::unordered_map<unsigned, int> index;
        for (int i = 0; i < int(frames.size()); ++i) {
            for (auto [id, xy] : frames[i]->marks) {
                auto [entry, added] = index.emplace(id, int(p.points.size()));
                if (added)
                    p.points.emplace_back();
                p.points[entry->second].samples.push_back({i, center(xy)});
            }
        }
        std::erase_if(p.points, [](auto& t) { return t.samples.size() < 3; });
        if (p.points.size() < 15)
            return {};
        std::stable_sort(p.points.begin(), p.points.end(), [](auto& a, auto& b) {
            return int(a.samples.size()) - a.samples.front().frame >
                   int(b.samples.size()) - b.samples.front().frame;
        });
        if (p.points.size() > 80)
            p.points.resize(80);
        if (observe) observe(p);
        if (!p.solve())
            return {};
        auto r = p.read(now.at);
        if (r) {
            r->aligned = aligned;
        }
        return r;
    }
};

WindowTracker::WindowTracker() : impl(std::make_unique<Impl>()) {}
WindowTracker::~WindowTracker() = default;
void WindowTracker::Clear() {
    *impl = Impl{};
}
WindowState WindowTracker::Push(const cv::Mat& panel, Time at, std::optional<double> heading,
                                std::optional<Location> player, Time measured, std::optional<double> pitch) {
    auto& w = *impl;
    if (panel.type() != CV_8U || panel.size() != cv::Size(890, 384)) {
        Clear();
        return {};
    }
    if (at <= w.last)
        return {};
    if (at - w.last > 225ms)
        Clear();
    w.last = at;
    if (w.fixes.add(at, player, measured)) {
        w.state = {};
        w.flow = {};
        w.history.clear();
        w.instrument = {};
        w.adjustment = {};
    }
    bool key =
        heading && *heading >= 0 && *heading < 360 && (w.history.empty() || at - w.history.back().at >= 74ms);
    w.flow.advance(panel, key);
    WindowState out{};
    auto vel = w.fixes.velocity();
    auto& state = w.state;
    out.speed = std::hypot(vel[0], vel[1]);
    if (key || w.instrument.depression < 0 || std::abs(state.pitch) > 36) {
        w.instrument = ReadInstrument(panel);
        if (w.instrument.Forward() && out.speed > 15) {
            state.lastBoost = at;
            state.boost = w.instrument.boost;
        } else if (at - state.lastBoost < 330ms && out.speed > 19 && w.instrument.depression == 0) {
            w.instrument.boost = state.boost;
        } else
            w.instrument.boost = -1;
    }
    out.instrument = w.instrument;
    auto spin = rotate(w.flow.pairs, 640 / std::tan(.5 * rad * w.instrument.Fov()));
    out.slope = std::atan2(vel[2], out.speed) / rad;
    out.mismatch = std::abs(std::remainder(std::atan2(vel[0], vel[1]) / rad - heading.value_or(-1.), 360.));
    out.tilt = spin.tilt;
    out.turn = spin.turn;
    out.angle = spin.angle;
    out.spread = spin.spread;
    out.inliers = spin.count;
    if (w.instrument.Forward()) {
        if (auto flow = SolveFlightFlow(w.flow.pairs)) {
            auto f = 640 / std::tan(.5 * rad * w.instrument.Fov());
            spin.tilt = std::atan(flow->vertical / f) / rad;
            spin.count = std::max(spin.count, flow->inliers);
        }
    }
    state.track(at, spin, vel, w.instrument);
    if (!key && w.instrument.depression < 0 && at - state.manual > 2s) {
        state.confirmed = state.lastSteep = at;
        state.pitch = w.instrument.depression;
        state.turns.clear();
    }
    if (pitch && std::abs(*pitch) < 68) {
        state.manual = at;
        state.confirmed = at;
        state.pitch = *pitch;
        state.turns.clear();
        w.history.clear();
    }
    if (key && w.flow.marks.size() > 10) {
        if (w.instrument.depression < 0 && at - state.manual > 2s)
            state.pitch = w.instrument.depression;
        w.history.push_back({at, out.instrument, heading, w.flow.marks});
        while (at - w.history.front().at > 2100ms)
            w.history.pop_front();
        w.orbit(at);
        out.fit = w.estimate();
        w.align(out.fit, measured, at);
        state.correct(at, *heading, vel, w.instrument, out.fit);
    }

    if (out.speed < 4 && std::abs(vel[2]) > 6 && w.instrument.depression == 0 && at - state.manual > 2s &&
        (state.turns.empty() || at - state.turns.back().at > 250ms))
        state.confirmed = {};
    if (state.lastSupport == 0 || at - state.confirmed > 7s || state.confirmed == Time{} ||
        at - state.lastFlow > 140ms || at - state.headingAt > 420ms || !(std::abs(state.pitch) < 70))
        return out;
    auto& r = out.tracked;
    r.horizontalFov = w.instrument.Fov();
    r.rightOffset = w.instrument.Offset();
    r.source = pitch                                           ? Source::Manual
               : w.instrument.Forward()                        ? Source::Flight
               : w.instrument.depression < 0                   ? Source::Gauge
               : out.fit && state.confirmed == at              ? Source::Window
               : !state.turns.empty() && state.confirmed == at ? Source::Turn
                                                               : Source::Flow;
    if (w.instrument.Forward() && measured <= at && at - measured < 250ms && out.speed > 18 && out.speed < 42) {
        r.eastSpeed = vel[0];
        r.southSpeed = -vel[1];
    }
    w.project(r, player, measured, at);
    r.view = Reading{state.pitch, state.lastSupport};
    return out;
}
} // namespace DirectionHud::Vision

#include "SceneTracker.inc"
