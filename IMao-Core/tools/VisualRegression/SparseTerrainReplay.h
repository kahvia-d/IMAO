#pragma once
#include "App/RegionRecovery.h"
#include "Coordinate/locationCalculator/MapCoordinate.h"
#include "Coordinate/VisualLocalization/RecoveryPolicy.h"
#include "ImageProcessing/ImageProcessing.h"
#include <fstream>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <nlohmann/json.hpp>

// Independent targets from the tile grid or a game readout. The detector never
// receives the source crop or a feature ID. This measures a single observation,
// not the separate second-frame confirmation in App.
namespace SparseTerrainReplay {
using json = nlohmann::json;

inline cv::Mat Terrain(const std::filesystem::path& tiles, const Coordinate& world,
        double scale, int variant, int seed) {
    const double cx = world.x * 1024. / 850.;
    const double cy = world.y * 1024. / 850.;
    const int left = int(std::floor(cx)) - 112, top = int(std::floor(cy)) - 112;
    cv::Mat patch(224, 224, CV_8UC3, cv::Scalar());
    for (int y = int(std::floor(top/1024.)); y <= int(std::floor((top+223)/1024.)); ++y)
        for (int x = int(std::floor(left/1024.)); x <= int(std::floor((left+223)/1024.)); ++x) {
            const auto file = tiles / ("8_" + std::to_string(x+1) + "_" + std::to_string(-y) + ".png");
            const auto tile = cv::imread(file.string(), cv::IMREAD_COLOR);
            if (tile.size() != cv::Size(1024,1024)) throw std::runtime_error("Invalid tile: " + file.string());
            const cv::Rect src(x*1024, y*1024, 1024, 1024), target(left, top, 224, 224);
            const auto part = src & target;
            tile(part - src.tl()).copyTo(patch(part - target.tl()));
        }
    const int side = 246;
    const double factor = 184.0 * scale / side;
    const cv::Mat transform = (cv::Mat_<double>(2,3) << factor,0,cx-left-factor*side/2,
        0,factor,cy-top-factor*side/2);
    cv::Mat raw;
    cv::warpAffine(patch, raw, transform, {side,side}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
    const cv::Point center(side/2,side/2);
    if (variant) {
        // Transparent scene noise, camera sector, arrow, and one nearby icon.
        cv::RNG rng(seed);
        cv::Mat backdrop(12,12,raw.type());
        rng.fill(backdrop,cv::RNG::UNIFORM,cv::Scalar::all(20),cv::Scalar::all(170));
        cv::resize(backdrop,backdrop,raw.size(),0.,0.,cv::INTER_LINEAR);
        cv::addWeighted(raw,.78,backdrop,.22,0,raw);
        const int angle = seed % 360;
        cv::Mat overlay = raw.clone();
        cv::ellipse(overlay,center,{116,116},angle,-26,26,{225,225,225},-1);
        cv::addWeighted(raw,.86,overlay,.14,0,raw);
        cv::circle(raw,center+cv::Point(64,-38),9,{220,205,124},-1);
        cv::circle(raw,center+cv::Point(64,-38),9,{50,60,90},2);
        cv::arrowedLine(raw,center+cv::Point(0,13),center-cv::Point(0,15),{25,210,250},9,8,0,.5);
    }
    cv::Mat disk(raw.size(),CV_8U,cv::Scalar());
    cv::circle(disk,center,side/2-3,255,-1);
    raw.setTo(0,disk==0);
    return raw;
}

inline int Run(const json& manifest, const std::filesystem::path& report) {
    std::ofstream log(report);
    if (!log) throw std::runtime_error("Cannot write sparse terrain results");
    const std::filesystem::path tiles = manifest.at("sparseTiles").get<std::string>();
    using Clock = std::chrono::steady_clock;
    auto elapsed = [](auto t){return std::chrono::duration<double,std::milli>(Clock::now()-t).count();};
    int failed = 0, total = 0;
    for (const auto& test : manifest.at("samples")) {
        const Coordinate world{test.at("x").get<double>(),test.at("y").get<double>()};
        const auto scene = test.value("scene",1);
        const auto expected = MapCoordinate::IdentifyCoorToImgMapCoord(world,scene);
        const auto scale = Scene::MinimapScale(scene);
        cv::Mat raw;
        if (test.contains("snapshot")) {
            auto frame=cv::imread(test.at("snapshot").get<std::string>(),cv::IMREAD_UNCHANGED);
            if (frame.empty()) throw std::runtime_error("Missing snapshot");
            Coordinate bottom;
            raw=ImageProcessing::CropToMinMapAreaImg(frame,RECT{0,0,frame.cols,frame.rows},bottom);
        } else {
            raw=Terrain(tiles,world,scale,test.at("variant"),test.at("seed"));
        }
        cv::Mat input;
        ImageFeatureData features;
        MinimapFeatureDiagnostics d;
        const bool ready=GlobalVisualLocalizer::PrepareMinimap(raw,input,features,nullptr,&d);
        json result={{"case",test},{"points",d.retainedKeypointCount},{"ready",ready}};
        auto record=[&](const char* key, const VisualLocalizationCandidate& v, bool ok, double ms) {
            const double error = std::hypot(v.mapCenter.x-expected.x,v.mapCenter.y-expected.y);
            result[key]={{"ok",ok},{"correct",ok && v.sceneId==scene && error<=8.},
                {"distance",error},{"scene",v.sceneId},{"inliers",v.inlierCount},{"affine",v.affineEstimated},
                {"quadrants",v.coveredQuadrants},{"residual",v.medianReprojectionError},{"ms",ms}};
        };
        if (ready) {
            for (bool negative : {false,true}) {
                auto prior = expected;
                prior.x += negative ? 320.0 : 2.5;
                prior.y += negative ? -192.0 : -1.5;
                const VisualMapHint hint{scene,prior};
                auto start=Clock::now();
                auto c=GlobalVisualLocalizer::ProbeRegion(input,features,hint);
                record(negative?"wrong":"probe",c,RegionRecovery::Supported(c,hint),elapsed(start));
                VisualLocalizationCandidate v;
                start=Clock::now();
                bool ok=GlobalVisualLocalizer::TrackLocal(input,features,scene,prior,v);
                record(negative?"wrongTrack":"track",v,ok,elapsed(start));
            }
            const VisualMapHint other{scene==7?1:7,MapCoordinate::IdentifyCoorToImgMapCoord(world,scene==7?1:7)};
            auto start=Clock::now();
            auto c=GlobalVisualLocalizer::ProbeRegion(input,features,other);
            record("other",c,RegionRecovery::Supported(c,other),elapsed(start));
            if(test.value("blind",false)){
                VisualLocalizationRequest req;
                req.sessionId=++total; req.uiGeneration=1;req.requestId=total; req.frameId=total;
                req.normalizedMinimap=input; req.minimapFeatures=features;
                if(test.value("completePage",false)) req.completePageAt=Clock::now();
                if(!GlobalVisualLocalizer::Submit(req)) throw std::runtime_error("Cannot submit blind probe");
                start=Clock::now();
                VisualLocalizationResult r;
                while(!GlobalVisualLocalizer::TryTakeLatestResult(r)) {
                    if(elapsed(start)>30000.) throw std::runtime_error("Blind replay timed out");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if(r.requestId!=req.requestId) throw std::runtime_error("Wrong replay ID");
                VisualLocalizationCandidate v;
                bool ok=false;
                if(!r.candidates.empty() && !r.ambiguous && r.quality!=VisualLocalizationQuality::Rejected){
                    auto& best=r.candidates.front();
                    ok=GlobalVisualLocalizer::TrackNearby(input,features,best.sceneId,best.mapCenter,64.,v) &&
                        HasReacquisitionSupport(v.affineEstimated,v.inlierCount,v.inlierRatio,v.coveredQuadrants);
                }
                record("blind",v,ok,r.totalMilliseconds);
                result["incomplete"]=r.searchIncomplete;
                result["candidates"]=r.candidates.size();
            }
        }
        if(test.value("requireBlind",false) && (!result.contains("blind") || !result["blind"]["correct"].get<bool>())) ++failed;
        log<<result.dump()<<std::endl;
    }
    if(!log) throw std::runtime_error("Sparse terrain results were not written");
    return failed ? 1 : 0;
}
}
