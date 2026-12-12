#pragma once
#include <chrono>
#include <numeric>

template<class Check>
void CheckDistinctRows(Check check) {
    for (int cols : {7, 128, 131}) for (int type : {CV_8UC1, CV_32FC1}) {
        constexpr int n = 32768;
        ImageFeatureData source;
        source.imgDescriptors = cv::Mat(n, cols, type);
        cv::randu(source.imgDescriptors, 0, 80);
        if (type == CV_8UC1) source.descriptorEncoding = {{n/2, 0.25f, 0}, {n, 0.5f, -10}};
        std::vector<uint32_t> rows;
        for (int i = 0; i < n; ++i) {
            source.imgKeypoints.emplace_back(float(i % (n/2)), float(i % 8), 3.f);
            if (i % 4 == 0) source.imgDescriptors.row(i).setTo(i < n/2 ? 40 : 30);
            rows.push_back(i);
            if (i % 5 == 0) rows.push_back(i);
        }
        source.imgKeypoints[n/2].pt.x = -0.f;
        if (type == CV_32FC1) {
            source.imgDescriptors.row(4).setTo(0.f);
            source.imgDescriptors.row(n/2+4).setTo(0.f);
            source.imgDescriptors.at<float>(n/2+4,0) = -0.f;
        }
        std::reverse(rows.begin(), rows.end());
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<uint32_t> expected;
        {
            UniqueMapFeatures owning(rows.size());
            cv::Mat expanded(1, cols, CV_32FC1);
            for (auto row : rows) {
                source.CopyDescriptorRowTo(row, expanded.ptr<float>());
                if (owning.Insert(source.imgKeypoints[row], expanded)) expected.push_back(row);
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        const auto result = UniqueFeatureRows(source, rows);
        const auto t2 = std::chrono::steady_clock::now();
        check(result == expected, "row identity, order, signed zero and mixed encodings match owned float identities");
        const auto bytes = FeatureRowIndex::StorageBytes(rows.size());
        check(bytes <= 16 * rows.size(), "candidate scratch capacity is independent of descriptor width");
        if (cols == 128) std::cout << "rows=" << rows.size() << " type=" << type << " indexBytes=" << bytes
            << " oldPayloadBytes=" << expected.size()*128*sizeof(float)
            << " oldMs=" << std::chrono::duration<double,std::milli>(t1-t0).count()
            << " newMs=" << std::chrono::duration<double,std::milli>(t2-t1).count() << '\n';
    }
}
