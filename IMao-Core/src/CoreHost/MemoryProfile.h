#pragma once
#include "../Runtime/FrameStorageAccounting.h"
#include <filesystem>
#include <nlohmann/json_fwd.hpp>

namespace MemoryProfile {
bool Start(const std::filesystem::path& file);
void Capture(nlohmann::json& row, const FrameStorage::Allocator& allocator,
             const std::vector<FrameStorage::MatRange>& mats);
void Finish();
}
