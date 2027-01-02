#pragma once

namespace CoordinateFields {
// Model inputs and capture use the same aspect ratio. The older CTC verifier
// consumes its own 10:1 crop. Never stretch a short line to fill either input.
inline constexpr int kAspect = 13;
inline constexpr int kHeight = 32;
inline constexpr int kWidth = kAspect * kHeight;
inline constexpr int kMinHeight = 12;
inline constexpr int StripWidth(int height) { return height * kAspect; }
} // namespace CoordinateFields
