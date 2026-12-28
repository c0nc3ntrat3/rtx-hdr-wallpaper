// RTX HDR for Wallpaper Engine v1.2.5 — WebView2 native host & JSON bridge.
#pragma once

#include "panel_internal.h"
#ifdef RTX_WEB_BRIDGE_TEST
#ifndef RTX_IPC_MAPPING_NAME
#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlBridgeTestV2"
#endif
#endif
#include "live_ipc.h"
#include "crash_log.h"

constexpr const char* kPanelVersion = "1.2.7";
constexpr UINT kResUiHtml = 101;
constexpr size_t kMaskRawBytes = kMaskFileBytes - kMaskHeaderBytes; // 294,912
extern HWND g_hwnd; // defined in host_shims.cpp
extern bool g_wpBgIsLivePreview; // clean backbuffer BMP loaded into g_wpBgBmp

// ---------------- Host hooks (implemented by host_webview.cpp / host_main.cpp) ----------------
// Under RTX_WEB_BRIDGE_TEST these are provided as headless stubs in host_shims.cpp.
void PostJsonToWeb(const std::string& json);
void HostSetWindowTheme(bool systemDark);
void HostApplyWindowMode(const std::string& mode);
void HostSetGhostAlpha(bool active, int alpha);
void HostSetSystemDark(bool dark);
void HostInitShims();
bool HostGetSystemDark();
int HostGetPreviewRev();
void HostBumpPreviewRev();
void HostWebviewSetTheme(bool dark);
void HostWebviewReveal();
bool HostWebviewIsRevealed();
void HostStartSplashFade();
std::wstring HostLogsDir();
void HostLog(const char* level, _In_z_ _Printf_format_string_ const char* fmt, ...);
HRESULT HostWebviewInit();
void HostWebviewResize();
void HostWebviewShutdown();

// ---------------- Shared live IPC (host_bridge.cpp / host_shims.cpp) ----------------
RtxHdrIpcCtrl* HostGetLiveIpc();
bool HostIsLiveProxyRunning();
void HostSetCompareBypass(bool active);
bool HostRequestBackbufferCapture(bool waitForFresh);
std::string HostPreviewSource();

// ---------------- JSON bridge (host_bridge.cpp) ----------------
std::string BuildStateJson(bool systemDark, int previewRev);
bool ApplyConfigPatchJson(const std::string& payloadJson, bool& outSaveToWallpaper,
                          std::string& outErr);
bool Base64DecodeMask(const std::string& b64, std::vector<uint8_t>& out);
std::string Base64Encode(const uint8_t* data, size_t len);
std::string HandleBridgeMessage(const std::string& rawJson, HWND hwnd);
