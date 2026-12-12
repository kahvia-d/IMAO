#pragma once
#include <bcrypt.h>

// Exercise the production loader, both localization workers and their shared
// repository. Touch every descriptor and index reference, then repeat with a
// fresh read-only view to catch lifetime, ordering and encoding regressions.
namespace ResourceSessionTests {
struct Digest {
    BCRYPT_ALG_HANDLE provider = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    ~Digest() {
        if (hash) BCryptDestroyHash(hash);
        if (provider) BCryptCloseAlgorithmProvider(provider, 0);
    }
    void Start() {
        if (BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) ||
            BCryptCreateHash(provider, &hash, nullptr, 0, nullptr, 0, 0))
            throw std::runtime_error("Session digest initialization failed");
    }
    void Add(const void* data, size_t bytes) {
        auto* p = static_cast<const unsigned char*>(data);
        while (bytes) {
            auto n = static_cast<ULONG>((std::min)(bytes, size_t{1} << 28));
            if (BCryptHashData(hash, const_cast<unsigned char*>(p), n, 0))
                throw std::runtime_error("Session digest update failed");
            bytes -= n;
            p += n;
        }
    }
    template<class T> void Add(const T& v) { Add(&v, sizeof(v)); }
    std::string Finish() {
        std::array<uint8_t, 32> bytes{};
        if (BCryptFinishHash(hash, bytes.data(), static_cast<ULONG>(bytes.size()), 0))
            throw std::runtime_error("Session digest finalization failed");
        return FeatureBinaryCodec::Sha256Hex(bytes);
    }
};

inline std::string Fingerprint(const RuntimeFeatureResources& r) {
    Digest digest;
    digest.Start();
    const auto& d = r.map.imgDescriptors;
    if (!d.isContinuous() || d.empty() || r.map.imgKeypoints.size() != static_cast<size_t>(d.rows))
        throw std::runtime_error("Invalid runtime matrix");
    digest.Add(d.rows); digest.Add(d.cols); digest.Add(d.type());
    digest.Add(d.data, d.total() * d.elemSize());
    for (const auto& encoding : r.map.descriptorEncoding) {
        digest.Add(encoding.endRow); digest.Add(encoding.scale); digest.Add(encoding.offset);
    }
    for (const auto& pt : r.map.imgKeypoints) {
        digest.Add(pt.pt.x); digest.Add(pt.pt.y); digest.Add(pt.size); digest.Add(pt.angle);
        digest.Add(pt.response); digest.Add(pt.octave); digest.Add(pt.class_id);
    }
    std::vector<uint32_t> rows;
    const auto& index = r.visualIndex;
    for (size_t i = 0; i < index.tiles.size(); ++i) {
        rows.clear();
        r.VisitTileRows(i, [&](auto row) { rows.push_back(row); });
        digest.Add(index.tiles[i].sceneId); digest.Add(rows.size());
        digest.Add(rows.data(), rows.size() * sizeof(uint32_t));
    }
    for (size_t i = 0; i < r.PostingCount(); ++i) {
        const auto p = r.Posting(i);
        digest.Add(p.tileIndex); digest.Add(p.weight);
    }
    return digest.Finish();
}

inline int Run(const std::filesystem::path& source, bool snapshot) {
    auto& repo = RuntimeFeatureRepository::Instance();
    const auto retire = [] {
        MapViewportLocalizer::Shutdown();
        GlobalVisualLocalizer::Shutdown();
    };
    try {
        std::string error, expected;
        if (snapshot) {
            nlohmann::json data;
            if (!ResourceSnapshotValidation::ReadAndValidate(source, data, error)) throw std::runtime_error(error);
            ResourceSnapshotContext::Initialize(std::move(data));
        }
        const auto start = std::chrono::steady_clock::now();
        repo.BeginPreload(snapshot ? ResourceSnapshotContext::BaselineRoot() : source / "Assets");
        for (int pass = 0; pass < 2; ++pass) {
            auto resources = repo.AwaitReady(error);
            if (!resources) throw std::runtime_error(error);
            PROCESS_MEMORY_COUNTERS_EX memory{};
            if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
                throw std::runtime_error("Cannot measure session memory");
            const auto ready = std::chrono::steady_clock::now();
            nlohmann::json result{{"pass",pass}, {"readyMs",std::chrono::duration<double,std::milli>(ready-start).count()},
                {"peakCommit",memory.PeakPagefileUsage}, {"peakWs",memory.PeakWorkingSetSize},
                {"private",memory.PrivateUsage}, {"rows",resources->map.imgDescriptors.rows},
                {"tiles",resources->visualIndex.tiles.size()}};
            const bool mapped = MappedDescriptorStorage::IsMapped(resources->map.imgDescriptors);
            result["mapped"] = mapped;
            if (!GlobalVisualLocalizer::Initialize(resources,error) || !MapViewportLocalizer::Initialize(resources,error))
                throw std::runtime_error(error);
            auto fingerprint = Fingerprint(*resources);
            if (pass && expected != fingerprint) throw std::runtime_error("Session contents changed");
            result["fingerprint"] = expected = fingerprint;
            auto* address = resources->map.imgDescriptors.data;
            repo.ReleaseSessionPages();
            if (resources->map.imgDescriptors.data != address) throw std::runtime_error("Live mapping was replaced");
            retire();
            resources.reset();
            repo.ReleaseSessionPages();
            if (!repo.IsReady()) throw std::runtime_error("Stopping made resources unavailable");
            resources = repo.AwaitReady(error);
            if (mapped) {
                if (resources->map.imgDescriptors.data == address) throw std::runtime_error("Idle mapping was not replaced");
                size_t bytes = 0;
                if (!MappedDescriptorStorage::ResidentBytes(resources->map.imgDescriptors, bytes, error))
                    throw std::runtime_error(error);
                result["idleResident"] = bytes;
            }
            std::cout << result.dump() << std::endl;
        }
        repo.Shutdown();
        if (MappedDescriptorStorage::Read().mappings || MappedDescriptorStorage::Read().closeErrors)
            throw std::runtime_error("Descriptor lifetime did not end cleanly");
        return 0;
    } catch (const std::exception& e) {
        retire(); repo.Shutdown();
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
} // namespace ResourceSessionTests
