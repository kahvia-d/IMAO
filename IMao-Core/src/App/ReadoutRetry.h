#pragma once
#include "../Runtime/OverlayPacing.h"

// Only a brief OCR dropout warrants extra captures. A persistently unreadable
// HUD must settle back to the chosen profile rather than run a permanent burst.
class ReadoutRetry {
public:
    bool Observe(bool accepted) {
        if (accepted) misses_ = 0;
        else if (misses_ < 4) ++misses_;
        return misses_ > 0 && misses_ <= 3;
    }
    static OverlayPacing::EffectivePacing Pacing(OverlayPacing::EffectivePacing pacing, bool retry) {
        if (retry && pacing.profile == OverlayPacing::PerformanceProfile::Balanced) {
            pacing.minimapReadoutCapturePeriod = std::chrono::milliseconds(100);
            pacing.ocrSubmissionInterval = std::chrono::milliseconds(100);
        }
        return pacing;
    }
private:
    int misses_ = 0;
};
