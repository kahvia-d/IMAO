// Shared translation unit with WindowTracker.cpp so both estimators use
// exactly the same tracks, lens model, bundle adjustment and position frame.
#include "SceneMotion.h"
#include "Runtime/AnchorHeading.h"

namespace DirectionHud::Vision {
namespace {
struct FocalVotes {
    struct Vote {
        Time t;
        double angle, score;
    };
    std::deque<Vote> votes;
    Time passed{}, moved{}, decision{};
    bool active = false;
    double wide = 74, filtered = 74;
    cv::Vec4d last{};
    double update(Time now, double speed, double fallback, cv::Vec4d cue) {
        if (speed > 12)
            moved = now;
        if (now - moved > 270ms) {
            votes.clear();
            active = false;
        }
        while (!votes.empty() && now - votes.front().t > 4200ms)
            votes.pop_front();
        const bool changed = last != cue;
        if (changed) {
            last = cue;
            double f = cue[0], g = cue[1], z = cue[2], c = cue[3];
            if (speed > 12 && f > 62 && f < 100 && z >= 5 && c > 4)
                votes.push_back(
                    {now, f, std::min(1., c / 25) * std::min(1., z / 7) * (f > 80 && g <= 0 ? .25 : 1.)});
        }
        if (changed || now - decision > 90ms) {
            decision = now;
            double support = 0, angle = 74;
            for (auto& center : votes) {
                double sum = 0, mean = 0;
                for (auto& x : votes) {
                    double d = (x.angle - center.angle) / 5;
                    double w = x.score * std::exp(-.5 * d * d - elapsed(now, x.t) / 1.6);
                    mean += w * x.angle;
                    sum += w;
                }
                if (sum > support) {
                    angle = mean / sum;
                    support = sum;
                }
            }
            if (support >= 1.16) {
                active = angle > 79;
                if (active) {
                    wide = angle;
                    passed = now;
                }
            }
            if (now - passed > 2500ms)
                active = false;
        }
        if (speed > .3 && speed < 8 && active) {
            active = false;
            votes.clear();
        }
        filtered += std::clamp((active ? wide : fallback) - filtered, -2.5, 2.5);
        return filtered;
    }
};
struct MotionLens {
    FocalVotes pool;
    // Profile the robust bundle cost over a shared focal length. All five
    // trials get the same points and pose priors. No labels or HUD pixels.
    Time zoomAt{}, support{}, lastMotion{};
    bool wasStill = false;
    double savedZoom = 74;
    int streak = 0;
    double anchor = 74., pending = 0., previous = 0., estimate = 74.;
    // A scale event is identifiable at an almost stationary pivot. Do not
    // integrate expansion due to normal travel as if it were a lens change.
    void zoom(const Spin& a, Time now, double speed) {
        bool ok = speed < 2 && a.count >= 45 && a.spread > 475 && std::abs(a.turn) < 3 &&
                  std::abs(a.tilt) < 3 && std::abs(a.dilation) > .005 && std::abs(a.dilation) < .065;
        if (!ok || pending * a.dilation < 0) {
            pending = 0;
            streak = 0;
        }
        if (!ok)
            return;
        if (!streak)
            anchor = estimate;
        ++streak;
        pending += a.dilation;
        if (streak >= 3 && std::abs(pending) > .038) {
            double ratio = std::exp(-pending);
            estimate = std::clamp(2 * std::atan(std::tan(.5 * rad * anchor) * ratio) / rad, 60., 104.);
            zoomAt = now;
            savedZoom = estimate;
        }
    }
    Time fitAt{}, calibrated{};
    double visual = 74., best = 0, gain = 0, span = 0, curve = 0;
    void observe(const Problem& seed, Time now) {
        if (now - fitAt < 290ms || seed.points.size() < 30 || seed.lens.size() < 6)
            return;
        fitAt = now;
        span = 0;
        const auto& front = seed.lens.front();
        bool fixedPivot = true;
        for (const auto& l : seed.lens) {
            fixedPivot = fixedPivot && cv::norm(l.pivot() - front.pivot()) < 1.3;
            double yaw = std::remainder(l.p[0] - front.p[0], 2 * CV_PI);
            span = std::max(span, std::hypot(yaw * front.c, l.p[1] - front.p[1]) / rad);
        }
        gain = best = curve = 0;
        if (span < 4)
            return;
        auto cost = [&](double fov) -> double {
            Problem trial = seed;
            for (auto& l : trial.lens) {
                l.f = 640. / std::tan(fov * .5 * rad);
                l.offset = 0;
                l.weight[1] = 1. / std::pow(12 * rad, 2);
            }
            if (!trial.solve())
                return NAN;
            return trial.evaluate(.85, false);
        };
        double loss[5];
        for (int j = 0; j < 5; ++j) {
            loss[j] = cost(66. + j * 8.);
            if (!std::isfinite(loss[j]))
                return;
        }
        int idx = int(std::min_element(loss, loss + 5) - loss);
        int mid = std::clamp(idx, 1, 3);
        curve = loss[mid - 1] + loss[mid + 1] - 2 * loss[mid];
        if (curve <= 0)
            return;
        double d = .5 * (loss[mid - 1] - loss[mid + 1]) / curve;
        best = 66 + 8 * (mid + std::clamp(d, -1., 1.));
        gain = loss[1] - loss[idx];
        if (idx == 0 || idx == 4 || curve < 2.0 || loss[idx] > 1400)
            return;
        {
            // Refit on a narrower interval to avoid a quadratic fit through
            // widely spaced samples of a strongly non-quadratic loss.
            double half = 3., c = loss[idx];
            double lo = cost(66. + 8 * idx - half), hi = cost(66. + 8 * idx + half);
            if (!std::isfinite(lo + hi) || lo + hi <= 2 * c)
                return;
            best = 66. + idx * 8 + half * std::clamp(.5 * (lo - hi) / (lo + hi - 2 * c), -1.5, 1.5);
            if (span < 7 || curve < 6 || loss[idx] > 740 || now - zoomAt < 1900ms)
                return;
            bool agree = now - support < 800ms && std::abs(best - previous) < 4;
            previous = best;
            support = now;
            if (!agree)
                return;
            wasStill = fixedPivot;
            visual = best;
            calibrated = now;
            return;
        }
    }
    Spin initial;
    double az = -1;
    Time seen{};
    Instrument infer(const std::vector<PanPair>& pairs, Time at, std::optional<double> heading, V v,
                     bool hasFix) {
        if (heading) {
            az = *heading;
            seen = at;
        }
        const double speed = std::hypot(v[0], v[1]);
        initial = rotate(pairs, 640 / std::tan(.5 * rad * fov));
        const bool still = hasFix && cv::norm(v) < 1.5;
        if (!still)
            lastMotion = at;
        const bool resting = still && at - lastMotion > 400ms;
        zoom(initial, at, resting ? cv::norm(v) : 100.);
        // Moving and fixed-pivot calibrations have different degeneracies.
        if (!resting)
            zoomAt = {};
        const bool wide = at - calibrated < 1300ms && std::abs(visual - fov) > 6;
        estimate = fov;
        if (wide && !wasStill && speed > 12)
            estimate = visual;
        if (resting && wasStill && wide && span > 9 && curve > 20)
            estimate = visual;
        if (resting && at - zoomAt < 1900ms)
            estimate = savedZoom;
        Instrument result{};
        result.estimatedFov = pool.update(at, speed, estimate, {best, gain, span, curve});
        return result;
    }
};

constexpr auto fitWindow = 2100ms;
struct Measurement {
    Time at{}, measured{};
    std::optional<Location> player;
    std::optional<WindowFit> fit;
    Instrument optics;
    Spin raw;
    V vel{};
    double orbit = -999, heading = -1;
    bool key = false, correct = false, still = false, sameView = false;
    std::optional<double> manual;
};
struct Fused : Attitude {
    // A level traverse can have abundant image support but too little
    // parallax for a fresh absolute fit. Accumulate drift risk from the
    // last confirmation. A broken chain needs a new absolute observation.
    Time baseline{}, lastStep{};
    double levelPitch{}, drift{};
    void followLevel(const Measurement& m, const Spin& spin) {
        const auto at = m.at;
        if (confirmed == at) {
            baseline = at;
            levelPitch = pitch;
            lastStep = {};
            drift = 0;
            return;
        }
        if (baseline == Time{} || baseline != confirmed) return;
        const double speed = std::hypot(m.vel[0], m.vel[1]);
        if (!m.player || m.measured > at || at - m.measured > 200ms || at - headingAt > 200ms ||
            speed > 10 || std::abs(m.vel[2]) > 1 || std::abs(m.optics.Fov() - 74) > 1 ||
            spin.count < 36 || spin.spread < 350 || std::abs(spin.turn) > 1 ||
            std::abs(spin.tilt) > .25 || std::abs(pitch - levelPitch) > 1.25) {
            baseline = {};
            return;
        }
        if (speed >= 1.5) lastStep = at;
        drift += std::abs(spin.tilt) + .05 * std::abs(spin.turn);
    }
    bool level(Time at) const {
        return baseline != Time{} && baseline == confirmed && at - baseline <= 14s &&
               lastStep != Time{} && at - lastStep <= 1200ms && drift < 14;
    }
    // A re-observed view preserves an existing orientation. It is not a
    // new absolute pitch measurement. Give a verified view two compass
    // intervals between checks. Once moving, a continuous track may
    // bridge at most one fit window, measured from the last direct match.
    Time verified{};
    bool departing = false;
    bool recent(Time at) const {
        return confirmed != Time{} && (at - confirmed <= 7s ||
               (verified >= confirmed && at - verified <= (departing ? fitWindow : 235ms)));
    }
    Time lastRay{}, pendingAt{}, pendingFix{};
    V rayPivot{}, pendingXYZ{};
    double rayPitch{}, candidate{}, pendingPitch{}, pendingHeading{};
    int stable{};
};
struct Bundle {
    Measurement s;
    Fused before;
    std::optional<double> tilt, turn, lift;
    bool supported = false, restored = false, correctionOnly = false;
};

struct Fusion {
    std::deque<Bundle> series;
    Fused state;

    // Only replay the attitude, never the image matching, triangulation or
    // the position guard. Past frames already rendered are immutable.
    bool apply(const Bundle& e) {
        const auto& m = e.s;
        const auto at = m.at, measured = m.measured;
        const auto& player = m.player;
        auto spin = m.raw;
        if (e.tilt)
            spin.tilt = *e.tilt;
        const auto& vel = m.vel;
        const double speed = std::hypot(vel[0], vel[1]);
        const auto& optics = m.optics;
        if (at - state.lastRay < 800ms && at - state.headingAt <= 140ms && speed > 3 && speed < 16 &&
            std::abs(vel[2]) < 2 && spin.count >= 45 && spin.spread > 400 && std::abs(spin.tilt) < 1.6 &&
            std::abs(spin.turn) < 1.2 && state.pitch < -38 && state.confirmed != Time{} &&
            std::abs(optics.Fov() - 74) < 1) {
            // Translation of the pivot adds a vertical image displacement.
            // Bound its subtraction and require expansion of the correct sign.
            const double imageTime = std::clamp(elapsed(at, state.last), 0., .05);
            const double az = rad * (state.heading + state.yaw), p = rad * state.pitch;
            const double travel = vel[0] * std::sin(az) + vel[1] * std::cos(az);
            const double radial = travel * std::cos(p) + vel[2] * std::sin(p);
            const double down = -travel * std::sin(p) + vel[2] * std::cos(p);
            if (spin.dilation * radial > 0 && std::abs(radial) > 1.5) {
                const double inv = std::min(imageTime / 80., spin.dilation / radial);
                spin.tilt -= std::clamp(inv * down / rad, -.24, .24);
            }
        }
        const bool preserve = m.sameView && state.recent(at) && std::abs(spin.tilt) < .05;
        if (preserve)
            spin.tilt = 0;
        state.track(at, spin, vel, optics);
        if (m.manual) {
            state.confirmed = state.manual = at;
            state.pitch = *m.manual;
            state.turns.clear();
        }

        if (m.orbit != -999 && (state.confirmed == Time{} || std::abs(m.orbit - state.pitch) < 5))
            state.accept(at, m.orbit, .28, .65);
        if (m.correct)
            // During a supported traverse the first returning fit is an
            // update to a live pose. Keep the normal correction bound.
            state.correct(at, m.heading, vel, optics, m.fit, state.level(at));
        if (speed < 4 && std::abs(vel[2]) > 6 && optics.depression == 0 && at - state.manual > 2s &&
            (state.turns.empty() || at - state.turns.back().at > 250ms))
            state.confirmed = {};
        if (preserve && m.correct && state.confirmed != Time{} && state.lastFlow == at) {
            state.verified = at;
            state.departing = false;
        } else if (state.verified != Time{} && !m.sameView) {
            const bool continuous = player && at >= measured && at - measured <= 200ms &&
                                    at - state.headingAt <= 200ms && spin.count >= 32 && spin.spread >= 350 &&
                                    state.verified >= state.confirmed && state.confirmed != Time{};
            state.departing = continuous && (state.departing || (!m.still && at - state.verified <= 235ms));
        }

        state.followLevel(m, spin);

        // A weak central estimate cannot immediately confirm an orbit while
        // moving. Wait for fresh post-turn flow and a new compass sample.
        if (state.pendingAt != Time{}) {
            const bool clean = at - state.pendingAt <= 210ms && player && at >= measured &&
                               at - measured <= 200ms && (*player)[2] == state.pendingXYZ[2] &&
                               cv::norm(V((*player)[0], (*player)[1], (*player)[2]) - state.pendingXYZ) < 5 &&
                               speed < 16 && std::abs(optics.Fov() - 74) < 1 && std::abs(spin.tilt) < 2.5 &&
                               std::abs(spin.turn) < 2.5 && state.confirmed == Time{} &&
                               at - state.manual > 2s && at - state.lastFlow <= 140ms;
            if (!clean)
                state.pendingAt = {};
            else {
                state.stable = (spin.count >= 16 && spin.spread >= 220) ? state.stable + 1 : 0;
                if (m.correct && state.stable >= 2 && measured > state.pendingFix && std::abs(vel[2]) < 3 &&
                    std::abs(std::remainder(m.heading - state.pendingHeading, 360.)) < 6) {
                    const double value = state.candidate + state.pitch - state.pendingPitch;
                    if (std::abs(value) < 70 && std::abs(value - state.pitch) < 12) {
                        state.turns.clear();
                        state.accept(at, value, 1., 70.);
                        state.pendingAt = {};
                        return true;
                    }
                    state.pendingAt = {};
                }
            }
        }
        if (!e.turn || !player || at < measured || at - measured > 200ms || at - state.lastFlow > 140ms ||
            at - state.headingAt > 140ms || !m.key || speed >= 16 || std::abs(optics.Fov() - 74) >= 1 ||
            at - state.manual <= 2s)
            return false;
        const double delta = std::abs(state.pitch - *e.turn);
        {
            const V point{(*player)[0], (*player)[1], (*player)[2]};
            const bool recent = state.recent(at);
            if (e.correctionOnly && (!recent || delta >= 12))
                return false;
            if (recent && delta < 12) {
                state.accept(at, *e.turn, .85, 5.);
            } else if (state.lastRay != Time{} && at - state.lastRay < 1300ms &&
                       std::abs(state.rayPitch - *e.turn) < 3 && speed < 2 && spin.count >= 16 &&
                       cv::norm(vel) < 3 && cv::norm(point - state.rayPivot) < 1.1) {
                state.turns.clear();
                state.confirmed = {};
                state.accept(at, *e.turn, 1., 70.);
            } else {
                if (!recent && state.confirmed == Time{} && e.supported && std::abs(vel[2]) < 7 &&
                    delta < 12 && state.lastSupport >= 9) {
                    state.pendingAt = at;
                    state.pendingFix = measured;
                    state.pendingXYZ = point;
                    state.pendingHeading = m.heading;
                    state.candidate = *e.turn;
                    state.pendingPitch = state.pitch;
                    state.stable = 0;
                }
            }
            state.lastRay = at;
            state.rayPitch = *e.turn;
            state.rayPivot = point;
        }
        return false;
    }

    std::optional<Reading> step(Measurement m, Scene::Motion& motion, SceneStats& stats, Source& source) {
        while (!series.empty() && (series.size() > 7 || m.at - series.front().s.at > 240ms))
            series.pop_front();
        size_t first = series.size();
        for (const auto& obs : motion.Drain(stats)) {
            auto it =
                std::find_if(series.begin(), series.end(), [&](const Bundle& b) { return b.s.at == obs.at; });
            if (it == series.end()) {
                ++stats.expired;
                continue;
            }
            stats.maxLagMs = std::max(stats.maxLagMs, 1000 * elapsed(m.at, obs.at));
            if (obs.tilt) {
                it->tilt = obs.tilt;
                ++stats.patches;
            }
            if (obs.turn) {
                it->turn = obs.turn;
                it->supported = obs.supported;
                it->correctionOnly = obs.correctionOnly;
                ++stats.turns;
            }
            if (obs.lift) {
                it->lift = obs.lift;
                ++stats.lifts;
            }
            if (obs.tilt || obs.turn)
                first = std::min(first, size_t(it - series.begin()));
        }
        series.push_back({m, state});
        state = series[first].before;
        bool recovered = false;
        for (size_t i = first; i < series.size(); ++i) {
            auto& b = series[i];
            b.before = state;
            const bool accepted = apply(b);
            if (accepted && !b.restored) {
                ++stats.recovered;
                recovered = true;
            }
            b.restored = accepted;
        }
        double height = -999;
        // Only carry a vertical ray across recent, stationary observations.
        for (auto it = series.rbegin(); it != series.rend(); ++it) {
            const auto& v = it->s;
            if (!m.player || !v.player || v.measured > v.at || v.at - v.measured > 200ms ||
                std::hypot(v.vel[0], v.vel[1]) >= 3 || (*m.player)[0] != (*v.player)[0] ||
                (*m.player)[1] != (*v.player)[1] ||
                (v.heading >= 0 && std::abs(std::remainder(v.heading - state.heading, 360.)) > .35) ||
                v.raw.count < 16 || std::abs(v.raw.tilt) > 1.2 || m.at - v.at > 235ms)
                break;
            if (it->lift.has_value()) {
                if (m.at - v.at <= 140ms)
                    height = *it->lift;
                else if (std::abs(m.vel[2]) > 2) {
                    // Delayed vertical-only signal: require a second completed
                    // observation and consistent Z motion, never extrapolate XY.
                    for (auto old = it + 1; old != series.rend(); ++old) {
                        const auto& u = old->s;
                        if (v.at - u.at > 135ms)
                            break;
                        if (u.heading < 0 || !old->lift)
                            continue;
                        if (u.player && std::abs(*old->lift - *it->lift) < 3 &&
                            (*u.player)[0] == (*v.player)[0] && (*u.player)[1] == (*v.player)[1] &&
                            ((*v.player)[2] - (*u.player)[2]) * m.vel[2] >= 0 &&
                            ((*m.player)[2] - (*v.player)[2]) * m.vel[2] >= 0 &&
                            std::abs(std::remainder(u.heading - v.heading, 360.)) < .35)
                            height = *it->lift;
                        break;
                    }
                }
                break;
            }
        }
        const auto at = m.at;
        const bool vertical = height != -999 && at - state.manual > 2s && m.player && m.measured <= at &&
                              at - m.measured <= 200ms && at - state.lastFlow <= 140ms &&
                              at - state.headingAt <= 140ms && std::abs(m.optics.Fov() - 74) < 1 &&
                              std::hypot(m.vel[0], m.vel[1]) < 3 && m.raw.count >= 16 &&
                              state.confirmed == Time{};
        const bool walking = !state.recent(at) && state.level(at);
        const bool valid = state.lastSupport > 0 &&
                           (vertical || ((state.recent(at) || walking) && std::abs(state.pitch) < 70)) &&
                           at - state.lastFlow <= 140ms && at - state.headingAt <= 420ms;

        if (!valid)
            return {};
        stats.walking = walking && !vertical;
        stats.verified = !vertical && !walking && at - state.confirmed > 7s;
        source = m.manual                                        ? Source::Manual
                 : vertical || recovered                         ? Source::Recovered
                 : m.fit && state.confirmed == at                ? Source::Window
                 : !state.turns.empty() && state.confirmed == at ? Source::Turn
                                                                 : Source::Flow;
        return Reading{vertical ? height : state.pitch, state.lastSupport};
    }
};
} // namespace

struct SceneTracker::Impl {
    WindowTracker::Impl center;
    MotionLens optics;
    Fusion filter;
    Scene::Motion motion;
    SceneStats stats;
    HeadingTracker compass;
    double lastSweep{};
    Time lastAttempt{};
    Time headingAt{};
    Time quietSince{};
    double yaw{};

    // Adjacent frames alone cannot distinguish stillness from a very
    // slow pan. Keep one fixed reference for the entire quiet interval.
    // Re-match the fixed image directly. Chaining subpixel estimates by
    // track ID can lose a stationary scene after a few hundred frames.
    struct Reference {
        Time at;
        Location position;
        double heading, fov;
        std::vector<cv::Mat> image;
        std::vector<cv::Point2f> points;
        bool aligned = false;

        bool matches(const std::vector<cv::Mat>& current) const {
            if (points.size() < 32)
                return false;
            std::vector<cv::Point2f> next, back;
            std::vector<uchar> ok, valid;
            std::vector<float> error;
            const cv::TermCriteria end(cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 12, .03);
            cv::calcOpticalFlowPyrLK(image, current, points, next, ok, error, {17, 17}, 0, end, 0, 2e-6);
            cv::calcOpticalFlowPyrLK(current, image, next, back, valid, cv::noArray(), {17, 17}, 0, end, 0, 2e-6);
            size_t stable = 0, matched = 0;
            float left = 890, right = 0;
            for (size_t i = 0; i < points.size(); ++i) {
                if (!ok[i] || !valid[i] || error[i] >= 13 || cv::norm(back[i] - points[i]) >= 1.2)
                    continue;
                ++matched;
                if (cv::norm(next[i] - points[i]) > 1.)
                    continue;
                ++stable;
                left = std::min(left, points[i].x);
                right = std::max(right, points[i].x);
            }
            // Lighting and animated scenery can obscure some of the
            // original points. Require both absolute and relative support.
            return right - left >= 350 && stable >= 32 && 2 * stable >= matched && 3 * stable >= points.size();
        }
    };
    std::optional<Reference> reference;

    bool verify(const Measurement& m, bool still) {
        if (!still) {
            reference.reset();
            return false;
        }
        if (!m.player || m.at - m.measured > 200ms || m.at - optics.seen > 200ms ||
            cv::norm(m.vel) >= 1.5 || std::abs(m.raw.tilt) >= .05)
            return false;
        if (!reference || *m.player != reference->position) {
            // Position may finish rounding after the camera settles. Only
            // the original absolute lifetime may establish a new reference.
            const auto confirmed = filter.state.confirmed;
            if (m.key && confirmed != Time{} && m.at - confirmed <= 7s &&
                m.at - quietSince >= 600ms) {
                // Let the orbit arm settle after the last player step. A
                // single unchanged XYZ does not establish a fixed pivot.
                const auto& trail = center.fixes.trail;
                if (trail.empty() || m.measured - trail.front().at < 600ms)
                    return false;
                for (auto it = trail.rbegin(); it != trail.rend() && m.measured - it->at <= 600ms; ++it)
                    if (it->xyz != trail.back().xyz)
                        return false;
                const auto& levels = center.flow.prev;
                reference = Reference{m.at, *m.player, optics.az, m.optics.Fov(),
                                      {levels[0], levels[1]}};
                for (const auto& mark : center.flow.marks)
                    reference->points.push_back(mark.xy);
            }
            return false;
        }
        auto& ref = *reference;
        if (m.at - ref.at < 200ms ||
            std::abs(std::remainder(optics.az - ref.heading, 360.)) > .35 ||
            std::abs(m.optics.Fov() - ref.fov) > .25)
            return false;

        if (m.key)
            ref.aligned = ref.matches(center.flow.prev);
        return ref.aligned;
    }

    // A sliding window can still contain an old pan even when the new
    // observations are copies of the same view. Require distributed,
    // subpixel correspondences, not just a small fitted rotation (which
    // translation, a zoom, or a tracking failure could also produce).
    bool stationary(Time at, const Spin& spin) {
        const auto& pairs = center.flow.pairs;
        const auto quiet = std::count_if(pairs.begin(), pairs.end(), [](const auto& pair) {
            const auto [a, b] = pair;
            return (a - b).dot(a - b) < .35f * .35f;
        });
        if (spin.count < 32 || spin.spread < 350 || 3 * quiet < 2 * std::ssize(pairs)) {
            quietSince = {};
            return false;
        }
        if (quietSince == Time{}) quietSince = at;
        return at - quietSince >= 50ms;
    }

    // Only bridge between actual compass samples. A poor flow invalidates
    // the entire partial integral until the next compass observation.
    double between(Time at, std::optional<double> heading, const Spin& spin) {
        if (heading) {
            headingAt = at;
            yaw = 0;
        } else if (spin.count >= 12 && spin.spread >= 260 && at - headingAt <= 100ms) {
            yaw += spin.turn;
            if (std::abs(yaw) >= .36 && std::abs(yaw) <= 22 && at - headingAt <= 75ms)
                return yaw;
        } else {
            headingAt = {};
            yaw = 0;
        }
        return 0;
    }
};

SceneTracker::SceneTracker() : impl(std::make_unique<Impl>()) {}
SceneTracker::~SceneTracker() = default;

void SceneTracker::Clear() {
    auto& p = *impl;
    p.motion.Clear();
    p.center = {};
    p.optics = {};
    p.filter = {};
    p.compass = {};
    p.lastSweep = 0.;
    p.lastAttempt = {};
    p.headingAt = {};
    p.quietSince = {};
    p.reference.reset();
    p.yaw = 0;
}
SceneStats SceneTracker::TakeStats() {
    auto result = impl->stats;
    impl->stats = {};
    return result;
}
PanResult SceneTracker::Push(const cv::Mat& panel, const cv::Mat& wide, Time at,
                             std::optional<double> heading, std::optional<Location> player, Time measured,
                             std::optional<double> pitch, const FanReadings* fan) {
    auto& p = *impl;
    auto& w = p.center;
    if (panel.type() != CV_8U || panel.size() != cv::Size(890, 384) || wide.type() != CV_8U ||
        wide.size() != cv::Size(960, 540)) {
        Clear();
        return {};
    }
    if (at <= w.last)
        return {};
    if (heading && !(*heading >= 0 && *heading < 360))
        heading.reset();
    if (pitch && !(std::abs(*pitch) < 68))
        pitch.reset();
    if (player && (measured == Time{} || measured > at || at - measured > 400ms ||
                   !std::all_of(player->begin(), player->end(), [](double x) { return std::isfinite(x); })))
        player.reset();
    if (at - w.last > 225ms || pitch)
        Clear();
    if (w.fixes.add(at, player, measured)) {
        Clear();
        w.fixes.add(at, player, measured);
    }
    const auto previousAt = w.last;
    w.last = at;
    Measurement m{};
    m.at = at;
    m.measured = measured;
    m.player = player;
    m.manual = pitch;
    // Keyframe cadence is independent of a missed fan. Otherwise a single
    // recovery shifts all subsequent feature renewals and outer turn samples.
    const bool due = !fan || p.lastAttempt == Time{} || at - p.lastAttempt >= 82ms;
    if (fan && due) p.lastAttempt = at;
    const bool renew = fan ? due && fan->unique
                           : heading && (w.history.empty() || at - w.history.back().at >= 74ms);
    w.flow.advance(panel, renew);
    m.vel = w.fixes.velocity();
    const auto& vel = m.vel;
    const double speed = std::hypot(vel[0], vel[1]);
    m.optics = w.instrument = p.optics.infer(w.flow.pairs, at, heading, vel, w.fixes.point(at).has_value());
    m.raw = m.optics.Fov() == fov ? p.optics.initial
                                  : rotate(w.flow.pairs, 640 / std::tan(.5 * rad * m.optics.Fov()));
    AnchorHeading bearing;
    if (fan) {
        bearing = p.compass.Update(*fan, at, m.raw.turn, m.raw.count, m.raw.spread);
        heading.reset();
        if (bearing.observed == at) {
            p.stats.resolved = bearing.resolved;
            if (due) {
                heading = bearing.angle;
                p.optics.az = *heading;
                p.optics.seen = at;
            }
        } else if (bearing.at == at) {
            p.stats.predicted = 1;
        }
    }
    m.heading = heading.value_or(-1);
    m.key = heading && (w.history.empty() || at - w.history.back().at >= 74ms);
    const double yaw = p.between(at, heading, m.raw);
    m.still = p.stationary(at, m.raw);
    m.sameView = p.verify(m, m.still);
    auto& state = w.state;
    Scene::Capture input{at,
                         measured,
                         player,
                         m.heading,
                         speed,
                         m.raw.tilt,
                         m.optics.Fov(),
                         m.raw.turn,
                         m.raw.angle,
                         state.confirmed == Time{} ? -999. : state.pitch,
                         m.raw.count,
                         p.optics.initial.count,
                         panel,
                         wide};
    if (m.key) {
        input.marks.reserve(w.flow.marks.size());
        for (const auto& a : w.flow.marks)
            input.marks.push_back({a.id, a.xy});
    }

    // Keep the primary fits independent of the timing of worker results.
    state.track(at, m.raw, vel, m.optics);
    if (pitch) {
        state.manual = state.confirmed = at;
        state.pitch = *pitch;
        state.turns.clear();
    }
    if (m.key && w.flow.marks.size() > 10) {
        w.history.push_back({at, m.optics, heading, w.flow.marks});
        while (at - w.history.front().at > fitWindow)
            w.history.pop_front();
        // Keep collecting tracks and compass observations. A cold start
        // can still use the preceding pan, but a confirmed pose must not
        // repeatedly assimilate the same baseline as fresh evidence.
        if (!m.still || !p.filter.state.recent(at)) {
            m.orbit = w.orbit(at);
            m.fit = w.estimate([&](const Problem& seed) {
                if (speed > 12 || cv::norm(vel) < 1.5)
                    p.optics.observe(seed, at);
            });
            w.align(m.fit, measured, at);
        }
        state.correct(at, *heading, vel, m.optics, m.fit);
        m.correct = true;
    }
    if (speed < 4 && std::abs(vel[2]) > 6 && at - state.manual > 2s &&
        (state.turns.empty() || at - state.turns.back().at > 250ms))
        state.confirmed = {};

    PanResult r{};
    r.bearing = bearing;
    if (r.bearing.at == at) {
        r.bearing.ObserveFlow(previousAt, m.raw.turn, m.raw.count, m.raw.spread);
        r.bearing.ObserveTilt(previousAt, m.raw.tilt, m.raw.count, m.raw.spread);
        r.bearing.ObserveSweep(previousAt, m.raw.turn, m.raw.count, m.raw.spread, p.lastSweep);
    }
    p.lastSweep = AnchorHeading::Motion(previousAt, at, m.raw.turn, m.raw.count, m.raw.spread);
    r.view = p.filter.step(m, p.motion, p.stats, r.source);
    p.stats.key = m.key;
    p.stats.tilt = m.raw.tilt;
    p.stats.turn = m.raw.turn;
    p.stats.support = m.raw.count;
    p.stats.still = m.still;
    p.stats.orbit = m.orbit;
    p.stats.fit = m.fit ? m.fit->pitch : -999.;
    p.stats.between = yaw;
    p.motion.Submit(std::move(input), p.stats);
    if (pitch)
        r.source = Source::Manual;
    if (!r.view)
        return r;
    r.horizontalFov = m.optics.Fov();
    if (r.horizontalFov > 79 && at - p.optics.seen < 160ms &&
        std::abs(std::remainder(std::atan2(vel[0], vel[1]) / rad - p.optics.az, 360.)) < 25 && player &&
        at - measured < 250ms && speed > 18 && speed < 42) {
        r.eastSpeed = vel[0];
        r.southSpeed = -vel[1];
    }
    w.project(r, player, measured, at);
    if (r.adjustment.camera == at && yaw != 0) {
        r.adjustment.compass = p.headingAt;
        r.adjustment.sinceCompass = yaw;
    }
    return r;
}
} // namespace DirectionHud::Vision
