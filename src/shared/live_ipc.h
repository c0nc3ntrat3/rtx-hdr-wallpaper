// RTX HDR for Wallpaper Engine v1.2.5 — shared live IPC between proxy and panel.
// Fixed-layout POD mapping used for zero-latency original-image compare bypass
// and for requesting clean shadow-backbuffer preview frames from the proxy.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>

// Tests can override this before including the header so they never touch the
// real system-wide named mapping used by the running proxy/panel.
#ifndef RTX_IPC_MAPPING_NAME
#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlV2"
#endif

static constexpr uint32_t kRtxHdrIpcMagic = 0x52545849u; // "RTXI"
static constexpr uint32_t kRtxHdrIpcVersion = 2u;

// 32/64-bit identical layout: only fixed-width POD fields, no pointers.
struct RtxHdrIpcCtrl {
    uint32_t magic;             // kRtxHdrIpcMagic
    uint32_t version;           // kRtxHdrIpcVersion
    volatile LONG proxyPid;     // pid of the live dxgi.dll proxy host (WE)
    volatile LONG compareActive;// 0/1: hold-to-compare original SDR bypass
    volatile LONG compareOwnerPid; // pid of the panel that enabled compare
    volatile LONG captureReqSeq;// panel increments to request a fresh backbuffer frame
    volatile LONG captureAckSeq;// proxy sets to the completed reqSeq
    volatile LONG captureW;     // width of the captured BMP
    volatile LONG captureH;     // height of the captured BMP
    char captureMonitorKey[32]; // target monitor key ("Monitor0"), empty = any/primary
    char captureWpId[64];       // proxy writes the wallpaper id of the captured frame
    volatile LONG configSeq;    // panel increments after atomic config write for 1-frame live reload
};

static_assert(sizeof(RtxHdrIpcCtrl) == 136, "RtxHdrIpcCtrl must be exactly 136 bytes");
static_assert(offsetof(RtxHdrIpcCtrl, magic) == 0, "magic offset");
static_assert(offsetof(RtxHdrIpcCtrl, version) == 4, "version offset");
static_assert(offsetof(RtxHdrIpcCtrl, proxyPid) == 8, "proxyPid offset");
static_assert(offsetof(RtxHdrIpcCtrl, compareActive) == 12, "compareActive offset");
static_assert(offsetof(RtxHdrIpcCtrl, compareOwnerPid) == 16, "compareOwnerPid offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureReqSeq) == 20, "captureReqSeq offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureAckSeq) == 24, "captureAckSeq offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureW) == 28, "captureW offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureH) == 32, "captureH offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureMonitorKey) == 36, "captureMonitorKey offset");
static_assert(offsetof(RtxHdrIpcCtrl, captureWpId) == 68, "captureWpId offset");
static_assert(offsetof(RtxHdrIpcCtrl, configSeq) == 132, "configSeq offset");

// RAII owner of the named file mapping + mapped view.
class LiveIpcHandle {
public:
    LiveIpcHandle() = default;
    LiveIpcHandle(HANDLE h, RtxHdrIpcCtrl* ptr, bool created)
        : h_(h), ptr_(ptr), created_(created) {}
    ~LiveIpcHandle() { Close(); }

    LiveIpcHandle(const LiveIpcHandle&) = delete;
    LiveIpcHandle& operator=(const LiveIpcHandle&) = delete;

    LiveIpcHandle(LiveIpcHandle&& other) noexcept
        : h_(other.h_), ptr_(other.ptr_), created_(other.created_) {
        other.h_ = nullptr;
        other.ptr_ = nullptr;
        other.created_ = false;
    }
    LiveIpcHandle& operator=(LiveIpcHandle&& other) noexcept {
        if (this != &other) {
            Close();
            h_ = other.h_;
            ptr_ = other.ptr_;
            created_ = other.created_;
            other.h_ = nullptr;
            other.ptr_ = nullptr;
            other.created_ = false;
        }
        return *this;
    }

    bool valid() const { return ptr_ != nullptr; }
    RtxHdrIpcCtrl* get() const { return ptr_; }
    HANDLE handle() const { return h_; }
    bool created() const { return created_; }
    void Close() {
        if (ptr_) { UnmapViewOfFile(ptr_); ptr_ = nullptr; }
        if (h_) { CloseHandle(h_); h_ = nullptr; }
        created_ = false;
    }

private:
    HANDLE h_ = nullptr;
    RtxHdrIpcCtrl* ptr_ = nullptr;
    bool created_ = false;
};

inline LiveIpcHandle OpenOrCreateLiveIpc() {
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                  0, sizeof(RtxHdrIpcCtrl), RTX_IPC_MAPPING_NAME);
    if (!h) return LiveIpcHandle();
    const bool created = (GetLastError() == ERROR_SUCCESS);
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RtxHdrIpcCtrl));
    if (!view) {
        CloseHandle(h);
        return LiveIpcHandle();
    }
    RtxHdrIpcCtrl* ipc = static_cast<RtxHdrIpcCtrl*>(view);
    if (created) {
        std::memset(view, 0, sizeof(RtxHdrIpcCtrl));
        ipc->version = kRtxHdrIpcVersion;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&ipc->magic), (LONG)kRtxHdrIpcMagic);
    } else {
        for (int spin = 0; spin < 20 && ipc->magic == 0; ++spin) Sleep(1);
        if (ipc->magic != kRtxHdrIpcMagic || ipc->version != kRtxHdrIpcVersion) {
            UnmapViewOfFile(view);
            CloseHandle(h);
            return LiveIpcHandle();
        }
    }
    return LiveIpcHandle(h, ipc, created);
}

// Returns true only if the process is still alive (WAIT_TIMEOUT on a
// SYNCHRONIZE handle). Used to auto-clear a stale compare bypass.
inline bool IsLiveProcessAlive(LONG pid) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return false;
    const DWORD wr = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wr == WAIT_TIMEOUT;
}

inline std::string SanitizePreviewMonitorKey(const std::string& key) {
    std::string out;
    out.reserve(key.size());
    for (unsigned char c : key) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back((char)c);
        }
    }
    if (out.size() > 24) out.resize(24);
    return out;
}

inline std::wstring LivePreviewBmpPath(const std::wstring& dataDir, const std::string& monitorKey) {
    const std::string safe = SanitizePreviewMonitorKey(monitorKey);
    if (safe.empty()) return dataDir + L"\\live-preview.bmp";
    std::wstring suffix;
    suffix.reserve(safe.size());
    for (char c : safe) suffix.push_back((wchar_t)(unsigned char)c);
    return dataDir + L"\\live-preview-" + suffix + L".bmp";
}
