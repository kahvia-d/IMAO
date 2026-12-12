#pragma once
#include "Runtime/MinimapCrop.h"
#include <opencv2/imgproc.hpp>

inline void CheckMinimapCrop(void (*check)(bool, const std::string&)) {
    cv::Mat mask, retained;
    cv::RNG random(0x2156);
    for (const auto& size : {cv::Size(246,246), cv::Size(246,246), cv::Size(231,221), cv::Size(370,370)}) {
        cv::Mat input(size.height + 39, size.width + 15, CV_8UC4);
        random.fill(input, cv::RNG::UNIFORM, 0, 256);
        const cv::Rect roi({5, 7}, size);
        auto tile = input(roi).clone();
        auto pixels = CapturePixels::Packed(tile.reshape(4,1), input.size(), {roi});
        auto* before = mask.data;
        MinimapCrop crop(pixels, roi, mask);
        check(!crop.Prepared() && crop.Radius() == size.height/2.f && mask.data == before,
            "a readout-only pass can measure the minimap without creating its pixels");
        cv::Mat reference, circle = cv::Mat::zeros(size, CV_8UC1);
        cv::circle(circle, cv::Point(size.width/2, size.height/2), (std::min)(size.width,size.height)/2-3, 255, -1);
        input(roi).copyTo(reference, circle);
        auto actual = crop.Pixels();
        check(actual.u != tile.u && cv::norm(actual, reference, cv::NORM_INF) == 0 &&
            actual.u == crop.Pixels().u && crop.Prepared(), "circle, odd sizes and read-only reuse match the old crop");
        if (!retained.empty()) check(retained.at<cv::Vec4b>(113,110)[0] == 123, "queued crop is independent");
        if (before && size == cv::Size(246,246)) check(before == mask.data, "unchanged dimensions reuse the mask");
        retained = actual;
        retained.at<cv::Vec4b>(113,110)[0] = 123;
        auto owned = pixels.OwnedCrop(roi);
        tile.setTo(cv::Scalar::all(0));
        check(owned.isContinuous() && cv::norm(owned,input(roi),cv::NORM_INF)==0,
            "OCR release of input pixels cannot change an independent queued crop");
    }
    MinimapCrop missing({}, {1,1,2,3}, mask);
    check(missing.Radius() == 0 && missing.Pixels().empty(), "missing client geometry yields no minimap");
}
