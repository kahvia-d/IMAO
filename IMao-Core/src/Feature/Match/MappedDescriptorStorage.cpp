#include "MappedDescriptorStorage.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <psapi.h>
#include <bcrypt.h>
#include <array>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>
#include <limits>
#include <new>
#include <set>

namespace MappedDescriptorStorage {
namespace {
std::atomic_uint64_t liveBytes{0}, liveMappings{0}, failures{0}, closeErrors{0}, readViews{0};
void CloseFailure() noexcept {
    closeErrors.fetch_add(1, std::memory_order_relaxed);
    OutputDebugStringA("IMao mapped descriptor cleanup failed; descriptor-storage closeErrors is incomplete\n");
}
struct Mapping {
    HANDLE file = INVALID_HANDLE_VALUE, section = nullptr;
    void* view = nullptr;
    size_t bytes = 0;
    bool counted = false;
    bool secondary = false;
    ~Mapping() {
        bool closed = true;
        if (view && !UnmapViewOfFile(view)) { CloseFailure(); closed = false; }
        if (section && !CloseHandle(section)) { CloseFailure(); closed = false; }
        if (file != INVALID_HANDLE_VALUE && !CloseHandle(file)) { CloseFailure(); closed = false; }
        if (counted && closed) {
            if (secondary) readViews.fetch_sub(1);
            else { liveBytes.fetch_sub(bytes); liveMappings.fetch_sub(1); }
        }
    }
};
class Allocator final : public cv::MatAllocator {
public:
    cv::UMatData* allocate(int dims, const int* sizes, int type, void* data, size_t* step,
        cv::AccessFlag flags, cv::UMatUsageFlags usage) const override {
        return cv::Mat::getDefaultAllocator()->allocate(dims, sizes, type, data, step, flags, usage);
    }
    bool allocate(cv::UMatData* data, cv::AccessFlag flags, cv::UMatUsageFlags usage) const override {
        return cv::Mat::getDefaultAllocator()->allocate(data, flags, usage);
    }
    void deallocate(cv::UMatData* data) const override {
        delete static_cast<Mapping*>(data->userdata);
        delete data;
    }
};
Allocator& StorageAllocator() {
    // Mat headers can survive other static owners at shutdown. Intentionally
    // keep the allocator object alive for the entire process, without a destructor.
    alignas(Allocator) static unsigned char storage[sizeof(Allocator)];
    static Allocator* allocator = new (storage) Allocator;
    return *allocator;
}
std::string WinError(const char* operation) { return std::string(operation) + " Win32=" + std::to_string(GetLastError()); }
bool Write(HANDLE file, const unsigned char* data, size_t bytes, std::string& error) {
    while (bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written != chunk) { error = WinError("descriptor write"); return false; }
        data += written; bytes -= written;
    }
    return true;
}
bool Open(std::unique_ptr<Mapping>& owner, std::string& error, const std::filesystem::path& directory) {
    std::filesystem::path root = directory;
    if (root.empty()) {
        wchar_t buffer[MAX_PATH + 1]{};
        const DWORD count = GetTempPathW(MAX_PATH + 1, buffer);
        if (!count || count > MAX_PATH) { error = WinError("descriptor temporary directory"); return false; }
        root = buffer;
    }
    std::array<unsigned char, 16> nonce{};
    const NTSTATUS randomStatus = BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (randomStatus != 0) { error = "descriptor temporary name RNG status=" + std::to_string(static_cast<long>(randomStatus)); return false; }
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring name = L"imd-";
    for (auto value : nonce) { name += hex[value >> 4]; name += hex[value & 15]; }
    name += L".tmp";
    const auto filename = root / name;
    if (filename.native().size() >= MAX_PATH) { error = "descriptor temporary path is too long"; return false; }
    owner = std::make_unique<Mapping>();
    // Atomic creation with DELETE_ON_CLOSE: even abrupt process exit cannot
    // leave a file created before a later ownership/open step.
    owner->file = CreateFileW(filename.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (owner->file == INVALID_HANDLE_VALUE) { error = WinError("descriptor file create"); return false; }
    return true;
}
bool WriteVerified(Mapping& mapping, const cv::Mat& source, std::string& error) {
    const size_t rowBytes = source.cols * source.elemSize();
    const size_t bytes = source.total() * source.elemSize();
    if (source.isContinuous()) {
        if (!Write(mapping.file, source.data, bytes, error)) return false;
    } else {
        for (int row = 0; row < source.rows; ++row)
            if (!Write(mapping.file, source.ptr(row), rowBytes, error)) return false;
    }
    if (!FlushFileBuffers(mapping.file)) { error = WinError("descriptor flush"); return false; }
    LARGE_INTEGER beginning{};
    beginning.QuadPart = static_cast<LONGLONG>(mapping.bytes);
    if (!SetFilePointerEx(mapping.file, beginning, nullptr, FILE_BEGIN)) { error = WinError("descriptor verify seek"); return false; }
    // Verify every byte before exposing a read-only view. No resource-file hash
    // or global row identity changes; noncontinuous inputs are packed row-wise.
    std::vector<unsigned char> check(std::min<size_t>(bytes, 1024 * 1024));
    size_t offset = 0;
    while (offset < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min(check.size(), bytes - offset));
        DWORD received = 0;
        if (!ReadFile(mapping.file, check.data(), chunk, &received, nullptr) || received != chunk) { error = WinError("descriptor verify read"); return false; }
        size_t compared = 0;
        while (compared < chunk) {
            const size_t at = offset + compared, row = at / rowBytes, column = at % rowBytes;
            const size_t count = std::min<size_t>(chunk - compared, rowBytes - column);
            if (std::memcmp(source.ptr(static_cast<int>(row)) + column, check.data() + compared, count)) {
                error = "descriptor temporary file verification mismatch"; return false;
            }
            compared += count;
        }
        offset += chunk;
    }
    mapping.bytes += bytes;
    return true;
}
bool Attach(std::unique_ptr<Mapping> owner, int rows, int cols, int type, cv::Mat& output, std::string& error) {
    owner->view = MapViewOfFile(owner->section, FILE_MAP_READ, 0, 0, 0);
    if (!owner->view) { error = WinError("descriptor read-only view"); return false; }
    cv::Mat mapped(rows, cols, type, owner->view);
    auto data = std::make_unique<cv::UMatData>(&StorageAllocator());
    data->data = data->origdata = static_cast<unsigned char*>(owner->view);
    data->size = owner->bytes;
    data->flags = cv::UMatData::USER_ALLOCATED;
    data->refcount = 1;
    owner->counted = true;
    if (owner->secondary) readViews.fetch_add(1);
    else { liveBytes.fetch_add(owner->bytes); liveMappings.fetch_add(1); }
    data->userdata = owner.release();
    mapped.u = data.release();
    mapped.allocator = &StorageAllocator();
    output = std::move(mapped);
    return true;
}
bool Publish(std::unique_ptr<Mapping> owner, int rows, int cols, int type, cv::Mat& output, std::string& error) {
    owner->section = CreateFileMappingW(owner->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!owner->section) { error = WinError("descriptor file mapping"); return false; }
    return Attach(std::move(owner), rows, cols, type, output, error);
}
}
struct Batch::State {
    std::filesystem::path directory;
    std::unique_ptr<Mapping> owner;
    int rows = 0, cols = 0, type = -1;
};
Batch::Batch(const std::filesystem::path& directory) : state_(std::make_unique<State>()) {
    state_->directory = directory;
}
Batch::~Batch() = default;

bool Batch::Append(const cv::Mat& source, std::string& error) {
    error.clear();
    try {
        if (!state_) error = "descriptor batch is closed";
        else if (source.empty() || source.dims != 2 || (source.type() != CV_8UC1 && source.type() != CV_32FC1))
            error = "descriptor mapping requires nonempty 2D uint8/float32 rows";
        else if (state_->rows && (state_->cols != source.cols || state_->type != source.type()))
            error = "incompatible descriptor shard";
        else if (source.rows > (std::numeric_limits<int>::max)() - state_->rows)
            error = "descriptor row count exceeds OpenCV limits";
        else if ((state_->owner || Open(state_->owner, error, state_->directory)) &&
                 WriteVerified(*state_->owner, source, error)) {
            state_->rows += source.rows;
            state_->cols = source.cols;
            state_->type = source.type();
            return true;
        }
    } catch (const std::exception& e) { error = std::string("descriptor append: ") + e.what(); }
    state_.reset();
    failures.fetch_add(1);
    return false;
}

bool Batch::Finish(cv::Mat& output, std::string& error) {
    error.clear();
    auto batch = std::move(state_);
    try {
        if (!batch || !batch->rows) error = "descriptor batch is empty or closed";
        else if (Publish(std::move(batch->owner), batch->rows, batch->cols, batch->type, output, error)) return true;
    } catch (const std::exception& e) { error = std::string("descriptor mapping: ") + e.what(); }
    failures.fetch_add(1);
    return false;
}

bool Create(const cv::Mat& source, cv::Mat& output, std::string& error, const std::filesystem::path& directory) {
    Batch batch(directory);
    return batch.Append(source, error) && batch.Finish(output, error);
}
bool IsMapped(const cv::Mat& image) noexcept { return image.u && image.u->currAllocator == &StorageAllocator(); }
bool OpenReadView(const cv::Mat& source, cv::Mat& output, std::string& error) {
    error.clear();
    if (!IsMapped(source) || source.isSubmatrix() || !source.isContinuous() || &source == &output) {
        error = "read view requires a separate full mapped descriptor matrix";
        return false;
    }
    const auto& original = *static_cast<const Mapping*>(source.u->userdata);
    if (source.data != original.view || source.total() * source.elemSize() != original.bytes) {
        error = "incomplete descriptor view";
        return false;
    }
    try {
        auto reader = std::make_unique<Mapping>();
        reader->secondary = true;
        reader->bytes = original.bytes;
        const auto process = GetCurrentProcess();
        if (!DuplicateHandle(process, original.section, process, &reader->section, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            error = WinError("descriptor section handle");
        } else if (Attach(std::move(reader), source.rows, source.cols, source.type(), output, error)) {
            return true;
        }
    } catch (const std::exception& e) { error = std::string("descriptor read view: ") + e.what(); }
    failures.fetch_add(1);
    return false;
}
bool ReopenIdleView(cv::Mat& image, std::string& error) {
    if (image.isSubmatrix()) { error = "idle remap requires a complete descriptor matrix"; return false; }
    cv::Mat* header = &image;
    return ReopenIdleViews({&header, 1}, error);
}

bool ReopenIdleViews(std::span<cv::Mat*> views, std::string& error) {
    error.clear();
    if (views.empty() || !views.front() || !IsMapped(*views.front())) {
        error = "idle remap requires mapped storage";
        return false;
    }
    auto* data = views.front()->u;
    if (CV_XADD(&data->refcount, 0) != static_cast<int>(views.size()) ||
        CV_XADD(&data->urefcount, 0) != 0) {
        error = "descriptor mapping has other readers";
        return false;
    }
    auto& owner = *static_cast<Mapping*>(data->userdata);
    std::vector<size_t> offsets;
    offsets.reserve(views.size());
    std::set<cv::Mat*> seen;
    for (auto* header : views) {
        if (!header || header->u != data || !seen.insert(header).second ||
            header->datastart != owner.view || header->dataend != header->datastart + owner.bytes ||
            header->datalimit != header->dataend || !header->isContinuous()) {
            error = "invalid descriptor view group";
            return false;
        }
        offsets.push_back(header->data - header->datastart);
    }
    // Map before dropping the old view. Failure leaves the original fully
    // usable, including the original UMatData and delete-on-close handles.
    auto* fresh = static_cast<unsigned char*>(MapViewOfFile(owner.section, FILE_MAP_READ, 0, 0, 0));
    if (!fresh) { error = WinError("descriptor idle view"); return false; }
    if (!UnmapViewOfFile(owner.view)) {
        error = WinError("descriptor idle unmap");
        if (!UnmapViewOfFile(fresh)) CloseFailure();
        return false;
    }
    owner.view = fresh;
    data->origdata = data->data = fresh;
    for (size_t i = 0; i < views.size(); ++i) {
        auto& image = *views[i];
        image.data = fresh + offsets[i];
        image.datastart = fresh;
        image.dataend = image.datalimit = fresh + owner.bytes;
    }
    return true;
}
bool ResidentBytes(const cv::Mat& image, size_t& bytes, std::string& error) {
    bytes = 0; error.clear();
    if (!IsMapped(image)) { error = "descriptor matrix is not mapped"; return false; }
    try {
        const auto* owner = static_cast<const Mapping*>(image.u->userdata);
        SYSTEM_INFO info{}; GetSystemInfo(&info);
        const size_t pages = (owner->bytes + info.dwPageSize - 1) / info.dwPageSize;
        std::vector<PSAPI_WORKING_SET_EX_INFORMATION> entries(std::min<size_t>(pages, 4096));
        for (size_t first = 0; first < pages; first += entries.size()) {
            const size_t count = std::min(entries.size(), pages - first);
            for (size_t i = 0; i < count; ++i) {
                entries[i] = {}; entries[i].VirtualAddress = static_cast<unsigned char*>(owner->view) + (first + i) * info.dwPageSize;
            }
            if (!QueryWorkingSetEx(GetCurrentProcess(), entries.data(), static_cast<DWORD>(count * sizeof(entries[0])))) {
                error = WinError("descriptor resident query"); return false;
            }
            for (size_t i = 0; i < count; ++i) if (entries[i].VirtualAttributes.Valid) bytes += info.dwPageSize;
        }
        return true;
    } catch (const std::exception& e) { error = std::string("descriptor resident query: ") + e.what(); return false; }
}
Statistics Read() noexcept {
    return {liveBytes.load(), liveMappings.load(), failures.load(), closeErrors.load(), readViews.load()};
}
}
