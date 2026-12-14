#pragma once
#include "Feature/Match/EncodedExactMatcher.h"
#include "Feature/Match/FeatureRowCache.h"
#include "Runtime/FrameStorageAccounting.h"
#include <Windows.h>
#include <bit>
#include <numeric>
#include <cstring>
#include <chrono>
#include <iostream>

template<class Check> void TestEncodedCandidates(Check check) {
    ImageFeatureData source;
    cv::Mat backing(9004,132,CV_8U); cv::RNG(417).fill(backing,cv::RNG::UNIFORM,0,256);
    source.imgDescriptors=backing(cv::Rect(2,2,128,9000));
    source.descriptorEncoding={{4500,1.f/4096,-128},{9000,1.f/2048,-64}};
    for(int i=0;i<9000;++i) source.imgKeypoints.emplace_back(float(i),float(i%73),1.f);
    source.imgKeypoints[4096]=source.imgKeypoints[0];
    source.imgDescriptors.row(0).copyTo(source.imgDescriptors.row(4096));
    std::vector<uint32_t> rows(9000);std::iota(rows.begin(),rows.end(),0);
    rows.push_back(8999); rows.push_back(0);
    auto plain=UniqueFeatureSubset(source,rows), encoded=UniqueEncodedFeatureSubset(source,rows);
    check(encoded.imgDescriptors.type()==CV_8UC1,"candidate subset keeps original encoded bytes");
    const auto expanded=encoded.FloatDescriptors();
    check(expanded.size()==plain.imgDescriptors.size() && std::memcmp(expanded.data,plain.imgDescriptors.data,expanded.total()*sizeof(float))==0,
        "encoded candidate deduplication, row order and decoding preserve every float bit");
    check(encoded.imgKeypoints.size()==plain.imgKeypoints.size(),"encoded candidate keeps every unique keypoint");
    for(size_t i=0;i<plain.imgKeypoints.size();++i)
        check(encoded.imgKeypoints[i].pt==plain.imgKeypoints[i].pt,"encoded candidate geometry order is unchanged");
    cv::Mat query=plain.imgDescriptors.rowRange(0,36).clone(); query.row(0).copyTo(query.row(1));
    std::vector<std::vector<cv::DMatch>> a,b,c,d;
    MatchDescriptorsExactly(plain.imgDescriptors,query,a,b);
    MatchDescriptorsExactly(encoded,query,c,d);
    const auto equal=[](const auto& x,const auto& y) {
        if(x.size()!=y.size())return false;
        for(size_t i=0;i<x.size();++i){if(x[i].size()!=y[i].size())return false;
            for(size_t j=0;j<x[i].size();++j)if(x[i][j].queryIdx!=y[i][j].queryIdx || x[i][j].trainIdx!=y[i][j].trainIdx ||
                std::memcmp(&x[i][j].distance,&y[i][j].distance,sizeof(float)))return false;}
        return true;
    };
    check(equal(a,c)&&equal(b,d),"encoded matching keeps exact forward/reverse distances, IDs and ties");
    {
        ExactMatchScratch scratch;
        scratch.streamSmallQueries = true;
        const auto compareNeighbors = [&](const ImageFeatureData& map, const cv::Mat& queryRows) {
            const auto reference = map.FloatDescriptors();
            std::vector<std::vector<cv::DMatch>> forward, reverse;
            cv::BFMatcher matcher(cv::NORM_L2);
            matcher.knnMatch(reference, queryRows, forward, 2);
            matcher.knnMatch(queryRows, reference, reverse, 1);
            int visited = 0;
            bool same = true;
            VisitExactNeighbors(map, queryRows, scratch, [&](int row, int first, int second, const float* values) {
                const auto& pair = forward[row];
                same = same && row == visited && pair[0].trainIdx == first && pair[1].trainIdx == second &&
                    values[first] == pair[0].distance && values[second] == pair[1].distance;
                ++visited;
            });
            for (int i = 0; i < queryRows.rows; ++i)
                same = same && reverse[i][0].trainIdx == scratch.reverseRows[i] &&
                    reverse[i][0].distance == scratch.reverseDistances[i];
            check(same && visited == reference.rows, "streamed nearest rows agree with independent BF distances and ties");
        };
        // Row 4096 ties row 0 across a batch boundary. The next search is
        // shorter, has no perfect match and must not inherit a reverse winner.
        compareNeighbors(source, query);
        const auto decoded = scratch.decoded.u, distances = scratch.distances.u;
        const auto smallTile = UniqueEncodedFeatureSubset(source, std::vector<uint32_t>{53,54,55,56,57});
        compareNeighbors(smallTile, query);
        check(scratch.decoded.u == decoded && scratch.distances.u == distances,
            "smaller tiles reuse both decoded rows and distance storage");
        compareNeighbors(plain, query.rowRange(0, 7));
        // Values beyond the two nearest rows also feed reverse minima and
        // optional floor replay. Use non-power-of-two scales to catch a
        // change in rounding, including on strided rows and in scalar tails.
        std::cout << "minimap grouped distances=" << SurfDistances::Enabled() << '\n';
        cv::Mat candidates(257, 131, CV_32F), observations(128, 137, CV_32F);
        cv::RNG random(817);
        random.fill(candidates, cv::RNG::UNIFORM, -0.23f, 0.43f);
        random.fill(observations, cv::RNG::UNIFORM, -0.42f, 0.13f);
        ImageFeatureData arbitrary;
        arbitrary.imgDescriptors = candidates.colRange(1, 129);
        const auto inputs = observations.colRange(3, 131);
        inputs.row(2).copyTo(inputs.row(7));
        inputs.row(2).copyTo(arbitrary.imgDescriptors.row(0));
        inputs.row(2).copyTo(arbitrary.imgDescriptors.row(256));
        for (int count : {3, 4, 5, 14, 35, 36, 53, 127, 128}) {
            const auto obs = inputs.rowRange(0, count);
            compareNeighbors(arbitrary, obs);
            cv::Mat reference;
            cv::batchDistance(arbitrary.imgDescriptors, obs, reference, CV_32F, cv::noArray(), cv::NORM_L2);
            bool identical = true;
            VisitExactNeighbors(arbitrary, obs, scratch,
                [&](int row, int, int, const float* values) {
                    identical &= !std::memcmp(reference.ptr(row), values, count * sizeof(float));
                });
            check(identical, "all 128-component L2 values match OpenCV bit for bit");
        }
        cv::Mat paddedQuery(129, 131, CV_32F);
        auto stridedQuery = paddedQuery.colRange(2, 130);
        plain.imgDescriptors.rowRange(0, 129).copyTo(stridedQuery);
        compareNeighbors(smallTile, stridedQuery.rowRange(0, 128));
        compareNeighbors(smallTile, stridedQuery);
        VisitExactNeighbors(smallTile, query.row(0), scratch, [&](int, int first, int second, const float*) {
            check(first == 0 && second == -1, "single-query replay cannot inherit a runner-up");
        });
        VisitExactNeighbors(ImageFeatureData{}, query, scratch, [](int, int, int, const float*) {});
        check(std::all_of(scratch.reverseRows.begin(), scratch.reverseRows.end(), [](int row) { return row == -1; }),
            "empty candidate set clears all previous reverse matches");
    }
    {
        FrameStorage::Allocator census(cv::Mat::getDefaultAllocator(),nullptr,true);
        const auto restore=wil::scope_exit([&]{cv::Mat::setDefaultAllocator(census.Base());});
        cv::Mat::setDefaultAllocator(&census);
        MatchDescriptorsExactly(source,query,c,d);
        check(census.Read().matPeakBytes<=3*1024*1024,"encoded matching only expands bounded batches, never the full candidate matrix");
        check(census.Read().matLiveBytes==0,"encoded matcher releases its actual decode and distance buffers");
        bool cancelled=false;int calls=0;
        try{MatchDescriptorsExactly(source,query,c,d,[&]{return ++calls==2;});}catch(const SearchInterrupted&){cancelled=true;}
        check(cancelled&&census.Read().matLiveBytes==0,"encoded matching cancellation releases scratch buffers");
        calls=0; cancelled=false;
        try{MatchDescriptorsExactly(source,query,c,d,[&]{return ++calls==10;});}catch(const SearchInterrupted&){cancelled=true;}
        check(cancelled&&census.Read().matLiveBytes==0,"encoded cancellation after a completed distance batch releases scratch");
        ImageFeatureData invalid=source; invalid.descriptorEncoding={{4096,1.f/4096,-128}};
        bool rejected=false;
        try{MatchDescriptorsExactly(invalid,query,c,d);}catch(const std::runtime_error&){rejected=true;}
        check(rejected&&census.Read().matLiveBytes==0,"invalid later encoding releases already used decode buffers");
        MatchDescriptorsExactly(source,plain.imgDescriptors.rowRange(0,512),c,d);
        check(census.Read().matPeakBytes<=4*1024*1024,"128-column encoded scratch stays within four MiB at larger query counts");
    }
    std::vector<uint32_t> alternating{4500,2,4501,3,4502,4,4500,2};
    const auto reordered=UniqueEncodedFeatureSubset(source,alternating).FloatDescriptors();
    const auto reorderedPlain=UniqueFeatureSubset(source,alternating).imgDescriptors;
    check(reordered.size()==reorderedPlain.size() && std::memcmp(reordered.data,reorderedPlain.data,reordered.total()*sizeof(float))==0,
        "encoding segments follow reordered mixed-scale candidate rows");
    FeatureRowCache floatCache(source,6000), byteCache(source,6000,true);
    std::vector<uint32_t> first{0,1,2,3,4,5,6,7},second{8,9,10,11,12,13,14,15};
    auto f=floatCache.Get(first), e=byteCache.Get(first);
    check(e->imgDescriptors.type()==CV_8UC1 && byteCache.Get(first)==e,"runtime encoded cache stores compact immutable hits");
    floatCache.Get(second);byteCache.Get(second);
    check(floatCache.Get(first)!=f && byteCache.Get(first)!=e,"encoded cache preserves float-equivalent admission and eviction policy");
    ImageFeatureData legacy=source;legacy.imgDescriptors=source.FloatDescriptors();legacy.descriptorEncoding.clear();
    FeatureRowCache fallback(legacy,6000,true);
    check(fallback.Get(first)->imgDescriptors.type()==CV_32FC1,"legacy float source remains compatible");
}

// Alternating order limits drift from CPU frequency and background load.
// Alternate within one process. Includes encoded-row decoding, distance
// computation, both directions of neighbour selection and a result checksum.
inline int BenchmarkMinimapMatches() {
    if (!SurfDistances::Enabled()) {
        std::cerr << "Grouped minimap kernel is unavailable or disabled\n";
        return 2;
    }
    cv::RNG random(518);
    for (int count : {1024, 8192, 32768}) {
        ImageFeatureData map;
        map.imgDescriptors.create(count, 128, CV_8U);
        random.fill(map.imgDescriptors, cv::RNG::UNIFORM, 0, 256);
        map.descriptorEncoding = {{count / 2, 0.0017f, -128}, {count, 0.0013f, -100}};
        for (int queries : {36, 53, 128}) {
            cv::Mat obs(queries, 128, CV_32F);
            random.fill(obs, cv::RNG::UNIFORM, -0.13f, 0.21f);
            ExactMatchScratch scratch[2];
            scratch[0].streamSmallQueries = scratch[1].streamSmallQueries = true;
            scratch[0].allowGrouped = false;
            std::vector<double> elapsed[2];
            std::vector<ULONG64> cycles[2];
            uint64_t checksum[2]{};
            for (int pass = 0; pass < 11; ++pass) {
                for (int order = 0; order < 2; ++order) {
                    const int mode = (order + pass) % 2;
                    auto& state = scratch[mode];
                    ULONG64 before, after;
                    if (!QueryThreadCycleTime(GetCurrentThread(), &before)) {
                        std::cerr << "Cannot read initial thread cycles\n"; return 3;
                    }
                    const auto start = std::chrono::steady_clock::now();
                    uint64_t hash = 0;
                    VisitExactNeighbors(map, obs, state, [&](int, int first, int second, const float* values) {
                        hash = hash * 1099511628211ULL + first * 131 + second + std::bit_cast<uint32_t>(values[first]);
                    });
                    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start).count();
                    if (!QueryThreadCycleTime(GetCurrentThread(), &after) || after < before) {
                        std::cerr << "Cannot read final thread cycles\n"; return 3;
                    }
                    checksum[mode] = hash;
                    if (pass >= 2) {
                        elapsed[mode].push_back(ms);
                        cycles[mode].push_back(after - before);
                    }
                }
                if (checksum[0] != checksum[1] || scratch[0].reverseDistances != scratch[1].reverseDistances ||
                    scratch[0].reverseRows != scratch[1].reverseRows) {
                    std::cerr << "Minimap benchmark results differ\n"; return 1;
                }
            }
            const auto median = [](auto& v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
            std::cout << "minimap rows=" << count << " queries=" << queries
                << " refMs=" << median(elapsed[0]) << " groupedMs=" << median(elapsed[1])
                << " refCycles=" << median(cycles[0]) << " groupedCycles=" << median(cycles[1])
                << " refDecoded=" << scratch[0].decoded.total() * sizeof(float)
                << " groupedDecoded=" << scratch[1].decoded.total() * sizeof(float) << '\n';
        }
    }
    return 0;
}

inline int BenchmarkEncodedCandidates() {
    cv::setNumThreads(4);
    for (int count : {1024, 8192, 32768}) {
        ImageFeatureData source;
        source.imgDescriptors.create(count,128,CV_8U);
        cv::RNG(417).fill(source.imgDescriptors,cv::RNG::UNIFORM,0,256);
        source.descriptorEncoding={{count,1.f/4096,-128}};
        for(int i=0;i<count;++i) source.imgKeypoints.emplace_back(float(i),float(i%73),1.f);
        std::vector<uint32_t> rows(count); std::iota(rows.begin(),rows.end(),0);
        const auto plain=UniqueFeatureSubset(source,rows), encoded=UniqueEncodedFeatureSubset(source,rows);
        for(int queries : {36,128,512}) {
            cv::Mat query=plain.imgDescriptors.rowRange(0,queries).clone();
            std::vector<std::vector<cv::DMatch>> a,b;
            std::vector<double> times[2];
            for(int repeat=0;repeat<14;++repeat) for(int order=0;order<2;++order) {
                const int mode=(repeat+order)%2;
                const auto start=std::chrono::steady_clock::now();
                if(mode) MatchDescriptorsExactly(encoded,query,a,b);
                else MatchDescriptorsExactly(plain.imgDescriptors,query,a,b);
                const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
                if(repeat>=2) times[mode].push_back(ms);
            }
            for(auto& values:times) std::sort(values.begin(),values.end());
            std::cout << "encoded-benchmark rows=" << count << " queries=" << queries
                << " floatMedianMs=" << times[0][times[0].size()/2]
                << " encodedMedianMs=" << times[1][times[1].size()/2]
                << " floatBytes=" << plain.imgDescriptors.total()*plain.imgDescriptors.elemSize()
                << " encodedBytes=" << encoded.imgDescriptors.total()*encoded.imgDescriptors.elemSize() << "\n";
        }
    }
    return 0;
}
