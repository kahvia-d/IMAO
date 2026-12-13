#pragma once
#include <opencv2/core.hpp>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <cstdint>

namespace MappedDescriptorStorage {
// Additional read views alias the same backing bytes. Count their address
// ranges separately, never as extra map data or private allocations.
struct Statistics { uint64_t bytes = 0, mappings = 0, failures = 0, closeErrors = 0, readViews = 0; };
// A source may be released as soon as Append succeeds. A failed shard
// invalidates the whole batch. Only Finish publishes the immutable matrix.
class Batch {
public:
    explicit Batch(const std::filesystem::path& directory = {});
    ~Batch();
    bool Append(const cv::Mat& source, std::string& error);
    bool Finish(cv::Mat& output, std::string& error);
private:
    struct State;
    std::unique_ptr<State> state_;
};

// Owns a verified read-only, delete-on-close temporary file through UMatData,
// so shallow copies and ROIs preserve its lifetime without changing row access.
bool Create(const cv::Mat& source, cv::Mat& output, std::string& error,
    const std::filesystem::path& scratchDirectory = {});
// The caller must have exclusive access to the full matrix. Remap the
// existing verified section without touching unrelated process pages.
bool ReopenIdleView(cv::Mat& image, std::string& error);
// Supply every header sharing one region, including full/sample aliases.
bool ReopenIdleViews(std::span<cv::Mat*> views, std::string& error);
bool IsMapped(const cv::Mat& image) noexcept;
// Independent read-only address range over the same verified bytes. It can
// retire its pages while unrelated readers keep using the original header.
bool OpenReadView(const cv::Mat& source, cv::Mat& output, std::string& error);
bool ResidentBytes(const cv::Mat& image, size_t& bytes, std::string& error);
Statistics Read() noexcept;
}
