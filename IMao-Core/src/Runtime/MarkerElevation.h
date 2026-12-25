#pragma once
#include "../Domain/MapData.h"
#include <optional>
#include <string_view>

// Only called while materializing actual snapshot items. Does not supply any XY points.
MarkerElevation LookupMarkerElevation(const ItemDatas& item, Coordinate game, int gravity);

struct AnchorPosition { double x, y, z; };
// Display only. Requires a previously validated catalogue match for this ID.
std::optional<AnchorPosition> LookupAnchorPosition(std::string_view id, MarkerElevation validated);
