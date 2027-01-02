#pragma once
#include "IdentifyWorldCoordinates/Spatial/ReadoutGeometry.h"
// The game lays its HUD out at ONE uniform scale and anchors each widget to the screen edges it
// hugs.  The reference layout every box below is measured in is 1600x900.
//
// Measured, not assumed (2026-09-26 player session, `app-init client` plus two captures):
//   * scale = min(clientWidth/1600, clientHeight/900).  On a 2560x1600 client the minimap circle is
//     246px across (154 * 2560/1600), NOT 154 * 1600/900 = 274: three chord measurements (rows 150,
//     177, 200) only agree with the width ratio.  A 3840x2160 client is 2.4 either way, so 16:9
//     clients never distinguish the two rules.
//   * the top-left cluster (minimap, task icon, quest text) sits at exactly the same pixels in a
//     2560x1440 and a 2560x1600 frame, so it hugs the top edge.  Scaling y by height/900 moved every
//     such widget 0.178 * yReference pixels too low on a 16:10 client: the task-icon box landed 36px
//     below the glyph, the state detector then read an empty crop and reported the HUD as absent.
//   * the coordinate readout keeps its 8..33px gap to the bottom edge in both frames, so it hugs the
//     bottom.
//   * the big-map zoom column does NOT hug the bottom: it is CENTRED on the client. This file first
//     recorded it as "moves down by exactly the 160px the frame grew" (i.e. bottom anchored), and a
//     16:9 client cannot tell the two apart - the anchors coincide whenever height == 900 * scale.
//     Re-measured 2026-09-26 on four captures (2560x1600 player big map, 1920x1200 window big map,
//     and the 2560x1440 mouse and controller development captures): the +/- glyph centres and the
//     RT/LT capsules sit at the client centre offset by 185 and 165 reference units, and the
//     production shape test in MapUiVisualDetector only fires for a centre-anchored crop. The
//     bottom-anchored box misses its tolerance by (height - 900 * scale) / 2: 60px at 1920x1200,
//     80px at 2560x1600, 150px at 1600x1200. That is what made the big map unusable on every client
//     taller than 16:9 - the controls were never detected, so the state had no confirmation left.
//   * the central map rectangle is symmetric in the reference (160px left/right, 135px top/bottom),
//     so it grows around the centre.
//
// A min-scale layout also keeps every widget inside the client by construction, which is what lets
// the callers use the mapped rectangle as an unchecked OpenCV ROI.
#include <array>
#include <algorithm>
#include <cmath>
#include <opencv2/core.hpp>

namespace hud {

inline constexpr double kReferenceWidth = 1600.0;
inline constexpr double kReferenceHeight = 900.0;

enum class AnchorX { Left, Center, Right };
enum class AnchorY { Top, Center, Bottom };

/// One widget of the reference layout: the 1600x900 rectangle it occupies, plus the edges it hugs.
struct Box {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    AnchorX horizontal = AnchorX::Left;
    AnchorY vertical = AnchorY::Top;
};

// The reference layout in one place: every runtime crop asks the layout for one of these boxes.
inline constexpr Box kMinimap = { 30, 23, 184, 177, AnchorX::Left, AnchorY::Top };
inline constexpr Box kTaskIcon = { 12, 183, 39, 207, AnchorX::Left, AnchorY::Top };
inline constexpr Box kWavePlateCrystal = { 969, 37, 999, 66, AnchorX::Right, AnchorY::Top };
// The gameplay timestamp starts immediately after the readout on current clients, so the legacy box
// ends at the historical 160px right edge: including the timestamp makes the recognizer return one
// long mixed string that the strict coordinate parser has to reject. The left padding is kept for the
// leading minus sign, and the bottom edge is the client's own bottom, which is what makes this box
// land within 6px of the truth on any client.
inline constexpr Box kCoordinateReadout = { 20, 865, 160, 900, AnchorX::Left, AnchorY::Bottom };
inline constexpr Box kCtcCoordinateLine = { 20, 878, 400, 899, AnchorX::Left, AnchorY::Bottom };

// CTC uses a 10:1 strip based on the line's height after rounding to client pixels.
inline int CtcStripWidth(int lineHeight) {
    return (std::max)(16, lineHeight * 10);
}

inline constexpr Box kMapCenterArea = { 160, 135, 1440, 765, AnchorX::Center, AnchorY::Center };
inline constexpr Box kBigMapCompass = { 10, 52, 82, 116, AnchorX::Left, AnchorY::Top };
inline constexpr Box kBigMapZoomStrip = { 1480, 235, 1540, 645, AnchorX::Right, AnchorY::Center };
// The region-switch panel's own button column - the stack of large light-grey region buttons that
// only exists while that list is open. Measured 2026-10-08 from a 2560x1440 capture of the open
// panel, where the buttons occupy x 1408..1822, y 168..822, i.e. reference 880..1139 by 105..514;
// the box below is inset by ten reference units on every side so the panel's outer edge, the
// selection frame and the gaps between buttons never vote.
//
// Right-anchored, and honestly so: the panel hangs off the right screen edge with a 62-unit margin,
// which on a 16:9 client is the same pixel as left-anchored - the two only diverge on a client
// taller or wider than 16:9, exactly the ambiguity the zoom strip above records. Vertical is Top,
// not Center: the panel occupies the upper 59% of the reference height.
inline constexpr Box kRegionPanelButtons = { 890, 115, 1130, 505, AnchorX::Right, AnchorY::Top };
// The whole right-hand strip every one of those panels is drawn inside, scanned for the panel's own
// left edge. Wider than the panels themselves on purpose: the region list starts at reference 880
// and the detail panels at 1068, so the edge has to be looked for across the range rather than at a
// place. Right-anchored for the same reason as the box above.
inline constexpr Box kMapSidePanel = { 900, 60, 1560, 830, AnchorX::Right, AnchorY::Top };

/// The single scale and the anchor rules one client size implies.
struct Layout {
    double scale = 1.0;
    double width = kReferenceWidth;
    double height = kReferenceHeight;

    static Layout For(double clientWidth, double clientHeight) {
        Layout layout;
        // Parenthesized: <Windows.h> may be in scope with its min/max macros, and every translation
        // unit that includes this header also includes it.
        layout.width = (std::max)(1.0, clientWidth);
        layout.height = (std::max)(1.0, clientHeight);
        layout.scale = (std::min)(layout.width / kReferenceWidth, layout.height / kReferenceHeight);
        return layout;
    }

    static Layout For(const cv::Size& client) {
        return For(client.width, client.height);
    }

    /// The identity layout: a client already in reference units.
    static Layout Reference() { return Layout{}; }

    double MapX(double reference, AnchorX anchor) const {
        switch (anchor) {
        case AnchorX::Center: return width / 2.0 + (reference - kReferenceWidth / 2.0) * scale;
        case AnchorX::Right: return width - (kReferenceWidth - reference) * scale;
        case AnchorX::Left: break;
        }
        return reference * scale;
    }

    double MapY(double reference, AnchorY anchor) const {
        switch (anchor) {
        case AnchorY::Center: return height / 2.0 + (reference - kReferenceHeight / 2.0) * scale;
        case AnchorY::Bottom: return height - (kReferenceHeight - reference) * scale;
        case AnchorY::Top: break;
        }
        return reference * scale;
    }
};

/// Integer client rectangle of one reference box.
inline cv::Rect MapBox(const Layout& layout, const Box& box) {
    const int left = static_cast<int>(std::lround(layout.MapX(box.left, box.horizontal)));
    const int top = static_cast<int>(std::lround(layout.MapY(box.top, box.vertical)));
    const int right = static_cast<int>(std::lround(layout.MapX(box.right, box.horizontal)));
    const int bottom = static_cast<int>(std::lround(layout.MapY(box.bottom, box.vertical)));
    return cv::Rect(left, top, (std::max)(0, right - left), (std::max)(0, bottom - top));
}

inline cv::Rect MapBox(const cv::Size& client, const Box& box) {
    return MapBox(Layout::For(client), box);
}

// Include the compass template's complete search neighbourhood.
inline constexpr int kCompassSearchRadius = 2;
inline std::array<cv::Rect, 5> CaptureRegions(const Layout& layout) {
    auto compass = MapBox(layout, kBigMapCompass);
    compass += cv::Size(2 * kCompassSearchRadius, 2 * kCompassSearchRadius);
    compass -= cv::Point(kCompassSearchRadius, kCompassSearchRadius);
    compass &= cv::Rect(0, 0, cvRound(layout.width), cvRound(layout.height));
    // Packed frames fill missing pixels with black. Cover both readers without
    // transferring the unused right half of the full coordinate line.
    auto strip = MapBox(layout, kCtcCoordinateLine);
    strip.width = (std::min)(strip.width, CoordinateFields::StripWidth(strip.height));
    return {MapBox(layout, kMinimap), MapBox(layout, kTaskIcon), compass,
        MapBox(layout, kBigMapZoomStrip), MapBox(layout, kCoordinateReadout) | strip};
}

/// The scale a consumer gets after normalising a client crop by dividing through by `layout.scale`.
/// That canvas is 1600 wide and at least 900 tall (1000 on a 16:10 client), so a detector written
/// against the reference layout keeps working with its own absolute coordinates: a top-anchored box
/// stays where it is, a centre-anchored one moves down by (canvasHeight - 900) / 2.
inline Layout NormalizedCanvas(const Layout& layout) {
    return Layout::For(layout.width / layout.scale, layout.height / layout.scale);
}

}  // namespace hud
