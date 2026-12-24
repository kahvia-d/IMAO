#include "MarkerElevation.h"
#include <algorithm>
#include <charconv>
#include <iterator>

namespace {
using Q = MarkerElevation::Match;
struct Record {
    std::uint64_t id;
    std::uint32_t placement;
    int cm;
    Q quality;
};
constexpr Record table[] = {
#include "MarkerElevation.inc"
};

int Centimeters(double coordinate) {
    return static_cast<int>(std::floor(coordinate * 100 + 0.500001));
}

std::uint32_t Placement(const ItemDatas& item, Coordinate game) {
    const auto s = std::to_string(item.layer.stateId) + "|" + std::to_string(item.layer.countryId) +
        "|" + item.nameId + "|" + item.layer.floorId + "|" + std::to_string(Centimeters(game.x)) +
        "|" + std::to_string(Centimeters(game.y));
    std::uint32_t tag = 2166136261u;
    for (unsigned char byte : s) tag = (tag ^ byte) * 16777619u;
    return tag;
}
}

MarkerElevation LookupMarkerElevation(const ItemDatas& item, Coordinate game, int gravity) {
    if (item.layer.stopKind != StopKind::Catalog || item.itemId.empty() || item.itemId.front() == '0' ||
        !(std::abs(game.x) <= 100000 && std::abs(game.y) <= 100000)) return {};
    std::uint64_t id = 0;
    const auto end = item.itemId.data() + item.itemId.size();
    const auto parsed = std::from_chars(item.itemId.data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
    const auto it = std::lower_bound(std::begin(table), std::end(table), id,
        [](const Record& r, std::uint64_t key) { return r.id < key; });
    if (it == std::end(table) || it->id != id || it->placement != Placement(item, game)) return {};
    return {it->cm, gravity == 1 ? it->quality : Q::SpecialGravity};
}
