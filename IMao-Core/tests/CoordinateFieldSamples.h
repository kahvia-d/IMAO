#pragma once
// Portable test fixture from IMao-Core. Include CtcPrefixCheck.h first
// for the reference glyphs. No captured game frames are required.
#include <array>
#include <string_view>
#include <utility>

namespace FieldSamples {
struct Case {
    std::string_view text;
    std::string_view suffix;
    cv::Size frame;
};

// Rasterize the HUD at a reference height then quantize to the actual
// client resolution. The generator has no dependency on the decoder.
inline cv::Mat Raster(std::string_view text, std::string_view suffix, cv::Size extent,
                      double suffixAdvance = 37.08) {
    using namespace CoordinateCtc;
    cv::Mat line(33,608,CV_32F,cv::Scalar(80));
    double x = 30.883;
    const auto draw = [&](std::string_view s) {
        for (char c : s) {
            const auto place = [&](const cv::Mat& g, double cx, int cy) {
                const cv::Rect box(cvRound(cx)-g.cols/2, cy-g.rows/2, g.cols, g.rows);
                if ((box & cv::Rect({},line.size()))==box) line(box) += g * 52;
            };
            if (c == ',') {
                place(Glyph<8>(kCommaPrototype), x-4.1, 23);
                x += 8.714;
            } else if (c == '-') {
                place(Glyph<12>(kMinusPrototype), x-3., 15);
                x += 11.791;
            } else {
                if (c != ' ') place(DigitTemplates().at(c-'0'), x, 14);
                x += 16.870;
            }
        }
    };
    draw(text);
    x += suffixAdvance - 16.870;
    draw(suffix);
    cv::Mat pixels;
    line.convertTo(pixels,CV_8U);
    cv::resize(pixels,pixels,extent,0,0,cv::INTER_AREA);
    cv::cvtColor(pixels,pixels,cv::COLOR_GRAY2BGRA);
    return pixels;
}

inline const auto present = std::array{
        Case{"-10108,-1111,4","2036-08-09",{1024,768}},
        Case{"0,1,2","2027-01-02",{1280,720}},
        Case{"-7,-9,-3","2100-11-28",{1600,900}},
        Case{"-11111,10000,-1111","1999-12-31",{1920,1080}},
        Case{"19,-208,0","0000-02-29",{1920,1200}},
        Case{"-20000,-20000,-5000","8888-12-31",{2560,1440}},
        Case{"-1254,1816,2","2027-01-02",{2560,1600}},
        Case{"14999,17777,1234","",{3440,1440}},
        Case{"11963,-4059,132","2099-01-01",{3840,2160}},
        Case{"-1254,1808,2","1-2-2077",{2560,1440}},
        Case{"7021,-123,0","31-12-77",{1920,1080}},
        Case{"-381,449,-15","7-9-33",{1600,900}}};

inline const auto absent = std::array{
        std::pair{"-1254,1816,","2027-01-02"}, std::pair{"-1254,1816,-","2027-01-02"},
        std::pair{" 1254,1816,2","2027-01-02"}, std::pair{"12 45,-123,4","2027-01-02"},
        std::pair{"2027-01-01",""},std::pair{"",""}};
} // namespace FieldSamples
