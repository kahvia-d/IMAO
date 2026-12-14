#pragma once
#include "Feature/Match/OwnedFlannMatcher.h"
#include "Feature/Match/ViewportVocabulary.h"
#include "App/ViewportCacheBudget.h"
#include <cstring>

// Exercise each production configuration against its own OpenCV reference.
// A different RNG position here can change later searches even if the first
// nearest neighbour happens to agree.
template<class Expect>
void CheckViewportFlann(Expect expect) {
    const auto saved = cv::theRNG().state;
#if defined(_MSC_VER) && defined(_M_X64)
    if (cv::checkHardwareSupport(CV_CPU_AVX2)) {
        cv::Mat sample(101, 128, CV_32F);
        cv::RNG(7236).fill(sample, cv::RNG::UNIFORM, -0.583f, 0.746f);
        int permutation[101];
        for (int i = 0; i < 101; ++i) permutation[i] = (i * 79 + 17) % 101;
        bool exact = true;
        for (int count = 2; count <= 101; ++count) {
            float mean[128], otherMean[128], variance[128], otherVariance[128];
            const auto* rows = permutation + 101 - count;
            ViewportFlann::Moments({sample.ptr<float>(), 101, 128}, rows, count, mean, variance);
            ViewportFlann::PackedMomentsAvx2(sample.ptr<float>(), rows, count, otherMean, otherVariance);
            exact &= std::memcmp(mean, otherMean, sizeof(mean)) == 0 &&
                std::memcmp(variance, otherVariance, sizeof(variance)) == 0;
        }
        expect(exact, "all packed subtree sizes preserve split means and variances bit for bit");
    }
#endif
    bool sameCandidates = true, sameWords = true, sameState = true, sameDistances = true;
    bool sameBatches = true;
    bool cancelledCleanly = true;
    ViewportWorkerPool workers;
    bool packedExact = true, packedSize = true, packedRng = true, packedWeight = true;
    for (const int rows : {2, 17, 100, 101, 102, 4096, 65537}) {
        cv::RNG random(rows + 5);
        for (const int kind : {0, 1, 2}) {
            cv::Mat codes(rows, 128, CV_8U), query(521, 128, CV_32F);
            random.fill(codes, cv::RNG::UNIFORM, 0, 256);
            random.fill(query, cv::RNG::UNIFORM, -0.25f, 0.25f);
            if (kind == 1) for (int i = 0; i < rows; i += 3) codes.row(i).setTo(0);
            if (kind == 2) codes.setTo(80);
            ImageFeatureData source;
            source.imgDescriptors = codes;
            if (kind == 1) source.descriptorEncoding.push_back({rows/2, 0.001113f, -64});
            source.descriptorEncoding.push_back({rows, 0.003412f, -125});
            const auto decoded = source.FloatDescriptors();
            decoded.row(0).copyTo(query.row(0));
            auto format = ViewportFlann::PackedIndex::Encodings(rows, source.descriptorEncoding);
            cv::setRNGSeed(712 + rows + kind);
            OwnedFlannMatcher reference(decoded);
            packedWeight &= reference.IndexBytes() == ViewportCacheBudget::FloatTreeWeight(rows);
            const auto state = cv::theRNG().state;
            cv::setRNGSeed(712 + rows + kind);
            if (rows == 65537 && kind == 1) {
                const auto seed = cv::theRNG().state;
                const auto live = OwnedFlannMatcher::LiveIndexBytes();
                const auto bytes = OwnedFlannMatcher::LiveDescriptorBytes();
                struct Stop {};
                int calls = 0;
                try {
                    OwnedFlannMatcher partial(codes, [&] { if (++calls == 20) throw Stop{}; }, format);
                } catch (const Stop&) {}
                expect(calls == 20 && cv::theRNG().state == seed && OwnedFlannMatcher::LiveIndexBytes() == live &&
                    OwnedFlannMatcher::LiveDescriptorBytes() == bytes, "interrupted packed tree rolls back RNG and owners");
            }
            OwnedFlannMatcher packed(codes, {}, std::move(format));
            packedRng &= cv::theRNG().state == state;
            packedSize &= packed.DescriptorBytes() == size_t(rows) * 128 && packed.IndexBytes() <= size_t(rows) * 40;
            codes.release();
            source = {};
            std::vector<std::vector<cv::DMatch>> a, b;
            reference.knnMatch(query, a, 2);
            packed.knnMatch(query, b, 2, &workers);
            packedExact &= a.size() == b.size();
            for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
                packedExact &= a[i].size() == 2 && b[i].size() == 2;
                for (size_t j = 0; j < a[i].size() && j < b[i].size(); ++j)
                    packedExact &= a[i][j].trainIdx == b[i][j].trainIdx && a[i][j].distance == b[i][j].distance;
            }
        }
    }
    expect(packedExact, "packed trees preserve float IDs and distances including ties and multiple shard scales");
    expect(packedRng, "packed trees consume the same random sequence as float trees");
    expect(packedWeight, "packed admission weight matches actual two-tree OpenCV allocator accounting");
    expect(packedSize, "packed candidates use 128 descriptor bytes and at most 40 index bytes per row");
    for (const int cols : {17, 128}) {
        for (const int rows : {2, 100, 101, 102, 4096}) {
            cv::RNG data(9301 + rows);
            cv::Mat train(rows, cols, CV_32F), owner(257, cols + 5, CV_32F);
            data.fill(train, cv::RNG::UNIFORM, -.25f, .25f);
            data.fill(owner, cv::RNG::UNIFORM, -.25f, .25f);
            auto queries = owner.colRange(1, cols + 1);
            train.row(0).copyTo(queries.row(0));
            for (int kind = 0; kind < 3; ++kind) {
                // Repeated rows and equal variances stress split and tie order.
                if (kind == 1) {
                    for (int row = 0; row < rows; row += 3) train.row(row).setTo(0);
                    queries.row(1).setTo(0);
                }
                if (kind == 2) train.setTo(0);
                const int seed = rows + 123 * kind;
                for (int i = 0; i < queries.rows; ++i) {
                    const auto* a = train.ptr<float>(i % rows);
                    const auto* b = queries.ptr<float>(i);
                    const float reference = cvflann::L2<float>()(a, b, cols);
                    const float actual = ViewportFlann::Distance()(a, b, cols);
                    sameDistances &= std::memcmp(&reference, &actual, sizeof(float)) == 0;
                }
                cv::setRNGSeed(seed);
                cv::flann::Index original(train, cv::flann::KDTreeIndexParams(OwnedFlannMatcher::TreeCount));
                const auto state = cv::theRNG().state;
                cv::Mat ids, errors;
                original.knnSearch(queries.clone(), ids, errors, 2, cv::flann::SearchParams(32));
                cv::setRNGSeed(seed);
                OwnedFlannMatcher matcher(train);
                sameState &= cv::theRNG().state == state;
                std::vector<std::vector<cv::DMatch>> pairs;
                matcher.knnMatch(queries, pairs, 2);
                sameCandidates &= pairs.size() == size_t(queries.rows);
                for (size_t row = 0; row < pairs.size(); ++row) {
                    sameCandidates &= pairs[row].size() == 2;
                    for (int n = 0; n < int(pairs[row].size()); ++n) {
                        const auto& m = pairs[row][n];
                        sameCandidates &= m.queryIdx == int(row) && m.trainIdx == ids.at<int>(int(row), n)
                            && m.distance == std::sqrt(errors.at<float>(int(row), n));
                    }
                }
                if (cols != 128 || rows != 4096) continue;
                // Reuse the same index across batches. Include a final partial
                // batch, non-contiguous input, duplicate rows and distance ties.
                cv::Mat larger;
                cv::repeat(owner, 9, 1, larger);
                const auto many = larger.colRange(1, cols + 1);
                std::vector<std::vector<cv::DMatch>> parallel;
                std::atomic<int> checkpoints{0};
                try {
                    matcher.knnMatch(many, parallel, 2, &workers, [&] {
                        if (++checkpoints > 2) throw std::runtime_error("stop query");
                    });
                    cancelledCleanly = false;
                } catch (const std::runtime_error& e) {
                    cancelledCleanly &= std::string(e.what()) == "stop query" && parallel.empty();
                }
                matcher.knnMatch(many, parallel, 2, &workers);
                sameBatches &= parallel.size() == size_t(many.rows);
                for (size_t row = 0; row < parallel.size(); ++row) {
                    const auto& expected = pairs[row % queries.rows];
                    sameBatches &= parallel[row].size() == expected.size();
                    for (size_t n = 0; n < parallel[row].size() && n < expected.size(); ++n) {
                        const auto& m = parallel[row][n];
                        sameBatches &= m.queryIdx == int(row) && m.trainIdx == expected[n].trainIdx
                            && m.imgIdx == expected[n].imgIdx && m.distance == expected[n].distance;
                    }
                }
                sameState &= cv::theRNG().state == state;
                cv::setRNGSeed(seed);
                cv::flann::Index dictionary(train, cv::flann::KDTreeIndexParams(4));
                const auto dictionaryState = cv::theRNG().state;
                dictionary.knnSearch(queries.clone(), ids, errors, 1, cv::flann::SearchParams(64));
                cv::setRNGSeed(seed);
                cv::Mat source = train.clone();
                if (kind == 1) {
                    source = cv::Mat(rows, cols + 3, CV_32F).colRange(1, cols + 1);
                    train.copyTo(source);
                }
                ViewportFlann::Vocabulary vocabulary(source);
                source.release();
                sameState &= cv::theRNG().state == dictionaryState;
                cv::Mat words(queries.rows, 1, CV_32S), distances(queries.rows, 1, CV_32F);
                // Two parallel batches followed by a single serial tail row.
                for (int first = 0; first < queries.rows; first += 128) {
                    const int end = (std::min)(first + 128, queries.rows);
                    auto out = words.rowRange(first, end), dist = distances.rowRange(first, end);
                    vocabulary.Lookup(queries.rowRange(first, end), out, dist, 64);
                }
                sameWords &= !std::memcmp(ids.data, words.data, words.total() * sizeof(int))
                    && !std::memcmp(errors.data, distances.data, distances.total() * sizeof(float));
            }
        }
    }
#if defined(_M_X64) || defined(__SSE2__)
    {
        cv::Mat train(16384, 128, CV_32F);
        cv::RNG(892).fill(train, cv::RNG::UNIFORM, -0.25f, 0.25f);
        const auto seed = cv::theRNG().state;
        const auto descriptors = OwnedFlannMatcher::LiveDescriptorBytes();
        const auto indices = OwnedFlannMatcher::LiveIndexBytes();
        struct CancelBuild {};
        unsigned visits = 0;
        try {
            OwnedFlannMatcher partial(train, [&] { if (++visits == 12) throw CancelBuild{}; });
        } catch (const CancelBuild&) {}
        expect(visits == 12 && cv::theRNG().state == seed &&
            OwnedFlannMatcher::LiveDescriptorBytes() == descriptors && OwnedFlannMatcher::LiveIndexBytes() == indices,
            "aborted viewport tree releases ownership and rolls back partial split randomness");
        const auto queries = train.rowRange(0, 64);
        std::vector<std::vector<cv::DMatch>> actual, reference;
        OwnedFlannMatcher resumed(train, [&] { ++visits; });
        resumed.knnMatch(queries, actual, 2);
        const auto after = cv::theRNG().state;
        cv::theRNG().state = seed;
        OwnedFlannMatcher clean(train);
        clean.knnMatch(queries, reference, 2);
        bool same = visits > 12 && after == cv::theRNG().state && actual.size() == reference.size();
        for (size_t i = 0; same && i < actual.size(); ++i) {
            same = actual[i].size() == 2 && reference[i].size() == 2;
            for (int n = 0; same && n < 2; ++n)
                same = actual[i][n].trainIdx == reference[i][n].trainIdx && actual[i][n].distance == reference[i][n].distance;
        }
        expect(same, "fresh search after aborted build matches uninterrupted tree IDs, distances and RNG");
    }
#endif
    cv::theRNG().state = saved;
    expect(sameDistances, "viewport L2 preserves OpenCV's exact sum on unaligned input");
    expect(sameCandidates, "viewport candidate pairs and distances equal seeded OpenCV at the same tree count");
    expect(sameBatches, "viewport batched search preserves row order, tied IDs and exact distances");
    expect(cancelledCleanly, "cancelling between candidate batches publishes no partial pair list");
    expect(sameState, "viewport indices leave the random generator at the same position");
    expect(sameWords, "vocabulary word IDs and distance bytes match after caller releases its matrix");
}
