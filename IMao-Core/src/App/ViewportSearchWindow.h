#pragma once

#include "MapUiStateController.h"
#include "MapViewportLocalizer.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>

// Only a continuous run of confirmed BigMap frames can consume a search.
// The detector owns transitions. The localizer may still be preparing a crop
// when the detector leaves the map and even opens another one.
class ViewportSearchWindow {
public:
    std::uint64_t FirstFrame() const { return firstFrame_.load(); }
    bool Open() const { return FirstFrame() != 0; }
    bool Current(std::uint64_t first) const { return first != 0 && first == FirstFrame(); }

    void Observe(MapUiState state, std::uint64_t frame) {
        if (!MapUiStateController::IsStableBigMap(state)) {
            Close();
        } else if (!Open()) {
            firstFrame_.store(frame);
        }
    }

    void Close() {
        if (!Open()) return;
        std::scoped_lock lock(queueMutex_);
        firstFrame_.store(0);
        MapViewportLocalizer::CancelPending();
    }

    bool Submit(std::uint64_t first, MapViewportLocalizationRequest request) {
        // Serialize only the queue handoff with cancellation. No image work
        // or waiting for the worker while holding this lock.
        std::scoped_lock lock(queueMutex_);
        return Current(first) && request.frameId >= first && MapViewportLocalizer::Submit(std::move(request));
    }

private:
    std::atomic_uint64_t firstFrame_{0};
    std::mutex queueMutex_;
};
