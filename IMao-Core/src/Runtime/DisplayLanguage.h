#pragma once
#include "ResourceSnapshotContext.h"
#include "StructuredLogger.h"
#include <bcrypt.h>
#include <array>
#include "UiLanguage.h"

// The UI passes its session language down to the host. Never use translated text
// as a route, resource or profile identifier, even when the text looks unique.
namespace DisplayLanguage {
inline nlohmann::json Load(const char* file) {
    try {
        const auto path=ResourceSnapshotContext::ExecutableDirectory()/"Languages"/"en-US"/file;
        if (std::filesystem::file_size(path)<=8*1024*1024) {
            std::ifstream stream(path,std::ios::binary);
            auto entries=nlohmann::json::parse(stream);
            if (entries.is_object()) return entries;
        }
    } catch (const std::exception&) {}
    StructuredLogger::Record("warning","language","english-pack-unavailable",file);
    return {};
}
inline std::string Lookup(const nlohmann::json& entries,const std::string& key) {
    const auto it=entries.find(key);
    return it!=entries.end() && it->is_string()?it->get<std::string>():std::string{};
}
inline std::string Term(const std::string& original) {
    if (!English()) return original;
    static const auto terms=Load("terms.json");
    auto result=Lookup(terms,original);
    return result.empty()?original:result;
}
inline std::string Guide(const std::string& raw) {
    if (!English() || raw.empty()) return {};
    // Keep in sync with GameText.Guide and the offline importer.
    constexpr auto whitespace=" \t\r\n\f\v";
    const auto first=raw.find_first_not_of(whitespace);
    if (first==std::string::npos) return {};
    const auto last=raw.find_last_not_of(whitespace);
    std::string source;
    for (auto i=first;i<=last;++i) {
        if (raw[i]=='\r') {
            source.push_back('\n');
            if (i<last && raw[i+1]=='\n') ++i;
        } else source.push_back(raw[i]);
    }
    std::array<UCHAR,32> hash{};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,
            reinterpret_cast<PUCHAR>(source.data()),ULONG(source.size()),hash.data(),ULONG(hash.size())))) {
        StructuredLogger::Record("warning","language","guide-digest-failed");
        return {};
    }
    constexpr char hex[]="0123456789ABCDEF";
    std::string key;
    for (auto c:hash) { key.push_back(hex[c>>4]); key.push_back(hex[c&15]); }
    static const auto guides=Load("guides.json");
    return Lookup(guides,key);
}
}
