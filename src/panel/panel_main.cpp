// RTX HDR panel — window animation, panel layout/input dispatch, WndProc and executable entry.
#include "panel_internal.h"

int g_postSubTab = 0;
int g_inspSubTab = 0;
int g_curveDragPoint = -1;
int g_activeTab = 0;
std::wstring g_toastText;
DWORD g_toastExpire = 0;
UINT g_dpi = 96;
bool g_animActive = false;
float g_animStartW = 500.0f;
float g_animTargetW = 500.0f;
float g_animCurW = 500.0f;
DWORD g_animStartTick = 0;
int g_animAnchorCenterX = 0;
int g_animTop = 0;
RECT g_animWork = {};
HICON g_appIcon = nullptr;
Layout g_L;
LayoutV2 g_R;
ControlId g_hover = CTL_NONE;
ControlId g_drag = CTL_NONE;
bool g_trackingMouse = false;
DWORD g_lastDragSave = 0;
float g_monShift = 0.0f;
RectL g_monPills[8];
int g_monPillCount = 0;
RectL g_monCopyRect = {};

// AdjustWindowRectEx is not DPI aware. A per-monitor-v2 window moved to a monitor
// with a different scale factor (WM_DPICHANGED) would otherwise size its client
// area with the wrong non-client metrics, clipping the layout by the caption-height
// difference. Resolve the DPI-aware API (Windows 10 1607+) dynamically.
typedef BOOL(WINAPI* PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
static BOOL AdjustWindowRectForDpi(LPRECT prc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
    static PFN_AdjustWindowRectExForDpi fn = nullptr;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll"))
            fn = (PFN_AdjustWindowRectExForDpi)GetProcAddress(u32, "AdjustWindowRectExForDpi");
    }
    if (fn && dpi >= 96) return fn(prc, style, menu, exStyle, dpi);
    return AdjustWindowRectEx(prc, style, menu, exStyle);
}

static void ApplyWindowLogicalWidth(HWND hwnd, float logicalW, int anchorCenterX, int topY, const RECT& work) {
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    RECT wr = { 0, 0, SI(logicalW), SI((float)LogicalH()) };
    AdjustWindowRectForDpi(&wr, style, FALSE, 0, g_dpi);
    int newW = wr.right - wr.left;
    int newH = wr.bottom - wr.top;
    int nx = anchorCenterX - newW / 2;
    int ny = topY;
    if (work.right > work.left && work.bottom > work.top) {
        if (nx + newW > work.right) nx = work.right - newW;
        if (nx < work.left) nx = work.left;
        if (ny + newH > work.bottom) ny = work.bottom - newH;
        if (ny < work.top) ny = work.top;
    }
    SetWindowPos(hwnd, nullptr, nx, ny, newW, newH, SWP_NOZORDER | SWP_NOACTIVATE);
}

void StopResizeAnimation(HWND hwnd) {
    if (g_animActive) {
        g_animActive = false;
        if (hwnd && IsWindow(hwnd)) KillTimer(hwnd, kTimerResizeAnim);
    }
}

void StepResizeAnimation(HWND hwnd) {
    if (!g_animActive || !hwnd || !IsWindow(hwnd)) return;
    DWORD elapsed = GetTickCount() - g_animStartTick;
    float t = (elapsed >= kResizeAnimMs) ? 1.0f : ((float)elapsed / (float)kResizeAnimMs);
    float inv = 1.0f - t;
    float ease = 1.0f - inv * inv * inv; // Ease-Out Cubic
    g_animCurW = g_animStartW + (g_animTargetW - g_animStartW) * ease;
    if (t >= 1.0f) {
        g_animCurW = g_animTargetW;
        g_animActive = false;
        KillTimer(hwnd, kTimerResizeAnim);
    }
    ApplyWindowLogicalWidth(hwnd, g_animCurW, g_animAnchorCenterX, g_animTop, g_animWork);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
}

void ResizePanelForTab(HWND hwnd, bool animate) {
    if (!hwnd || !IsWindow(hwnd)) return;
    RECT curWr{};
    GetWindowRect(hwnd, &curWr);
    RECT curCr{};
    GetClientRect(hwnd, &curCr);
    int curCenterX = (curWr.left + curWr.right) / 2;
    int curTop = curWr.top;

    RECT work = { 0, 0, 0, 0 };
    HMONITOR hm = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hm && GetMonitorInfoW(hm, &mi)) work = mi.rcWork;

    const float targetW = (g_activeTab == 2) ? (float)LOGICAL_W_WIDE : (float)LOGICAL_W;
    const float curW = g_animActive ? g_animCurW : U(curCr.right - curCr.left);

    if (!animate || std::fabs(curW - targetW) < 2.0f) {
        StopResizeAnimation(hwnd);
        g_animCurW = targetW;
        ApplyWindowLogicalWidth(hwnd, targetW, curCenterX, curTop, work);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    g_animActive = true;
    g_animStartW = curW;
    g_animTargetW = targetW;
    g_animCurW = curW;
    g_animStartTick = GetTickCount();
    g_animAnchorCenterX = curCenterX;
    g_animTop = curTop;
    g_animWork = work;
    SetTimer(hwnd, kTimerResizeAnim, 15, nullptr);
    StepResizeAnimation(hwnd);
}

void ShowToast(HWND hwnd, const std::wstring& msg) {
    g_toastText = msg;
    g_toastExpire = GetTickCount() + 3500;
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void PickLutFile(HWND hwnd) {
    wchar_t buf[MAX_PATH] = {0};
    if (!g_cfg.lutPath.empty()) {
        std::wstring cur = Utf8ToWide(g_cfg.lutPath);
        wcsncpy_s(buf, cur.c_str(), MAX_PATH - 1);
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"3D LUT 文件 (*.cube)\0*.cube\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"选择 3D LUT (.cube) 调色文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        g_cfg.lutPath = WideToUtf8(buf);
        g_cfg.postEnabled = true;
        SaveCurrentSettings();
        ShowToast(hwnd, L"✓ 已加载 3D LUT 并应用");
    }
}

static void RunRepair(HWND hwnd) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    size_t sl = dir.find_last_of(L'\\');
    if (sl != std::wstring::npos) dir = dir.substr(0, sl);
    std::wstring script = dir + L"\\repair.ps1";
    if (!FileExistsW(script)) {
        ShowToast(hwnd, L"未找到 repair.ps1，请使用安装包修复");
        return;
    }
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\"";
    sei.lpVerb = L"runas";
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOW;
    if (!ShellExecuteExW(&sei)) {
        ShowToast(hwnd, L"已取消管理员权限修复");
        return;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 60000);
        CloseHandle(sei.hProcess);
    }
    RefreshWallpaperAndInstall(false);
    ShowToast(hwnd, g_installOk ? L"✓ 修复完成，组件正常" : L"修复已执行，请检查 WE 路径");
}


// ---------------- UI Layout & Hit Testing ----------------
static bool IsV2Control(ControlId c) {
    return (int)c >= (int)CTL_REG_BASE_SDR && (int)c <= (int)CTL_BTN_WAND_FULLSCREEN;
}

static float SliderInputX(ControlId c, float lx) {
    return IsV2Control(c) ? lx : (lx - kTabShift);
}

// Dynamic header/tab/footer rects adapting cleanly to narrow (500px) and wide (860px) modes.
RectL DynTabBarRect() {
    float w = (float)CurrentLogicalW() - 40.0f;
    return RectL{ 20.0f, 72.0f, w, 34.0f };
}
RectL DynTabItemRect(int i) {
    RectL bar = DynTabBarRect();
    float innerW = bar.w - 6.0f;
    float itemW = (innerW - 4.0f) / 3.0f;
    return RectL{ bar.x + 3.0f + (float)i * (itemW + 2.0f), bar.y + 3.0f, itemW, 28.0f };
}
RectL DynFooterRepairRect() { return RectL{ 20.0f, 698.0f, 86.0f, 34.0f }; }
RectL DynFooterSaveRect()   { return RectL{ (float)CurrentLogicalW() - 194.0f, 698.0f, 102.0f, 34.0f }; }
RectL DynFooterCloseRect()  { return RectL{ (float)CurrentLogicalW() - 84.0f, 698.0f, 64.0f, 34.0f }; }

void ComputeMonitorStrip() {
    g_monPillCount = 0;
    g_monCopyRect = RectL{ 0, 0, 0, 0 };
    g_monShift = 0.0f;
    if (!g_multiMon || g_monitors.empty()) return;
    g_monShift = kMonShift;
    const float winW = (float)CurrentLogicalW();
    const float left = 20.0f, right = winW - 20.0f, y = 72.0f, hgt = 34.0f, gap = 6.0f;
    const int n = (std::min)((int)g_monitors.size(), 8);
    const float copyW = 100.0f;
    const float copyX = right - copyW;
    g_monCopyRect = RectL{ copyX, y, copyW, hgt };
    const float pillsW = (copyX - gap) - left;
    float pillW = (pillsW - gap * (float)(n - 1)) / (float)n;
    if (pillW < 8.0f) pillW = 8.0f;
    for (int i = 0; i < n; ++i) g_monPills[i] = RectL{ left + (float)i * (pillW + gap), y, pillW, hgt };
    g_monPillCount = n;
}

ControlId HitTest(float lx, float ly) {
    ComputeMonitorStrip();
    for (int i = 0; i < g_monPillCount; i++) {
        if (g_monPills[i].Contains(lx, ly)) return (ControlId)(CTL_MONITOR_0 + i);
    }
    if (g_monPillCount > 0 && g_monCopyRect.Contains(lx, ly)) return CTL_MON_COPY;
    ly -= g_monShift; // everything below is drawn inside the monitor-strip translation

    if (DynTabItemRect(0).Contains(lx, ly)) return CTL_TAB_HDR;
    if (DynTabItemRect(1).Contains(lx, ly)) return CTL_TAB_POST;
    if (DynTabItemRect(2).Contains(lx, ly)) return CTL_TAB_REGION;

    const float ox = lx - ((float)CurrentLogicalW() - 480.0f) * 0.5f;
    if (g_activeTab == 0) {
        if (g_L.toggleHdr.Contains(ox, ly)) return CTL_TOGGLE_HDR;
        if (g_L.preset0.Contains(ox, ly)) return CTL_PRESET_0;
        if (g_L.preset1.Contains(ox, ly)) return CTL_PRESET_1;
        if (g_L.preset2.Contains(ox, ly)) return CTL_PRESET_2;
        if (g_L.sliderContrast.Contains(ox, ly)) return CTL_SLIDER_CONTRAST;
        if (g_L.sliderSat.Contains(ox, ly)) return CTL_SLIDER_SAT;
        if (g_L.autoMg.Contains(ox, ly)) return CTL_AUTO_MG;
        if (!g_cfg.middleGrayAuto && g_L.sliderMg.Contains(ox, ly)) return CTL_SLIDER_MG;
        if (g_L.autoPeak.Contains(ox, ly)) return CTL_AUTO_PEAK;
        if (!g_cfg.peakAuto && g_L.sliderPeak.Contains(ox, ly)) return CTL_SLIDER_PEAK;
        if (g_L.btnRefreshWp.Contains(ox, ly)) return CTL_BTN_REFRESH_WP;
        if (!g_wpId.empty() && g_L.toggleWpHdr.Contains(ox, ly)) return CTL_TOGGLE_WP_HDR;
        if (!g_wpId.empty() && g_L.btnSaveProf.Contains(ox, ly)) return CTL_BTN_SAVE_PROFILE;
        if (g_wpHasProfile && g_L.btnClearProf.Contains(ox, ly)) return CTL_BTN_CLEAR_PROFILE;
    } else if (g_activeTab == 1) {
        if (g_L.btnResetPost.Contains(ox, ly)) return CTL_BTN_RESET_POST;
        if (g_L.togglePost.Contains(ox, ly)) return CTL_TOGGLE_POST;
        if (g_L.postSubBasic.Contains(ox, ly)) return CTL_POST_SUB_BASIC;
        if (g_L.postSubPro.Contains(ox, ly)) return CTL_POST_SUB_PRO;
        if (g_postSubTab == 0) {
            if (g_L.sliderRolloff.Contains(ox, ly)) return CTL_SLIDER_ROLLOFF;
            if (g_L.sliderShadow.Contains(ox, ly)) return CTL_SLIDER_SHADOW;
            if (g_L.toggleSkin.Contains(ox, ly)) return CTL_TOGGLE_SKIN;
            if (g_L.sliderVibrance.Contains(ox, ly)) return CTL_SLIDER_VIBRANCE;
            if (g_L.btnPickLut.Contains(ox, ly)) return CTL_BTN_PICK_LUT;
            if (!g_cfg.lutPath.empty() && g_L.btnClearLut.Contains(ox, ly)) return CTL_BTN_CLEAR_LUT;
            if (!g_cfg.lutPath.empty() && g_L.sliderLutStr.Contains(ox, ly)) return CTL_SLIDER_LUT_STR;
        } else {
            if (g_L.curveToggle.Contains(ox, ly)) return CTL_CURVE_TOGGLE;
            for (int i = 0; i < 4; i++) {
                if (g_L.curveChip[i].Contains(ox, ly)) return (ControlId)(CTL_CURVE_PRESET_0 + i);
            }
            if (g_L.curveGraph.Contains(ox, ly)) return CTL_CURVE_GRAPH;
            if (g_L.sliderWbTemp.Contains(ox, ly)) return CTL_SLIDER_WB_TEMP;
            if (g_L.sliderWbTint.Contains(ox, ly)) return CTL_SLIDER_WB_TINT;
            if (g_L.sliderBloomStrength.Contains(ox, ly)) return CTL_SLIDER_BLOOM_STRENGTH;
            if (g_L.sliderBloomThreshold.Contains(ox, ly)) return CTL_SLIDER_BLOOM_THRESHOLD;
            if (g_L.sliderBloomRadius.Contains(ox, ly)) return CTL_SLIDER_BLOOM_RADIUS;
        }
    } else {
        if (g_cfg.regions.empty()) return CTL_NONE;
        // Left: Tool Bar (9 tools)
        for (int i = 0; i < 9; i++) {
            if (g_R.ToolBtn(i).Contains(lx, ly)) return (ControlId)(CTL_TOOL_0 + i);
        }
        // Left: Canvas & Action Bar
        if (g_R.regionCanvas.Contains(lx, ly)) return CTL_CANVAS;
        if (g_R.btnScreenDraw.Contains(lx, ly)) return CTL_BTN_SCREEN_DRAW;
        if (g_R.btnGrabDesktop.Contains(lx, ly)) return CTL_BTN_GRAB_DESKTOP;
        if (g_R.chipShowBg.Contains(lx, ly)) return CTL_CHIP_SHOW_BG;
        if (g_R.chipBorder.Contains(lx, ly)) return CTL_REG_BORDER;
        if (g_R.btnResetRegion.Contains(lx, ly)) return CTL_BTN_RESET_REGION;

        // Left: Layers & Scene Templates
        const int n = (std::min)(RegionCount(), (int)g_cfg.regions.size());
        if (n < kMaxRegions && g_R.btnAddLayer.Contains(lx, ly)) return CTL_BTN_ADD_LAYER;
        if (n < kMaxRegions && g_R.btnDupLayer.Contains(lx, ly)) return CTL_BTN_DUP_LAYER;
        if (n > 1 && g_R.btnDelLayer.Contains(lx, ly)) return CTL_BTN_DEL_LAYER;
        if (g_activeRegion < n - 1 && g_R.btnLayerUp.Contains(lx, ly)) return CTL_BTN_LAYER_UP;
        if (g_activeRegion > 0 && g_R.btnLayerDown.Contains(lx, ly)) return CTL_BTN_LAYER_DOWN;
        for (int i = 0; i < n; i++) {
            if (n > 1 && g_R.LayerDelBtn(i).Contains(lx, ly)) return (ControlId)(CTL_LAYER_DEL_0 + i);
            if (g_R.LayerRow(i).Contains(lx, ly)) return (ControlId)(CTL_LAYER_0 + i);
        }
        for (int i = 0; i < 4; i++) {
            if (g_R.tpl[i].Contains(lx, ly)) return (ControlId)(CTL_TPL_SPLIT + i);
        }

        // Right: Master & Default Background
        if (g_R.toggleRegion.Contains(lx, ly)) return CTL_TOGGLE_REGION;
        if (g_R.baseSdr.Contains(lx, ly)) return CTL_REG_BASE_SDR;
        if (g_R.baseHdr.Contains(lx, ly)) return CTL_REG_BASE_HDR;

        // Right: Context Inspector (Wand vs Brush vs Layer)
        if (IsWandTool()) {
            if (!g_canvasMaskUndo.empty() && g_R.btnWandUndo.Contains(lx, ly)) return CTL_BTN_WAND_UNDO;
            if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
            if (g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
            if (g_R.wandTargetHdr.Contains(lx, ly)) return CTL_WAND_TARGET_HDR;
            if (g_R.wandTargetSdr.Contains(lx, ly)) return CTL_WAND_TARGET_SDR;
            if (g_R.wandScopeContig.Contains(lx, ly)) return CTL_WAND_CONTIGUOUS;
            if (g_R.wandScopeGlobal.Contains(lx, ly)) return CTL_WAND_GLOBAL;
            if (g_R.sliderWandTol.Contains(lx, ly)) return CTL_SLIDER_WAND_TOL;
            if (g_R.sliderWandFeather.Contains(lx, ly)) return CTL_SLIDER_WAND_FEATHER;
            if (g_R.btnWandFullscreen.Contains(lx, ly)) return CTL_BTN_WAND_FULLSCREEN;
        } else if (IsBrushTool()) {
            // Strictly contextual: each brush tool only exposes its own controls.
            if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
            if (g_regionTool != TOOL_BRUSH_ERASE) {
                if (g_R.btnClearChannel.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_CHANNEL;
                if (g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
                if (g_R.sliderBrushSize.Contains(lx, ly)) return CTL_SLIDER_BRUSH_SIZE;
                if (g_R.sliderBrushFeather.Contains(lx, ly)) return CTL_SLIDER_BRUSH_FEATHER;
                if (g_R.btnBrushFullscreen.Contains(lx, ly)) return CTL_BTN_FULLSCREEN_BRUSH;
                if (g_regionTool == TOOL_BRUSH_HDR) {
                    if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_STRENGTH;
                    if (g_R.sliderBrushLuma.Contains(lx, ly)) return CTL_SLIDER_BRUSH_LUMA;
                } else if (g_regionTool == TOOL_BRUSH_SDR) {
                    if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_EXCLUDE;
                }
            } else {
                if (g_R.sliderBrushSize.Contains(lx, ly)) return CTL_SLIDER_BRUSH_SIZE;
                if (g_R.sliderBrushFeather.Contains(lx, ly)) return CTL_SLIDER_BRUSH_FEATHER;
                if (g_R.btnBrushFullscreen.Contains(lx, ly)) return CTL_BTN_FULLSCREEN_BRUSH;
            }
        } else {
            ClampActiveRegion();
            const HdrRegion& a = g_cfg.regions[g_activeRegion];
            if (g_R.inspSubBasic.Contains(lx, ly)) return CTL_INSP_SUB_BASIC;
            if (g_R.inspSubColor.Contains(lx, ly)) return CTL_INSP_SUB_COLOR;
            if (g_inspSubTab == 1) {
                if (g_R.sliderLcTemp.Contains(lx, ly)) return CTL_SLIDER_REG_TEMP;
                if (g_R.sliderLcContrast.Contains(lx, ly)) return CTL_SLIDER_REG_CONTRAST;
                if (g_R.sliderLcSaturation.Contains(lx, ly)) return CTL_SLIDER_REG_SATURATION;
                if (g_R.btnResetLc.Contains(lx, ly)) return CTL_BTN_RESET_REG_COLOR;
                if (DynFooterRepairRect().Contains(lx, ly)) return CTL_BTN_REPAIR;
                if (DynFooterSaveRect().Contains(lx, ly)) return CTL_BTN_SAVE;
                if (DynFooterCloseRect().Contains(lx, ly)) return CTL_BTN_CLOSE;
                return CTL_NONE;
            }
            for (int i = 0; i < 3; i++) {
                if (g_R.modeOpt[i].Contains(lx, ly)) return (ControlId)(CTL_MODE_0 + i);
            }
            if (g_R.sliderStrength.Contains(lx, ly)) return CTL_SLIDER_STRENGTH;
            if (g_R.sliderFeather.Contains(lx, ly)) return CTL_SLIDER_FEATHER;

            if (a.shape == 0) {
                if (g_R.sliderRadius.Contains(lx, ly)) return CTL_SLIDER_RADIUS;
                if (g_R.sliderAngle.Contains(lx, ly)) return CTL_SLIDER_ANGLE;
            } else if (a.shape == 1) {
                if (g_R.sliderEllipseAngle.Contains(lx, ly)) return CTL_SLIDER_ANGLE;
            } else if (a.shape == 2) {
                for (int i = 0; i < 4; i++) {
                    if (g_R.gradDir[i].Contains(lx, ly)) return (ControlId)(CTL_GRAD_UP + i);
                }
                if (g_R.gradInvert.Contains(lx, ly)) return CTL_GRAD_INVERT;
            } else if (a.shape == 3) {
                for (int i = 0; i < 3; i++) {
                    if (g_R.polyQuick[i].Contains(lx, ly)) return (ControlId)(CTL_POLY_TRI + i);
                }
                if (g_R.btnPolyPick.Contains(lx, ly)) return CTL_BTN_POLY_PICK;
            }

            if (g_R.sliderLuma.Contains(lx, ly)) return CTL_SLIDER_LUMA;
            if (g_R.btnEyedropper.Contains(lx, ly)) return CTL_BTN_EYEDROPPER;
            if (g_R.hueToggleHit.Contains(lx, ly)) return CTL_TOGGLE_HUE;
            if (g_R.rainbowBar.Contains(lx, ly)) return CTL_SLIDER_HUE_CENTER;
            if (g_R.sliderHueRange.Contains(lx, ly)) return CTL_SLIDER_HUE_RANGE;
        }
    }

    if (DynFooterRepairRect().Contains(lx, ly)) return CTL_BTN_REPAIR;
    if (DynFooterSaveRect().Contains(lx, ly)) return CTL_BTN_SAVE;
    if (DynFooterCloseRect().Contains(lx, ly)) return CTL_BTN_CLOSE;
    return CTL_NONE;
}

// `lx` must be in the coordinate space of the slider's own Layout rect
// (callers use SliderInputX() for that).
void UpdateSliderFromX(ControlId ctl, float lx, bool liveSave) {
    auto frac = [&](const RectL& r) {
        float pad = 8.0f;
        float t = (lx - (r.x + pad)) / (r.w - pad * 2.0f);
        return (std::max)(0.0f, (std::min)(1.0f, t));
    };
    if (ctl == CTL_SLIDER_CONTRAST) {
        int v = (int)std::round(frac(g_L.sliderContrast) * 200.0f);
        g_cfg.contrast = v / 200.0;
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_SAT) {
        int v = (int)std::round(frac(g_L.sliderSat) * 200.0f);
        g_cfg.saturation = v / 200.0;
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_MG) {
        g_cfg.middleGrayNits = ClampI((int)std::round(10.0f + frac(g_L.sliderMg) * 90.0f), 10, 100);
    } else if (ctl == CTL_SLIDER_PEAK) {
        int raw = (int)std::round(400.0f + frac(g_L.sliderPeak) * 1600.0f);
        raw = ((raw + 5) / 10) * 10;
        g_cfg.peakNits = ClampI(raw, 400, 2000);
    } else if (ctl == CTL_SLIDER_ROLLOFF) {
        g_cfg.highlightRolloff = ClampI((int)std::round(frac(g_L.sliderRolloff) * 100.0f), 0, 100);
        if (g_cfg.highlightRolloff > 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_SHADOW) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderShadow) * 100.0f), -50, 50);
        if (std::abs(v) <= 2) v = 0;
        g_cfg.shadowLift = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_VIBRANCE) {
        int v = ClampI((int)std::round(-100.0f + frac(g_L.sliderVibrance) * 200.0f), -100, 100);
        if (std::abs(v) <= 3) v = 0;
        g_cfg.vibrance = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_LUT_STR) {
        g_cfg.lutStrength = ClampI((int)std::round(frac(g_L.sliderLutStr) * 100.0f), 0, 100);
    } else if (ctl == CTL_SLIDER_WB_TEMP) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.whiteBalanceTemp = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_WB_TINT) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTint) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.whiteBalanceTint = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_BLOOM_STRENGTH) {
        g_cfg.bloomStrength = ClampI((int)std::round(frac(g_L.sliderBloomStrength) * 100.0f), 0, 100);
        if (g_cfg.bloomStrength > 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_BLOOM_THRESHOLD) {
        g_cfg.bloomThreshold = ClampI((int)std::round(100.0f + frac(g_L.sliderBloomThreshold) * 200.0f), 100, 300);
    } else if (ctl == CTL_SLIDER_BLOOM_RADIUS) {
        g_cfg.bloomRadius = ClampI((int)std::round(10.0f + frac(g_L.sliderBloomRadius) * 90.0f), 10, 100);
    } else if (ctl == CTL_SLIDER_STRENGTH) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        int mx = (int)MaxRegionStrength(a.mode);
        a.strength = (double)ClampI((int)std::round(frac(g_R.sliderStrength) * (float)mx), 0, mx);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_FEATHER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].feather = (double)ClampI((int)std::round(frac(g_R.sliderFeather) * 20.0f), 0, 20);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_RADIUS) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].radius = (double)ClampI((int)std::round(frac(g_R.sliderRadius) * 100.0f), 0, 100);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_ANGLE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        const RectL& sr = (a.shape == 1) ? g_R.sliderEllipseAngle : g_R.sliderAngle;
        int ang = ClampI((int)std::round(-180.0f + frac(sr) * 360.0f), -180, 180);
        if (std::abs(ang) <= 3) ang = 0; // Gentle snap to 0°
        a.angle = (double)ang;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_LUMA) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].lumaMin = (double)ClampI((int)std::round(frac(g_R.sliderLuma) * 95.0f), 0, 95);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_HUE_CENTER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].hueCenter = (double)ClampI((int)std::round(frac(g_R.rainbowBar) * 360.0f), 0, 360);
        g_cfg.regions[g_activeRegion].hueEnabled = true; // dragging rainbow bar auto-enables hue lock
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_HUE_RANGE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].hueRange = (double)ClampI((int)std::round(5.0f + frac(g_R.sliderHueRange) * 85.0f), 5, 90);
        g_cfg.regions[g_activeRegion].hueEnabled = true;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_BRUSH_SIZE) {
        g_brushRadius = ClampI((int)std::round(4.0f + frac(g_R.sliderBrushSize) * 116.0f), 4, 120);
    } else if (ctl == CTL_SLIDER_BRUSH_FEATHER) {
        g_brushFeather = ClampI((int)std::round(frac(g_R.sliderBrushFeather) * 100.0f), 0, 100);
    } else if (ctl == CTL_SLIDER_BRUSH_STRENGTH) {
        g_cfg.regionBrushStrength = ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 150.0f), 0, 150);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_BRUSH_LUMA) {
        g_cfg.regionBrushLumaMin = ClampI((int)std::round(frac(g_R.sliderBrushLuma) * 95.0f), 0, 95);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_WAND_TOL) {
        g_wandTolerance = ClampI((int)std::round(5.0f + frac(g_R.sliderWandTol) * 55.0f), 5, 60);
    } else if (ctl == CTL_SLIDER_WAND_FEATHER) {
        g_wandFeather = ClampI((int)std::round(frac(g_R.sliderWandFeather) * 4.0f), 0, 4);
    } else if (ctl == CTL_SLIDER_BRUSH_EXCLUDE) {
        g_cfg.regionBrushExcludeStrength = ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 100.0f), 0, 100);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_TEMP) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].temp = v;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_CONTRAST) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcContrast) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].contrast = v;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_SATURATION) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcSaturation) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].saturation = v;
        g_cfg.regionEnabled = true;
    }

    DWORD now = GetTickCount();
    if (liveSave && (now - g_lastDragSave > 200)) {
        g_lastDragSave = now;
        SaveCurrentSettings();
    }
}

// 5-point curve editor hit testing / dragging (coordinates are in the Tab 1
// layout space, i.e. already shifted by kTabShift and the monitor strip).
int CurvePointHitTest(float ox, float cy) {
    const RectL& r = g_L.curveGraph;
    for (int i = 0; i < 5; ++i) {
        const float px = r.x + r.w * (float)i / 4.0f;
        const float py = r.y + r.h * (1.0f - (float)g_cfg.curvePoints[i]);
        const float dx = ox - px, dy = cy - py;
        if (dx * dx + dy * dy <= 13.0f * 13.0f) return i;
    }
    return -1;
}

void CurveDragMove(float ox, float cy) {
    (void)ox; // only vertical dragging is allowed; x positions are fixed
    if (g_curveDragPoint < 0 || g_curveDragPoint > 4) return;
    const RectL& r = g_L.curveGraph;
    double y = 1.0 - ((double)cy - (double)r.y) / (double)r.h;
    y = ClampD(y, 0.0, 1.0);
    const double lo = (g_curveDragPoint > 0) ? g_cfg.curvePoints[g_curveDragPoint - 1] : 0.0;
    const double hi = (g_curveDragPoint < 4) ? g_cfg.curvePoints[g_curveDragPoint + 1] : 1.0;
    g_cfg.curvePoints[g_curveDragPoint] = ClampD(y, lo, hi);
    g_cfg.curveEnabled = true;
    g_cfg.postEnabled = true;
}


void ApplyWindowStyle(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    COLORREF caption = RGB(18, 20, 26);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    COLORREF textCol = RGB(238, 242, 248);
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &textCol, sizeof(textCol));
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    if (!g_appIcon) g_appIcon = CreateAppIcon();
    if (g_appIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_appIcon);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_appIcon);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        ApplyWindowStyle(hwnd);
        SetTimer(hwnd, 1, 2500, nullptr);
        return 0;

    case WM_TIMER:
        if (wp == kTimerResizeAnim) {
            StepResizeAnimation(hwnd);
            return 0;
        }
        if (wp == 1) {
            if (IsOverlayActive()) return 0; // avoid reloading a profile under the modal-ish screen overlay
            std::string prevMon = g_activeMonKey;
            std::string prevId = g_wpId;
            bool prevOn = g_wpHdrOn;
            bool prevOk = g_installOk;
            bool prevProf = g_wpHasProfile;
            bool prevMulti = g_multiMon;
            RefreshWallpaperAndInstall(true);
            // Active monitor changed (unplugged / primary moved): reload that
            // monitor's merged config even when both screens show the same wallpaper.
            if (prevMon != g_activeMonKey) LoadConfigForCurrentWallpaper();
            // A display was added/removed: grow or shrink the window for the
            // multi-monitor strip while staying on the current tab.
            if (prevMulti != g_multiMon) ResizePanelForTab(hwnd, false);
            bool toastExpired = (!g_toastText.empty() && GetTickCount() >= g_toastExpire);
            if (toastExpired) g_toastText.clear();
            if (prevId != g_wpId || prevOn != g_wpHdrOn || prevOk != g_installOk || prevProf != g_wpHasProfile || toastExpired) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_DPICHANGED: {
        StopResizeAnimation(hwnd);
        g_dpi = HIWORD(wp);
        RECT* prc = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        PaintWindow(hwnd);
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            if (g_activeTab == 2 && g_drag == CTL_NONE) {
                POINT pt;
                if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                    float clx = U(pt.x), cly = U(pt.y) - g_monShift;
                    if (g_R.regionCanvas.Contains(clx, cly)) {
                        SetCursor(LoadCursorW(nullptr, CanvasCursorId(clx, cly)));
                        return TRUE;
                    }
                }
            }
            SetCursor(LoadCursorW(nullptr, (g_hover != CTL_NONE || g_drag != CTL_NONE) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE: {
        if (!g_trackingMouse) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_trackingMouse = true;
        }
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift; // content-space y (below the monitor strip)
        g_canvasMouseLx = lx;
        g_canvasMouseLy = ly;
        bool wasIn = g_canvasMouseIn;
        g_canvasMouseIn = (g_activeTab == 2 && g_R.regionCanvas.Contains(lx, ly));
        if (g_drag != CTL_NONE) {
            if (g_drag == CTL_CANVAS) CanvasMouseMove(lx, ly);
            else if (g_drag == CTL_CURVE_GRAPH) CurveDragMove(lx - kTabShift, ly);
            else UpdateSliderFromX(g_drag, SliderInputX(g_drag, lx), true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        ControlId h = HitTest(lx, lyRaw);
        int hoverCode = -1;
        if (g_activeTab == 2 && h == CTL_CANVAS) hoverCode = CanvasHoverCode(lx, ly);
        if (h != g_hover || hoverCode != g_canvasHoverCode
            || ((IsBrushTool() || g_eyedropperActive) && (g_canvasMouseIn || wasIn))
            || h == CTL_CURVE_GRAPH) {
            g_hover = h;
            g_canvasHoverCode = hoverCode;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_trackingMouse = false;
        if (g_hover != CTL_NONE || g_canvasHoverCode != -1 || g_canvasMouseIn) {
            g_hover = CTL_NONE;
            g_canvasHoverCode = -1;
            g_canvasMouseIn = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift;
        ControlId hit = HitTest(lx, lyRaw);
        switch (hit) {
        case CTL_TAB_HDR:
            if (g_activeTab != 0) {
                g_activeTab = 0; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_POST:
            if (g_activeTab != 1) {
                g_activeTab = 1; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_REGION:
            if (g_activeTab != 2) {
                g_activeTab = 2; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                EnsureRegions();
                EnsureBrushLoaded();
                EnsureWallpaperBackdrop();
                ResizePanelForTab(hwnd, true);
            }
            break;

        // v1.2.1 multi-monitor strip
        case CTL_MONITOR_0:
        case CTL_MONITOR_1:
        case CTL_MONITOR_2:
        case CTL_MONITOR_3:
        case CTL_MONITOR_4:
        case CTL_MONITOR_5:
        case CTL_MONITOR_6:
        case CTL_MONITOR_7: {
            const int idx = (int)hit - (int)CTL_MONITOR_0;
            if (idx >= 0 && idx < (int)g_monitors.size()) {
                const MonitorEntry m = g_monitors[(size_t)idx];
                if (!m.key.empty() && m.key != g_activeMonKey) {
                    SaveCurrentSettings();
                    g_activeMonKey = m.key;
                    RefreshWallpaperAndInstall(false);
                    LoadConfigForCurrentWallpaper();
                    EnsureRegions();
                    EnsureBrushLoaded();
                    g_hover = CTL_NONE;
                    g_canvasHoverCode = -1;
                    std::wstring lbl = (m.primary ? L"主屏" : L"副屏") + std::wstring(L" · ") +
                                       std::to_wstring(m.w) + L"×" + std::to_wstring(m.h);
                    ShowToast(hwnd, L"✓ 已切换到 " + lbl);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            break;
        }
        case CTL_MON_COPY:
            SaveCurrentSettings();
            CopySettingsToOtherMonitors();
            ShowToast(hwnd, L"✓ 已把当前显示器的设置复制到其他屏");
            break;

        // Tab 0: HDR Basic (unchanged behaviour)
        case CTL_TOGGLE_HDR:
            g_cfg.hdrEnabled = !g_cfg.hdrEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.hdrEnabled ? L"✓ 已开启 RTX HDR" : L"已暂停 HDR（切回 SDR）");
            break;
        case CTL_PRESET_0:
            ApplyPreset(g_cfg, 0); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：柔和风格");
            break;
        case CTL_PRESET_1:
            ApplyPreset(g_cfg, 1); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：自然风格");
            break;
        case CTL_PRESET_2:
            ApplyPreset(g_cfg, 2); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：鲜明风格");
            break;
        case CTL_SLIDER_CONTRAST:
        case CTL_SLIDER_SAT:
        case CTL_SLIDER_MG:
        case CTL_SLIDER_PEAK:
        case CTL_SLIDER_ROLLOFF:
        case CTL_SLIDER_SHADOW:
        case CTL_SLIDER_VIBRANCE:
        case CTL_SLIDER_LUT_STR:
        case CTL_SLIDER_WB_TEMP:
        case CTL_SLIDER_WB_TINT:
        case CTL_SLIDER_BLOOM_STRENGTH:
        case CTL_SLIDER_BLOOM_THRESHOLD:
        case CTL_SLIDER_BLOOM_RADIUS:
            g_drag = hit;
            SetCapture(hwnd);
            UpdateSliderFromX(hit, SliderInputX(hit, lx), true);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_AUTO_MG:
            g_cfg.middleGrayAuto = g_cfg.middleGrayAuto ? 0 : 1;
            if (g_cfg.middleGrayAuto) g_cfg.middleGrayNits = MiddleGrayFromWhite(g_sdrWhite);
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.middleGrayAuto ? L"✓ 中间灰已匹配 SDR 白点" : L"已切换手动中间灰");
            break;
        case CTL_AUTO_PEAK:
            g_cfg.peakAuto = g_cfg.peakAuto ? 0 : 1;
            if (g_cfg.peakAuto) g_cfg.peakNits = ClampI((int)(g_maxLum + 0.5), 400, 2000);
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.peakAuto ? L"✓ 峰值已匹配显示器" : L"已切换手动峰值");
            break;
        case CTL_BTN_REFRESH_WP: {
            const std::string prevMon = g_activeMonKey;
            const bool prevMulti = g_multiMon;
            QueryDisplay();
            RefreshWallpaperAndInstall(true);
            if (prevMon != g_activeMonKey) LoadConfigForCurrentWallpaper();
            if (prevMulti != g_multiMon) ResizePanelForTab(hwnd, false);
            ShowToast(hwnd, L"✓ 已刷新壁纸与显示器信息");
            break;
        }
        case CTL_TOGGLE_WP_HDR:
            if (!g_wpId.empty()) {
                g_wpHdrOn = !g_wpHdrOn;
                SetWallpaperHdr(g_wpId, g_wpHdrOn ? 1 : 0);
                ShowToast(hwnd, g_wpHdrOn ? L"✓ 已为此壁纸启用 HDR" : L"已为此壁纸切换至 SDR");
            }
            break;
        case CTL_BTN_SAVE_PROFILE:
            if (!g_wpId.empty()) {
                SaveAsWallpaperProfile();
                ShowToast(hwnd, L"✓ 已保存此壁纸独立配置");
            }
            break;
        case CTL_BTN_CLEAR_PROFILE:
            if (g_wpHasProfile) {
                ClearWallpaperProfile();
                ShowToast(hwnd, L"✓ 已恢复使用全局默认配置");
            }
            break;

        // Tab 1: Post-Processing (unchanged behaviour)
        case CTL_TOGGLE_POST:
            g_cfg.postEnabled = !g_cfg.postEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.postEnabled ? L"✓ 已启用画面后处理" : L"已关闭后处理（直通 TrueHDR）");
            break;
        case CTL_BTN_RESET_POST:
            g_cfg.highlightRolloff = 0;
            g_cfg.shadowLift = 0;
            g_cfg.vibrance = 0;
            g_cfg.skinProtect = true;
            g_cfg.lutPath.clear();
            g_cfg.lutStrength = 100;
            // v1.2.1: the reset button also resets the 专业光影 parameters.
            g_cfg.whiteBalanceTemp = 0;
            g_cfg.whiteBalanceTint = 0;
            g_cfg.curveEnabled = false;
            for (int i = 0; i < 5; i++) g_cfg.curvePoints[i] = (double)i * 0.25;
            g_cfg.bloomStrength = 0;
            g_cfg.bloomThreshold = 150;
            g_cfg.bloomRadius = 50;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置基础调色与专业光影参数");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_POST_SUB_BASIC:
            g_postSubTab = 0; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_POST_SUB_PRO:
            g_postSubTab = 1; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CURVE_TOGGLE:
            g_cfg.curveEnabled = !g_cfg.curveEnabled;
            if (g_cfg.curveEnabled) g_cfg.postEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.curveEnabled ? L"✓ 已启用 5 点 HDR 光影曲线" : L"已关闭 5 点 HDR 光影曲线");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CURVE_PRESET_0:
        case CTL_CURVE_PRESET_1:
        case CTL_CURVE_PRESET_2:
        case CTL_CURVE_PRESET_3: {
            const int pi = (int)hit - (int)CTL_CURVE_PRESET_0;
            for (int i = 0; i < 5; i++) g_cfg.curvePoints[i] = kCurvePreset[pi][i];
            g_cfg.curveEnabled = true;
            g_cfg.postEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 已应用光影曲线预设：") + kCurvePresetName[pi]);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_CURVE_GRAPH: {
            const int idx = CurvePointHitTest(lx - kTabShift, ly);
            if (idx >= 0) {
                g_curveDragPoint = idx;
                g_drag = CTL_CURVE_GRAPH;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_TOGGLE_SKIN:
            g_cfg.skinProtect = !g_cfg.skinProtect;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.skinProtect ? L"✓ 已开启肤色保护" : L"已关闭肤色保护");
            break;
        case CTL_BTN_PICK_LUT:
            PickLutFile(hwnd);
            break;
        case CTL_BTN_CLEAR_LUT:
            g_cfg.lutPath.clear();
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已清除 3D LUT");
            break;

        // ================= Tab 2: Region HDR Studio =================
        case CTL_REG_BASE_SDR:
            if (g_cfg.regionBaseHdr) {
                g_cfg.regionBaseHdr = false;
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 未选中区域：保持原生 SDR");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_REG_BASE_HDR:
            if (!g_cfg.regionBaseHdr) {
                g_cfg.regionBaseHdr = true;
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 未选中区域：全屏开启 HDR");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_REG_BORDER:
            g_cfg.regionShowBorder = !g_cfg.regionShowBorder;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionShowBorder ? L"✓ 已在壁纸上显示分色轮廓线" : L"已隐藏壁纸轮廓线");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CHIP_SHOW_BG:
            g_showCanvasBg = !g_showCanvasBg;
            if (g_showCanvasBg) EnsureWallpaperBackdrop();
            ShowToast(hwnd, g_showCanvasBg ? L"✓ 已显示壁纸画布底图" : L"已切换为纯网格画布");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_GRAB_DESKTOP:
            if (CaptureDesktopBackdrop(hwnd)) {
                ShowToast(hwnd, L"✓ 已抓取当前桌面作为 1:1 画布底图");
            } else {
                ShowToast(hwnd, L"抓取桌面底图失败");
            }
            break;
        case CTL_TOGGLE_REGION:
            g_cfg.regionEnabled = !g_cfg.regionEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionEnabled ? L"✓ 已启用自定义区域 HDR" : L"已关闭自定义区域 HDR");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_0: // 选择
            g_regionTool = TOOL_SELECT;
            g_eyedropperActive = false;
            g_inspTab = 0;
            g_canvasHoverCode = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_1: // 矩形
        case CTL_TOOL_2: // 椭圆
        case CTL_TOOL_3: // 渐变
        case CTL_TOOL_4: { // 多边形
            int sh = (int)hit - (int)CTL_TOOL_1;
            g_regionTool = TOOL_RECT + sh;
            g_eyedropperActive = false;
            g_inspTab = 0;
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape != sh) {
                SetActiveRegionShape(sh);
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, std::wstring(L"✓ 当前层已切换为：") + ShapeName(sh));
            }
            g_canvasHoverCode = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_TOOL_5: // 魔棒
            g_regionTool = TOOL_WAND;
            g_eyedropperActive = false;
            g_inspTab = 3;
            g_canvasHoverCode = -1;
            EnsureBrushLoaded();
            EnsureWallpaperBackdrop();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_6: // 点亮笔
        case CTL_TOOL_7: // 排除笔
        case CTL_TOOL_8: { // 橡皮
            int bm = (int)hit - (int)CTL_TOOL_6;
            g_regionTool = TOOL_BRUSH_HDR + bm;
            g_brushMode = bm;
            g_eyedropperActive = false;
            g_inspTab = 3;
            g_canvasHoverCode = -1;
            EnsureBrushLoaded();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_EYEDROPPER:
            EnsureRegions();
            EnsureWallpaperBackdrop();
            if (!g_wpBgBmp || !g_showCanvasBg) {
                g_eyedropperActive = false;
                if (!StartRegionOverlay(hwnd, OT_EYEDROPPER)) ShowToast(hwnd, L"无法启动全屏吸管取色");
            } else {
                g_eyedropperActive = !g_eyedropperActive;
                ShowToast(hwnd, g_eyedropperActive ? L"点击左侧壁纸即可吸取色相（或点全屏吸管）" : L"已取消吸管取色");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_WAND_TARGET_HDR:
            g_wandTarget = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_TARGET_SDR:
            g_wandTarget = 1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_CONTIGUOUS:
            g_wandContiguous = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_GLOBAL:
            g_wandContiguous = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_WAND_UNDO:
            if (!g_canvasMaskUndo.empty()) {
                g_brushMask = std::move(g_canvasMaskUndo.back());
                g_canvasMaskUndo.pop_back();
                WriteMaskAndCommit(g_brushMask, false);
                ShowToast(hwnd, L"✓ 已撤销上一步蒙版操作");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_BTN_WAND_FULLSCREEN:
            EnsureBrushLoaded();
            if (!StartRegionOverlay(hwnd, OT_WAND)) ShowToast(hwnd, L"无法启动全屏魔棒");
            break;
        case CTL_BTN_SCREEN_DRAW: {
            EnsureRegions();
            int tool = OT_RECT;
            if (g_eyedropperActive) {
                g_eyedropperActive = false;
                tool = OT_EYEDROPPER;
            } else if (IsWandTool()) {
                tool = OT_WAND;
            } else if (IsBrushTool()) {
                tool = OT_BRUSH;
            } else {
                int sh = g_cfg.regions[g_activeRegion].shape;
                tool = sh == 1 ? OT_ELLIPSE : (sh == 2 ? OT_GRADIENT : (sh == 3 ? OT_POLYGON : OT_RECT));
            }
            if (!StartRegionOverlay(hwnd, tool)) ShowToast(hwnd, L"无法启动屏幕绘制");
            break;
        }
        case CTL_BTN_RESET_REGION:
            ResetRegionLayers();
            g_regionTool = TOOL_SELECT;
            g_eyedropperActive = false;
            g_inspTab = 0;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置为默认单层左半屏选区");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_LAYER_0:
        case CTL_LAYER_1:
        case CTL_LAYER_2:
        case CTL_LAYER_3:
        case CTL_LAYER_4:
        case CTL_LAYER_5:
        case CTL_LAYER_6:
        case CTL_LAYER_7: {
            int idx = (int)hit - (int)CTL_LAYER_0;
            if (idx >= 0 && idx < RegionCount() && idx < (int)g_cfg.regions.size()) {
                g_activeRegion = idx;
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                g_canvasHoverCode = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_LAYER_DEL_0:
        case CTL_LAYER_DEL_1:
        case CTL_LAYER_DEL_2:
        case CTL_LAYER_DEL_3:
        case CTL_LAYER_DEL_4:
        case CTL_LAYER_DEL_5:
        case CTL_LAYER_DEL_6:
        case CTL_LAYER_DEL_7: {
            int idx = (int)hit - (int)CTL_LAYER_DEL_0;
            if (DeleteRegionAt(idx)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_BTN_ADD_LAYER:
            if (AddRegionLayer()) {
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已添加新区域图层并置顶");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"最多支持 8 个共存图层");
            }
            break;
        case CTL_BTN_DUP_LAYER:
            if (DuplicateActiveRegion()) {
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已复制当前图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"最多支持 8 个共存图层");
            }
            break;
        case CTL_BTN_DEL_LAYER:
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"至少保留 1 个图层");
            }
            break;
        case CTL_BTN_LAYER_UP:
            if (MoveActiveLayer(1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 图层已上移（优先覆盖下层）");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_BTN_LAYER_DOWN:
            if (MoveActiveLayer(-1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 图层已下移");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_CANVAS:
            CanvasMouseDown(hwnd, lx, ly, false);
            break;
        case CTL_TPL_SPLIT:
        case CTL_TPL_GLOW:
        case CTL_TPL_SKY:
        case CTL_TPL_EYE: {
            const int t = (int)hit - (int)CTL_TPL_SPLIT;
            ApplySceneTemplate(t);
            g_eyedropperActive = false;
            if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            static const wchar_t* kTplToast[4] = {
                L"✓ 已应用：左右对比模板", L"✓ 已应用：仅亮部发光（高光自发光）",
                L"✓ 已应用：顶部天空渐变", L"✓ 已应用：护眼避让桌面图标"
            };
            ShowToast(hwnd, kTplToast[ClampI(t, 0, 3)]);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_MODE_0:
        case CTL_MODE_1:
        case CTL_MODE_2: {
            int m = (int)hit - (int)CTL_MODE_0;
            SetActiveLayerMode(m);
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 当前层效果：") + ModeNameLong(m));
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_GRAD_UP:
        case CTL_GRAD_DOWN:
        case CTL_GRAD_RIGHT:
        case CTL_GRAD_DIAG: {
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape == 2) {
                int d = (int)hit - (int)CTL_GRAD_UP;
                SetActiveGradientDir(d);
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                static const wchar_t* kDirToast[4] = {
                    L"✓ 渐变方向：上 → 下", L"✓ 渐变方向：下 → 上",
                    L"✓ 渐变方向：左 → 右", L"✓ 渐变方向：斜向 45°"
                };
                ShowToast(hwnd, kDirToast[ClampI(d, 0, 3)]);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_GRAD_INVERT:
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape == 2) {
                InvertActiveGradient();
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已反转渐变方向（起点 ↔ 终点）");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_POLY_TRI:
        case CTL_POLY_DIAMOND:
        case CTL_POLY_HEX: {
            int k = (int)hit - (int)CTL_POLY_TRI;
            EnsureRegions();
            SetActivePolygonPreset(k);
            g_cfg.regionEnabled = true;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            ShowToast(hwnd, k == 0 ? L"✓ 已生成三角形" : (k == 1 ? L"✓ 已生成菱形" : L"✓ 已生成六边形"));
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_POLY_PICK:
            if (!StartRegionOverlay(hwnd, OT_POLYGON)) ShowToast(hwnd, L"无法启动屏幕打点");
            break;
        case CTL_TOGGLE_HUE: {
            EnsureRegions();
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.hueEnabled = !a.hueEnabled;
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, a.hueEnabled ? L"✓ 已开启色相锁定" : L"已关闭色相锁定");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_TOGGLE_BRUSH_ENABLED: {
            if (!g_cfg.regionBrushEnabled) {
                EnsureBrushLoaded();
                if (!WriteMaskAndCommit(g_brushMask, false)) {
                    ShowToast(hwnd, L"写入画笔蒙版失败，请检查磁盘/权限后重试");
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }
                g_cfg.regionBrushEnabled = true;
                g_cfg.regionEnabled = true;
            } else {
                g_cfg.regionBrushEnabled = false;
            }
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionBrushEnabled ? L"✓ 已启用画笔蒙版" : L"已关闭画笔蒙版");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_FULLSCREEN_BRUSH:
            EnsureBrushLoaded();
            if (!StartRegionOverlay(hwnd, OT_BRUSH)) ShowToast(hwnd, L"无法启动全屏涂抹");
            break;
        case CTL_BTN_CLEAR_BRUSH:
        case CTL_BTN_CLEAR_BRUSH_ALL: {
            EnsureBrushLoaded();
            PushCanvasMaskUndo();
            bool ok = ClearBrushMask();
            ShowToast(hwnd, ok ? L"✓ 已清空全部画笔笔迹（Ctrl+Z 可撤销）" : L"写入画笔蒙版失败");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_CLEAR_BRUSH_CHANNEL: {
            EnsureBrushLoaded();
            PushCanvasMaskUndo();
            const bool sdr = (g_regionTool == TOOL_BRUSH_SDR);
            bool ok = ClearBrushMaskChannels(sdr ? 2 : 1);
            ShowToast(hwnd, ok ? (sdr ? L"✓ 已清空排除笔迹（保留点亮笔迹）" : L"✓ 已清空点亮笔迹（保留排除笔迹）")
                               : L"写入画笔蒙版失败");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_INSP_SUB_BASIC:
            g_inspSubTab = 0; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_INSP_SUB_COLOR:
            g_inspSubTab = 1; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_RESET_REG_COLOR:
            EnsureRegions();
            g_cfg.regions[g_activeRegion].temp = 0;
            g_cfg.regions[g_activeRegion].contrast = 0;
            g_cfg.regions[g_activeRegion].saturation = 0;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置本层局部调色");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BRUSH_MODE_0:
        case CTL_BRUSH_MODE_1:
        case CTL_BRUSH_MODE_2:
            g_brushMode = (int)hit - (int)CTL_BRUSH_MODE_0;
            g_regionTool = TOOL_BRUSH_HDR + g_brushMode;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SLIDER_STRENGTH:
        case CTL_SLIDER_FEATHER:
        case CTL_SLIDER_RADIUS:
        case CTL_SLIDER_ANGLE:
        case CTL_SLIDER_LUMA:
        case CTL_SLIDER_HUE_CENTER:
        case CTL_SLIDER_HUE_RANGE:
        case CTL_SLIDER_BRUSH_SIZE:
        case CTL_SLIDER_BRUSH_FEATHER:
        case CTL_SLIDER_BRUSH_STRENGTH:
        case CTL_SLIDER_BRUSH_LUMA:
        case CTL_SLIDER_BRUSH_EXCLUDE:
        case CTL_SLIDER_WAND_TOL:
        case CTL_SLIDER_WAND_FEATHER:
        case CTL_SLIDER_REG_TEMP:
        case CTL_SLIDER_REG_CONTRAST:
        case CTL_SLIDER_REG_SATURATION:
            if (g_cfg.regions.empty()) { NormalizeRegions(g_cfg.regions); ClampActiveRegion(); }
            g_drag = hit;
            SetCapture(hwnd);
            UpdateSliderFromX(hit, lx, true);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        // Footer
        case CTL_BTN_REPAIR:
            RunRepair(hwnd);
            break;
        case CTL_BTN_SAVE:
            EnsureRegions();
            SaveCurrentSettings();
            ShowToast(hwnd, g_wpHasProfile ? L"✓ 已保存（当前壁纸独立配置）" : L"✓ 已保存并即时生效");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_CLOSE:
            DestroyWindow(hwnd);
            break;
        default:
            break;
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_drag == CTL_CANVAS) {
            CanvasMouseUp(hwnd);
        } else if (g_drag != CTL_NONE) {
            ReleaseCapture();
            const bool uiOnlySlider = (g_drag == CTL_SLIDER_WAND_TOL || g_drag == CTL_SLIDER_WAND_FEATHER
                                    || g_drag == CTL_SLIDER_BRUSH_SIZE || g_drag == CTL_SLIDER_BRUSH_FEATHER);
            if (g_drag == CTL_CURVE_GRAPH) g_curveDragPoint = -1;
            g_drag = CTL_NONE;
            if (!uiOnlySlider) {
                SaveCurrentSettings();
                ShowToast(hwnd, g_wpHasProfile ? L"✓ 独立配置已实时应用" : L"✓ 参数已实时应用");
            }
        }
        return 0;

    case WM_RBUTTONDOWN: {
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift;
        if (g_activeTab == 2 && g_drag == CTL_NONE) {
            ControlId hit = HitTest(lx, lyRaw);
            if (hit == CTL_CANVAS) CanvasMouseDown(hwnd, lx, ly, true);
        }
        return 0;
    }

    case WM_RBUTTONUP:
        if (g_drag == CTL_CANVAS) CanvasMouseUp(hwnd);
        return 0;

    case WM_MOUSEWHEEL:
        if (g_activeTab == 2 && (IsBrushTool() || IsWandTool()) && g_drag == CTL_NONE) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            float clx = U(pt.x), cly = U(pt.y) - g_monShift;
            if (g_R.regionCanvas.Contains(clx, cly)) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (delta != 0) {
                    if (IsWandTool()) {
                        g_wandTolerance = ClampI(g_wandTolerance + (delta > 0 ? 3 : -3), 5, 60);
                        ShowToast(hwnd, L"魔棒颜色容差 " + std::to_wstring(g_wandTolerance));
                    } else {
                        int step = (std::max)(1, g_brushRadius / 10);
                        g_brushRadius = ClampI(g_brushRadius + (delta > 0 ? step : -step), 4, 120);
                        ShowToast(hwnd, L"笔刷大小 " + std::to_wstring(g_brushRadius) + L" px");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
        }
        break;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_eyedropperActive) {
            g_eyedropperActive = false;
            ShowToast(hwnd, L"已取消吸管取色");
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_activeTab == 2 && wp == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) && g_drag == CTL_NONE) {
            if (!g_canvasMaskUndo.empty()) {
                g_brushMask = std::move(g_canvasMaskUndo.back());
                g_canvasMaskUndo.pop_back();
                WriteMaskAndCommit(g_brushMask, false);
                ShowToast(hwnd, L"✓ 已撤销上一步蒙版操作");
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        if (g_activeTab == 2 && !IsBrushTool() && !IsWandTool() && wp == VK_DELETE && g_drag == CTL_NONE) {
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"至少保留 1 个图层");
            }
            return 0;
        }
        break;

    case WM_DESTROY:
        StopResizeAnimation(hwnd);
        KillTimer(hwnd, 1);
        g_canvasMaskUndo.clear();
        if (IsOverlayActive()) {
            CloseOverlay(false, L"", false);
        }
        ReleaseWallpaperBackdrop();
        ReleasePanelRenderCache();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

#ifndef RTX_PANEL_TEST
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    typedef BOOL(WINAPI* PFN_SetDpiCtx)(DPI_AWARENESS_CONTEXT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = (PFN_SetDpiCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext")) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        } else {
            SetProcessDPIAware();
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gsi, nullptr);

    QueryDisplay();
    RefreshWallpaperAndInstall(false);
    LoadConfigForCurrentWallpaper();

    HDC sdc = GetDC(nullptr);
    if (sdc) { g_dpi = (UINT)GetDeviceCaps(sdc, LOGPIXELSX); ReleaseDC(nullptr, sdc); }
    if (g_dpi < 96) g_dpi = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"RtxHdrModernPanel";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr = {0, 0, SI(LOGICAL_W), SI((float)LogicalH())};
    AdjustWindowRectForDpi(&wr, style, FALSE, 0, g_dpi);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND win = CreateWindowExW(0, L"RtxHdrModernPanel", L"RTX HDR · 壁纸增强",
                               style, x, y, winW, winH, nullptr, nullptr, inst, nullptr);
    ShowWindow(win, SW_SHOW);
    UpdateWindow(win);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    ReleasePanelRenderCache();
    GdiplusShutdown(gdipToken);
    CoUninitialize();
    return 0;
}
#endif
