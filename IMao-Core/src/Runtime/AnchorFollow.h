#pragma once
#include "SpatialAnchor.h"
#include <algorithm>
#include <deque>
#include <numbers>
#include <opencv2/core/types.hpp>

namespace DirectionHud {
// All inputs have already passed the route, pose and position guards. This
// object cannot invent a draw, change a position or extend a measurement time.
// Separate player displacement and angular velocity before projection so a
// one-cell update never enters the camera's angular-rate estimate.
class AnchorFollow {
    using Time = NavigationHeight::Clock::time_point;
    using Fix = NavigationHeight::Fix;
    struct Point {
        double x{}, y{};
        Point operator+(Point b) const { return {x + b.x, y + b.y}; }
        Point operator-(Point b) const { return {x - b.x, y - b.y}; }
        Point operator*(double s) const { return {x * s, y * s}; }
        double length() const { return std::hypot(x, y); }
    };
    struct Image {
        Time at;
        Point map;
    };
    struct Sample {
        Time at;
        Point center, map;
    };
    std::deque<Image> images;
    std::deque<Sample> fixes;
    Time checkedAt{}, priorAt{};
    double priorHeading{}, recentRate{};
    struct Rotation {
        Time at;
        double heading, speed;
    };
    std::deque<Rotation> turns;
    double drift{};
    void calibrate(const AnchorHeading &h, Time now) {
        using namespace std::chrono_literals;
        if (!h.opticalRate || h.conflict || h.at != h.observed || !h.Fresh(now)) {
            turns.clear();
            drift = 0;
            return;
        }
        if (!turns.empty()) {
            const auto dt = h.at - turns.back().at;
            if (dt == 0ms)
                return;
            if (dt < 8ms || dt > 70ms)
                turns.clear();
        }
        turns.push_back({h.at, h.angle, *h.opticalRate});
        while (h.at - turns.front().at > 320ms)
            turns.pop_front();
        drift = 0;
        double span = time(h.at, turns.front().at);
        if (turns.size() < 5 || span < .18)
            return;
        double integral = 0, variation = 0;
        for (size_t i = 1; i < turns.size(); ++i) {
            integral += turns[i].speed * time(turns[i].at, turns[i - 1].at);
            variation = std::max(variation, std::abs(turns[i].speed - turns[i - 1].speed));
        }
        double dh = std::remainder(h.angle - turns.front().heading, 360.);
        // The fan is not necessarily sampled in phase with scene rotation.
        const double slope = turns.back().speed - turns.front().speed;
        const double d = (integral - dh - .025 * slope) / span;
        const double uncertainty = (.15 + .025 * std::abs(slope) + .012 * variation) / span;
        drift = std::copysign(std::clamp(std::abs(d) - uncertainty, 0., 20.), d);
    }
    bool rateValid = false;
    Time pitchAt{};
    Time drawnAt{};
    double cadence{};
    double firstAge{};
    double slopeY{}, lastSlopeY{};
    double blendY{}, lastBlend{};
    double pitchLast{}, pitchFlow{}, pitchLead{};
    void pitch(const std::optional<CameraView> &view, Time now) {
        if (!view || !view->bearing.Fresh(now) || view->bearing.conflict ||
            view->bearing.at != view->bearing.observed || view->pivot != AnchorPivot::Orbit) {
            pitchAt = {};
            pitchLead = pitchFlow = 0;
            return;
        }
        const auto &b = view->bearing;
        if (b.at == pitchAt)
            return;
        const double dt = time(b.at, pitchAt);
        pitchLead = 0;
        const double v = b.pitchRate.value_or(0);
        if (pitchAt != Time{} && dt > .008 && dt <= .065) {
            const double d = (view->pitch - pitchLast) / dt;
            const bool supported = d * v > 0 && std::abs(d) < 245 && std::abs(d - v) < 24 + .35 * std::abs(v);
            if (supported && pitchFlow * v > 0 && std::abs(pitchFlow) > 20 && std::abs(v) > 25)
                pitchLead = std::clamp((std::abs(v) - 25.) / 24., 0., 1.) * v;
        }
        pitchLast = view->pitch;
        pitchAt = b.at;
        firstAge = time(now, b.at);
        pitchFlow = v;
    }
    Time priorSample{}, priorCapture{};
    bool returning = false;
    double rate{}, screenSpeed{};
    static double time(Time a, Time b) { return std::chrono::duration<double>(a - b).count(); }
    static Point center(const Fix &p) {
        auto mid = [](double v) { return v != 0 && std::trunc(v) == v ? v + std::copysign(.45, v) : v; };
        return {mid(p.x), mid(p.y)};
    }
    void angle(const AnchorHeading &h, Time now) {
        using namespace std::chrono_literals;
        if (!h.Fresh(now) || h.at != h.observed || h.conflict || !std::isfinite(h.angle)) {
            priorAt = {};
            rate = 0;
            rateValid = false;
            return;
        }
        if (h.at == priorAt)
            return;
        double dt = time(h.at, priorAt);
        rate = 0;
        if (priorAt != Time{} && dt > .008 && dt <= .085) {
            double speed = std::remainder(h.angle - priorHeading, 360.) / dt;
            if (rateValid && std::abs(speed) <= 210) {
                rate = .60 * speed + .40 * recentRate;
                if (speed * recentRate <= 0)
                    rate = 0;
                // At a stop a small fan refinement cannot confirm a large
                // previous turn. Scene evidence can still lead a new turn.
                else if (std::abs(rate) > 2. * std::abs(speed))
                    rate = 2. * speed;
            }
            recentRate = speed;
            rateValid = std::abs(speed) <= 210;
        } else {
            rateValid = false;
        }
        priorHeading = h.angle;
        priorAt = h.at;
    }
    std::optional<Point> displacement(Time sample, Time now, Point &fitted, double horizon) const {
        using namespace std::chrono_literals;
        if (checkedAt != sample || fixes.size() < 3 || sample != fixes.back().at || now < sample ||
            now - sample > 200ms || images.size() < 5)
            return {};
        const auto &last = fixes.back();
        // Each registered map is target minus player. Center plus map
        // should therefore be constant up to quantization and HUD timing.
        Point change{};
        double weight = 0;
        int count = 0;
        for (auto it = fixes.rbegin(); it != fixes.rend(); ++it) {
            const auto offset = it->center - last.center + it->map - last.map;
            if (offset.length() > 1.8)
                return {};
            const double w = std::exp(time(it->at, sample) / .26);
            change = change + offset * w;
            weight += w;
            ++count;
        }
        if (count < 3 || sample - fixes.front().at < 150ms)
            return {};
        change = change * (1. / weight);
        change.x = std::clamp(change.x, -.45, .45);
        change.y = std::clamp(change.y, -.45, .45);
        // Fit a local translation to distinct capture times. Per-exposure
        // map differences are often zero between the minimap's own updates.
        const auto &curr = images.back();
        const auto start = curr.at - 320ms;
        Point z{}, tz{};
        double n = 0, t = 0, tt = 0;
        int samples = 0;
        for (const auto &a : images) {
            if (a.at < start)
                continue;
            const double dt = time(a.at, curr.at);
            auto delta = curr.map - a.map;
            const double w = 1. + 4. * std::exp(dt / .095);
            ++samples;
            n += w;
            t += dt * w;
            tt += dt * dt * w;
            z = z + delta * w;
            tz = tz + delta * (w * dt);
        }
        if (samples < 5 || n * tt - t * t < .05 * n * n / 25)
            return {};
        const auto speed = (tz * n - z * t) * (1. / (n * tt - t * t));
        const auto intercept = (z - speed * t) * (1. / n);
        if (speed.length() > 16)
            return {};
        for (const auto &a : images)
            if (a.at >= start && (curr.map - a.map - intercept - speed * time(a.at, curr.at)).length() > 1.45)
                return {};
        fitted = speed;
        return change + speed * std::min(.19, horizon);
    }

  public:
    // The visual estimator uses a central 16:9 crop. Recalibrate the normal
    // lens inside that crop. Keep history and predicted-edge tests unmodified.
    // This contracts an already eligible point towards the principal point.
    // It never expands the raw frustum or changes the tracking intrinsics.
    static void CorrectLens(cv::Point2d &anchor, const CameraView &view, int width, int height,
                            double sceneWidth) {
        if (view.pivot != AnchorPivot::Orbit || !(view.travel >= 0 && view.travel < .2) ||
            !(sceneWidth > 0 && sceneWidth <= width))
            return;
        constexpr double half = std::numbers::pi / 360.;
        const double tangent = std::tan(view.horizontalFov * half) * sceneWidth / width;
        const double measured = std::atan(tangent) / half;
        const double strength = (1. - std::abs(measured - 74.) / 3.) * (1. - 5 * view.travel);
        if (!(strength > 0))
            return;
        const double adjusted = std::tan((measured + strength) * half);
        const double factor = tangent / adjusted;
        anchor.x = width * .5 + (anchor.x - width * .5) * factor;
        anchor.y = height * .5 + (anchor.y - height * .5) * factor;
    }
    void Observe(const std::optional<Fix> &input, const std::optional<Fix> &checked, Time captured, Time now,
                 double east, double south, bool registered, const AnchorHeading &h,
                 const std::optional<CameraView> &camera) {
        using namespace std::chrono_literals;
        // A second presentation of the same sensor packet can cross the
        // forecast deadline. Its lead must stop immediately, but the filter
        // should not mistake that expiry for evidence of a reversal.
        returning = h.at != Time{} && h.at == priorAt && captured == priorCapture && now - h.at > 80ms &&
                    input && input->at == priorSample;
        priorCapture = captured;
        priorSample = input ? input->at : Time{};
        angle(h, now);
        pitch(camera, now);
        const double step = time(now, drawnAt);
        cadence = step > .09 ? .06 : std::max(step, cadence * std::exp(-step / .105));
        drawnAt = now;
        lastSlopeY = slopeY;
        lastBlend = blendY;
        blendY = 0;
        slopeY = 0;
        calibrate(camera ? camera->bearing : AnchorHeading{}, now);
        screenSpeed = 0;
        checkedAt = {};
        if (!registered || now < captured || now - captured > 100ms || !std::isfinite(east) ||
            !std::isfinite(south)) {
            images.clear();
            fixes.clear();
            return;
        }
        const Point map{east, south};
        if (!images.empty()) {
            const auto &old = images.back();
            double dt = time(captured, old.at);
            if (dt < 0 || dt > .1 || (old.map - map).length() > 1.5 + 22 * dt ||
                (dt == 0 && (old.map - map).length() > .5)) {
                images.clear();
                fixes.clear();
            }
        }
        if (images.empty() || images.back().at < captured)
            images.push_back({captured, map});
        while (!images.empty() && captured - images.front().at > 420ms)
            images.pop_front();
        if (!checked || !input || input->at != checked->at || input->at > captured ||
            input->x != checked->x || input->y != checked->y || input->z != checked->z ||
            now - input->at > 200ms || !std::isfinite(input->x) || !std::isfinite(input->y))
            return;
        checkedAt = input->at;
        auto value = center(*input);
        if (!fixes.empty()) {
            double dt = time(checkedAt, fixes.back().at);
            if (dt == 0) {
                if ((value - fixes.back().center).length() != 0)
                    fixes.clear();
                return;
            }
            if (dt < 0 || dt > .215 || (value - fixes.back().center).length() > 1.6 + 16 * dt)
                fixes.clear();
        }
        for (const auto &a : images) {
            if (a.at == checkedAt) {
                fixes.push_back({a.at, value, a.map});
                break;
            }
        }
        while (!fixes.empty() && (fixes.size() > 6 || checkedAt - fixes.front().at > 550ms))
            fixes.pop_front();
    }
    double Predict(double raw, int width, int height, double scale, const CameraView &camera,
                   const AnchorHeading &bearing, const AnchorPosition &target, const Fix &displayed,
                   const std::optional<Fix> &input, Time now) {
        using namespace std::chrono_literals;
        if (!(scale > 0) || !std::isfinite(raw) || !bearing.Fresh(now) || !displayed.Fresh(now))
            return raw;
        const bool newLocation =
            input && displayed.at == input->at && now >= input->at && now - input->at <= 200ms;
        const auto &source = input && displayed.at == input->at ? *input : displayed;
        const auto a = camera.adjustment.Resolve(camera.pivot, source.x, source.y, source.at, now);
        Point player{displayed.x + a.east, displayed.y + a.south};
        const double weight = std::clamp((.080 - time(now, bearing.at)) / .020, 0., 1.);
        const double lost = (1. - weight) * std::min(.12, .040 + time(now, bearing.at));
        const double horizon = std::max(0., time(now, source.at) - lost);
        Point fitted{}, walking{};
        if (newLocation && camera.pivot == AnchorPivot::Orbit) {
            if (auto d = displacement(input->at, now, fitted, horizon)) {
                const auto next = center(*input) + *d;
                if ((player - next).length() <= 1.8) {
                    player = next;
                    walking = fitted * weight;
                }
            }
        }
        double turn = 0, omega = 0;
        double room = 95.;
        // A fitted camera bias does not advance the exposure time. If a
        // newer adjustment includes optical yaw, do not cover it twice.
        const bool advanced = a.yaw != 0 && camera.adjustment.camera > bearing.at;
        if (!advanced && bearing.at == priorAt && bearing.at == bearing.observed && !bearing.conflict &&
            now - bearing.at <= 80ms && rateValid) {
            double velocity = rate;
            const auto &flow = camera.bearing;
            if (flow.opticalRate && flow.Fresh(now) && flow.at == flow.observed && !flow.conflict &&
                flow.at <= bearing.at && bearing.at - flow.at <= 42ms && now - flow.at <= 90ms &&
                std::abs(*flow.opticalRate - velocity) < 45)
                velocity = *flow.opticalRate - drift;
            if (flow.opticalRate && flow.at == flow.observed && !flow.conflict && flow.Fresh(now) &&
                flow.at <= bearing.at && bearing.at - flow.at <= 42ms && now - flow.at <= 90ms &&
                std::abs(*flow.opticalRate) < .45 * std::abs(velocity) && std::abs(velocity) > 40)
                velocity *= .35;
            if (std::abs(velocity) < 3. && std::abs(rate) < 6.)
                velocity = 0;
            omega = velocity * weight;
            turn = std::clamp(velocity * std::min(.09, .040 + time(now, bearing.at)), -5., 5.) * weight;
            // Speed from the camera is a previous interval, not a point sample.
            // Extra motion is permitted only when there is independently
            // measured yaw on both the HUD and the scene.
            const auto extra = flow.sweepRate ? flow.sweepRate : flow.opticalRate;
            if (extra && flow.at == flow.observed && !flow.conflict && flow.Fresh(now) &&
                flow.at <= bearing.at && bearing.at - flow.at <= 42ms && now - flow.at <= 90ms) {
                const double scene = *extra - drift;
                const double speed = std::abs(scene);
                const double measured = std::abs(rate);
                const double agreement = std::min(speed, measured);
                const bool sameSign = scene * rate > 0;
                const bool start = flow.sweepRate && sameSign && flow.at == bearing.at && measured >= 4 &&
                                   speed > 65 && speed > measured;
                // A high-quality image interval already turned while a delayed
                // fan pair still straddles the direction change.
                if (!sameSign && speed > 40 && measured < 35 && flow.at == bearing.at) {
                    turn = std::clamp(.040 * scene, -3.3, 3.3) * weight;
                    omega = scene * weight;
                }
                if (start || (sameSign && agreement > 35 && std::abs(scene - rate) < 90)) {
                    const double confidence =
                        std::clamp((start ? speed - 55. : agreement - 35.) / 40., 0., 1.);
                    const double advance = std::min(.075, .028 + time(now, bearing.at));
                    const double swept = std::clamp(scene * advance, -10., 10.) * weight;
                    turn += confidence * (swept - turn);
                    omega += confidence * (scene * weight - omega);
                    // Keep the unobserved future bounded as angular speed rises.
                    room += confidence * std::clamp((speed - 45.) * .95, 0., 110.);
                }
            }
        }
        auto next = ProjectOffset(width, height, target.x - player.x, target.y - player.y,
                                  bearing.angle + a.yaw + turn, camera, target.z - displayed.z - a.up);
        if (!next)
            return raw;
        // Project this same instantaneous motion twice, a short interval
        // apart. A quantization step cannot become a screen velocity here.
        constexpr double interval = 1. / 60;
        const auto prior = ProjectOffset(width, height, target.x - player.x + walking.x * interval,
                                         target.y - player.y + walking.y * interval,
                                         bearing.angle + a.yaw + turn - omega * interval, camera,
                                         target.z - displayed.z - a.up);
        if (prior)
            screenSpeed = std::clamp((next->x - prior->x) / interval, -7000. * scale, 7000. * scale);
        return raw + std::clamp(next->x - raw, -room * scale, room * scale);
    }
    double ProjectY(double y, int width, int height, double scale, CameraView view,
                    const AnchorHeading &heading, const AnchorPosition &target, const Fix &displayed,
                    const std::optional<Fix> &input, Time now) {
        const double age = time(now, pitchAt);
        if (pitchLead == 0 || age < 0 || age > .080 || pitchAt != view.bearing.at ||
            !view.bearing.Fresh(now) || !heading.Fresh(now) || heading.conflict || !displayed.Fresh(now))
            return y;
        // At a slow display cadence a one-draw extrapolation may disappear
        // without an intermediate draw. Keep the observed projection instead.
        const double factor =
            std::clamp((.030 - cadence) / .010, 0., 1.) * std::clamp((firstAge - .020) / .016, 0., 1.);
        if (factor <= 0)
            return y;
        const double delta = pitchLead * std::min(age, .057);
        const auto &source = input && input->at == displayed.at ? *input : displayed;
        const auto a = view.adjustment.Resolve(view.pivot, source.x, source.y, source.at, now);
        view.pitch += std::clamp(delta, -6., 6.);
        auto q =
            ProjectOffset(width, height, target.x - displayed.x - a.east, target.y - displayed.y - a.south,
                          heading.angle + a.yaw, view, target.z - displayed.z - a.up);
        if (!q)
            return y;
        blendY = factor * std::clamp((.080 - age) / .010, 0., 1.);
        if (age > .001)
            slopeY = std::clamp((q->y - y) / age, -7000. * scale, 7000. * scale);
        return y + std::clamp(q->y - y, -145. * scale, 145. * scale);
    }
    double Vertical(double y, double last, double dt, double scale, double original) const {
        if (!(dt > 0 && dt < .08 && scale > 0) || (slopeY == 0 && lastSlopeY == 0) ||
            std::abs(y - last) > 520 * scale)
            return original;
        const double v = slopeY * dt;
        const double err = y - last;
        const double coast = v * err > 0 ? std::copysign(std::min(std::abs(v), std::abs(err)), v) : 0;
        const double rest = err - coast;
        const double candidate = last + coast + rest * (1 - std::exp(-dt * 20.));
        const double mix = slopeY == 0 ? lastBlend : blendY;
        return original + mix * (candidate - original);
    }
    double Follow(double aim, double last, double dt, double scale) const {
        if (!(scale > 0) || !std::isfinite(aim) || !std::isfinite(last) || !(dt > 0 && dt < .09) ||
            std::abs(aim - last) > 720 * scale)
            return aim;
        // One exposure may be drawn twice around an abrupt change in the
        // phase correction. An opposing residual is weak evidence of reversal
        // while the current measurement still has a large forward speed.
        if (screenSpeed * (aim - last) < 0 && std::abs(screenSpeed) > 1200. * scale &&
            std::abs(aim - last) < 160. * scale)
            return last + (aim - last) * (1 - std::exp(-dt * 8.));
        if (returning && std::abs(aim - last) < 130 * scale)
            return last + (aim - last) * (1 - std::exp(-dt * 9.));
        // Follow physical motion immediately. Only its innovation is damped.
        const double step = std::clamp(.6 * screenSpeed * dt, -70. * scale, 70. * scale);
        const double motion = (aim - last) * step > 0
                                  ? std::copysign(std::min(std::abs(step), std::abs(aim - last)), step)
                                  : 0.;
        const double delta = aim - last - motion;
        const double response = std::abs(aim - last) < 2 * scale && std::abs(screenSpeed) < 20 * scale
                                    ? 7.
                                    : std::min(43., 11. + .42 * std::abs(delta) / scale);
        return last + motion + delta * (1 - std::exp(-dt * response));
    }
};
} // namespace DirectionHud
