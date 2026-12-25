#include "SceneMotion.h"
#include "Runtime/LatestTaskWorker.h"
#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>
#include <semaphore>
#include <stdexcept>
#include <utility>

namespace DirectionHud::Vision::Scene {
namespace {
using namespace std::chrono_literals;
// Only ancillary vision threads wait for a batch. Each helper owns one
// reusable below-normal worker, with no separate queue of stale frames.
struct Helper {
    std::binary_semaphore done{0};
    LatestTaskWorker<std::function<void()>, int> worker{[](auto task) {
                                                            task();
                                                            return 1;
                                                        },
                                                        [this] { done.release(); }};
};
struct Batch {
    std::unique_ptr<Helper[]> helpers;
    void operator()(size_t count, const std::function<void(size_t)>& fn) {
        if (!count)
            return;
        if (!helpers)
            helpers = std::make_unique<Helper[]>(2);
        std::atomic_size_t next{0};
        auto work = [&] {
            for (size_t i = next++; i < count; i = next++)
                fn(i);
        };
        size_t active = 0;
        std::exception_ptr failure;
        try {
            for (; active < std::min(count - 1, size_t(2)); ++active)
                if (!helpers[active].worker.Submit(work))
                    throw std::runtime_error("scene worker unavailable");
            work();
        } catch (...) {
            failure = std::current_exception();
        }
        // Always join the entire batch before destroying any captured references.
        for (size_t i = 0; i < active; ++i) {
            helpers[i].done.acquire();
            int result = 0;
            std::string error;
            if (!helpers[i].worker.Take(result, error) || !result)
                failure = std::make_exception_ptr(std::runtime_error("scene worker: " + error));
        }
        if (failure)
            std::rethrow_exception(failure);
    }
};
constexpr double rad = CV_PI / 180;
const double focal = 480 / std::tan(37 * rad);
double seconds(Time a, Time b) { return std::chrono::duration<double>(a - b).count(); }
double median(std::vector<double> values) {
    if (values.empty())
        return 0;
    const size_t n = values.size() / 2;
    auto mid = values.begin() + n;
    std::nth_element(values.begin(), mid, values.end());
    return values.size() % 2 ? *mid : (*mid + *std::max_element(values.begin(), mid)) * .5;
}
double deviation(std::vector<double> v, double center) {
    for (auto& t : v)
        t = std::abs(t - center);
    return median(std::move(v));
}
double span(const std::vector<double>& v) {
    if (v.empty())
        return 0;
    auto [a, b] = std::minmax_element(v.begin(), v.end());
    return *b - *a;
}

// Recover large inter-frame motion only when sparse tracking is weak.
// Exclude UI and the moving character in both search directions.
bool usable(int x, int y) {
    const int d = std::abs(x - 215);
    return !((y < 65 && d > 96) || (y > 66 && d < 57) || (y > 51 && d > 89 && d < 158) || (y < 22 && d < 72));
}
struct PatchImage {
    cv::Mat fine, coarse;
    explicit PatchImage(const cv::Mat& src) {
        auto m = src.clone();
        m(cv::Rect(70, 95, 174, 289)).setTo(0);
        m(cv::Rect(610, 95, 180, 289)).setTo(0);
        cv::resize(m, fine, {445, 192}, 0, 0, cv::INTER_AREA);
        fine.convertTo(fine, CV_32F);
        cv::Mat low;
        cv::GaussianBlur(fine, low, {}, 4.);
        fine -= low;
        cv::resize(fine, coarse, {223, 96}, 0, 0, cv::INTER_AREA);
    }
};
struct Shift {
    double x, y, u, v, w;
};
void proposals(const PatchImage& a, const PatchImage& b, int sign, int stride, std::vector<Shift>& found) {
    cv::Mat corr;
    int index = 0;
    for (int x = 135; x < 298; x += 11)
        for (int y = 16; y < 175; y += 14) {
            if (!usable(x, y) || (index++ % stride) != 0)
                continue;
            int u = x / 2, v = y / 2;
            auto patch = a.coarse(cv::Rect(u - 6, v - 6, 12, 12));
            cv::Scalar mean, sd;
            cv::meanStdDev(patch, mean, sd);
            if (sd[0] < .42)
                continue;
            int top = std::max(0, v - 41);
            auto area = b.coarse(cv::Range(top, std::min(v + 41, b.coarse.rows)), cv::Range(u - 43, u + 43));
            cv::matchTemplate(area, patch, corr, cv::TM_CCOEFF_NORMED);
            cv::Point p;
            double sim, next;
            cv::minMaxLoc(corr, nullptr, &sim, nullptr, &p);
            if (sim < .38)
                continue;
            int dx = 2 * (p.x - 37), dy = 2 * (p.y + top + 6 - v);
            if (dx * dx + dy * dy < 10 || !usable(x + dx, y + dy))
                continue;
            corr(cv::Rect(p.x - 2, p.y - 2, 5, 5) & cv::Rect(0, 0, corr.cols, corr.rows)).setTo(-1);
            cv::minMaxLoc(corr, nullptr, &next);
            if (next > sim * .96)
                continue;
            auto box = cv::Rect(x + dx - 13, y + dy - 13, 26, 26) & cv::Rect(0, 0, b.fine.cols, b.fine.rows);
            if (box.height < 22 || box.width < 22)
                continue;
            cv::matchTemplate(b.fine(box), a.fine(cv::Rect(x - 11, y - 11, 22, 22)), corr,
                              cv::TM_CCOEFF_NORMED);
            cv::minMaxLoc(corr, nullptr, &sim, nullptr, &p);
            int i = p.x + box.x + 11, j = p.y + box.y + 11;
            if (sim >= .43 && usable(i, j) && (i - x) * (i - x) + (j - y) * (j - y) >= 25)
                found.push_back(
                    {(i + x) * .5, (j + y) * .5, double(sign * (i - x)), double(sign * (j - y)), sim});
        }
}
std::optional<double> recover(const cv::Mat& old, const Capture& now, double previous, Batch& batch) {
    PatchImage a(old), b(now.panel);
    // Flat frames and nearly stationary texture do not warrant a large
    // displacement search. Ignore the fixed mask boundaries in this test.
    if (std::abs(now.tilt) < .6) {
        const auto area = cv::Rect(136, 16, 154, 142);
        double change = cv::norm(a.fine(area), b.fine(area), cv::NORM_L2SQR);
        if (change < .18 * cv::norm(a.fine(area), cv::NORM_L2SQR) || change < 1200)
            return {};
    }
    // Sample the whole crop at half density. Keep the dense search when
    // the preceding tilt was large and the primary tracks have collapsed.
    const int stride = now.count < 9 && std::abs(previous) > 2.8 ? 1 : 2;
    std::vector<Shift> shifts, back;
    batch(2, [&](size_t i) {
        if (!i)
            proposals(a, b, 1, stride, shifts);
        else
            proposals(b, a, -1, stride, back);
    });
    shifts.insert(shifts.end(), back.begin(), back.end());
    if (shifts.size() < 8)
        return {};
    auto dist = [](auto& p, auto& q) { return (p.u - q.u) * (p.u - q.u) + (p.v - q.v) * (p.v - q.v); };
    double best = 0;
    Shift peak{};
    for (auto& p : shifts) {
        double s = 0;
        for (auto& q : shifts)
            s += std::max(0., 1 - dist(p, q) / 49) * q.w;
        if (s > best) {
            best = s;
            peak = p;
        }
    }
    std::vector<double> dy, xs;
    for (auto& p : shifts)
        if (dist(peak, p) < 36) {
            double x = (p.x - 214.75) / 425., y = (p.y - 149.75) / 425.;
            dy.push_back((p.v - p.u * x * y) / (1 + y * y));
            xs.push_back(p.x);
        }
    double tilt = std::atan(median(dy) * std::tan(.5 * now.fov * rad) / 320) / rad;
    int n = int(xs.size());
    if (n < 8 || std::abs(tilt) < .92 || std::abs(tilt) > 9 ||
        (span(xs) < 66 && (n < 13 || previous * tilt <= 0 || std::abs(previous - tilt) > 2.2)) ||
        std::abs(tilt) < std::abs(now.tilt) + .42 || tilt * now.tilt < -.5 ||
        (now.count < 9 && previous * tilt < 0 && std::abs(previous) > 1) ||
        (now.count >= 9 && std::abs(tilt - now.tilt) > 4 && n < 16))
        return {};
    return tilt;
}
struct Adjacent {
    Batch batch;
    Time last{};
    cv::Mat previous;
    double tilt{};
    Observation operator()(const Capture& a, bool) {
        Observation out{a.at};
        if (!previous.empty() && a.at - last <= 75ms && a.initial <= 42 && a.speed <= 17 &&
            (a.count <= 24 || (a.count <= 42 && std::abs(a.tilt) > .45)))
            out.tilt = recover(previous, a, a.at - last > 52ms ? 0. : tilt, batch);
        previous = a.panel;
        last = a.at;
        tilt = out.tilt.value_or(a.tilt);
        return out;
    }
};

bool clear(cv::Point2f pt) {
    double x = pt.x / .75, y = pt.y / .75;
    return (x > 20 && x < 940 && y > 427 && y < 637 && (x < 446 || x > 808)) ||
           (y > 110 && y < 185 && x > 224 && x < 1090 && (x < 574 || x > 704)) ||
           (x > 442 && x < 535 && y > 163 && y < 331) || (x > 764 && x < 837 && y > 163 && y < 340) ||
           (x > 32 && x < 150 && y > 183 && y < 264);
}
struct Sample {
    Capture data;
    cv::Mat contrast;
    const cv::Mat& image() {
        if (contrast.empty()) {
            auto a = data.wide.clone();
            a(cv::Rect(210, 116, 131, 217)).setTo(0);
            a(cv::Rect(615, 116, 135, 217)).setTo(0);
            cv::Mat base;
            cv::GaussianBlur(a, a, {5, 5}, 1.1);
            cv::blur(a, base, {31, 31});
            cv::addWeighted(a, 4.5, base, -3.7, 64, contrast);
            data.wide.release();
        }
        return contrast;
    }
    bool fresh() const { return data.player && data.at >= data.measured && data.at - data.measured <= 200ms; }
};
using P = cv::Point2f;
using Pairs = std::vector<PanPair>;
using Pyramid = std::vector<cv::Mat>;
Pyramid verticalPyramid(Sample& sample) {
    Pyramid levels;
    cv::buildOpticalFlowPyramid(sample.image(), levels, {17, 17}, 2);
    return levels;
}
Pairs outer(Sample& a, Sample& b, double yaw = 0, const Pyramid* destination = nullptr) {
    static const auto grid = [] {
        std::vector<P> pts;
        for (float y = 10; y < 540; y += 13)
            for (float x = 10; x < 960; x += 13)
                if (clear({x, y}))
                    pts.emplace_back(x, y);
        return pts;
    }();
    const bool vertical = destination != nullptr;
    // Each vertical baseline uses the same endpoint, in both directions.
    // Reuse its pyramid and derivatives. Keep all scratch local to this batch.
    const auto source = vertical ? verticalPyramid(a) : Pyramid{};
    std::vector<P> q, p, back;
    std::vector<uchar> ok;
    std::vector<float> err;
    const P center(479.5f, 269.5f);
    // Initialize large-turn LK searches from the compass interval, then fit
    // the model independently using only bidirectionally matched features.
    if (yaw != 0) {
        double pitch = std::abs(a.data.prior) < 70 ? a.data.prior * rad : -.35;
        double u = -yaw * std::cos(pitch), roll = yaw * std::sin(pitch), tilt = b.data.tilt;
        for (auto pt : grid) {
            double x = (pt.x - center.x) / focal, y = (pt.y - center.y) / focal;
            q.emplace_back(float(pt.x + focal * rad * ((1 + x * x) * u + x * y * tilt - y * roll)),
                           float(pt.y + focal * rad * (x * y * u + (1 + y * y) * tilt + x * roll)));
        }
    }
    auto lk = [&](bool reverse, const std::vector<P>& from, std::vector<P>& to) {
        if (vertical)
            cv::calcOpticalFlowPyrLK(reverse ? *destination : source, reverse ? source : *destination,
                                     from, to, ok, err, {17, 17}, 2, {3, 12, .04}, 0, 2.e-6);
        else
            cv::calcOpticalFlowPyrLK(reverse ? b.image() : a.image(), reverse ? a.image() : b.image(),
                                     from, to, ok, err, {23, 23}, yaw != 0 ? 2 : 3, {3, 24, .02},
                                     yaw != 0 ? cv::OPTFLOW_USE_INITIAL_FLOW : 0, 2.e-6);
    };
    lk(false, grid, q);
    for (size_t i = 0; i < grid.size(); ++i)
        if (ok[i] && err[i] < 24 && clear(q[i])) {
            // The elevation fit ignores these rays even on a perfect
            // backward match. Do not launch those searches.
            if (vertical && (std::abs(grid[i].x - center.x) <= 85 || cv::norm(q[i] - grid[i]) <= .8))
                continue;
            q[p.size()] = q[i];
            p.push_back(grid[i]);
        }
    if (p.size() < 9)
        return {};
    q.resize(p.size());
    if (yaw != 0)
        back = p;
    lk(true, q, back);
    Pairs out;
    for (size_t i = 0; i < p.size(); ++i)
        if (ok[i] && cv::norm(back[i] - p[i]) < 1.35)
            out.push_back({p[i] - center, q[i] - center});
    return out;
}
Pairs inner(const Capture& a, const Capture& b) {
    Pairs out;
    const P center(429.5f, 299.5f);
    for (size_t i = 0, j = 0; i < a.marks.size() && j < b.marks.size();) {
        auto& s = a.marks[i];
        auto& t = b.marks[j];
        if (s.id == t.id)
            out.push_back({(s.xy - center) * .75f, (t.xy - center) * .75f});
        if (s.id <= t.id)
            ++i;
        if (s.id >= t.id)
            ++j;
    }
    return out;
}
// Fit angular velocity and isotropic scale at ray midpoints. Start with
// two widely separated tracks, then down-weight inconsistent depths.
struct Rotation {
    double tilt{}, yaw{}, u{}, roll{}, scale{}, width{}, height{}, dt{};
    int count{}, total{};
};
Rotation solve(const Pairs& pairs, double dt, int side = 0) {
    struct Row {
        cv::Vec4d x, y;
        double u, v;
        double error(const cv::Vec4d& d) const {
            double a = x.dot(d) - u, b = y.dot(d) - v;
            return a * a + b * b;
        }
    };
    std::vector<Row> rows;
    for (auto [a, b] : pairs) {
        if (side && (side * a.x <= 65 || side * b.x <= 65))
            continue;
        const double x = (a.x + b.x) * .5 / focal, y = (a.y + b.y) * .5 / focal;
        rows.push_back({{1 + x * x, x * y, -y, x}, {x * y, 1 + y * y, x, y}, b.x - a.x, b.y - a.y});
    }
    if (rows.size() < 9)
        return {};
    cv::RNG rng(2);
    double best = 0;
    cv::Vec4d d{};
    for (int i = 0; i < 160; ++i) {
        auto& a = rows[rng.uniform(0, int(rows.size()))];
        auto& b = rows[rng.uniform(0, int(rows.size()))];
        if (std::abs(a.x[3] - b.x[3]) + .7 * std::abs(a.y[3] - b.y[3]) <= .29)
            continue;
        cv::Matx44d m;
        for (int j = 0; j < 4; ++j) {
            m(0, j) = a.x[j];
            m(1, j) = a.y[j];
            m(2, j) = b.x[j];
            m(3, j) = b.y[j];
        }
        cv::Vec4d trial(m.solve(cv::Vec4d(a.u, a.v, b.u, b.v)).val);
        double score = 0;
        for (auto& r : rows)
            score += std::max(0., 1 - r.error(trial) / (2.2 * 2.2));
        if (score > best) {
            d = trial;
            best = score;
        }
    }
    if (best < 5)
        return {};
    Rotation out;
    for (double cut : {2.5, 1.6, 1.05, .9}) {
        auto m = cv::Matx44d::eye() * 1e-6;
        cv::Vec4d rhs{};
        double l = 1, r = -1, t = 1, b = -1;
        int n = 0;
        for (auto& a : rows) {
            double w = 1 - a.error(d) / (cut * cut);
            if (w <= 0)
                continue;
            m += (a.x * a.x.t() + a.y * a.y.t()) * w;
            rhs += (a.u * a.x + a.v * a.y) * w;
            if (w <= .1)
                continue;
            ++n;
            l = std::min(l, a.x[3]);
            r = std::max(r, a.x[3]);
            t = std::min(t, a.y[3]);
            b = std::max(b, a.y[3]);
        }
        if (n < 8)
            return {};
        d = cv::Vec4d(m.solve(rhs, cv::DECOMP_CHOLESKY).val);
        out.width = (r - l) * focal;
        out.height = (b - t) * focal;
        out.count = n;
    }
    d *= 1 / (focal * rad);
    out.tilt = d[1];
    out.yaw = std::copysign(std::hypot(d[0], d[2]), -d[0]);
    out.u = d[0];
    out.roll = d[2];
    out.scale = d[3];
    out.total = int(rows.size());
    out.dt = dt;
    return out;
}
using Slice = std::vector<Rotation>;
std::optional<double> sweep(const Slice& z, double delta, double lateral, bool side = false,
                            bool partial = false) {
    double sign = std::copysign(1., delta), yaw = 0, tail = 0;
    std::vector<double> votes;
    for (auto i = z.rbegin(); i != z.rend(); ++i) {
        auto& r = *i;
        tail += r.tilt;
        const double width = side ? 155 : (partial ? 240 : 420);
        const double height = side ? 175 : (partial ? 80 : 210);
        const int minimum = side ? 15 : (partial ? 26 : 35);
        if (r.yaw * sign <= .45 || r.width <= width || r.height <= height || r.count < minimum ||
            r.count < r.total * .14 || std::abs(r.scale) >= .52 * r.dt * 60)
            continue;
        yaw += r.yaw;
        const double p = std::atan2(sign * r.roll * .937, -sign * (r.u + lateral * r.dt / 100 / rad)) / rad;
        votes.push_back(p + 1.06 * (tail - .5 * r.tilt));
    }
    if (votes.size() < (partial ? 2 : 3) || (!side && std::abs(yaw) < 2.8) || yaw / delta <= .45 ||
        yaw / delta >= 1.65)
        return {};
    // Two longer intervals at 30 Hz may span the same physical turn as
    // several short ones. Demand tighter agreement, for correction only.
    if (partial && (span(votes) > 3 || yaw / delta < .53 || yaw / delta > 1.25))
        return {};
    const double m = median(votes);
    if (span(votes) > (side ? 10. : 14.) || deviation(votes, m) > 2 || std::abs(m) >= 69)
        return {};
    return m;
}

// Translate the two-camera epipolar equation into a scalar residual per
// feature. Eliminate depth, search the pitch increment and refine both
// angles. Require real vertical parallax and a well-conditioned fit.
struct Vertical {
    Time origin;
    double pitch, step, dz;
};
std::optional<Vertical> elevation(const Pairs& pairs, double dz, Time from, bool center) {
    std::vector<cv::Vec4d> rays;
    for (auto [p, q] : pairs)
        if (std::abs(p.x) > (center ? 72 : 85) && cv::norm(q - p) > (center ? 1.7 : .8))
            rays.emplace_back(p.x / focal, p.y / focal, q.x / focal, q.y / focal);
    if (rays.size() < (center ? 45 : 55))
        return {};
    double best = 1e9, pitch = 0, d = 0;
    std::vector<double> votes, err, amt, xs;
    for (int k = -6; k <= 6; ++k) {
        double a = std::cos(k * rad), b = std::sin(k * rad);
        votes.clear();
        err.clear();
        for (auto& q : rays) {
            double x = q[0], y = q[1], u = q[2], v = q[3];
            double left = x - u * (a - y * b), right = x * v - u * (b + y * a);
            if (std::abs(right) >= 1e-5)
                votes.push_back(std::atan(-left / right));
        }
        if (votes.size() < 6)
            continue;
        double p = median(votes), c = std::cos(p), h = std::sin(p);
        for (auto& q : rays) {
            double x = q[0], y = q[1], u = q[2], v = q[3];
            err.push_back(std::abs(c * (x - u * (a - y * b)) + h * (x * v - u * (b + y * a))) * focal);
        }
        double cost =
            median(err) / std::max(.4, std::abs(c)) + .006 * std::abs(k) + (std::abs(p) > 1.3 ? 50. : 0.);
        if (cost < best) {
            best = cost;
            pitch = p;
            d = k * rad;
        }
    }
    if (best >= 50)
        return {};
    cv::Matx22d cov{};
    for (double cut : {3., 2., 1.2, .8, .6, .5, .5, .5}) {
        double a = std::cos(pitch - d), b = std::sin(pitch - d), c = std::cos(pitch), h = std::sin(pitch);
        auto normal = cv::Matx22d::eye() * 1.e-6;
        normal(1, 1) += 1 / .0036;
        cv::Vec2d rhs(0, d / .0036);
        for (auto& q : rays) {
            double x = q[0], y = q[1], u = q[2], v = q[3];
            double e = x * (c + v * h) - u * (a + y * b);
            double w = focal * focal / (cut * cut + e * e * focal * focal);
            cv::Vec2d jac(x * (v * c - h) - u * (y * a - b), u * (y * a - b));
            normal += (jac * jac.t()) * w;
            rhs += jac * (w * e);
        }
        cov = normal.inv();
        const auto move = cov * rhs;
        pitch -= std::clamp(move[0], -.34, .34);
        d -= std::clamp(move[1], -.1, .1);
    }
    double a = std::cos(pitch - d), b = std::sin(pitch - d), c = std::cos(pitch), h = std::sin(pitch);
    double angle = (pitch + std::asin(std::clamp(6.3 * (c - a) / dz, -1., 1.))) / rad;
    if (!(std::abs(angle) < 55 && std::abs(d) < 6 * rad && std::sqrt(cov(1, 1)) < .75 * rad &&
          std::sqrt(cov(0, 0)) < (center ? 3 : 2) * rad))
        return {};
    err.clear();
    for (auto& q : rays) {
        double x = q[0], y = q[1], u = q[2], v = q[3];
        double e = std::abs(x * (c + v * h) - u * (a + y * b)) * focal;
        double shift = ((v - y) * std::cos(d) - (1 + v * y) * std::sin(d)) * focal * std::copysign(1., dz);
        if (e < 1 && shift > 1.2)
            xs.push_back(x * focal);
        err.push_back(e);
        amt.push_back(shift);
    }
    std::sort(amt.begin(), amt.end());
    if (xs.size() < (center ? 45 : 55) || xs.size() < rays.size() * (center ? .63 : .5) ||
        span(xs) < (center ? 375 : 450) || median(err) >= (center ? .62 : .72) ||
        amt[amt.size() / 4] <= 1.5 || amt[amt.size() * 3 / 4] >= 115)
        return {};
    return Vertical{from, angle, d / rad, dz};
}

struct LiftHistory {
    struct Vote {
        Time at;
        double value, direction;
    };
    std::deque<Vote> recent;
    std::deque<std::pair<Time, double>> record;
    Time hold{};
    double result{};
    std::optional<double> update(Time at, const std::vector<Vertical>& pool) {
        while (!recent.empty() && at - recent.front().at > 400ms)
            recent.pop_front();
        while (!record.empty() && at - record.front().first > 605ms)
            record.pop_front();
        if (pool.empty() ||
            std::none_of(pool.begin(), pool.end(), [](auto& a) { return std::abs(a.dz) >= 2; }))
            return {};
        double dz = pool.front().dz;
        if (!recent.empty() && dz * recent.back().direction < 0)
            *this = {};
        std::vector<double> votes, steps, prior;
        bool distinct = false;
        for (auto& r : pool) {
            distinct |= r.origin != pool.front().origin;
            votes.push_back(r.pitch);
            for (auto [t, p] : record)
                if (t == r.origin)
                    steps.push_back(p + r.step);
        }
        double candidate = median(votes);
        for (auto& vote : recent)
            if (std::abs(vote.value - candidate) < 5)
                prior.push_back(vote.value);
        if (!prior.empty() && deviation(votes, candidate) < 4) {
            prior.insert(prior.end(), 2, candidate);
            double guess = median(prior);
            if (at - hold > 235ms) {
                result = guess;
                hold = at;
            } else if (!steps.empty()) {
                double predicted = median(steps);
                result = predicted + std::clamp(.24 * (guess - predicted), -1., 1.);
                hold = at;
            } else if (std::abs(guess - result) < 5) {
                result += std::clamp(.5 * (guess - result), -1.35, 1.35);
                hold = at;
            }
        } else if ((distinct || !recent.empty()) && at - hold <= 235ms && steps.size() >= 2 &&
                   span(steps) < 3) {
            result = median(steps);
            hold = at;
        }
        recent.push_back({at, candidate, dz});
        // Reusing a held reading here would restart its age on delivery.
        if (at != hold || !(std::abs(result) < 60))
            return {};
        record.emplace_back(at, result);
        return result;
    }
};

struct Periphery {
    Batch batch;
    std::deque<Sample> frames;
    LiftHistory lift;
    Time fixedSince{};
    double fixedHeading = -1;

    double lateral(int end, double heading) const {
        auto& a = frames[end].data;
        if (!a.player)
            return 0;
        for (int i = end - 1; i >= 0; --i) {
            auto& b = frames[i].data;
            if (a.at - b.at < 295ms)
                continue;
            double dt = seconds(a.measured, b.measured);
            if (!b.player || dt <= .14 || dt >= .5)
                break;
            return std::clamp((((*a.player)[0] - (*b.player)[0]) * std::cos(heading * rad) +
                               ((*a.player)[1] - (*b.player)[1]) * std::sin(heading * rad)) /
                                  dt,
                              -14., 14.);
        }
        return 0;
    }
    int previous(int j) const {
        for (int i = j - 1; i >= 0; --i)
            if (frames[i].data.heading >= 0)
                return i;
        return -1;
    }
    // Estimate roll induced by sideways travel only when at least two
    // earlier compass intervals agree on the shear per unit of travel.
    void compensate(Observation& out, int start, double delta, double right, Slice fit) {
        auto& now = frames.back().data;
        int end = int(frames.size()) - 1;
        double speed = lateral(end, now.heading);
        if (std::abs(speed) < 4)
            return;
        std::vector<double> candidates;
        for (int j = start, i = previous(j); i >= 0 && candidates.size() < 3; j = i, i = previous(j)) {
            auto& a = frames[i].data;
            auto& b = frames[j].data;
            if (now.at - b.at > 600ms || b.at - a.at > 160ms ||
                std::abs(std::remainder(b.heading - now.heading, 360.)) > 28)
                break;
            if (std::abs(std::remainder(b.heading - a.heading, 360.)) > .18 || b.speed > 16)
                continue;
            double v = lateral(j, b.heading);
            if (v * speed <= 0 || std::abs(v) < 3)
                continue;
            std::vector<double> roll;
            for (int k = i + 1; k <= j; ++k) {
                auto& q = frames[k];
                auto& p = frames[k - 1];
                double dt = seconds(q.data.at, p.data.at);
                if (std::abs(q.data.tilt) > 1 || dt > .056) {
                    roll.clear();
                    break;
                }
                auto r = solve(outer(p, q), dt);
                if (r.count >= 90 && r.width > 400 && r.height > 200)
                    roll.push_back(r.roll / (30 * dt));
            }
            if (roll.size() >= 2 && span(roll) <= .22)
                candidates.push_back(median(roll) * 30 / v);
        }
        if (candidates.size() < 2)
            return;
        double shear = median(candidates);
        if (std::abs(shear * speed / 30) < .065 || deviation(candidates, shear) * std::abs(speed) / 30 > .08)
            return;
        for (auto& r : fit) {
            double travel = speed * r.dt - 6.3 * rad * r.yaw * std::cos(*out.turn * rad);
            r.roll -= std::clamp(shear * travel, -.28, .28);
        }
        auto p = sweep(fit, delta, right);
        if (p && std::abs(*p - *out.turn) < 10)
            out.turn = p;
    }
    void turn(Observation& out, int end, bool busy) {
        int start = previous(end);
        if (start < 0 || end - start < 3)
            return;
        const auto& now = frames[end].data;
        auto& old = frames[start].data;
        double delta = std::remainder(now.heading - old.heading, 360.);
        if (now.at - old.at > 200ms || std::abs(delta) < 3.5 || now.speed >= 16)
            return;
        double sum = 0;
        bool weak = std::abs(old.prior) >= 26;
        for (int i = start + 1; i <= end; ++i) {
            auto& r = frames[i].data;
            if (r.at - frames[i - 1].data.at > 60ms)
                return;
            sum += r.turn;
            weak |= std::abs(r.prior) >= 26 || (std::abs(r.turn) >= .65 && std::abs(r.angle) > 26);
        }
        if (!weak && std::abs(std::abs(delta) - std::abs(sum)) <= std::max(1.8, .42 * std::abs(delta)))
            return;
        double right = lateral(end, now.heading - .5 * delta);
        Slice all(end - start), left, rightSide;
        std::vector<Pairs> matches(all.size());
        for (int j = start; j <= end; ++j)
            frames[j].image();
        batch(all.size(), [&](size_t i) {
            auto& a = frames[start + i];
            auto& b = frames[start + i + 1];
            matches[i] = outer(a, b, delta * seconds(b.data.at, a.data.at) / seconds(now.at, old.at));
            all[i] = solve(matches[i], seconds(b.data.at, a.data.at));
        });
        auto pitch = sweep(all, delta, right);
        if (!pitch) {
            auto partial = sweep(all, delta, right, false, true);
            if (partial && std::abs(*partial) > 38) {
                out.turn = partial;
                out.correctionOnly = true;
            }
            return;
        }
        if (!pitch || std::abs(*pitch) <= 38)
            return;
        out.turn = pitch;
        for (size_t i = 0; i < all.size(); ++i) {
            left.push_back(solve(matches[i], all[i].dt, -1));
            rightSide.push_back(solve(matches[i], all[i].dt, 1));
        }
        auto l = sweep(left, delta, right, true), r = sweep(rightSide, delta, right, true);
        out.supported = l && r && std::abs(*l - *r) <= 5;
        // A temporal cross-check requires disjoint pairs. Never split one
        // long frame into two fictitious measurements.
        if (!out.supported && all.size() >= 6) {
            auto mid = all.begin() + all.size() / 2;
            double tail = 0;
            for (auto it = mid; it != all.end(); ++it)
                tail += it->tilt;
            auto first = sweep(Slice(all.begin(), mid), delta * .5, right);
            auto last = sweep(Slice(mid, all.end()), delta * .5, right);
            out.supported = first && last && std::abs(*first + 1.06 * tail - *last) < 5;
        }
        if (!busy)
            compensate(out, start, delta, right, all);
    }
    std::optional<double> climb(int end, bool busy) {
        const auto& now = frames[end].data;
        if (now.count < 16 || std::abs(now.tilt) > 1.2 || now.at - fixedSince < 195ms)
            return {};
        std::vector<std::pair<int, double>> baselines;
        int last = end;
        double direction = 0;
        for (int i = previous(end); i >= 0; i = previous(i)) {
            const auto& past = frames[i].data;
            if (!frames[i].fresh() || past.at < fixedSince || now.at - past.at > 605ms ||
                frames[last].data.at - past.at > 200ms ||
                std::abs(std::remainder(now.heading - past.heading, 360.)) > .32)
                break;
            double step = (*frames[last].data.player)[2] - (*past.player)[2];
            if (step * direction < 0)
                break;
            direction += step;
            last = i;
            double dt = seconds(now.at, past.at);
            if (dt >= .195 && std::abs(direction) >= 1 && std::abs(direction) <= 22 * dt + 2)
                baselines.emplace_back(i, direction);
        }
        if (std::abs(direction) < 2)
            return {};
        if (busy && baselines.size() > 3)
            baselines = {baselines.front(), baselines[baselines.size() / 2], baselines.back()};
        std::vector<Vertical> pool;
        std::vector<std::optional<Vertical>> estimates(baselines.size() * 2);
        if (baselines.empty())
            return lift.update(now.at, pool);
        const auto destination = verticalPyramid(frames[end]);
        batch(baselines.size(), [&](size_t k) {
            auto [i, dz] = baselines[k];
            auto& a = frames[i];
            estimates[k * 2] = elevation(inner(a.data, now), dz, a.data.at, true);
            estimates[k * 2 + 1] = elevation(outer(a, frames[end], 0, &destination), dz, a.data.at, false);
        });
        for (auto& q : estimates)
            if (q)
                pool.push_back(*q);
        return lift.update(now.at, pool);
    }
    Observation operator()(const Capture& a, bool busy) {
        auto at = a.at;
        Observation out{at};
        while (!frames.empty() && (frames.size() >= 40 || at - frames.front().data.at > 950ms))
            frames.pop_front();
        frames.push_back({a});
        int end = int(frames.size()) - 1;
        bool fixed = end > 0 && a.speed < 3 && frames.back().fresh() && frames[end - 1].fresh() &&
                     frames[end - 1].data.at >= fixedSince && at - frames[end - 1].data.at <= 120ms &&
                     (*frames[end - 1].data.player)[0] == (*a.player)[0] &&
                     (*frames[end - 1].data.player)[1] == (*a.player)[1] &&
                     (a.heading < 0 || std::abs(std::remainder(a.heading - fixedHeading, 360.)) <= .35);
        if (!fixed) {
            lift = {};
            fixedSince = at;
            fixedHeading = a.heading;
        }
        if (a.heading < 0)
            return out;
        if (fixedHeading < 0)
            fixedHeading = a.heading;
        turn(out, end, busy);
        if (!out.turn && fixed)
            out.lift = climb(end, busy);
        return out;
    }
};

// Serial ownership of each history. Work may finish after cancellation;
// check the generation at publication, not just at dequeue.
template <class Estimator> class Lane {
    struct Job {
        Capture frame;
        Time queued;
    };
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Job> queue;
    std::vector<Observation> ready;
    std::exception_ptr failure;
    unsigned generation{}, expired{};
    bool stop = false;
    std::jthread worker;
    void run() {
        Estimator estimate;
        unsigned active = 0;
        std::unique_lock lock(mutex);
        while (true) {
            const auto readyToRun = [&] { return stop || active != generation || !queue.empty(); };
            if (!changed.wait_for(lock, 1s, readyToRun)) {
                // Release retained frames when preview stops. The worker is
                // owned by the vision context and may survive many scenes.
                lock.unlock();
                estimate = {};
                lock.lock();
                changed.wait(lock, readyToRun);
            }
            if (stop)
                return;
            if (active != generation) {
                active = generation;
                auto team = std::move(estimate.batch);
                estimate = {};
                estimate.batch = std::move(team);
            }
            if (queue.empty())
                continue;
            auto job = std::move(queue.front());
            queue.pop_front();
            auto age = Clock::now() - job.queued;
            if (age > 220ms) {
                ++expired;
                continue;
            }
            lock.unlock();
            try {
                auto obs = estimate(job.frame, age > 35ms);
                lock.lock();
                if (active == generation && (obs.tilt || obs.turn || obs.lift))
                    ready.push_back(obs);
            } catch (...) {
                if (!lock.owns_lock())
                    lock.lock();
                if (active == generation)
                    failure = std::current_exception();
            }
        }
    }

  public:
    ~Lane() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        changed.notify_one();
        if (worker.joinable())
            worker.join();
    }
    void submit(Capture a, SceneStats& stats) {
        std::lock_guard lock(mutex);
        if (!worker.joinable()) {
            worker = std::jthread([this] { run(); });
            ThreadPriority::MakeBackground(worker);
        }
        if (queue.size() >= 7) {
            queue.pop_front();
            ++stats.dropped;
        }
        queue.push_back({std::move(a), Clock::now()});
        changed.notify_one();
    }
    void clear() {
        std::lock_guard lock(mutex);
        ++generation;
        queue.clear();
        ready.clear();
        failure = nullptr;
        expired = 0;
        changed.notify_one();
    }
    void drain(std::vector<Observation>& values, SceneStats& stats) {
        std::lock_guard lock(mutex);
        if (failure)
            std::rethrow_exception(std::exchange(failure, nullptr));
        values.insert(values.end(), ready.begin(), ready.end());
        ready.clear();
        stats.expired += std::exchange(expired, 0u);
    }
};
} // namespace

struct Motion::Impl {
    Lane<Adjacent> adjacent;
    Lane<Periphery> outer;
};
Motion::Motion() : impl(std::make_unique<Impl>()) {}
Motion::~Motion() = default;
void Motion::Clear() {
    impl->adjacent.clear();
    impl->outer.clear();
}
void Motion::Submit(Capture a, SceneStats& stats) {
    auto central = a;
    central.wide.release();
    central.marks.clear();
    a.panel.release();
    impl->adjacent.submit(std::move(central), stats);
    impl->outer.submit(std::move(a), stats);
}
std::vector<Observation> Motion::Drain(SceneStats& stats) {
    std::vector<Observation> values;
    impl->adjacent.drain(values, stats);
    impl->outer.drain(values, stats);
    return values;
}
} // namespace DirectionHud::Vision::Scene
