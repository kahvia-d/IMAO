#pragma once
#include "CoordinateFields.h"
#include <nlohmann/json.hpp>

namespace CoordinateFields {
extern const char kModelSha256[65];
inline constexpr char kEngine[] = "coordinate-fields-v3";

inline nlohmann::json Select(const Reading& r, bool mirrorBlocked) {
    if (!r.valid || mirrorBlocked) return nullptr;
    nlohmann::json selected = {{"xy", {r.x, r.y}}, {"xyScore", r.xyScore},
        {"textXY", r.XY()}, {"text", r.Text()}, {"engine", kEngine}};
    if (r.hasHeight) {
        selected["z"] = r.z;
        selected["zScore"] = r.zScore;
    }
    return selected;
}

inline nlohmann::json Trace(const Reading& r, bool calibrated, bool cloud, const char* verifier,
                            bool mirrorBlocked, const nlohmann::json& selected) {
    return {
        {"engine", kEngine}, {"channel", "fields"}, {"profile", cloud ? "cloud" : "standard"},
        {"modelSha256", std::string(kModelSha256)}, {"xyConflict", r.xyConflict}, {"zConflict", r.zConflict},
        {"weakXY", r.weakXY}, {"weakZ", r.weakZ},
        {"calibrated", calibrated}, {"text", r.Text()}, {"minProb", r.xyScore},
        {"origin", r.geometry.origin}, {"pitch", r.geometry.pitch}, {"residual", r.geometry.error},
        {"spacingValid", r.valid}, {"separateSuffix", r.separateSuffix}, {"suffixGapCells", r.gap},
        {"heightWithheld", r.valid && !r.hasHeight}, {"reason", r.reason},
        {"verifier", verifier}, {"maskedColumns", r.maskedColumns},
        {"retryCount", r.attempts}, {"confirmedView", r.confirmedView}, {"mirrorBlocked", mirrorBlocked}, {"selected", selected}
    };
}
} // namespace CoordinateFields
