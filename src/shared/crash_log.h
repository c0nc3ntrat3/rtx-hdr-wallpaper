// RTX HDR for Wallpaper Engine v1.2.7 — shared structured logging & crash dump helper.
// Header-only, zero extra link dependencies (dbghelp.dll is loaded dynamically).
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

// Minimal MINIDUMP_EXCEPTION_INFORMATION layout so we do not require <dbghelp.h>
// or dbghelp.lib at link time.
#pragma pack(push, 4)
struct RtxMiniDumpExceptionInfo {
    DWORD ThreadId;
    PEXCEPTION_POINTERS ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)

using PFN_RtxMiniDumpWriteDump = BOOL(WINAPI*)(
    HANDLE hProcess,
    DWORD ProcessId,
    HANDLE hFile,
    int DumpType,
    RtxMiniDumpExceptionInfo* ExceptionParam,
    void* UserStreamParam,
    void* CallbackParam);

inline std::wstring RtxEnsureLogsDir(const std::wstring& dataDir) {
    CreateDirectoryW(dataDir.c_str(), nullptr);
    const std::wstring logs = dataDir + L"\\logs";
    CreateDirectoryW(logs.c_str(), nullptr);
    return logs;
}

inline void RtxRotateLogIfNeeded(const std::wstring& path, ULONGLONG maxBytes = 2ull * 1024ull * 1024ull) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return;
    const ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | (ULONGLONG)fad.nFileSizeLow;
    if (sz < maxBytes) return;
    const std::wstring backup = path + L".1";
    MoveFileExW(path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
}

inline void RtxAppendLogLine(const std::wstring& path, const char* level,
                             const char* component, const char* msg) {
    RtxRotateLogIfNeeded(path);
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char header[160];
    const int hlen = std::snprintf(
        header, sizeof(header),
        "[%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu] [%s] [%s] ",
        (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
        (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds,
        (unsigned long)GetCurrentProcessId(), (unsigned long)GetCurrentThreadId(),
        level ? level : "INFO",
        component ? component : "app");
    std::string line;
    if (hlen > 0) line.append(header, (size_t)hlen);
    if (msg) line.append(msg);
    line.append("\r\n");
    DWORD wrote = 0;
    WriteFile(h, line.data(), (DWORD)line.size(), &wrote, nullptr);
    CloseHandle(h);
}

inline void RtxLogF(const std::wstring& path, const char* level, const char* component,
                    _In_z_ _Printf_format_string_ const char* fmt, ...) {
    char buf[1536];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = '\0';
    RtxAppendLogLine(path, level, component, buf);
}

inline std::string RtxQueryWindowsBuildString() {
    struct RtlOsVerInfoW {
        ULONG dwOSVersionInfoSize;
        ULONG dwMajorVersion;
        ULONG dwMinorVersion;
        ULONG dwBuildNumber;
        ULONG dwPlatformId;
        WCHAR szCSDVersion[128];
    };
    using PFN_RtlGetVersion = LONG(WINAPI*)(RtlOsVerInfoW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto fn = (PFN_RtlGetVersion)GetProcAddress(ntdll, "RtlGetVersion");
        if (fn) {
            RtlOsVerInfoW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "Windows %lu.%lu (Build %lu)",
                              (unsigned long)vi.dwMajorVersion,
                              (unsigned long)vi.dwMinorVersion,
                              (unsigned long)vi.dwBuildNumber);
                return buf;
            }
        }
    }
    return "Windows (unknown build)";
}

inline const char* RtxExceptionCodeName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:         return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:    return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_BREAKPOINT:               return "EXCEPTION_BREAKPOINT";
    case EXCEPTION_DATATYPE_MISALIGNMENT:    return "EXCEPTION_DATATYPE_MISALIGNMENT";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:       return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INVALID_OPERATION:    return "EXCEPTION_FLT_INVALID_OPERATION";
    case EXCEPTION_ILLEGAL_INSTRUCTION:      return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:            return "EXCEPTION_IN_PAGE_ERROR";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:       return "EXCEPTION_INT_DIVIDE_BY_ZERO";
    case EXCEPTION_PRIV_INSTRUCTION:         return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_STACK_OVERFLOW:           return "EXCEPTION_STACK_OVERFLOW";
    case 0xE06D7363u:                        return "MSVC_CPP_EXCEPTION";
    default:                                 return "UNKNOWN_EXCEPTION";
    }
}

inline void RtxFormatModuleAddress(const void* addr, char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    if (!addr) {
        std::snprintf(out, outCap, "0x0");
        return;
    }
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) && mod) {
        wchar_t wpath[MAX_PATH] = {0};
        if (GetModuleFileNameW(mod, wpath, MAX_PATH) > 0) {
            const wchar_t* base = wcsrchr(wpath, L'\\');
            base = base ? (base + 1) : wpath;
            char name[128] = {0};
            WideCharToMultiByte(CP_UTF8, 0, base, -1, name, (int)sizeof(name), nullptr, nullptr);
            const uintptr_t rva = (uintptr_t)addr - (uintptr_t)mod;
            std::snprintf(out, outCap, "%s+0x%llX (0x%p)",
                          name[0] ? name : "module",
                          (unsigned long long)rva, addr);
            return;
        }
    }
    std::snprintf(out, outCap, "0x%p", addr);
}

inline void RtxPruneOldCrashFiles(const std::wstring& logsDir, size_t maxKeep = 10) {
    struct Entry {
        std::wstring path;
        ULONGLONG mtime;
    };
    std::vector<Entry> items;
    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileW((logsDir + L"\\crash-*.*").c_str(), &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULONGLONG t = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) |
                      (ULONGLONG)fd.ftLastWriteTime.dwLowDateTime;
        items.push_back({ logsDir + L"\\" + fd.cFileName, t });
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);

    // Each crash can produce both .log and .dmp; allow 2 files per crash entry.
    const size_t fileLimit = maxKeep * 2;
    if (items.size() <= fileLimit) return;
    std::sort(items.begin(), items.end(), [](const Entry& a, const Entry& b) {
        return a.mtime > b.mtime; // newest first
    });
    for (size_t i = fileLimit; i < items.size(); ++i) {
        DeleteFileW(items[i].path.c_str());
    }
}

inline std::wstring RtxWriteCrashReport(const std::wstring& dataDir,
                                        const char* component,
                                        const char* version,
                                        const char* reason,
                                        EXCEPTION_POINTERS* ep,
                                        bool writeMiniDump) {
    const std::wstring logsDir = RtxEnsureLogsDir(dataDir);
    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t compW[64] = {0};
    if (component && component[0]) {
        MultiByteToWideChar(CP_UTF8, 0, component, -1, compW, 64);
    } else {
        wcscpy_s(compW, L"app");
    }

    wchar_t suffix[128];
    std::swprintf(suffix, 128, L"\\crash-%s-%04u%02u%02u-%02u%02u%02u-pid%lu",
                  compW,
                  (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                  (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
                  (unsigned long)GetCurrentProcessId());
    const std::wstring stem = logsDir + suffix;
    const std::wstring logPath = stem + L".log";
    const std::wstring dmpPath = stem + L".dmp";

    std::string report;
    report.reserve(4096);
    char line[512];

    std::snprintf(line, sizeof(line),
                  "=== RTX HDR for Wallpaper Engine Crash Report ===\r\n"
                  "Timestamp : %04u-%02u-%02u %02u:%02u:%02u.%03u\r\n"
                  "Component : %s\r\n"
                  "Version   : %s\r\n"
                  "OS        : %s\r\n"
                  "PID / TID : %lu / %lu\r\n"
                  "Reason    : %s\r\n",
                  (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                  (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds,
                  component ? component : "app",
                  version ? version : "unknown",
                  RtxQueryWindowsBuildString().c_str(),
                  (unsigned long)GetCurrentProcessId(),
                  (unsigned long)GetCurrentThreadId(),
                  reason ? reason : "unhandled_exception");
    report += line;

    wchar_t exePath[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        char exeUtf8[MAX_PATH * 3] = {0};
        WideCharToMultiByte(CP_UTF8, 0, exePath, -1, exeUtf8, (int)sizeof(exeUtf8), nullptr, nullptr);
        report += "Process   : ";
        report += exeUtf8;
        report += "\r\n";
    }

    if (ep && ep->ExceptionRecord) {
        const EXCEPTION_RECORD* er = ep->ExceptionRecord;
        char modAddr[256];
        RtxFormatModuleAddress(er->ExceptionAddress, modAddr, sizeof(modAddr));
        std::snprintf(line, sizeof(line),
                      "Exception : 0x%08lX (%s)\r\n"
                      "FaultAddr : %s\r\n",
                      (unsigned long)er->ExceptionCode,
                      RtxExceptionCodeName(er->ExceptionCode),
                      modAddr);
        report += line;
        if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
            const char* op = (er->ExceptionInformation[0] == 0) ? "READ"
                           : (er->ExceptionInformation[0] == 1) ? "WRITE"
                           : (er->ExceptionInformation[0] == 8) ? "DEP_EXEC" : "OTHER";
            std::snprintf(line, sizeof(line), "AV Detail : %s @ 0x%llX\r\n",
                          op, (unsigned long long)er->ExceptionInformation[1]);
            report += line;
        }
#if defined(_M_X64) || defined(__x86_64__)
        if (ep->ContextRecord) {
            const CONTEXT* ctx = ep->ContextRecord;
            std::snprintf(line, sizeof(line),
                          "Registers : RIP=0x%016llX RSP=0x%016llX RBP=0x%016llX\r\n",
                          (unsigned long long)ctx->Rip,
                          (unsigned long long)ctx->Rsp,
                          (unsigned long long)ctx->Rbp);
            report += line;
        }
#endif
    }

    void* frames[32] = {};
    const USHORT captured = CaptureStackBackTrace(0, 32, frames, nullptr);
    report += "\r\nStack Backtrace:\r\n";
    for (USHORT i = 0; i < captured; ++i) {
        char modAddr[256];
        RtxFormatModuleAddress(frames[i], modAddr, sizeof(modAddr));
        std::snprintf(line, sizeof(line), "  #%02u  %s\r\n", (unsigned)i, modAddr);
        report += line;
    }

    bool dumpOk = false;
    if (writeMiniDump && ep) {
        HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        if (dbghelp) {
            auto fn = (PFN_RtxMiniDumpWriteDump)GetProcAddress(dbghelp, "MiniDumpWriteDump");
            if (fn) {
                HANDLE df = CreateFileW(dmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (df != INVALID_HANDLE_VALUE) {
                    RtxMiniDumpExceptionInfo mei{};
                    mei.ThreadId = GetCurrentThreadId();
                    mei.ExceptionPointers = ep;
                    mei.ClientPointers = FALSE;
                    // MiniDumpNormal (0) | MiniDumpWithIndirectlyReferencedMemory (0x40)
                    dumpOk = (fn(GetCurrentProcess(), GetCurrentProcessId(), df,
                                 0x00000040, &mei, nullptr, nullptr) != FALSE);
                    CloseHandle(df);
                    if (!dumpOk) DeleteFileW(dmpPath.c_str());
                }
            }
            FreeLibrary(dbghelp);
        }
    }
    report += dumpOk ? "\r\nMiniDump  : written (.dmp)\r\n" : "\r\nMiniDump  : not written\r\n";

    HANDLE lf = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lf != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(lf, report.data(), (DWORD)report.size(), &wrote, nullptr);
        CloseHandle(lf);
    }

    RtxPruneOldCrashFiles(logsDir, 10);
    return logPath;
}

namespace rtx_crash_detail {
struct CrashConfig {
    wchar_t dataDir[MAX_PATH];
    char component[32];
    char version[32];
    LPTOP_LEVEL_EXCEPTION_FILTER prevFilter;
    volatile LONG installed;
    volatile LONG handling;
};

inline CrashConfig& Config() {
    static CrashConfig cfg{};
    return cfg;
}

inline LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* ep) {
    CrashConfig& cfg = Config();
    if (InterlockedExchange(&cfg.handling, 1) == 0) {
        RtxWriteCrashReport(cfg.dataDir, cfg.component, cfg.version,
                            "unhandled_seh_exception", ep, true);
        InterlockedExchange(&cfg.handling, 0);
    }
    if (cfg.prevFilter) return cfg.prevFilter(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

inline void TerminateHandler() {
    CrashConfig& cfg = Config();
    if (InterlockedExchange(&cfg.handling, 1) == 0) {
        RtxWriteCrashReport(cfg.dataDir, cfg.component, cfg.version,
                            "std_terminate", nullptr, false);
        InterlockedExchange(&cfg.handling, 0);
    }
    std::abort();
}

inline void InvalidParamHandler(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
    CrashConfig& cfg = Config();
    if (InterlockedExchange(&cfg.handling, 1) == 0) {
        RtxWriteCrashReport(cfg.dataDir, cfg.component, cfg.version,
                            "crt_invalid_parameter", nullptr, false);
        InterlockedExchange(&cfg.handling, 0);
    }
}
} // namespace rtx_crash_detail

inline void RtxInstallCrashHandlers(const std::wstring& dataDir,
                                    const char* component,
                                    const char* version,
                                    bool installCrtHandlers) {
    rtx_crash_detail::CrashConfig& cfg = rtx_crash_detail::Config();
    if (InterlockedCompareExchange(&cfg.installed, 1, 0) != 0) return;
    wcsncpy_s(cfg.dataDir, dataDir.c_str(), _TRUNCATE);
    strncpy_s(cfg.component, component ? component : "app", _TRUNCATE);
    strncpy_s(cfg.version, version ? version : "unknown", _TRUNCATE);
    RtxEnsureLogsDir(dataDir);
    cfg.prevFilter = SetUnhandledExceptionFilter(rtx_crash_detail::UnhandledFilter);
    if (installCrtHandlers) {
        std::set_terminate(rtx_crash_detail::TerminateHandler);
        _set_invalid_parameter_handler(rtx_crash_detail::InvalidParamHandler);
    }
}
