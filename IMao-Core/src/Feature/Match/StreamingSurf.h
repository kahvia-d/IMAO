#pragma once
#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <functional>
#include <cstdint>

class ViewportWorkerPool;

struct ViewportSurfStatistics {
    // Rolling integral (including its carry row) + live Hessian determinants/trace signs.
    // Excludes caller pixels, descriptors, keypoints and library/parallel overhead.
    size_t detectorScratchBytes = 0;
    double detectMilliseconds = 0;
    double describeMilliseconds = 0;
    unsigned detectorWorkers = 0;
    unsigned descriptorWorkers = 0; // Dispatch bound, including the calling worker.
    uint64_t descriptorWindowPixels = 0;
    int descriptorMaxWindow = 0;
};

// Same CPU SURF(100,4,3,true,true). All octaves share one rolling integral,
// released before description. Each worker holds three adjacent Hessian bands.
// Trace storage keeps only the sign consumed by keypoint class_id.
// No mask, scale omission, feature pruning or changed descriptor arithmetic.
// Input is the same grayscale conversion used by FeatureMatch. On cancellation,
// no partial output escapes; all detector temporaries are owned by this call.
// Cancellation callbacks are serialized between 32-row bands and 32-keypoint
// chunks. Both phases use at most four participants independently of OpenCV.
// 按 cols×rows 空间网格分桶保留每格响应最强的特征点（总计不超过 maxTotal），
// 防止高亮 UI 图标挤占稀疏地形名额，同时削减过剩描述子与 FLANN 匹配耗时。
void PruneKeypointsGrid(std::vector<cv::KeyPoint>& points, cv::Size imageSize,
    int cols, int rows, int maxTotal);

void ExtractViewportSurf(const cv::Mat& gray, std::vector<cv::KeyPoint>& points,
    cv::Mat& descriptors, const std::function<bool()>& interrupted = {},
    ViewportSurfStatistics* statistics = nullptr, int maxKeypoints = 0,
    ViewportWorkerPool* workers = nullptr);
