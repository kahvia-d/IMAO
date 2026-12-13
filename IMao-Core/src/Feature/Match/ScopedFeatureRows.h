#pragma once
#include "FeatureRowIndex.h"
#include "MappedDescriptorStorage.h"
#include "../../Diagnostics/Diagnostics.h"

// Keypoints live in the shared map. A cache miss only borrows descriptors
// until it has copied the selected rows into an independently owned subset.
// A minimap search can share the view between successive candidate sets.
// The cached subsets never refer back to this view.
class ScopedFeatureRows {
public:
    enum class Reader { Viewport, Minimap };
    ScopedFeatureRows(const ImageFeatureData& map, Reader reader) : map_(map) {
        if (!MappedDescriptorStorage::IsMapped(map.imgDescriptors) || !Enabled(reader)) return;
        std::string error;
        if (MappedDescriptorStorage::OpenReadView(map.imgDescriptors, temporary_.imgDescriptors, error)) {
            temporary_.descriptorEncoding = map.descriptorEncoding;
        } else {
            Diagnostics::Record("descriptor-storage-error", std::string("point=") +
                (reader == Reader::Viewport ? "viewport" : "minimap") + " fallback=shared error=" + error);
        }
    }
    FeatureRows Rows() const & {
        return {map_, temporary_.imgDescriptors.empty() ? map_ : temporary_};
    }
    FeatureRows Rows() const && = delete;
    bool For(const ImageFeatureData& map) const { return &map == &map_; }
private:
    static bool Enabled(Reader reader) {
        static const bool viewport = Flag("IMAO_SCOPED_VIEWPORT_READS");
        static const bool minimap = Flag("IMAO_SCOPED_MINIMAP_READS");
        return reader == Reader::Viewport ? viewport : minimap;
    }
    static bool Flag(const char* name) {
        char value[8]{};
        size_t length = 0;
        return getenv_s(&length, value, sizeof(value), name) == 0 && value[0] == '1';
    }
    const ImageFeatureData& map_;
    ImageFeatureData temporary_;
};
