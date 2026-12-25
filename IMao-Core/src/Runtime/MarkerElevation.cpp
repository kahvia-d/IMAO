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

const Record* Find(std::string_view text) {
    if (text.empty() || text.front()=='0') return nullptr;
    std::uint64_t id=0;
    const auto end=text.data()+text.size();
    const auto parsed=std::from_chars(text.data(),end,id);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end) return nullptr;
    const auto it=std::lower_bound(std::begin(table),std::end(table),id,
        [](const Record& r,std::uint64_t key){ return r.id<key; });
    return it!=std::end(table) && it->id==id ? it : nullptr;
}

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
    if (item.layer.stopKind != StopKind::Catalog ||
        !(std::abs(game.x) <= 100000 && std::abs(game.y) <= 100000)) return {};
    const auto* it=Find(item.itemId);
    if (!it || it->placement != Placement(item, game)) return {};
    return {it->cm, gravity == 1 ? it->quality : Q::SpecialGravity};
}

std::optional<AnchorPosition> LookupAnchorPosition(std::string_view id, MarkerElevation validated) {
#ifdef IMAO_SPATIAL_PREVIEW
    struct Site { std::uint64_t id; std::uint32_t placement; AnchorPosition position; };
    static constexpr Site sites[]={
#include "AnchorPositions.inc"
    };
    if (validated.match!=Q::Near) return {};
    const auto* marker=Find(id);
    if (!marker || marker->quality!=Q::Near || marker->cm!=validated.centimeters) return {};
    const auto site=std::lower_bound(std::begin(sites),std::end(sites),marker->id,
        [](const Site& s,std::uint64_t key){ return s.id<key; });
    if (site!=std::end(sites) && site->id==marker->id && site->placement==marker->placement &&
        Centimeters(site->position.z)==marker->cm) return site->position;
#endif
    return {};
}
