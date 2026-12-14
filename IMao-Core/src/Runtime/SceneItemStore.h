#pragma once
#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Readers retain an immutable scene snapshot while the UI changes selection.
// Re-enabling a category is idempotent, including after page navigation.
template<class Group>
class SceneItemStore {
public:
    using Groups = std::vector<Group>;
    using Snapshot = std::shared_ptr<const Groups>;

    Snapshot Read(int scene) const {
        std::scoped_lock lock(mutex);
        const auto found = scenes.find(scene);
        return found == scenes.end() ? empty : found->second;
    }

    bool Add(int scene, const Group& group) {
        std::scoped_lock lock(mutex);
        const auto found = scenes.find(scene);
        const auto& before = found == scenes.end() ? empty : found->second;
        if (std::any_of(before->begin(), before->end(), [&](const Group& item) { return item.nameId == group.nameId; })) return false;
        auto next = std::make_shared<Groups>(*before);
        next->push_back(group);
        scenes[scene] = std::move(next);
        return true;
    }

    bool Remove(const std::string& name) {
        std::scoped_lock lock(mutex);
        bool changed = false;
        for (auto& [scene, current] : scenes) {
            const auto found = std::find_if(current->begin(), current->end(), [&](const Group& item) { return item.nameId == name; });
            if (found == current->end()) continue;
            auto next = std::make_shared<Groups>(*current);
            next->erase(next->begin() + (found - current->begin()));
            current = std::move(next);
            changed = true;
        }
        return changed;
    }

private:
    mutable std::mutex mutex;
    std::unordered_map<int, Snapshot> scenes;
    const Snapshot empty = std::make_shared<const Groups>();
};
