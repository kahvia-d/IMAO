// Public guide data. No cookies, account credentials, redirection, or arbitrary file paths.
// The shared cache uses MarkerDetailService's exact keys, age limits and response envelope.
#pragma once
#include "Canvas.h"
#include "../../Coordinate/CoordinateStruct.h"
#include "../../Runtime/ResourceSnapshotContext.h"
#include "../../Runtime/StructuredLogger.h"
#include "../../Runtime/DisplayLanguage.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <array>
#include <charconv>
#include <chrono>
#include <functional>
#include <map>
#include <stop_token>

namespace guide {
using DisplayLanguage::Choose;
using Json = nlohmann::json;
struct Detail {
    std::wstring name, description, metadata, status;
    std::wstring translatedName, translatedText;
    std::vector<std::string> pictures;
    std::string source, link;
    void OfficialName(const std::string& value) {
        name=Wide(value);
        if (DisplayLanguage::English()) translatedName=Wide(DisplayLanguage::Term(value));
    }
    void OfficialText(const std::string& value) {
        description=Wide(value);
        translatedText=Wide(DisplayLanguage::Guide(value));
    }
};
inline void Note(const char* event) { StructuredLogger::Record("warning","guide",event); }
inline std::string Text(const Json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    return it->is_number_integer() ? it->dump() : "";
}
inline bool Digits(const std::string& id) {
    return !id.empty() && id.size()<=32 && id.find_first_not_of("0123456789")==std::string::npos;
}
inline void Need(bool ok) { if (!ok) throw std::runtime_error("guide data unavailable"); }
inline std::string HashName(const std::string& url) {
    std::array<UCHAR,32> hash{};
    Need(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(url.data())),ULONG(url.size()),hash.data(),ULONG(hash.size()))));
    std::string text;
    constexpr char hex[]="0123456789ABCDEF";
    for (auto c : hash) { text.push_back(hex[c>>4]); text.push_back(hex[c&15]); }
    return text+".image";
}
inline std::string Encode(const std::string& s) {
    constexpr char hex[]="0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c=='-' || c=='_' || c=='.' || c=='~') out.push_back(char(c));
        else { out.push_back('%'); out.push_back(hex[c>>4]); out.push_back(hex[c&15]); }
    }
    return out;
}
struct Address { std::string host, path; bool preview=false; };
inline std::optional<Address> Https(const std::string& value, bool image) {
    if (value.size()>8192 || !value.starts_with("https://") ||
        value.find_first_of("\\\"<>")!=std::string::npos ||
        std::any_of(value.begin(), value.end(), [](unsigned char c){return c<=32 || c==127;})) return {};
    const auto pos = value.find_first_of("/?#",8);
    auto host = value.substr(8,pos-8);
    if (host.ends_with(":443")) host.resize(host.size()-4);
    if (host.empty() || host.size()>253 || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=std::string::npos ||
        host.find('.')==std::string::npos || host.front()=='.' || host.back()=='.' || host.find("..")!=std::string::npos) return {};
    std::transform(host.begin(),host.end(),host.begin(),[](char c){return char(std::tolower(c));});
    if (host.ends_with(".local") || host.ends_with(".localhost") || !std::isalpha(host.back()) ||
        (image && host!="kurobbs.com" && !host.ends_with(".kurobbs.com"))) return {};
    auto path = pos==std::string::npos ? "/" : value.substr(pos);
    if (!path.starts_with('/')) path.insert(0,"/");
    if (auto fragment = path.find('#'); fragment!=std::string::npos) path.resize(fragment);
    return Address{host,path};
}
inline std::string PreviewUrl(const std::string& value) {
    const auto address=Https(value,true);
    if (!address || address->host!="prod-alicdn-community.kurobbs.com" ||
        value.find_first_of("?#")!=std::string::npos) return {};
    auto path=address->path;
    std::transform(path.begin(),path.end(),path.begin(),[](unsigned char c) { return char(std::tolower(c)); });
    if (!path.ends_with(".jpg") && !path.ends_with(".jpeg") && !path.ends_with(".png")) return {};
    auto preview=value+"?x-oss-process=image/resize,w_640/quality,q_80/format,webp";
    return Https(preview,true)?preview:std::string{};
}
inline Json ReadJson(const fs::path& file, uintmax_t maximum) {
    if (!fs::exists(file)) return nullptr;
    Need(fs::file_size(file)<=maximum);
    std::ifstream stream(file,std::ios::binary);
    return Json::parse(stream);
}
inline void WriteFileAtomic(const fs::path& file, const std::string& bytes) {
    fs::create_directories(file.parent_path());
    const auto tmp=fs::path(file.wstring()+L"."+std::to_wstring(GetCurrentProcessId())+L"."+
        std::to_wstring(GetCurrentThreadId())+L".tmp");
    try {
        std::ofstream output(tmp,std::ios::binary|std::ios::trunc);
        output.write(bytes.data(),bytes.size());
        output.close();
        Need(output.good() && MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING));
    } catch (...) { std::error_code ec; fs::remove(tmp,ec); throw; }
}
inline int64_t UtcSeconds(SYSTEMTIME time) {
    FILETIME stamp{};
    if (!SystemTimeToFileTime(&time,&stamp)) return 0;
    return ((int64_t(stamp.dwHighDateTime)<<32)+stamp.dwLowDateTime)/10000000;
}
inline int64_t CacheAge(const std::string& saved) {
    SYSTEMTIME t{}, now{};
    if (sscanf_s(saved.c_str(),"%hu-%hu-%huT%hu:%hu:%hu",&t.wYear,&t.wMonth,&t.wDay,
        &t.wHour,&t.wMinute,&t.wSecond)!=6 || !(saved.ends_with("Z") || saved.ends_with("+00:00"))) return INT64_MAX;
    GetSystemTime(&now);
    return UtcSeconds(now)-UtcSeconds(t);
}
inline std::string NowUtc() {
    SYSTEMTIME t{}; GetSystemTime(&t);
    char text[32]{};
    sprintf_s(text,"%04u-%02u-%02uT%02u:%02u:%02uZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    return text;
}
inline bool Signature(const std::string& data) {
    return data.size()>=12 && (data.starts_with("\x89PNG\r\n\x1a\n") || data.starts_with("\xff\xd8\xff") ||
        data.starts_with("GIF") || (data.starts_with("RIFF") && data.substr(8,4)=="WEBP"));
}

// One immutable lookup per snapshot and thread. Lists and details run on
// separate threads and use the same floor names, with no guide or network I/O.
inline std::wstring FloorName(const fs::path& root,const std::string& level,bool compact=false) {
    if (level.empty() || level=="0") return {};
    struct Floor { std::wstring full,layer; };
    thread_local fs::path loaded;
    thread_local std::map<std::string,Floor> floors;
    if (root!=loaded) {
        loaded=root;
        floors.clear();
        try {
            const auto packs=root.parent_path()/"FeaturesDatas"/"KuroTilePacks";
            if (fs::exists(packs)) for (const auto& f:fs::recursive_directory_iterator(packs)) {
                if (f.path().filename()!="floor-index.json") continue;
                auto index=ReadJson(f.path(),8*1024*1024);
                if (index.contains("floors")) for (const auto& item:index.at("floors"))
                    floors[Text(item,"floorId")]={Wide(DisplayLanguage::Term(Text(item,"floorName"))),
                        Wide(DisplayLanguage::Term(Text(item,"layerName")))};
            }
        } catch (...) { Note("floor-label-failed"); }
    }
    const auto it=floors.find(level);
    if (it==floors.end()) return {};
    const auto& [full,layer]=it->second;
    if (compact && !layer.empty() && full.starts_with(layer)) {
        const auto i=full.find_first_not_of(L" ·-—",layer.size());
        if (i!=std::wstring::npos) return full.substr(i);
    }
    return full;
}

class Content {
    static constexpr size_t detailLimit=2*1024*1024, imageLimit=12*1024*1024;
    // Foreground, next-page and current-target jobs share one bounded set of
    // locks. A foreground request waiting for the same URL reuses its result.
    static auto Acquire(const fs::path& file,std::stop_token token) {
        static std::array<std::timed_mutex,32> gates;
        std::unique_lock lock(gates[fs::hash_value(file)%gates.size()],std::defer_lock);
        while (!token.stop_requested() && !lock.try_lock_for(std::chrono::milliseconds(50))) {}
        Need(lock.owns_lock());
        return lock;
    }
    fs::path root, cache;
    struct Handle {
        HINTERNET h;
        ~Handle(){ if (h) WinHttpCloseHandle(h); }
    };
    // Each transfer is bounded and cancellable between reads, on the content thread only.
    static std::string Fetch(const Address& url, std::stop_token stop, const std::string& id={}, int state=0) {
        const bool image=id.empty();
        const auto until=GetTickCount64()+(url.preview?5000:20000);
        Handle session{WinHttpOpen(L"IMao",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr,nullptr,0)};
        Need(session.h && WinHttpSetTimeouts(session.h,2500,3000,3000,4000));
        Handle server{WinHttpConnect(session.h,Wide(url.host).c_str(),INTERNET_DEFAULT_HTTPS_PORT,0)};
        Need(server.h!=nullptr);
        Handle req{WinHttpOpenRequest(server.h,image ? L"GET" : L"POST",Wide(url.path).c_str(),nullptr,nullptr,nullptr,
            WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE)};
        DWORD disable=WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION;
        Need(req.h && WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)));
        const auto headers=image ? std::wstring{} : L"source: h5\r\nwiki_type: 10\r\nstate_id: "+std::to_wstring(state)+
            L"\r\nContent-Type: application/x-www-form-urlencoded\r\n";
        auto body=image?std::string{}:"id="+id;
        Need(!stop.stop_requested() && WinHttpSendRequest(req.h,headers.c_str(),DWORD(headers.size()),
            body.empty()?nullptr:body.data(),DWORD(body.size()),DWORD(body.size()),0) && WinHttpReceiveResponse(req.h,nullptr));
        DWORD code=0,size=sizeof(code);
        Need(WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&size,nullptr)
             && code>=200 && code<300);
        if (image) {
            wchar_t mime[256]{}; size=sizeof(mime);
            Need(WinHttpQueryHeaders(req.h,WINHTTP_QUERY_CONTENT_TYPE,nullptr,mime,&size,nullptr));
            const auto type=std::wstring(mime).substr(0,std::wstring(mime).find(L';'));
            Need(type==L"image/webp" || (!url.preview && (type==L"image/png" || type==L"image/jpeg" || type==L"image/gif")));
        }
        std::string data;
        std::array<char,32768> buffer{};
        for (;;) {
            DWORD n=0;
            Need(!stop.stop_requested() && GetTickCount64()<until && WinHttpReadData(req.h,buffer.data(),DWORD(buffer.size()),&n));
            if (n==0) break;
            Need(data.size()+n<=((image && !url.preview)?imageLimit:detailLimit));
            data.append(buffer.data(),n);
        }
        Need(!image || Signature(data));
        return data;
    }
    decltype(&Fetch) download;
    std::wstring Metadata(const Json& p) {
        const auto level=Text(p,"level");
        std::wstring label;
        if (!level.empty() && level!="0") {
            label=FloorName(root,level);
            if (label.empty()) {
                auto number=level.substr(0,level.find('/'));
                int floor=0;
                auto result=std::from_chars(number.data(),number.data()+number.size(),floor);
                if (result.ec==std::errc{} && result.ptr==number.data()+number.size() && floor>=-20 && floor<=20 && floor)
                    label=Choose(L"第 ",L"Floor ")+std::to_wstring(std::abs(floor))+Choose(L" 层",L"");
            }
        }
        auto layer=(!level.empty() && level!="0") || !Text(p,"floorId").empty();
        return (layer? Choose(L"分层区域 · ",L"Layered map · ")+(label.empty()?std::wstring{}:label+L" · "):std::wstring{})+
            Choose(L"攻略来源：库街区",L"Source: KuroBBS");
    }

    // Discard unrelated point objects during parsing. The full state DOM can be many
    // times larger than its file, and the core already owns the matching catalog.
    void Local(const Json& p, Detail& out) {
        // Only the runtime groups carry catalog names. Legacy embedded scenes
        // may ship the raw state without a corresponding external runtime file.
        auto file=root/"states"/("state-"+Text(p,"stateId")+".json");
        for (const auto& scene : Scene::definitions) {
            if (scene.kuroStateId!=p.at("stateId").get<int>()) continue;
            const auto runtime=root/"runtime"/(std::string("itemsData_")+scene.name+".json");
            if (fs::is_regular_file(runtime)) file=runtime;
            break;
        }
        if (!fs::exists(file)) { Note("local-guide-catalog-missing"); return; }
        const auto id=Text(p,"pointId");
        bool selected=false;
        std::ifstream input(file,std::ios::binary);
        using Event=Json::parse_event_t;
        Json::parser_callback_t pick=[&](int depth,Event event,Json& node) {
            if (event!=Event::object_end) return true;
            if (depth==3) {
                if (Text(node,"id")==id) {
                    selected=true;
                    out.OfficialText(Text(node,"description"));
                }
                return false;
            }
            if (depth==1 && selected) {
                if (auto name=Text(node,"name"); !name.empty()) out.OfficialName(name);
                selected=false;
            }
            return depth!=1;
        };
        const auto ignored=Json::parse(input,pick);
    }
    static bool Parse(const Json& response, const Json& p, Detail& out) {
        if (!response.contains("data")) return false;
        const auto& data=response.at("data");
        if (Text(data,"id")!=Text(p,"pointId") || Text(data,"stateId")!=Text(p,"stateId")) return false;
        if (!data.contains("content") || !data.at("content").is_object()) return false;
        const auto& content=data.at("content");
        if (auto name=Text(data,"name"); !name.empty()) out.OfficialName(name);
        out.OfficialText(Text(content,"description"));
        out.pictures.clear();
        out.link.clear();
        if (content.contains("picturesUrl") && content.at("picturesUrl").is_array())
            for (const auto& url:content.at("picturesUrl")) {
                if (!url.is_string()) continue;
                const auto s=url.get<std::string>();
                if (Https(s,true) && std::find(out.pictures.begin(),out.pictures.end(),s)==out.pictures.end())
                    out.pictures.push_back(s);
                if (out.pictures.size()>=40) break;
            }
        if (content.contains("linkVisible") && (content.at("linkVisible")==true || content.at("linkVisible")==1)
                && content.contains("link")) {
            const auto link=Text(content.at("link"),"href");
            if (Https(link,false)) out.link=link;
        }
        return true;
    }
    static void Trim(const fs::path& folder) {
        std::vector<std::pair<fs::file_time_type,fs::path>> items;
        for (const auto& f : fs::directory_iterator(folder)) {
            if (f.path().extension()==".image" && f.is_regular_file())
                items.emplace_back(f.last_write_time(),f.path());
        }
        std::sort(items.rbegin(),items.rend());
        uintmax_t size=0;
        for (const auto& [time,path] : items) {
            size+=fs::file_size(path);
            if (size>256u*1024*1024) fs::remove(path);
        }
    }
public:
    Content(fs::path map, fs::path directory, decltype(&Fetch) transport=Fetch)
        :root(std::move(map)),cache(std::move(directory)),download(transport) {}
    Detail Resolve(const Json& p, bool refresh, std::stop_token token,
                   const std::function<void(const Detail&)>& initial, bool prefetch=false) {
        Detail out;
        out.metadata=Metadata(p);
        if (Text(p,"stopKind")=="free") {
            out.name=Wide(Text(p,"localName"));
            out.description=Text(p,"freeCategory")=="collectible" ? Choose(L"本地收集物自由点：完成后长期保留，可取消完成。",L"This custom collectible stays completed until you undo it.")
                : Choose(L"本地非收集物自由点：完成记录每日凌晨 04:00 刷新。",L"This custom point resets every day at 04:00.");
            out.status=Choose(L"本地自由点",L"Custom point");
            out.metadata=out.status;
            return out;
        }
        const auto id=Text(p,"pointId"), state=Text(p,"stateId");
        Need(Digits(id) && Digits(state) && p.at("stateId").get<int>()>0);
        auto type=Text(p,"nameId");
        if (type=="sx_qq") type="sx·qq";
        if (type=="sx_lgn") type="sx·lgn";
        out.name=Wide(type);
        out.source="https://www.kurobbs.com/mc/map/?state="+state+"&country="+Encode(Text(p,"countryId"))+
            "&typeId="+Encode(type)+"&pointId="+id;
        const auto file=cache/"details"/(state+"-"+id+".json");
        // A cancelled offline lookup is still allowed to return local text.
        std::unique_lock<std::timed_mutex> guard;
        if (!token.stop_requested()) guard=Acquire(file,token);
        bool cached=false;
        try {
            auto entry=ReadJson(file,detailLimit+1024);
            auto age=CacheAge(Text(entry,"savedAt"));
            cached=age>=-300 && age!=INT64_MAX && entry.contains("response") && Parse(entry.at("response"),p,out);
            if (!refresh && cached && age<86400) { out.status=Choose(L"已加载缓存攻略",L"Cached guide"); return out; }
        } catch (...) { Note("cache-detail-invalid"); }
        if (!cached && !prefetch) {
            try { Local(p,out); } catch (...) { Note("local-guide-unavailable"); }
        }
        out.status=refresh ? Choose(L"正在刷新攻略…",L"Refreshing guide…") : Choose(L"本地说明已就绪，正在加载图文攻略…",L"Loading online guide…");
        initial(out);
        if (token.stop_requested()) return out;
        try {
            const auto bytes=download({"api.kurobbs.com","/map/core/position/getDetailOnline"},token,id,p.at("stateId").get<int>());
            auto response=Json::parse(bytes);
            Need(Parse(response,p,out));
            out.status=Choose(L"攻略来源：库街区",L"Source: KuroBBS");
            if (!token.stop_requested()) try {
                WriteFileAtomic(file,Json{{"savedAt",NowUtc()},{"response",std::move(response)}}.dump());
            } catch (...) { out.status=Choose(L"攻略已加载，缓存暂不可写",L"Guide loaded. Could not cache."); Note("guide-cache-write-failed"); }
        } catch (...) {
            if (!token.stop_requested()) Note("online-detail-unavailable");
            out.status=cached?Choose(L"暂时无法更新，正在显示缓存攻略",L"Offline. Showing cached guide."):Choose(L"暂时无法加载在线攻略，正在显示本地说明",L"Offline. Showing local notes.");
        }
        return out;
    }
    struct Picture { fs::path file; bool preview=false; };
    static bool Cached(const fs::path& file) {
        return fs::is_regular_file(file) && fs::file_size(file)>0 && fs::file_size(file)<=imageLimit &&
            fs::file_time_type::clock::now()-fs::last_write_time(file)<std::chrono::days(30);
    }
    fs::path Image(const std::string& url, std::stop_token token, bool preview=false) {
        auto address=Https(url,true);
        Need(address.has_value());
        address->preview=preview;
        const auto file=cache/"images"/HashName(url);
        auto guard=Acquire(file,token);
        if (Cached(file)) return file;
        const auto bytes=download(*address,token,{},0);
        Need(!token.stop_requested() && Signature(bytes) && bytes.size()<=imageLimit);
        if (preview) Need(bytes.size()<=detailLimit && bytes.starts_with("RIFF") && bytes.substr(8,4)=="WEBP");
        WriteFileAtomic(file,bytes);
        try { Trim(file.parent_path()); } catch (...) { Note("image-cache-prune-failed"); }
        return file;
    }
    void Prefetch(const std::string& url,std::stop_token token) {
        const auto preview=PreviewUrl(url);
        if (!preview.empty() && !Cached(cache/"images"/HashName(url))) Image(preview,token,true);
    }
    Picture Preview(const std::string& url,std::stop_token token) {
        const auto preview=PreviewUrl(url);
        if (!preview.empty() && !Cached(cache/"images"/HashName(url))) {
            try { return {Image(preview,token,true),true}; }
            catch (...) { if (token.stop_requested()) throw; Note("thumbnail-unavailable"); }
        }
        return {Image(url,token)};
    }
};
} // namespace guide
