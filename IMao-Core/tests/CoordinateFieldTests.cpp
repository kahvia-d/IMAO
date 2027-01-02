// Real ONNX inference on generated samples, no captured game pixels required.
#include "Coordinate/IdentifyWorldCoordinates/CtcCoordinateRecognizer.h"
#include "Coordinate/IdentifyWorldCoordinates/CtcPrefixCheck.h"
#include "Coordinate/HudLayout.h"
#include "Runtime/CapturePixels.h"
#include "Coordinate/IdentifyWorldCoordinates/Spatial/CoordinateFields.h"
#include "CoordinateFieldSamples.h"
#include "CoordinateFieldGeometryTests.h"
#include <filesystem>
#include <iostream>

int main(int argc,char** argv) try {
    if (argc!=2) return 2;
    CtcCoordinateRecognizer model{std::filesystem::path(argv[1])};
    FieldSamples::CheckGeometry();
    int failures=0;
    const auto small = CtcCoordinateRecognizer::Region({960,540});
    if (small.height != 12 || !CtcCoordinateRecognizer::Region({854,480}).empty())
        throw std::runtime_error("small PC readout support boundary");
    const auto tiny = FieldSamples::Raster("-17888,-11111,-2000", "2028-01-01", small.size());
    const auto found = model.Recognize(tiny, false);
    if (!found.is_object() || found.at("text") != "-17888,-11111,-2000")
        throw std::runtime_error("low resolution coordinate");
    for (const auto& [text,suffix,frame] : FieldSamples::present) {
        const auto region=CtcCoordinateRecognizer::Region(frame);
        const auto box=hud::CaptureRegions(hud::Layout::For(frame)).back();
        auto pixels=FieldSamples::Raster(text,suffix,region.size());
        cv::Mat packed(box.size(),CV_8UC4,cv::Scalar::all(0));
        const auto overlap=region&box;
        pixels(overlap-region.tl()).copyTo(packed(overlap-box.tl()));
        const auto crop=CapturePixels::Packed(packed.reshape(4,1),frame,{box}).OwnedCrop(region);
        nlohmann::json detection;
        const auto full = model.Recognize(pixels, false, nullptr, &detection);
        if (detection.at("selected") != full || detection.at("modelSha256").get<std::string>().size() != 64 ||
            detection.at("engine") != "coordinate-fields-v3" || detection.at("heightWithheld") != false)
            throw std::runtime_error("full line detection metadata");
        const auto observed=model.Recognize(crop,false);
        if (observed!=full || observed.is_null() || observed.at("text").get<std::string>()!=text) {
            ++failures;
            std::cerr<<frame<<" expected "<<text<<" beside "<<suffix<<" got "<<observed.dump()<<'\n';
        }
        if (overlap.width<region.height*13) {
            ++failures;
            std::cerr<<frame<<" packed readout truncates long lines\n";
        }
    }
    for (const auto& [text,suffix] : FieldSamples::absent) {
        const auto out=model.Recognize(FieldSamples::Raster(text,suffix,{608,33}),false);
        if (!out.is_null()) {
            ++failures;
            std::cerr<<"invalid coordinate accepted: "<<text<<" "<<out.dump()<<'\n';
        }
    }
    for (const auto gap : {28., 37.08}) {
        const auto pixels = FieldSamples::Raster("372,-844,0", "2028-12-20", {608,33}, gap);
        nlohmann::json detection;
        const auto selected = model.Recognize(pixels, false, nullptr, &detection);
        const bool full = gap > 30;
        if (detection.at("selected") != selected || detection.at("heightWithheld") != !full)
            throw std::runtime_error("lost height state in replay");
        if (!selected.is_object() || selected.at("textXY") != "372,-844" ||
            selected.contains("z") != full || (full && selected.at("z") != 0)) {
            std::cerr << "unknown or zero height misreported " << selected.dump() << '\n';
            ++failures;
        }
    }
    return failures ? 1 : 0;
} catch (const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
