#pragma once
#include <cstdint>

// Request-local scheduling only; never carries position or negative map evidence.
// Two failed image bridges tolerate one bad capture before retiring global work.
class MapViewportFreshness {
public:
    void Reset(bool afterOpeningPreview = false) {
        checked_ = false; failures_ = 0; clearerFrames_ = 0; lastCheck_ = 0;
        afterOpeningPreview_ = afterOpeningPreview;
    }
    bool AfterOpeningPreview() const { return afterOpeningPreview_; }
    bool Due(bool global, std::int64_t requestAgeMs, std::int64_t nowMs) {
        if (!global || requestAgeMs < 250 || (checked_ && nowMs - lastCheck_ < 250)) return false;
        checked_ = true; lastCheck_ = nowMs; return true;
    }
    bool Observe(bool bridgeable, bool openingFade = false) {
        // Only the first full pass following a failed opening preview can
        // yield to sharper imagery. Its replacement runs the normal policy.
        failures_ = bridgeable ? 0 : failures_ + 1;
        clearerFrames_ = afterOpeningPreview_ && bridgeable && openingFade ? clearerFrames_ + 1 : 0;
        return failures_ >= 2 || clearerFrames_ >= 2;
    }
private:
    bool checked_ = false;
    bool afterOpeningPreview_ = false;
    int failures_ = 0;
    int clearerFrames_ = 0;
    std::int64_t lastCheck_ = 0;
};
