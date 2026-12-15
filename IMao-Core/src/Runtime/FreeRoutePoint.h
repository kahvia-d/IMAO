#pragma once
#include "UiLanguage.h"
#include "../Domain/MapData.h"
#include <stdexcept>
#include <string>

namespace AutoRoute {
inline const char* CategoryId(FreePointCategory value) {
    return value == FreePointCategory::Collectible ? "collectible" : "daily";
}
inline FreePointCategory ParseCategory(const std::string& value) {
    if(value == "collectible") return FreePointCategory::Collectible;
    if(value == "daily") return FreePointCategory::Daily;
    throw std::invalid_argument(DisplayLanguage::Choose("请选择收集物或非收集物路线", "Choose a collectible or daily route"));
}
inline const char* IconId(FreePointIcon icon) {
    switch(icon) {
    case FreePointIcon::Number:return "number"; case FreePointIcon::Monster:return "monster";
    case FreePointIcon::Monster1C:return "monster1C"; case FreePointIcon::Monster3C:return "monster3C";
    case FreePointIcon::Plant:return "plant"; case FreePointIcon::Ore:return "ore";
    }
    throw std::invalid_argument(DisplayLanguage::Choose("自由点图标无效", "Invalid custom marker icon"));
}
inline FreePointIcon ParseIcon(const std::string& value) {
    for(auto icon : {FreePointIcon::Number, FreePointIcon::Monster, FreePointIcon::Monster1C,
        FreePointIcon::Monster3C, FreePointIcon::Plant, FreePointIcon::Ore})
        if(value == IconId(icon)) return icon;
    throw std::invalid_argument(DisplayLanguage::Choose("自由点图标无效", "Invalid custom marker icon"));
}
inline std::string FreePointLabel(FreePointIcon icon, int order) {
    switch(icon) {
    case FreePointIcon::Number:return std::to_string(order); case FreePointIcon::Monster:return DisplayLanguage::Choose("怪", "E");
    case FreePointIcon::Monster1C:return "1C"; case FreePointIcon::Monster3C:return "3C";
    case FreePointIcon::Plant:return DisplayLanguage::Choose("植", "P"); case FreePointIcon::Ore:return DisplayLanguage::Choose("矿", "O");
    }
    return {};
}
inline const char* CategoryLabel(FreePointCategory value) {
    return value == FreePointCategory::Collectible ? DisplayLanguage::Choose("收集物", "Collectible") : DisplayLanguage::Choose("非收集物（每日刷新）", "Daily reset");
}
inline std::string FreePointName(const ItemDatas& item, int order = 0) {
    // A catalog point also has a default numeric icon. It never owns a local label.
    if (item.layer.stopKind != StopKind::Free) return {};
    if(order<=0)order=item.freeDisplayOrder;
    const auto label = item.freeIcon == FreePointIcon::Number ? DisplayLanguage::Choose("数字", "Number") : FreePointLabel(item.freeIcon,order);
    return DisplayLanguage::Choose("自由点 · ", "Custom marker · ") + label + (order > 0 ? DisplayLanguage::Choose(" · 第 ", " · #") + std::to_string(order) + DisplayLanguage::Choose(" 个点", "") : "");
}
}
