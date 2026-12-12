#pragma once
#include "WgcCompassTests.h"
#include "App/MinimapHudEvidence.h"

inline void TestWgcClientPixels(void (*check)(bool, const std::string&)) {
    size_t compared = 0;
    const auto folder = std::filesystem::path(IMAO_SOURCE_DIR) / "Tests/MapUi";
    for (const auto& file : std::filesystem::directory_iterator(folder)) {
        if (file.path().extension() != ".png") continue;
        cv::Mat client;
        cv::cvtColor(cv::imread(file.path().string()), client, cv::COLOR_BGR2BGRA);
        const cv::Point origin(2, 37);
        const cv::Rect viewport(origin, client.size());
        const cv::Size window(client.cols + 4, client.rows + 42);
        const RECT bounds{0, 0, client.cols, client.rows};
        WgcRoiLayout layout{window, {}};
        const auto boxes = hud::CaptureRegions(hud::Layout::For(client.size()));
        cv::Mat staging(client.rows * 2, client.cols + 13, CV_8UC4);
        unsigned offset = 0;
        for (const auto& box : boxes) {
            client(box).copyTo(staging(cv::Rect(0, offset, box.width, box.height)));
            layout.slots.push_back({static_cast<unsigned>(box.x + origin.x), static_cast<unsigned>(box.y + origin.y),
                static_cast<unsigned>(box.width), static_cast<unsigned>(box.height), offset});
            offset += box.height;
        }
        cv::Mat packed, expanded;
        layout.Pack(staging.data, staging.step, packed);
        layout.Expand(packed, expanded);
        WgcFrameDelivery delivery;
        const auto pixels = delivery.ReadPublished(packed, 1, layout);
        const auto frame = delivery.Layout().ClientView(pixels, viewport);
        check(frame.size() == client.size() && frame.Storage().data == packed.data &&
            frame.Storage().total() * 10 < client.total(), "published HUD stays compact with a windowed origin");
        for (const auto& box : boxes) {
            const auto region = frame(box);
            check(region.u == packed.u && cv::norm(region, client(box), cv::NORM_INF) == 0,
                "every HUD box is an owned view of its original pixels");
        }
        const auto icon = hud::MapBox(client.size(), hud::kTaskIcon);
        MinimapHudEvidence direct, baseline;
        const auto a = direct.ObserveFast(frame, icon, true, false, [] {return true;});
        const auto b = baseline.ObserveFast(client, icon, true, false, [] {return true;});
        check(a.visible == b.visible && a.templateReady == b.templateReady, "HUD decisions agree");
        auto c = MapUiVisualDetector::DetectBigMapCompass(frame, bounds);
        auto d = MapUiVisualDetector::DetectBigMapCompass(client, bounds);
        check(c.goldPixels == d.goldPixels && c.templateVerified == d.templateVerified &&
            c.templateAgreement == d.templateAgreement && c.visible == d.visible, "compass search includes the whole template margin");
        const auto e = MapUiVisualDetector::DetectBigMapControlLayout(frame, bounds);
        const auto f = MapUiVisualDetector::DetectBigMapControlLayout(client, bounds);
        check(e.mouse == f.mouse && e.controller == f.controller && e.visible == f.visible, "control layouts agree");
        check(cv::norm(frame.Full(), expanded(viewport), cv::NORM_INF) == 0,
            "diagnostic expansion keeps the legacy gaps and overlapping boxes");
        check(frame(cv::Rect(-1, 0, 50, 50)).empty() &&
              layout.ClientView(packed, cv::Rect(0,0,window.width+1,window.height)).empty() &&
              layout.ClientView(packed.colRange(1,packed.cols), viewport).empty(), "invalid geometry and short readbacks are rejected");
        ++compared;
    }
    check(compared >= 12, "all gameplay, controller, panel and compass captures were replayed");
    std::cout << "Compact WGC HUD replay frames=" << compared << '\n';
}
