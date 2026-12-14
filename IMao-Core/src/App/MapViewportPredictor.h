#pragma once

#include "../Coordinate/CoordinateStruct.h"

#include <opencv2/core.hpp>

#include <cstdint>
#include <vector>

struct MapViewportPrediction {
    int sceneId = 0;
    Coordinate centerMapCoordinate;
    std::vector<cv::Point2f> captureCorners;
    bool isConfirmed = false;
    bool isPredicted = false;
    int confidence = 0;
    std::uint64_t revision = 0;
};

// ObserveFrame produces a new immutable thumbnail for each capture. Keep its
// original dimensions as well: resizing to 256x256 must not make a client
// resize appear to be a valid bridge.
struct MapViewportFrame {
    cv::Size cropSize;
    cv::Mat tracking;
    bool Compatible(const MapViewportFrame& other) const {
        return !cropSize.empty() && cropSize == other.cropSize &&
            !tracking.empty() && tracking.size() == other.tracking.size();
    }
};

// Keeps a short-lived, image-only estimate of the currently visible map.
// Confirmed visual matches remain the authority; this only prevents marker
// flicker while the user drags, scrolls or waits for the next local match.
class MapViewportPredictor {
public:
    void Reset();
    void Confirm(int sceneId, const Coordinate& centerMapCoordinate,
        const std::vector<cv::Point2f>& captureCorners);
    bool SetDragCenter(const Coordinate& centerMapCoordinate);
    bool ObserveFrame(const cv::Mat& mapCrop,
        MapViewportPrediction& prediction, int* inlierCount = nullptr,
        double* scale = nullptr);
    bool GetPrediction(MapViewportPrediction& prediction) const;
    // ObserveFrame's return value reports motion, not validity: a verified
    // stationary frame is anchored even when ObserveFrame returns false.
    bool IsCurrentFrameAnchored() const { return currentFrameAnchored_; }
    const cv::Mat& TrackingFrame() const { return latestFrame_; }
    bool SmallVerifiedMotion() const;
    static bool TryBridgePrediction(const cv::Mat& requestCrop, const cv::Mat& currentCrop,
        const MapViewportPrediction& requestPrediction, MapViewportPrediction& currentPrediction,
        int* inlierCount = nullptr, double* scale = nullptr);
    // Conservative image-only witness for retaining work, including near-static
    // sparse frames. Supplies no position, geometric acceptance or publication.
    static bool CanRetainRequestFrame(const cv::Mat& requestCrop, const cv::Mat& currentCrop,
        bool* openingFade = nullptr);
    static bool CanConfirmAfterBridge(const cv::Mat& pendingCrop, const cv::Mat& currentCrop,
        const MapViewportPrediction& pendingPrediction, const MapViewportPrediction& currentPrediction,
        double centerTolerance, double scaleRatioTolerance);

private:
    bool hasPrediction_ = false;
    bool currentFrameAnchored_ = false;
    std::uint64_t revision_ = 0;
    int trackingFailures_ = 0;
    MapViewportPrediction prediction_;
    MapViewportPrediction referencePrediction_;
    MapViewportPrediction absolute_;
    cv::Mat previousFrame_;
    cv::Mat latestFrame_;
    // 缓存基准帧的角点，小幅连续拖动未 rebase 前无需每帧重复跑 goodFeaturesToTrack。
    std::vector<cv::Point2f> previousPoints_;
    bool previousPointsValid_ = false;
    // 记录最近一次实际完成光流校验的帧与内点数，用于完全静止画面的极速像素差短路。
    cv::Mat lastTrackedFrame_;
    int lastTrackedInliers_ = 0;
    bool hasTrackedAnchor_ = false;
};

// A short request-local history. Only the middle observation is needed
// for a two-hop bridge. Release everything if the history grows stale.
class MapViewportTrail {
public:
    void Record(const cv::Mat& trackingFrame);
    bool TryBridge(const cv::Mat& source, const cv::Mat& current,
                   const MapViewportPrediction& pose, MapViewportPrediction& result,
                   int* inliers = nullptr, double* scale = nullptr) const;
private:
    std::vector<cv::Mat> frames_;
    bool expired_ = false;
};
