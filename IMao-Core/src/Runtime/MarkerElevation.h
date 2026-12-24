#pragma once
#include "../Domain/MapData.h"

// Only called while materializing actual snapshot items. Does not supply any XY points.
MarkerElevation LookupMarkerElevation(const ItemDatas& item, Coordinate game, int gravity);
