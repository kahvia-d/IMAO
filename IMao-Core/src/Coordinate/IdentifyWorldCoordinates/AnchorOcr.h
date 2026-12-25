#pragma once
#include "IdentifyWorldCoordinates.h"

namespace DirectionHud {
// The low-rate height path remains available if the overlay cannot sample.
inline std::atomic_uint64_t anchorReadoutSession{0};
// One producer (the existing OCR worker) and one consumer (the overlay).
// Dropping the ticket abandons the answer without touching the main mailbox.
struct AnchorTicket {
    std::atomic_bool ready{false};
    CoordinateRecognitionResult result;

    void Finish(CoordinateRecognitionResult value) {
        result = std::move(value);
        ready.store(true, std::memory_order_release);
    }
};

// A null ticket means the reader is busy or the frame is ineligible.
std::shared_ptr<AnchorTicket> SubmitAnchorOcr(CoordinateRecognitionRequest request, const CapturePixels& source);
}
