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
float g_animStartH = 748.0f;
float g_animTargetH = 748.0f;
float g_animCurH = 748.0f;
float g_clientLogW = 0.0f;
float g_clientLogH = 0.0f;
DWORD g_animStartTick = 0;
int g_animAnchorCenterX = 0;
int g_animTop = 0;
RECT g_animWork = {};
int g_regionView = RVIEW_MASK_LIST;
int g_maskTarget = MTARGET_LAYER;
int g_createMenuMode = CMENU_NONE;
float g_inspScrollY = 0.0f;
float g_inspMaxScrollY = 0.0f;
bool g_secEffectOpen = true;
bool g_secShapeOpen = true;
bool g_secRangeOpen = false;
bool g_secColorOpen = false;
DWORD g_layerLastClickTick = 0;
int g_layerLastClickId = -1;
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

static void ApplyWindowLogicalSize(HWND hwnd, float logicalW, float logicalH, int anchorCenterX, int topY, const RECT& work) {
    if (IsZoomed(hwnd)) return;
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    RECT wr = { 0, 0, SI(logicalW), SI(logicalH) };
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
    g_animCurH = g_animStartH + (g_animTargetH - g_animStartH) * ease;
    if (t >= 1.0f) {
        g_animCurW = g_animTargetW;
        g_animCurH = g_animTargetH;
        g_animActive = false;
        KillTimer(hwnd, kTimerResizeAnim);
    }
    ApplyWindowLogicalSize(hwnd, g_animCurW, g_animCurH, g_animAnchorCenterX, g_animTop, g_animWork);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
}

void ResizePanelForTab(HWND hwnd, bool animate) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (IsZoomed(hwnd)) {
        StopResizeAnimation(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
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

    SanitizePanelUiPrefs(g_uiPrefs);
    const float targetW = (g_activeTab == 2) ? (float)g_uiPrefs.wideW : (float)g_uiPrefs.narrowW;
    const float targetH = (float)LogicalH();
    const float curW = g_animActive ? g_animCurW : U(curCr.right - curCr.left);
    const float curH = g_animActive ? g_animCurH : U(curCr.bottom - curCr.top);

    if (!animate || (std::fabs(curW - targetW) < 2.0f && std::fabs(curH - targetH) < 2.0f)) {
        StopResizeAnimation(hwnd);
        g_animCurW = targetW;
        g_animCurH = targetH;
        g_clientLogW = targetW;
        g_clientLogH = targetH;
        ApplyWindowLogicalSize(hwnd, targetW, targetH, curCenterX, curTop, work);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    g_animActive = true;
    g_animStartW = curW;
    g_animTargetW = targetW;
    g_animCurW = curW;
    g_animStartH = curH;
    g_animTargetH = targetH;
    g_animCurH = curH;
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


// All Tab 0 / Tab 1 / Tab 2 layout rects live directly in logical window coordinates.
static float SliderInputX(ControlId /*c*/, float lx) {
    return lx;
}

// Dynamic header/tab/footer rects adapting cleanly to any custom window size.
// On wide/maximized windows, keep the segmented tab bar at a comfortable centered
// width so the tabs and active dots never stretch across an ultra-wide screen.
RectL DynTabBarRect() {
    const float winW = (float)CurrentLogicalW();
    const float barW = ClampF(winW - 40.0f, 360.0f, 720.0f);
    const float barX = std::floor((winW - barW) * 0.5f);
    return RectL{ barX, 72.0f, barW, 34.0f };
}
RectL DynTabItemRect(int i) {
    RectL bar = DynTabBarRect();
    float innerW = bar.w - 6.0f;
    float itemW = (innerW - 4.0f) / 3.0f;
    return RectL{ bar.x + 3.0f + (float)i * (itemW + 2.0f), bar.y + 3.0f, itemW, 28.0f };
}
float DynFooterY() {
    const float contentH = (float)CurrentLogicalH() - g_monShift;
    const float minY = (g_activeTab == 2) ? 570.0f : 698.0f;
    return (std::max)(minY, contentH - 50.0f);
}
RectL DynFooterRepairRect() { return RectL{ 20.0f, DynFooterY(), 86.0f, 34.0f }; }
RectL DynFooterSaveRect()   { return RectL{ (float)CurrentLogicalW() - 194.0f, DynFooterY(), 102.0f, 34.0f }; }
RectL DynFooterCloseRect()  { return RectL{ (float)CurrentLogicalW() - 84.0f, DynFooterY(), 64.0f, 34.0f }; }

void EnterMaskEditView(int target) {
    g_regionView = RVIEW_MASK_EDIT;
    g_maskTarget = ClampI(target, MTARGET_LAYER, MTARGET_WAND);
    g_createMenuMode = CMENU_NONE;
    g_inspScrollY = 0.0f;
    g_hover = CTL_NONE;
    g_canvasHoverCode = -1;
    if (g_maskTarget == MTARGET_BRUSH) {
        g_regionTool = TOOL_BRUSH_HDR + ClampI(g_brushMode, 0, 2);
        g_inspTab = 3;
        g_eyedropperActive = false;
        EnsureBrushLoaded();
    } else if (g_maskTarget == MTARGET_WAND) {
        g_regionTool = TOOL_WAND;
        g_inspTab = 3;
        g_eyedropperActive = false;
        EnsureBrushLoaded();
        EnsureWallpaperBackdrop();
    } else {
        EnsureRegions();
        if (g_cfg.regions.empty()) {
            ReturnToMaskListView();
            return;
        }
        ClampActiveRegion();
        g_regionTool = TOOL_SELECT;
        g_inspTab = 0;
        const HdrRegion& ar = g_cfg.regions[g_activeRegion];
        g_secEffectOpen = true;
        g_secShapeOpen = !IsRangeOnlyMask(ar);
        g_secRangeOpen = (ar.lumaMin > 0.5 || ar.hueEnabled);
        g_secColorOpen = (ar.temp != 0 || ar.contrast != 0 || ar.saturation != 0);
    }
}

void ReturnToMaskListView() {
    g_regionView = RVIEW_MASK_LIST;
    g_createMenuMode = CMENU_NONE;
    g_eyedropperActive = false;
    g_inspScrollY = 0.0f;
    g_regionTool = TOOL_SELECT;
    g_inspTab = 0;
    g_hover = CTL_NONE;
    g_canvasHoverCode = -1;
}

static void LayoutTab2Inner(float rightX, float rightW, float cardY, float cardH) {
    const float ix = rightX + 14.0f;
    const float iw = rightW - 28.0f;

    if (g_regionView == RVIEW_MASK_LIST) {
        g_R.btnCreateMask = RectL{ ix, cardY + 40.0f, iw, 34.0f };
        const float listTop = cardY + 82.0f;
        const float bottomBarY = cardY + cardH - 36.0f;
        const float listBot = (std::max)(listTop + 60.0f, bottomBarY - 8.0f);
        g_R.scrollViewport = RectL{ rightX + 1.0f, listTop, rightW - 2.0f, listBot - listTop };
        g_R.scrollTrack = RectL{ rightX + rightW - 7.0f, listTop + 2.0f, 4.0f, (std::max)(10.0f, g_R.scrollViewport.h - 4.0f) };

        // Bottom 4-button layer action strip (acts on selected geometric layer)
        const float gap = 6.0f;
        const float bw = (iw - gap * 3.0f) * 0.25f;
        g_R.btnDupLayer  = RectL{ ix, bottomBarY, bw, 26.0f };
        g_R.btnLayerUp   = RectL{ ix + (bw + gap) * 1.0f, bottomBarY, bw, 26.0f };
        g_R.btnLayerDown = RectL{ ix + (bw + gap) * 2.0f, bottomBarY, bw, 26.0f };
        g_R.btnDelLayer  = RectL{ ix + (bw + gap) * 3.0f, bottomBarY, bw, 26.0f };

        const int rn = (std::min)(RegionCount(), kMaxRegions);
        auto placeRows = [&](float scrollY) -> float {
            float cy = listTop + 2.0f - scrollY;
            const float rowW = iw - 6.0f;
            if (rn == 0) {
                g_R.emptyMaskBox = RectL{ ix, cy, rowW, 60.0f };
                cy += 68.0f;
            } else {
                g_R.emptyMaskBox = RectL{ 0, 0, 0, 0 };
            }
            for (int i = 0; i < rn; ++i) {
                RectL rr = { ix, cy, rowW, 52.0f };
                g_R.layerRow[i]   = rr;
                g_R.layerThumb[i] = RectL{ rr.x + 8.0f, rr.y + 13.0f, 42.0f, 26.0f };
                g_R.layerDel[i]   = RectL{ rr.x + rr.w - 28.0f, rr.y + 14.0f, 22.0f, 24.0f };
                g_R.layerEdit[i]  = RectL{ rr.x + rr.w - 74.0f, rr.y + 14.0f, 42.0f, 24.0f };
                g_R.layerEye[i]   = RectL{ rr.x + rr.w - 100.0f, rr.y + 14.0f, 22.0f, 24.0f };
                cy += 58.0f;
            }
            for (int i = rn; i < kMaxRegions; ++i) {
                g_R.layerRow[i] = g_R.layerThumb[i] = g_R.layerEdit[i] = g_R.layerEye[i] = g_R.layerDel[i] = RectL{ 0, 0, 0, 0 };
            }
            g_R.brushDivider = RectL{ ix, cy + 2.0f, rowW, 18.0f };
            cy += 24.0f;
            RectL br = { ix, cy, rowW, 52.0f };
            g_R.brushRow   = br;
            g_R.brushThumb = RectL{ br.x + 8.0f, br.y + 13.0f, 42.0f, 26.0f };
            g_R.brushDel   = RectL{ br.x + br.w - 28.0f, br.y + 14.0f, 22.0f, 24.0f };
            g_R.brushEdit  = RectL{ br.x + br.w - 74.0f, br.y + 14.0f, 42.0f, 24.0f };
            g_R.brushEye   = RectL{ br.x + br.w - 100.0f, br.y + 14.0f, 22.0f, 24.0f };
            cy += 58.0f;
            return (cy + scrollY) - listTop;
        };

        const float totalH = placeRows(0.0f);
        g_inspMaxScrollY = (std::max)(0.0f, totalH - g_R.scrollViewport.h);
        g_inspScrollY = ClampF(g_inspScrollY, 0.0f, g_inspMaxScrollY);
        if (g_inspScrollY > 0.0f) placeRows(g_inspScrollY);

        // "+ 创建新蒙版" floating popover menu (Lightroom-style grouped list, flush with button)
        const float popW = (std::max)(248.0f, g_R.btnCreateMask.w);
        const float popH = 8.0f * 30.0f + 2.0f * 10.0f + 16.0f;
        const float popX = g_R.btnCreateMask.x;
        const float contentH = (float)CurrentLogicalH() - g_monShift;
        float popY = g_R.btnCreateMask.y + g_R.btnCreateMask.h + 4.0f;
        if (popY + popH > contentH - 12.0f) popY = (std::max)(116.0f, contentH - 12.0f - popH);
        g_R.popoverBox = RectL{ popX, popY, popW, popH };
        float my = popY + 8.0f;
        for (int i = 0; i < 8; ++i) {
            if (i == 2 || i == 6) my += 10.0f; // subtle group divider
            g_R.createMenuItem[i] = RectL{ popX + 6.0f, my, popW - 12.0f, 28.0f };
            my += 30.0f;
        }
        return;
    }

    // ---------------- Level 2: Mask Edit Drill-Down ----------------
    const float hdrY1 = cardY + 10.0f;
    const float hdrY2 = cardY + 42.0f;
    g_R.btnBackMasks = RectL{ ix, hdrY1, 64.0f, 26.0f };

    if (g_maskTarget == MTARGET_LAYER) {
        g_R.btnResetLayer = RectL{ ix + iw - 44.0f, hdrY1 + 1.0f, 44.0f, 24.0f };
        g_R.chkInvert     = RectL{ g_R.btnResetLayer.x - 56.0f, hdrY1 + 1.0f, 52.0f, 24.0f };
        g_R.editTitleRect = RectL{ g_R.btnBackMasks.x + g_R.btnBackMasks.w + 6.0f, hdrY1,
                                   (std::max)(40.0f, g_R.chkInvert.x - (g_R.btnBackMasks.x + g_R.btnBackMasks.w) - 10.0f), 26.0f };
        g_R.btnEditEye    = RectL{ ix + iw - 28.0f, hdrY2, 28.0f, 26.0f };
        g_R.btnShapeMenu  = RectL{ ix, hdrY2, iw - 34.0f, 26.0f };

        // Shape switcher popover anchored directly below btnShapeMenu
        const float spW = (std::max)(188.0f, g_R.btnShapeMenu.w);
        const float spH = 4.0f * 30.0f + 12.0f;
        g_R.popoverBox = RectL{ g_R.btnShapeMenu.x, g_R.btnShapeMenu.y + g_R.btnShapeMenu.h + 4.0f, spW, spH };
        for (int i = 0; i < 4; ++i) {
            g_R.shapeMenuItem[i] = RectL{ g_R.popoverBox.x + 6.0f, g_R.popoverBox.y + 6.0f + (float)i * 30.0f, spW - 12.0f, 28.0f };
        }
    } else if (g_maskTarget == MTARGET_BRUSH) {
        const bool isErase = (g_regionTool == TOOL_BRUSH_ERASE);
        g_R.btnClearAll = RectL{ ix + iw - (isErase ? 84.0f : 64.0f), hdrY1 + 1.0f, isErase ? 84.0f : 64.0f, 24.0f };
        g_R.btnClearChannel = isErase ? RectL{ 0, 0, 0, 0 }
                                      : RectL{ g_R.btnClearAll.x - 74.0f, hdrY1 + 1.0f, 70.0f, 24.0f };
        const float rightLim = isErase ? g_R.btnClearAll.x : g_R.btnClearChannel.x;
        g_R.editTitleRect = RectL{ g_R.btnBackMasks.x + g_R.btnBackMasks.w + 6.0f, hdrY1,
                                   (std::max)(40.0f, rightLim - (g_R.btnBackMasks.x + g_R.btnBackMasks.w) - 10.0f), 26.0f };
        g_R.brushModeSeg = RectL{ ix, hdrY2, iw, 26.0f };
        const float sw = (iw - 6.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            g_R.brushModeOpt[i] = RectL{ ix + 2.0f + (float)i * (sw + 1.0f), hdrY2 + 1.0f, sw, 24.0f };
        }
        g_R.btnSwitchBrushWand = RectL{ 0, 0, 0, 0 };
    } else { // MTARGET_WAND
        g_R.btnClearAll   = RectL{ ix + iw - 54.0f, hdrY1 + 1.0f, 54.0f, 24.0f };
        g_R.btnWandUndo   = RectL{ g_R.btnClearAll.x - 52.0f, hdrY1 + 1.0f, 48.0f, 24.0f };
        g_R.editTitleRect = RectL{ g_R.btnBackMasks.x + g_R.btnBackMasks.w + 6.0f, hdrY1,
                                   (std::max)(40.0f, g_R.btnWandUndo.x - (g_R.btnBackMasks.x + g_R.btnBackMasks.w) - 10.0f), 26.0f };
        g_R.btnSwitchBrushWand = RectL{ ix, hdrY2, 92.0f, 26.0f };
        g_R.brushSwitch   = RectL{ ix + iw - 44.0f, hdrY2 + 1.0f, 44.0f, 24.0f };
        g_R.brushToggleHit = RectL{ g_R.btnSwitchBrushWand.x + g_R.btnSwitchBrushWand.w + 8.0f, hdrY2,
                                    iw - g_R.btnSwitchBrushWand.w - 8.0f, 26.0f };
    }

    const float viewTop = cardY + 76.0f;
    const float viewBot = cardY + cardH - 8.0f;
    g_R.scrollViewport = RectL{ rightX + 1.0f, viewTop, rightW - 2.0f, (std::max)(60.0f, viewBot - viewTop) };
    g_R.scrollTrack = RectL{ rightX + rightW - 7.0f, viewTop + 2.0f, 4.0f, (std::max)(10.0f, g_R.scrollViewport.h - 4.0f) };

    const float cw = iw - 6.0f; // leave 6px breathing room for thin scrollbar

    auto placeEditBody = [&](float scrollY) -> float {
        float cy = viewTop + 4.0f - scrollY;
        if (g_maskTarget == MTARGET_LAYER) {
            EnsureRegions();
            if (g_cfg.regions.empty()) return 0.0f;
            ClampActiveRegion();
            const HdrRegion& ar = g_cfg.regions[g_activeRegion];

            // ---- Section 1: 效果与羽化 ----
            g_R.secEffectHdr = RectL{ ix, cy, cw, 26.0f };
            cy += 32.0f;
            if (g_secEffectOpen) {
                g_R.modeSeg = RectL{ ix, cy, cw, 28.0f };
                const float mw = (cw - 6.0f) / 3.0f;
                for (int i = 0; i < 3; ++i) g_R.modeOpt[i] = RectL{ ix + 2.0f + (float)i * (mw + 1.0f), cy + 1.0f, mw, 26.0f };
                cy += 36.0f;

                g_R.strengthLabel  = RectL{ ix, cy, cw - 60.0f, 18.0f };
                g_R.strengthPill   = RectL{ ix + cw - 54.0f, cy - 1.0f, 54.0f, 20.0f };
                g_R.sliderStrength = RectL{ ix, cy + 20.0f, cw, 20.0f };
                cy += 46.0f;

                g_R.featherLabel   = RectL{ ix, cy, cw - 60.0f, 18.0f };
                g_R.featherPill    = RectL{ ix + cw - 54.0f, cy - 1.0f, 54.0f, 20.0f };
                g_R.sliderFeather  = RectL{ ix, cy + 20.0f, cw, 20.0f };
                cy += 48.0f;
            }

            // ---- Section 2: 形状微调 ----
            g_R.secShapeHdr = RectL{ ix, cy, cw, 26.0f };
            cy += 32.0f;
            if (g_secShapeOpen) {
                if (ar.shape == 0) {
                    g_R.radiusLabel  = RectL{ ix, cy, cw - 60.0f, 18.0f };
                    g_R.radiusPill   = RectL{ ix + cw - 54.0f, cy - 1.0f, 54.0f, 20.0f };
                    g_R.sliderRadius = RectL{ ix, cy + 19.0f, cw, 18.0f };
                    cy += 43.0f;

                    g_R.rotateLabel  = RectL{ ix, cy, cw - 66.0f, 18.0f };
                    g_R.rotatePill   = RectL{ ix + cw - 60.0f, cy - 1.0f, 60.0f, 20.0f };
                    g_R.sliderAngle  = RectL{ ix, cy + 19.0f, cw, 18.0f };
                    cy += 46.0f;
                } else if (ar.shape == 1) {
                    g_R.rotateLabel  = RectL{ ix, cy, cw - 66.0f, 18.0f };
                    g_R.rotatePill   = RectL{ ix + cw - 60.0f, cy - 1.0f, 60.0f, 20.0f };
                    g_R.sliderAngle  = RectL{ ix, cy + 19.0f, cw, 18.0f };
                    cy += 46.0f;
                } else if (ar.shape == 2) {
                    const float dw = (cw - 12.0f) * 0.25f;
                    for (int i = 0; i < 4; ++i) g_R.gradDir[i] = RectL{ ix + (float)i * (dw + 4.0f), cy, dw, 26.0f };
                    cy += 32.0f;
                    g_R.gradInvert = RectL{ ix, cy, cw, 26.0f };
                    cy += 34.0f;
                } else {
                    const float pw = (cw - 12.0f) / 3.0f;
                    for (int i = 0; i < 3; ++i) g_R.polyQuick[i] = RectL{ ix + (float)i * (pw + 6.0f), cy, pw, 26.0f };
                    cy += 32.0f;
                    g_R.btnPolyPick = RectL{ ix, cy, cw - 96.0f, 26.0f };
                    g_R.polyInfo    = RectL{ ix + cw - 92.0f, cy, 92.0f, 26.0f };
                    cy += 34.0f;
                }
            }

            // ---- Section 3: 范围限定 ----
            g_R.secRangeHdr = RectL{ ix, cy, cw, 26.0f };
            cy += 32.0f;
            if (g_secRangeOpen) {
                g_R.lumaLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
                g_R.lumaPill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
                g_R.sliderLuma = RectL{ ix, cy + 20.0f, cw, 18.0f };
                cy += 46.0f;

                g_R.hueSwitch     = RectL{ ix, cy + 3.0f, 38.0f, 20.0f };
                g_R.hueLabel      = RectL{ ix + 44.0f, cy, 102.0f, 26.0f };
                g_R.hueToggleHit  = RectL{ ix, cy, 146.0f, 26.0f };
                g_R.huePill       = RectL{ ix + cw - 52.0f, cy + 2.0f, 52.0f, 22.0f };
                g_R.btnEyedropper = RectL{ g_R.huePill.x - 58.0f, cy + 2.0f, 52.0f, 22.0f };
                g_R.rainbowBar    = RectL{ ix, cy + 30.0f, cw, 18.0f };
                cy += 56.0f;

                g_R.hueRangeLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
                g_R.hueRangePill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
                g_R.sliderHueRange = RectL{ ix, cy + 20.0f, cw, 18.0f };
                cy += 46.0f;
            }

            // ---- Section 4: 局部调色 ----
            g_R.secColorHdr = RectL{ ix, cy, cw, 26.0f };
            cy += 32.0f;
            if (g_secColorOpen) {
                cy += 22.0f; // subtitle line
                g_R.sliderLcTemp = RectL{ ix, cy + 22.0f, cw, 20.0f };
                cy += 54.0f;
                g_R.sliderLcContrast = RectL{ ix, cy + 22.0f, cw, 20.0f };
                cy += 54.0f;
                g_R.sliderLcSaturation = RectL{ ix, cy + 22.0f, cw, 20.0f };
                cy += 52.0f;
                g_R.btnResetLc = RectL{ ix, cy, cw, 30.0f };
                cy += 38.0f;
            }
        } else if (g_maskTarget == MTARGET_BRUSH) {
            const bool isErase = (g_regionTool == TOOL_BRUSH_ERASE);
            const bool isSdr   = (g_regionTool == TOOL_BRUSH_SDR);
            if (!isErase) {
                g_R.brushToggleHit = RectL{ ix, cy, cw, 28.0f };
                g_R.brushSwitch    = RectL{ ix + cw - 44.0f, cy + 2.0f, 44.0f, 24.0f };
                cy += 36.0f;
            } else {
                g_R.brushToggleHit = RectL{ 0, 0, 0, 0 };
                g_R.brushSwitch    = RectL{ 0, 0, 0, 0 };
                cy += 26.0f;
            }

            g_R.brushSizeLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
            g_R.brushSizePill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
            g_R.sliderBrushSize = RectL{ ix, cy + 20.0f, cw, 20.0f };
            cy += 48.0f;

            g_R.brushFeatherLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
            g_R.brushFeatherPill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
            g_R.sliderBrushFeather = RectL{ ix, cy + 20.0f, cw, 20.0f };
            cy += 48.0f;

            if (g_regionTool == TOOL_BRUSH_HDR) {
                g_R.brushStrengthLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
                g_R.brushStrengthPill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
                g_R.sliderBrushStrength = RectL{ ix, cy + 20.0f, cw, 20.0f };
                cy += 48.0f;

                g_R.brushLumaLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
                g_R.brushLumaPill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
                g_R.sliderBrushLuma = RectL{ ix, cy + 20.0f, cw, 20.0f };
                cy += 50.0f;
            } else if (isSdr) {
                g_R.brushStrengthLabel  = RectL{ ix, cy, cw - 62.0f, 18.0f };
                g_R.brushStrengthPill   = RectL{ ix + cw - 56.0f, cy - 1.0f, 56.0f, 20.0f };
                g_R.sliderBrushStrength = RectL{ ix, cy + 20.0f, cw, 20.0f };
                cy += 52.0f;
            } else {
                cy += 4.0f;
            }

            g_R.btnBrushFullscreen = RectL{ ix, cy, cw, 34.0f };
            cy += 44.0f;
            g_R.brushTipBox = RectL{ ix, cy, cw, 74.0f };
            cy += 82.0f;
        } else { // MTARGET_WAND
            cy += 18.0f; // "填充目标" label
            g_R.wandTargetSeg = RectL{ ix, cy, cw, 28.0f };
            const float hw = (cw - 6.0f) * 0.5f;
            g_R.wandTargetHdr = RectL{ ix + 2.0f, cy + 1.0f, hw, 26.0f };
            g_R.wandTargetSdr = RectL{ ix + 4.0f + hw, cy + 1.0f, hw, 26.0f };
            cy += 36.0f;

            cy += 18.0f; // "匹配范围" label
            g_R.wandScopeSeg    = RectL{ ix, cy, cw, 28.0f };
            g_R.wandScopeContig = RectL{ ix + 2.0f, cy + 1.0f, hw, 26.0f };
            g_R.wandScopeGlobal = RectL{ ix + 4.0f + hw, cy + 1.0f, hw, 26.0f };
            cy += 38.0f;

            g_R.sliderWandTol = RectL{ ix, cy + 22.0f, cw, 20.0f };
            cy += 50.0f;

            g_R.sliderWandFeather = RectL{ ix, cy + 22.0f, cw, 20.0f };
            cy += 52.0f;

            g_R.btnWandFullscreen = RectL{ ix, cy, cw, 34.0f };
            cy += 44.0f;

            g_R.wandTipBox = RectL{ ix, cy, cw, 92.0f };
            cy += 100.0f;
        }
        return (cy + scrollY) - viewTop;
    };

    const float totalH = placeEditBody(0.0f);
    g_inspMaxScrollY = (std::max)(0.0f, totalH - g_R.scrollViewport.h);
    g_inspScrollY = ClampF(g_inspScrollY, 0.0f, g_inspMaxScrollY);
    if (g_inspScrollY > 0.0f) placeEditBody(g_inspScrollY);
}

void ComputeTab01Layout() {
    const float winW = (float)CurrentLogicalW();
    const float footerY = DynFooterY();
    const float availTop = 118.0f;
    const float availH = (std::max)(560.0f, footerY - availTop - 12.0f);
    const bool wide = (winW >= 820.0f);
    g_L.wideMode = wide;

    // ---- Tab 0: HDR Basic ----
    if (!wide) {
        const float cw = ClampF(winW - 40.0f, 440.0f, 680.0f);
        const float cx = std::floor((winW - cw) * 0.5f);
        const float contentH = 228.0f + 12.0f + 148.0f + 12.0f + 126.0f;
        const float yOff = (availH > contentH + 48.0f) ? ClampF((availH - contentH) * 0.26f, 0.0f, 140.0f) : 0.0f;
        const float y0 = availTop + yOff;
        g_L.cardEnhance = RectL{ cx, y0, cw, 228.0f };
        g_L.cardLum     = RectL{ cx, y0 + 240.0f, cw, 148.0f };
        g_L.cardWp      = RectL{ cx, y0 + 400.0f, cw, 126.0f };
        g_L.wpPreview   = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };
    } else {
        const float cw = ClampF(winW - 64.0f, 756.0f, 1520.0f);
        const float cx = std::floor((winW - cw) * 0.5f);
        const float colGap = 18.0f;
        const float leftW = std::floor((cw - colGap) * 0.46f);
        const float rightW = cw - colGap - leftW;
        const float leftX = cx;
        const float rightX = cx + leftW + colGap;

        const float idealPrevW = (std::max)(240.0f, rightW - 32.0f);
        const float idealPrevH = ClampF(idealPrevW * 9.0f / 16.0f, 190.0f, 440.0f);
        const float totalH = ClampF(46.0f + idealPrevH + 118.0f, 444.0f, (std::min)(620.0f, availH - 12.0f));
        const float prevH = (std::max)(150.0f, totalH - 46.0f - 118.0f);
        const float enhH = std::floor((totalH - 14.0f) * 0.605f);
        const float lumH = totalH - 14.0f - enhH;
        const float yOff = ClampF((availH - totalH) * 0.34f, 0.0f, 220.0f);
        const float y0 = availTop + yOff;

        g_L.cardEnhance = RectL{ leftX, y0, leftW, enhH };
        g_L.cardLum     = RectL{ leftX, y0 + enhH + 14.0f, leftW, lumH };
        g_L.cardWp      = RectL{ rightX, y0, rightW, totalH };
        g_L.wpPreview   = RectL{ rightX + 16.0f, y0 + 46.0f, rightW - 32.0f, prevH };
    }

    // Tab 0 child rects computed purely from parent cards
    {
        const RectL& e = g_L.cardEnhance;
        const float ix = e.x + 16.0f;
        const float iw = e.w - 32.0f;
        const float rx = e.x + e.w - 16.0f;
        const float extra = (std::max)(0.0f, e.h - 228.0f);

        g_L.toggleHdr = RectL{ rx - 44.0f, e.y + 48.0f, 44.0f, 24.0f };
        const float segW = (std::min)(252.0f, iw * 0.56f);
        const float segX = rx - segW;
        g_L.presetSeg = RectL{ segX, e.y + 94.0f, segW, 30.0f };
        const float pw = (segW - 6.0f) / 3.0f;
        g_L.preset0 = RectL{ segX + 2.0f, e.y + 96.0f, pw, 26.0f };
        g_L.preset1 = RectL{ segX + 3.0f + pw, e.y + 96.0f, pw, 26.0f };
        g_L.preset2 = RectL{ segX + 4.0f + pw * 2.0f, e.y + 96.0f, segW - 6.0f - pw * 2.0f, 26.0f };

        const float s1Y = e.y + 152.0f + extra * 0.34f;
        const float s2Y = e.y + 196.0f + extra * 0.72f;
        g_L.sliderContrast = RectL{ ix, s1Y, iw, 22.0f };
        g_L.sliderSat      = RectL{ ix, s2Y, iw, 22.0f };
    }
    {
        const RectL& l = g_L.cardLum;
        const float ix = l.x + 16.0f;
        const float iw = l.w - 32.0f;
        const float rx = l.x + l.w - 16.0f;
        const float extra = (std::max)(0.0f, l.h - 148.0f);

        const float r1Y = l.y + 38.0f + extra * 0.22f;
        const float r2Y = l.y + 92.0f + extra * 0.64f;
        g_L.autoMg     = RectL{ rx - 74.0f - 8.0f - 52.0f, r1Y, 52.0f, 22.0f };
        g_L.sliderMg   = RectL{ ix, r1Y + 26.0f, iw, 22.0f };
        g_L.autoPeak   = RectL{ rx - 74.0f - 8.0f - 52.0f, r2Y, 52.0f, 22.0f };
        g_L.sliderPeak = RectL{ ix, r2Y + 26.0f, iw, 22.0f };
    }
    {
        const RectL& w = g_L.cardWp;
        const float ix = w.x + 16.0f;
        const float iw = w.w - 32.0f;
        const float rx = w.x + w.w - 16.0f;

        g_L.btnRefreshWp = RectL{ rx - 50.0f, w.y + 12.0f, 50.0f, 22.0f };
        const float infoTop = (g_L.wpPreview.h > 0.0f) ? (g_L.wpPreview.y + g_L.wpPreview.h + 12.0f) : (w.y + 40.0f);
        g_L.toggleWpHdr = RectL{ rx - 44.0f, infoTop + 8.0f, 44.0f, 24.0f };
        const float btnY = w.y + w.h - 38.0f;
        const float saveW = wide ? std::floor((iw - 8.0f) * 0.58f) : 154.0f;
        const float clearW = wide ? (iw - 8.0f - saveW) : 110.0f;
        g_L.btnSaveProf  = RectL{ ix, btnY, saveW, 26.0f };
        g_L.btnClearProf = RectL{ ix + saveW + 8.0f, btnY, clearW, 26.0f };
    }

    // ---- Tab 1: Post-Processing ----
    if (!wide) {
        const float cw = ClampF(winW - 40.0f, 440.0f, 680.0f);
        const float cx = std::floor((winW - cw) * 0.5f);
        const float contentH = 568.0f;
        const float yOff = (availH > contentH + 40.0f) ? ClampF((availH - contentH) * 0.24f, 0.0f, 120.0f) : 0.0f;
        const float y0 = availTop + yOff;

        g_L.cardPostMaster = RectL{ cx, y0, cw, 96.0f };
        g_L.cardPostGrade  = RectL{ cx, y0 + 108.0f, cw, 246.0f };
        g_L.cardPostLut    = RectL{ cx, y0 + 366.0f, cw, 160.0f };
        g_L.cardPostCurve  = RectL{ cx, y0 + 108.0f, cw, 206.0f };
        g_L.cardPostWb     = RectL{ cx, y0 + 322.0f, cw, 110.0f };
        g_L.cardPostBloom  = RectL{ cx, y0 + 440.0f, cw, 128.0f };
    } else {
        const float cw = ClampF(winW - 64.0f, 756.0f, 1520.0f);
        const float cx = std::floor((winW - cw) * 0.5f);
        const float colGap = 18.0f;
        const float leftW = std::floor((cw - colGap) * 0.50f);
        const float rightW = cw - colGap - leftW;
        const float leftX = cx;
        const float rightX = cx + leftW + colGap;

        const float masterH = 78.0f;
        const float baseColH = 508.0f;
        const float baseTotalH = masterH + 14.0f + baseColH;
        const float vGrow = ClampF((availH - baseTotalH) * 0.35f, 0.0f, 130.0f);
        const float totalH = baseTotalH + vGrow;
        const float yOff = ClampF((availH - totalH) * 0.32f, 0.0f, 200.0f);
        const float y0 = availTop + yOff;
        const float colY = y0 + masterH + 14.0f;
        const float colH = baseColH + vGrow;

        g_L.cardPostMaster = RectL{ cx, y0, cw, masterH };

        const float gradeH = 304.0f + std::floor(vGrow * 0.62f);
        const float lutH   = colH - 14.0f - gradeH;
        g_L.cardPostGrade  = RectL{ leftX, colY, leftW, gradeH };
        g_L.cardPostLut    = RectL{ leftX, colY + gradeH + 14.0f, leftW, lutH };

        const float wbH    = 122.0f;
        const float bloomH = 148.0f;
        const float curveH = colH - 14.0f - wbH - 14.0f - bloomH;
        g_L.cardPostCurve  = RectL{ rightX, colY, rightW, curveH };
        g_L.cardPostWb     = RectL{ rightX, colY + curveH + 14.0f, rightW, wbH };
        g_L.cardPostBloom  = RectL{ rightX, colY + curveH + 14.0f + wbH + 14.0f, rightW, bloomH };
    }

    // Tab 1 child rects computed purely from parent cards
    {
        const RectL& m = g_L.cardPostMaster;
        const float rx = m.x + m.w - 16.0f;
        if (!wide) {
            g_L.btnResetPost = RectL{ rx - 72.0f, m.y + 12.0f, 72.0f, 22.0f };
            g_L.togglePost   = RectL{ rx - 44.0f, m.y + 52.0f, 44.0f, 24.0f };
            const float segW = 176.0f;
            const float segX = (std::min)(m.x + 128.0f, g_L.btnResetPost.x - segW - 10.0f);
            g_L.postSubSeg   = RectL{ segX, m.y + 12.0f, segW, 24.0f };
            g_L.postSubBasic = RectL{ segX + 2.0f, m.y + 13.0f, 84.0f, 22.0f };
            g_L.postSubPro   = RectL{ segX + 88.0f, m.y + 13.0f, 86.0f, 22.0f };
        } else {
            g_L.togglePost   = RectL{ rx - 44.0f, m.y + 26.0f, 44.0f, 24.0f };
            g_L.btnResetPost = RectL{ g_L.togglePost.x - 16.0f - 82.0f, m.y + 26.0f, 82.0f, 24.0f };
            g_L.postSubSeg   = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };
            g_L.postSubBasic = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };
            g_L.postSubPro   = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };
        }
    }
    {
        const RectL& g = g_L.cardPostGrade;
        const float ix = g.x + 16.0f;
        const float iw = g.w - 32.0f;
        const float rx = g.x + g.w - 16.0f;
        const float extra = (std::max)(0.0f, g.h - 246.0f);

        const float y1 = g.y + 68.0f + extra * 0.16f;
        const float y2 = g.y + 136.0f + extra * 0.48f;
        const float y3 = g.y + 206.0f + extra * 0.80f;
        g_L.sliderRolloff  = RectL{ ix, y1, iw, 22.0f };
        g_L.sliderShadow   = RectL{ ix, y2, iw, 22.0f };
        g_L.toggleSkin     = RectL{ rx - 58.0f - 8.0f - 78.0f, y3 - 28.0f, 78.0f, 22.0f };
        g_L.sliderVibrance = RectL{ ix, y3, iw, 22.0f };
    }
    {
        const RectL& l = g_L.cardPostLut;
        const float ix = l.x + 16.0f;
        const float iw = l.w - 32.0f;
        const float rx = l.x + l.w - 16.0f;
        const float extra = (std::max)(0.0f, l.h - 160.0f);

        const float boxY = l.y + 42.0f + extra * 0.18f;
        g_L.lutBox       = RectL{ ix, boxY, iw, 36.0f };
        g_L.btnClearLut  = RectL{ rx - 6.0f - 52.0f, boxY + 5.0f, 52.0f, 26.0f };
        g_L.btnPickLut   = RectL{ g_L.btnClearLut.x - 6.0f - 82.0f, boxY + 5.0f, 82.0f, 26.0f };
        g_L.sliderLutStr = RectL{ ix, l.y + 120.0f + extra * 0.65f, iw, 22.0f };
    }
    {
        const RectL& c = g_L.cardPostCurve;
        const float ix = c.x + 16.0f;
        const float iw = c.w - 32.0f;
        const float rx = c.x + c.w - 16.0f;

        g_L.curveToggle = RectL{ rx - 44.0f, c.y + 9.0f, 44.0f, 22.0f };
        const float gap = 6.0f;
        const float chipW = (iw - gap * 3.0f) * 0.25f;
        for (int i = 0; i < 4; ++i) {
            g_L.curveChip[i] = RectL{ ix + (chipW + gap) * (float)i, c.y + 36.0f, chipW, 22.0f };
        }
        const float graphTop = c.y + 66.0f;
        const float graphBot = c.y + c.h - 24.0f;
        g_L.curveGraph = RectL{ ix + 10.0f, graphTop, iw - 20.0f, (std::max)(80.0f, graphBot - graphTop) };
    }
    {
        const RectL& wb = g_L.cardPostWb;
        const float ix = wb.x + 16.0f;
        const float iw = wb.w - 32.0f;
        const float extra = (std::max)(0.0f, wb.h - 110.0f);
        g_L.sliderWbTemp = RectL{ ix, wb.y + 50.0f + extra * 0.25f, iw, 16.0f };
        g_L.sliderWbTint = RectL{ ix, wb.y + 88.0f + extra * 0.65f, iw, 16.0f };
    }
    {
        const RectL& bl = g_L.cardPostBloom;
        const float ix = bl.x + 16.0f;
        const float iw = bl.w - 32.0f;
        const float extra = (std::max)(0.0f, bl.h - 128.0f);
        g_L.sliderBloomStrength  = RectL{ ix, bl.y + 52.0f + extra * 0.12f, iw, 14.0f };
        g_L.sliderBloomThreshold = RectL{ ix, bl.y + 82.0f + extra * 0.45f, iw, 14.0f };
        g_L.sliderBloomRadius    = RectL{ ix, bl.y + 110.0f + extra * 0.80f, iw, 14.0f };
    }
}

void ComputeStudioLayout() {
    const float winW = (float)CurrentLogicalW();
    const float footerY = DynFooterY();
    const float topY = 114.0f;
    const float bodyH = (std::max)(360.0f, footerY - topY - 10.0f);

    // Right column stays at a comfortable fixed-feel inspector width; left
    // canvas column absorbs all extra width and height as the user resizes.
    const float rightW = ClampF(winW * 0.30f, 312.0f, 420.0f);
    const float rightX = winW - 20.0f - rightW;
    const float leftX  = 20.0f;
    const float leftW  = (std::max)(340.0f, rightX - leftX - 12.0f);

    // ---- Left Column: Pure Giant 16:9 Live Canvas Workspace ----
    g_R.cardCanvas   = RectL{ leftX, topY, leftW, bodyH };
    g_R.canvasHeader = RectL{ leftX + 12.0f, topY + 8.0f, leftW - 24.0f, 24.0f };

    const float actionY = topY + bodyH - 38.0f;
    const float availX = leftX + 12.0f;
    const float availY = topY + 38.0f;
    const float availW = (std::max)(160.0f, leftW - 24.0f);
    const float availH = (std::max)(90.0f, actionY - 10.0f - availY);
    const float aspect = 16.0f / 9.0f;
    float cvW = availW;
    float cvH = cvW / aspect;
    if (cvH > availH) {
        cvH = availH;
        cvW = cvH * aspect;
    }
    g_R.regionCanvas = RectL{
        availX + (availW - cvW) * 0.5f,
        availY + (availH - cvH) * 0.5f,
        cvW,
        cvH
    };

    // Bottom canvas action strip (6 evenly proportioned buttons, zero clipping)
    const float gap = 6.0f;
    const float actW = leftW - 24.0f - gap * 5.0f;
    const float weights[6] = { 1.45f, 0.95f, 1.00f, 1.00f, 1.00f, 1.15f };
    const float wSum = 6.55f;
    RectL* actRects[6] = {
        &g_R.btnScreenDraw, &g_R.btnGrabDesktop, &g_R.chipShowBg,
        &g_R.chipShowOverlay, &g_R.chipBorder, &g_R.btnResetRegion
    };
    float ax = leftX + 12.0f;
    for (int i = 0; i < 6; ++i) {
        float bw = (i == 5) ? (leftX + leftW - 12.0f - ax) : std::floor(actW * (weights[i] / wSum));
        *actRects[i] = RectL{ ax, actionY, bw, 28.0f };
        ax += bw + gap;
    }

    // ---- Right Column Card 1: Master Switch & Default Background ----
    g_R.cardMaster   = RectL{ rightX, topY, rightW, 96.0f };
    g_R.toggleRegion = RectL{ rightX + rightW - 58.0f, topY + 10.0f, 44.0f, 24.0f };
    const float mIx = rightX + 14.0f;
    const float mIw = rightW - 28.0f;
    g_R.baseSeg = RectL{ mIx, topY + 58.0f, mIw, 28.0f };
    const float half = (mIw - 6.0f) * 0.5f;
    g_R.baseSdr = RectL{ mIx + 2.0f, topY + 60.0f, half, 24.0f };
    g_R.baseHdr = RectL{ mIx + 4.0f + half, topY + 60.0f, half, 24.0f };

    // ---- Right Column Card 2: Hierarchical Two-Level Mask Panel ----
    const float inspY = topY + 104.0f;
    const float inspH = (std::max)(240.0f, bodyH - 104.0f);
    g_R.cardInspector = RectL{ rightX, inspY, rightW, inspH };
    LayoutTab2Inner(rightX, rightW, inspY, inspH);
}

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

    if (g_activeTab == 0) {
        ComputeTab01Layout();
        if (g_L.toggleHdr.Contains(lx, ly)) return CTL_TOGGLE_HDR;
        if (g_L.preset0.Contains(lx, ly)) return CTL_PRESET_0;
        if (g_L.preset1.Contains(lx, ly)) return CTL_PRESET_1;
        if (g_L.preset2.Contains(lx, ly)) return CTL_PRESET_2;
        if (g_L.sliderContrast.Contains(lx, ly)) return CTL_SLIDER_CONTRAST;
        if (g_L.sliderSat.Contains(lx, ly)) return CTL_SLIDER_SAT;
        if (g_L.autoMg.Contains(lx, ly)) return CTL_AUTO_MG;
        if (!g_cfg.middleGrayAuto && g_L.sliderMg.Contains(lx, ly)) return CTL_SLIDER_MG;
        if (g_L.autoPeak.Contains(lx, ly)) return CTL_AUTO_PEAK;
        if (!g_cfg.peakAuto && g_L.sliderPeak.Contains(lx, ly)) return CTL_SLIDER_PEAK;
        if (g_L.btnRefreshWp.Contains(lx, ly)) return CTL_BTN_REFRESH_WP;
        if (!g_wpId.empty() && g_L.toggleWpHdr.Contains(lx, ly)) return CTL_TOGGLE_WP_HDR;
        if (!g_wpId.empty() && g_L.btnSaveProf.Contains(lx, ly)) return CTL_BTN_SAVE_PROFILE;
        if (g_wpHasProfile && g_L.btnClearProf.Contains(lx, ly)) return CTL_BTN_CLEAR_PROFILE;
    } else if (g_activeTab == 1) {
        ComputeTab01Layout();
        if (g_L.btnResetPost.Contains(lx, ly)) return CTL_BTN_RESET_POST;
        if (g_L.togglePost.Contains(lx, ly)) return CTL_TOGGLE_POST;
        if (!g_L.wideMode) {
            if (g_L.postSubBasic.Contains(lx, ly)) return CTL_POST_SUB_BASIC;
            if (g_L.postSubPro.Contains(lx, ly)) return CTL_POST_SUB_PRO;
        }
        if (g_L.wideMode || g_postSubTab == 0) {
            if (g_L.sliderRolloff.Contains(lx, ly)) return CTL_SLIDER_ROLLOFF;
            if (g_L.sliderShadow.Contains(lx, ly)) return CTL_SLIDER_SHADOW;
            if (g_L.toggleSkin.Contains(lx, ly)) return CTL_TOGGLE_SKIN;
            if (g_L.sliderVibrance.Contains(lx, ly)) return CTL_SLIDER_VIBRANCE;
            if (g_L.btnPickLut.Contains(lx, ly)) return CTL_BTN_PICK_LUT;
            if (!g_cfg.lutPath.empty() && g_L.btnClearLut.Contains(lx, ly)) return CTL_BTN_CLEAR_LUT;
            if (!g_cfg.lutPath.empty() && g_L.sliderLutStr.Contains(lx, ly)) return CTL_SLIDER_LUT_STR;
        }
        if (g_L.wideMode || g_postSubTab == 1) {
            if (g_L.curveToggle.Contains(lx, ly)) return CTL_CURVE_TOGGLE;
            for (int i = 0; i < 4; i++) {
                if (g_L.curveChip[i].Contains(lx, ly)) return (ControlId)(CTL_CURVE_PRESET_0 + i);
            }
            if (g_L.curveGraph.Contains(lx, ly)) return CTL_CURVE_GRAPH;
            if (g_L.sliderWbTemp.Contains(lx, ly)) return CTL_SLIDER_WB_TEMP;
            if (g_L.sliderWbTint.Contains(lx, ly)) return CTL_SLIDER_WB_TINT;
            if (g_L.sliderBloomStrength.Contains(lx, ly)) return CTL_SLIDER_BLOOM_STRENGTH;
            if (g_L.sliderBloomThreshold.Contains(lx, ly)) return CTL_SLIDER_BLOOM_THRESHOLD;
            if (g_L.sliderBloomRadius.Contains(lx, ly)) return CTL_SLIDER_BLOOM_RADIUS;
        }
    } else {
        ComputeStudioLayout();

        // Floating popover menus always sit on top and intercept clicks first.
        if (g_createMenuMode == CMENU_NEW_MASK) {
            for (int i = 0; i < 8; ++i) {
                if (g_R.createMenuItem[i].Contains(lx, ly)) return (ControlId)(CTL_CMENU_BRUSH + i);
            }
            if (g_R.popoverBox.Contains(lx, ly)) return CTL_NONE;
            if (g_R.btnCreateMask.Contains(lx, ly)) return CTL_BTN_CREATE_MASK;
            return CTL_POPOVER_DISMISS;
        }
        if (g_createMenuMode == CMENU_CHANGE_SHAPE) {
            for (int i = 0; i < 4; ++i) {
                if (g_R.shapeMenuItem[i].Contains(lx, ly)) return (ControlId)(CTL_SMENU_RECT + i);
            }
            if (g_R.popoverBox.Contains(lx, ly)) return CTL_NONE;
            if (g_R.btnShapeMenu.Contains(lx, ly)) return CTL_BTN_SHAPE_MENU;
            return CTL_POPOVER_DISMISS;
        }

        // Left Column: Giant Canvas & Bottom Action Bar
        if (g_R.regionCanvas.Contains(lx, ly)) return CTL_CANVAS;
        if (g_R.btnScreenDraw.Contains(lx, ly)) return CTL_BTN_SCREEN_DRAW;
        if (g_R.btnGrabDesktop.Contains(lx, ly)) return CTL_BTN_GRAB_DESKTOP;
        if (g_R.chipShowBg.Contains(lx, ly)) return CTL_CHIP_SHOW_BG;
        if (g_R.chipShowOverlay.Contains(lx, ly)) return CTL_CHIP_SHOW_OVERLAY;
        if (g_R.chipBorder.Contains(lx, ly)) return CTL_REG_BORDER;
        if (g_R.btnResetRegion.Contains(lx, ly)) return CTL_BTN_RESET_REGION;

        // Right Card 1: Master Switch & Default Background
        if (g_R.toggleRegion.Contains(lx, ly)) return CTL_TOGGLE_REGION;
        if (g_R.baseSdr.Contains(lx, ly)) return CTL_REG_BASE_SDR;
        if (g_R.baseHdr.Contains(lx, ly)) return CTL_REG_BASE_HDR;

        // Right Card 2: Two-Level Hierarchical Mask Panel
        const bool inView = g_R.scrollViewport.Contains(lx, ly);
        if (g_regionView == RVIEW_MASK_LIST) {
            if (g_R.btnCreateMask.Contains(lx, ly)) return CTL_BTN_CREATE_MASK;
            const int n = (std::min)(RegionCount(), (int)g_cfg.regions.size());
            if (n > 0 && n < kMaxRegions && g_R.btnDupLayer.Contains(lx, ly)) return CTL_BTN_DUP_LAYER;
            if (n > 1 && g_activeRegion < n - 1 && g_R.btnLayerUp.Contains(lx, ly)) return CTL_BTN_LAYER_UP;
            if (n > 1 && g_activeRegion > 0 && g_R.btnLayerDown.Contains(lx, ly)) return CTL_BTN_LAYER_DOWN;
            if (n > 0 && g_R.btnDelLayer.Contains(lx, ly)) return CTL_BTN_DEL_LAYER;

            if (inView) {
                for (int i = 0; i < n; ++i) {
                    if (g_R.layerDel[i].Contains(lx, ly))  return (ControlId)(CTL_LAYER_DEL_0 + i);
                    if (g_R.layerEye[i].Contains(lx, ly))  return (ControlId)(CTL_LAYER_EYE_0 + i);
                    if (g_R.layerEdit[i].Contains(lx, ly)) return (ControlId)(CTL_LAYER_EDIT_0 + i);
                    if (g_R.layerRow[i].Contains(lx, ly))  return (ControlId)(CTL_LAYER_0 + i);
                }
                if (g_R.brushDel.Contains(lx, ly))  return CTL_BRUSH_DEL;
                if (g_R.brushEye.Contains(lx, ly))  return CTL_BRUSH_EYE;
                if (g_R.brushEdit.Contains(lx, ly)) return CTL_BRUSH_EDIT;
                if (g_R.brushRow.Contains(lx, ly))  return CTL_BRUSH_ROW;
            }
        } else {
            // Level 2 Sticky Header
            if (g_R.btnBackMasks.Contains(lx, ly)) return CTL_BTN_BACK_MASKS;
            if (g_maskTarget == MTARGET_LAYER) {
                if (g_cfg.regions.empty()) return CTL_NONE;
                if (g_R.chkInvert.Contains(lx, ly))     return CTL_TOGGLE_INVERT;
                if (g_R.btnResetLayer.Contains(lx, ly)) return CTL_BTN_RESET_LAYER;
                if (g_R.btnShapeMenu.Contains(lx, ly))  return CTL_BTN_SHAPE_MENU;
                if (g_R.btnEditEye.Contains(lx, ly))    return CTL_EDIT_EYE;
                if (inView) {
                    ClampActiveRegion();
                    const HdrRegion& a = g_cfg.regions[g_activeRegion];
                    if (g_R.secEffectHdr.Contains(lx, ly)) return CTL_SEC_EFFECT;
                    if (g_R.secShapeHdr.Contains(lx, ly))  return CTL_SEC_SHAPE;
                    if (g_R.secRangeHdr.Contains(lx, ly))  return CTL_SEC_RANGE;
                    if (g_R.secColorHdr.Contains(lx, ly))  return CTL_SEC_COLOR;

                    if (g_secEffectOpen) {
                        for (int i = 0; i < 3; ++i) {
                            if (g_R.modeOpt[i].Contains(lx, ly)) return (ControlId)(CTL_MODE_0 + i);
                        }
                        if (g_R.sliderStrength.Contains(lx, ly)) return CTL_SLIDER_STRENGTH;
                        if (g_R.sliderFeather.Contains(lx, ly))  return CTL_SLIDER_FEATHER;
                    }
                    if (g_secShapeOpen) {
                        if (a.shape == 0) {
                            if (g_R.sliderRadius.Contains(lx, ly)) return CTL_SLIDER_RADIUS;
                            if (g_R.sliderAngle.Contains(lx, ly))  return CTL_SLIDER_ANGLE;
                        } else if (a.shape == 1) {
                            if (g_R.sliderAngle.Contains(lx, ly))  return CTL_SLIDER_ANGLE;
                        } else if (a.shape == 2) {
                            for (int i = 0; i < 4; ++i) {
                                if (g_R.gradDir[i].Contains(lx, ly)) return (ControlId)(CTL_GRAD_UP + i);
                            }
                            if (g_R.gradInvert.Contains(lx, ly)) return CTL_GRAD_INVERT;
                        } else if (a.shape == 3) {
                            for (int i = 0; i < 3; ++i) {
                                if (g_R.polyQuick[i].Contains(lx, ly)) return (ControlId)(CTL_POLY_TRI + i);
                            }
                            if (g_R.btnPolyPick.Contains(lx, ly)) return CTL_BTN_POLY_PICK;
                        }
                    }
                    if (g_secRangeOpen) {
                        if (g_R.sliderLuma.Contains(lx, ly))     return CTL_SLIDER_LUMA;
                        if (g_R.btnEyedropper.Contains(lx, ly))  return CTL_BTN_EYEDROPPER;
                        if (g_R.hueToggleHit.Contains(lx, ly))   return CTL_TOGGLE_HUE;
                        if (g_R.rainbowBar.Contains(lx, ly))     return CTL_SLIDER_HUE_CENTER;
                        if (g_R.sliderHueRange.Contains(lx, ly)) return CTL_SLIDER_HUE_RANGE;
                    }
                    if (g_secColorOpen) {
                        if (g_R.sliderLcTemp.Contains(lx, ly))       return CTL_SLIDER_REG_TEMP;
                        if (g_R.sliderLcContrast.Contains(lx, ly))   return CTL_SLIDER_REG_CONTRAST;
                        if (g_R.sliderLcSaturation.Contains(lx, ly)) return CTL_SLIDER_REG_SATURATION;
                        if (g_R.btnResetLc.Contains(lx, ly))         return CTL_BTN_RESET_REG_COLOR;
                    }
                }
            } else if (g_maskTarget == MTARGET_BRUSH) {
                if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
                if (g_regionTool != TOOL_BRUSH_ERASE && g_R.btnClearChannel.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_CHANNEL;
                for (int i = 0; i < 3; ++i) {
                    if (g_R.brushModeOpt[i].Contains(lx, ly)) return (ControlId)(CTL_BRUSH_MODE_0 + i);
                }
                if (inView) {
                    if (g_regionTool != TOOL_BRUSH_ERASE && g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
                    if (g_R.sliderBrushSize.Contains(lx, ly))    return CTL_SLIDER_BRUSH_SIZE;
                    if (g_R.sliderBrushFeather.Contains(lx, ly)) return CTL_SLIDER_BRUSH_FEATHER;
                    if (g_regionTool == TOOL_BRUSH_HDR) {
                        if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_STRENGTH;
                        if (g_R.sliderBrushLuma.Contains(lx, ly))     return CTL_SLIDER_BRUSH_LUMA;
                    } else if (g_regionTool == TOOL_BRUSH_SDR) {
                        if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_EXCLUDE;
                    }
                    if (g_R.btnBrushFullscreen.Contains(lx, ly)) return CTL_BTN_FULLSCREEN_BRUSH;
                }
            } else { // MTARGET_WAND
                if (!g_canvasMaskUndo.empty() && g_R.btnWandUndo.Contains(lx, ly)) return CTL_BTN_WAND_UNDO;
                if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
                if (g_R.btnSwitchBrushWand.Contains(lx, ly)) return CTL_BTN_SWITCH_TO_BRUSH;
                if (g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
                if (inView) {
                    if (g_R.wandTargetHdr.Contains(lx, ly))      return CTL_WAND_TARGET_HDR;
                    if (g_R.wandTargetSdr.Contains(lx, ly))      return CTL_WAND_TARGET_SDR;
                    if (g_R.wandScopeContig.Contains(lx, ly))    return CTL_WAND_CONTIGUOUS;
                    if (g_R.wandScopeGlobal.Contains(lx, ly))    return CTL_WAND_GLOBAL;
                    if (g_R.sliderWandTol.Contains(lx, ly))      return CTL_SLIDER_WAND_TOL;
                    if (g_R.sliderWandFeather.Contains(lx, ly))  return CTL_SLIDER_WAND_FEATHER;
                    if (g_R.btnWandFullscreen.Contains(lx, ly))  return CTL_BTN_WAND_FULLSCREEN;
                }
            }
        }
    }

    if (DynFooterRepairRect().Contains(lx, ly)) return CTL_BTN_REPAIR;
    if (DynFooterSaveRect().Contains(lx, ly)) return CTL_BTN_SAVE;
    if (DynFooterCloseRect().Contains(lx, ly)) return CTL_BTN_CLOSE;
    return CTL_NONE;
}

static bool IsUiOnlySlider(ControlId ctl) {
    return ctl == CTL_SLIDER_WAND_TOL || ctl == CTL_SLIDER_WAND_FEATHER
        || ctl == CTL_SLIDER_BRUSH_SIZE || ctl == CTL_SLIDER_BRUSH_FEATHER;
}

// `lx` must be in the coordinate space of the slider's own Layout rect
// (callers use SliderInputX() for that).
void UpdateSliderFromX(ControlId ctl, float lx, bool liveSave) {
    auto frac = [&](const RectL& r) {
        float pad = 8.0f;
        float t = (lx - (r.x + pad)) / (r.w - pad * 2.0f);
        return (std::max)(0.0f, (std::min)(1.0f, t));
    };
    bool changed = false;
    auto setI = [&](int& dst, int v) {
        if (dst != v) { dst = v; changed = true; }
    };
    auto setD = [&](double& dst, double v) {
        if (std::fabs(dst - v) > 1e-9) { dst = v; changed = true; }
    };
    auto setB = [&](bool& dst, bool v) {
        if (dst != v) { dst = v; changed = true; }
    };

    if (ctl == CTL_SLIDER_CONTRAST) {
        int v = (int)std::round(frac(g_L.sliderContrast) * 200.0f);
        setD(g_cfg.contrast, v / 200.0);
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_SAT) {
        int v = (int)std::round(frac(g_L.sliderSat) * 200.0f);
        setD(g_cfg.saturation, v / 200.0);
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_MG) {
        setI(g_cfg.middleGrayNits, ClampI((int)std::round(10.0f + frac(g_L.sliderMg) * 90.0f), 10, 100));
    } else if (ctl == CTL_SLIDER_PEAK) {
        int raw = (int)std::round(400.0f + frac(g_L.sliderPeak) * 1600.0f);
        raw = ((raw + 5) / 10) * 10;
        setI(g_cfg.peakNits, ClampI(raw, 400, 2000));
    } else if (ctl == CTL_SLIDER_ROLLOFF) {
        setI(g_cfg.highlightRolloff, ClampI((int)std::round(frac(g_L.sliderRolloff) * 100.0f), 0, 100));
        if (g_cfg.highlightRolloff > 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_SHADOW) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderShadow) * 100.0f), -50, 50);
        if (std::abs(v) <= 2) v = 0;
        setI(g_cfg.shadowLift, v);
        if (v != 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_VIBRANCE) {
        int v = ClampI((int)std::round(-100.0f + frac(g_L.sliderVibrance) * 200.0f), -100, 100);
        if (std::abs(v) <= 3) v = 0;
        setI(g_cfg.vibrance, v);
        if (v != 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_LUT_STR) {
        setI(g_cfg.lutStrength, ClampI((int)std::round(frac(g_L.sliderLutStr) * 100.0f), 0, 100));
    } else if (ctl == CTL_SLIDER_WB_TEMP) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        setI(g_cfg.whiteBalanceTemp, v);
        if (v != 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_WB_TINT) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTint) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        setI(g_cfg.whiteBalanceTint, v);
        if (v != 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_BLOOM_STRENGTH) {
        setI(g_cfg.bloomStrength, ClampI((int)std::round(frac(g_L.sliderBloomStrength) * 100.0f), 0, 100));
        if (g_cfg.bloomStrength > 0) setB(g_cfg.postEnabled, true);
    } else if (ctl == CTL_SLIDER_BLOOM_THRESHOLD) {
        setI(g_cfg.bloomThreshold, ClampI((int)std::round(100.0f + frac(g_L.sliderBloomThreshold) * 200.0f), 100, 300));
    } else if (ctl == CTL_SLIDER_BLOOM_RADIUS) {
        setI(g_cfg.bloomRadius, ClampI((int)std::round(10.0f + frac(g_L.sliderBloomRadius) * 90.0f), 10, 100));
    } else if (ctl == CTL_SLIDER_STRENGTH) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        int mx = (int)MaxRegionStrength(a.mode);
        setD(a.strength, (double)ClampI((int)std::round(frac(g_R.sliderStrength) * (float)mx), 0, mx));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_FEATHER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        setD(g_cfg.regions[g_activeRegion].feather, (double)ClampI((int)std::round(frac(g_R.sliderFeather) * 20.0f), 0, 20));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_RADIUS) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        setD(g_cfg.regions[g_activeRegion].radius, (double)ClampI((int)std::round(frac(g_R.sliderRadius) * 100.0f), 0, 100));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_ANGLE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        int ang = ClampI((int)std::round(-180.0f + frac(g_R.sliderAngle) * 360.0f), -180, 180);
        if (std::abs(ang) <= 3) ang = 0; // Gentle snap to 0°
        setD(a.angle, (double)ang);
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_LUMA) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        setD(g_cfg.regions[g_activeRegion].lumaMin, (double)ClampI((int)std::round(frac(g_R.sliderLuma) * 95.0f), 0, 95));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_HUE_CENTER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        setD(g_cfg.regions[g_activeRegion].hueCenter, (double)ClampI((int)std::round(frac(g_R.rainbowBar) * 360.0f), 0, 360));
        setB(g_cfg.regions[g_activeRegion].hueEnabled, true); // dragging rainbow bar auto-enables hue lock
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_HUE_RANGE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        setD(g_cfg.regions[g_activeRegion].hueRange, (double)ClampI((int)std::round(5.0f + frac(g_R.sliderHueRange) * 85.0f), 5, 90));
        setB(g_cfg.regions[g_activeRegion].hueEnabled, true);
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_BRUSH_SIZE) {
        g_brushRadius = ClampI((int)std::round(4.0f + frac(g_R.sliderBrushSize) * 116.0f), 4, 120);
    } else if (ctl == CTL_SLIDER_BRUSH_FEATHER) {
        g_brushFeather = ClampI((int)std::round(frac(g_R.sliderBrushFeather) * 100.0f), 0, 100);
    } else if (ctl == CTL_SLIDER_BRUSH_STRENGTH) {
        setI(g_cfg.regionBrushStrength, ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 150.0f), 0, 150));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_BRUSH_LUMA) {
        setI(g_cfg.regionBrushLumaMin, ClampI((int)std::round(frac(g_R.sliderBrushLuma) * 95.0f), 0, 95));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_WAND_TOL) {
        g_wandTolerance = ClampI((int)std::round(5.0f + frac(g_R.sliderWandTol) * 55.0f), 5, 60);
    } else if (ctl == CTL_SLIDER_WAND_FEATHER) {
        g_wandFeather = ClampI((int)std::round(frac(g_R.sliderWandFeather) * 4.0f), 0, 4);
    } else if (ctl == CTL_SLIDER_BRUSH_EXCLUDE) {
        setI(g_cfg.regionBrushExcludeStrength, ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 100.0f), 0, 100));
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_REG_TEMP) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        setI(g_cfg.regions[g_activeRegion].temp, v);
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_REG_CONTRAST) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcContrast) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        setI(g_cfg.regions[g_activeRegion].contrast, v);
        setB(g_cfg.regionEnabled, true);
    } else if (ctl == CTL_SLIDER_REG_SATURATION) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcSaturation) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        setI(g_cfg.regions[g_activeRegion].saturation, v);
        setB(g_cfg.regionEnabled, true);
    }

    if (liveSave && changed && !IsUiOnlySlider(ctl)) {
        DWORD now = GetTickCount();
        if (g_lastDragSave == 0 || (DWORD)(now - g_lastDragSave) >= 25) {
            g_lastDragSave = now;
            SaveCurrentSettings();
        }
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
    const double clamped = ClampD(y, lo, hi);
    const bool changed = (std::fabs(g_cfg.curvePoints[g_curveDragPoint] - clamped) > 1e-6)
        || !g_cfg.curveEnabled || !g_cfg.postEnabled;
    g_cfg.curvePoints[g_curveDragPoint] = clamped;
    g_cfg.curveEnabled = true;
    g_cfg.postEnabled = true;
    if (changed) {
        DWORD now = GetTickCount();
        if (g_lastDragSave == 0 || (DWORD)(now - g_lastDragSave) >= 25) {
            g_lastDragSave = now;
            SaveCurrentSettings();
        }
    }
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

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        if (mmi) {
            const float minW = (g_activeTab == 2) ? 780.0f : 480.0f;
            const float minH = ((g_activeTab == 2) ? 620.0f : 748.0f) + (g_multiMon ? 38.0f : 0.0f);
            DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
            if (style == 0) style = WS_OVERLAPPEDWINDOW;
            RECT wr = { 0, 0, SI(minW), SI(minH) };
            AdjustWindowRectForDpi(&wr, style, FALSE, 0, g_dpi);
            mmi->ptMinTrackSize.x = wr.right - wr.left;
            mmi->ptMinTrackSize.y = wr.bottom - wr.top;
        }
        return 0;
    }

    case WM_SIZE: {
        if (wp != SIZE_MINIMIZED) {
            const int cw = LOWORD(lp);
            const int ch = HIWORD(lp);
            if (cw > 0 && ch > 0) {
                g_clientLogW = U(cw);
                g_clientLogH = U(ch);
                if (!g_animActive && wp == SIZE_RESTORED) {
                    const int baseH = (int)std::lround(g_clientLogH - (g_multiMon ? 38.0f : 0.0f));
                    if (g_activeTab == 2) {
                        g_uiPrefs.wideW = (int)std::lround(g_clientLogW);
                        g_uiPrefs.wideH = baseH;
                    } else {
                        g_uiPrefs.narrowW = (int)std::lround(g_clientLogW);
                        g_uiPrefs.narrowH = baseH;
                    }
                    SanitizePanelUiPrefs(g_uiPrefs);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }

    case WM_EXITSIZEMOVE:
        if (!g_animActive && !IsIconic(hwnd)) SavePanelUiPrefs();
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
            if (g_activeTab == 2 && g_drag == CTL_NONE && g_createMenuMode == CMENU_NONE) {
                POINT pt;
                if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                    ComputeMonitorStrip();
                    ComputeStudioLayout();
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
        if (g_activeTab == 2) { ComputeMonitorStrip(); ComputeStudioLayout(); }
        bool wasIn = g_canvasMouseIn;
        g_canvasMouseIn = (g_activeTab == 2 && g_createMenuMode == CMENU_NONE && g_R.regionCanvas.Contains(lx, ly));
        if (g_drag != CTL_NONE) {
            if (g_drag == CTL_CANVAS) CanvasMouseMove(lx, ly);
            else if (g_drag == CTL_CURVE_GRAPH) CurveDragMove(lx - Tab01OffsetX(), ly);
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
                g_activeTab = 0; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false;
                g_eyedropperActive = false; g_createMenuMode = CMENU_NONE;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_POST:
            if (g_activeTab != 1) {
                g_activeTab = 1; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false;
                g_eyedropperActive = false; g_createMenuMode = CMENU_NONE;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_REGION:
            if (g_activeTab != 2) {
                g_activeTab = 2; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false;
                g_eyedropperActive = false; g_createMenuMode = CMENU_NONE;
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
            if (g_wpHasProfile && !g_wpId.empty()) {
                ShowToast(hwnd, L"当前壁纸使用独立预设，未复制到全局显示器配置");
            } else {
                CopySettingsToOtherMonitors();
                ShowToast(hwnd, L"✓ 已把当前显示器的设置复制到其他屏");
            }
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
            g_lastDragSave = 0;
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
            const int idx = CurvePointHitTest(lx - Tab01OffsetX(), ly);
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

        // ================= Tab 2: Hierarchical Region HDR Studio =================
        case CTL_POPOVER_DISMISS:
            g_createMenuMode = CMENU_NONE;
            g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_CREATE_MASK:
            g_createMenuMode = (g_createMenuMode == CMENU_NEW_MASK) ? CMENU_NONE : CMENU_NEW_MASK;
            g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_SHAPE_MENU:
            g_createMenuMode = (g_createMenuMode == CMENU_CHANGE_SHAPE) ? CMENU_NONE : CMENU_CHANGE_SHAPE;
            g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CMENU_BRUSH:
        case CTL_CMENU_WAND:
        case CTL_CMENU_GRADIENT:
        case CTL_CMENU_RADIAL:
        case CTL_CMENU_RECT:
        case CTL_CMENU_POLYGON:
        case CTL_CMENU_COLOR_RANGE:
        case CTL_CMENU_LUMA_RANGE: {
            const int kind = (int)hit - (int)CTL_CMENU_BRUSH;
            if (CreateTypedMaskLayer(kind)) {
                if (kind >= MASK_CREATE_GRADIENT) SaveCurrentSettings();
                static const wchar_t* kCreateToast[8] = {
                    L"✓ 已进入画笔蒙版编辑", L"✓ 已进入魔棒智能选区",
                    L"✓ 已创建：线性渐变蒙版", L"✓ 已创建：径向渐变蒙版",
                    L"✓ 已创建：矩形蒙版", L"✓ 已创建：多边形蒙版",
                    L"✓ 已创建：颜色范围蒙版（点击壁纸吸取目标色）", L"✓ 已创建：亮度范围蒙版"
                };
                ShowToast(hwnd, kCreateToast[ClampI(kind, 0, 7)]);
            } else {
                ShowToast(hwnd, L"最多支持 8 个几何/范围蒙版");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_SMENU_RECT:
        case CTL_SMENU_RADIAL:
        case CTL_SMENU_GRADIENT:
        case CTL_SMENU_POLYGON: {
            const int sh = (int)hit - (int)CTL_SMENU_RECT;
            g_createMenuMode = CMENU_NONE;
            EnsureRegions();
            SetActiveRegionShape(sh);
            g_cfg.regionEnabled = true;
            g_secShapeOpen = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 已切换蒙版形状：") + ShapeName(sh));
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_BACK_MASKS:
            ReturnToMaskListView();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOGGLE_INVERT: {
            EnsureRegions();
            if (g_cfg.regions.empty()) break;
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.inverted = !a.inverted;
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, a.inverted ? L"✓ 已反相当前蒙版" : L"已取消当前蒙版反相");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_RESET_LAYER:
            if (g_cfg.regions.empty()) break;
            ResetActiveMaskLayer();
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已复位当前蒙版参数");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_EDIT_EYE: {
            EnsureRegions();
            if (g_cfg.regions.empty()) break;
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.visible = !a.visible;
            SaveCurrentSettings();
            ShowToast(hwnd, a.visible ? L"✓ 已显示当前蒙版" : L"已暂时隐藏当前蒙版");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_SWITCH_TO_BRUSH:
            EnterMaskEditView(MTARGET_BRUSH);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_SWITCH_TO_WAND:
            EnterMaskEditView(MTARGET_WAND);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SEC_EFFECT:
            g_secEffectOpen = !g_secEffectOpen;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SEC_SHAPE:
            g_secShapeOpen = !g_secShapeOpen;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SEC_RANGE:
            g_secRangeOpen = !g_secRangeOpen;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SEC_COLOR:
            g_secColorOpen = !g_secColorOpen;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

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
        case CTL_CHIP_SHOW_OVERLAY:
            g_uiPrefs.showOverlay = !g_uiPrefs.showOverlay;
            SavePanelUiPrefs();
            ShowToast(hwnd, g_uiPrefs.showOverlay ? L"✓ 已显示画布蒙版叠加预览" : L"已隐藏画布蒙版叠加");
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
            } else if (!g_cfg.regions.empty()) {
                int sh = g_cfg.regions[g_activeRegion].shape;
                tool = sh == 1 ? OT_ELLIPSE : (sh == 2 ? OT_GRADIENT : (sh == 3 ? OT_POLYGON : OT_RECT));
            }
            if (!StartRegionOverlay(hwnd, tool)) ShowToast(hwnd, L"无法启动屏幕绘制");
            break;
        }
        case CTL_BTN_RESET_REGION:
            ClearAllMasks();
            ReturnToMaskListView();
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已删除所有蒙版");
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
            const int idx = (int)hit - (int)CTL_LAYER_0;
            if (idx >= 0 && idx < RegionCount() && idx < (int)g_cfg.regions.size()) {
                const DWORD now = GetTickCount();
                const bool dbl = (g_layerLastClickId == idx && now - g_layerLastClickTick <= (DWORD)GetDoubleClickTime());
                g_layerLastClickId = idx;
                g_layerLastClickTick = now;
                g_activeRegion = idx;
                g_eyedropperActive = false;
                g_regionTool = TOOL_SELECT;
                g_inspTab = 0;
                g_canvasHoverCode = -1;
                if (dbl) EnterMaskEditView(MTARGET_LAYER);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_LAYER_EDIT_0:
        case CTL_LAYER_EDIT_1:
        case CTL_LAYER_EDIT_2:
        case CTL_LAYER_EDIT_3:
        case CTL_LAYER_EDIT_4:
        case CTL_LAYER_EDIT_5:
        case CTL_LAYER_EDIT_6:
        case CTL_LAYER_EDIT_7: {
            const int idx = (int)hit - (int)CTL_LAYER_EDIT_0;
            if (idx >= 0 && idx < RegionCount() && idx < (int)g_cfg.regions.size()) {
                g_activeRegion = idx;
                EnterMaskEditView(MTARGET_LAYER);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_LAYER_EYE_0:
        case CTL_LAYER_EYE_1:
        case CTL_LAYER_EYE_2:
        case CTL_LAYER_EYE_3:
        case CTL_LAYER_EYE_4:
        case CTL_LAYER_EYE_5:
        case CTL_LAYER_EYE_6:
        case CTL_LAYER_EYE_7: {
            const int idx = (int)hit - (int)CTL_LAYER_EYE_0;
            if (idx >= 0 && idx < RegionCount() && idx < (int)g_cfg.regions.size()) {
                g_cfg.regions[idx].visible = !g_cfg.regions[idx].visible;
                SaveCurrentSettings();
                ShowToast(hwnd, g_cfg.regions[idx].visible ? L"✓ 已显示该蒙版图层" : L"已暂时隐藏该蒙版图层");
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
            const int idx = (int)hit - (int)CTL_LAYER_DEL_0;
            if (DeleteRegionAt(idx)) {
                g_canvasHoverCode = -1;
                if (g_cfg.regions.empty() && !g_cfg.regionBrushEnabled) g_cfg.regionEnabled = false;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除该蒙版");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_BRUSH_DEL: {
            EnsureBrushLoaded();
            PushCanvasMaskUndo();
            g_brushMask.assign(kMaskPixels, 0);
            if (g_cfg.regionBrushEnabled || !g_cfg.regionMaskFile.empty()) ClearBrushMask();
            g_cfg.regionBrushEnabled = false;
            if (g_cfg.regions.empty()) g_cfg.regionEnabled = false;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已清空画笔 / 魔棒蒙版");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BRUSH_ROW: {
            const DWORD now = GetTickCount();
            const bool dbl = (g_layerLastClickId == 99 && now - g_layerLastClickTick <= (DWORD)GetDoubleClickTime());
            g_layerLastClickId = 99;
            g_layerLastClickTick = now;
            if (dbl) EnterMaskEditView(MTARGET_BRUSH);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BRUSH_EDIT:
            EnterMaskEditView(MTARGET_BRUSH);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BRUSH_EYE:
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
        case CTL_BTN_DUP_LAYER:
            if (DuplicateActiveRegion()) {
                g_eyedropperActive = false;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已复制当前蒙版");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"最多支持 8 个共存蒙版");
            }
            break;
        case CTL_BTN_DEL_LAYER:
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                if (g_cfg.regions.empty() && !g_cfg.regionBrushEnabled) g_cfg.regionEnabled = false;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中蒙版");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"当前没有可删除的蒙版");
            }
            break;
        case CTL_BTN_LAYER_UP:
            if (MoveActiveLayer(1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 蒙版已上移（优先覆盖下层）");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_BTN_LAYER_DOWN:
            if (MoveActiveLayer(-1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 蒙版已下移");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_CANVAS:
            CanvasMouseDown(hwnd, lx, ly, false);
            break;
        case CTL_MODE_0:
        case CTL_MODE_1:
        case CTL_MODE_2: {
            int m = (int)hit - (int)CTL_MODE_0;
            SetActiveLayerMode(m);
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 当前蒙版效果：") + ModeNameLong(m));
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
        case CTL_BTN_FULLSCREEN_BRUSH:
            EnsureBrushLoaded();
            if (!StartRegionOverlay(hwnd, OT_BRUSH)) ShowToast(hwnd, L"无法启动全屏涂抹");
            break;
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
            g_lastDragSave = 0;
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
            const bool uiOnlySlider = IsUiOnlySlider(g_drag);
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
        if (g_activeTab == 2 && g_drag == CTL_NONE) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            ComputeMonitorStrip();
            ComputeStudioLayout();
            float clx = U(pt.x), cly = U(pt.y) - g_monShift;
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) {
                if (g_R.cardInspector.Contains(clx, cly) && g_inspMaxScrollY > 0.5f && g_createMenuMode == CMENU_NONE) {
                    g_inspScrollY = ClampF(g_inspScrollY - (delta > 0 ? 38.0f : -38.0f), 0.0f, g_inspMaxScrollY);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                if ((IsBrushTool() || IsWandTool()) && g_R.regionCanvas.Contains(clx, cly)) {
                    if (IsWandTool()) {
                        g_wandTolerance = ClampI(g_wandTolerance + (delta > 0 ? 3 : -3), 5, 60);
                        ShowToast(hwnd, L"魔棒颜色容差 " + std::to_wstring(g_wandTolerance));
                    } else {
                        int step = (std::max)(1, g_brushRadius / 10);
                        g_brushRadius = ClampI(g_brushRadius + (delta > 0 ? step : -step), 4, 120);
                        ShowToast(hwnd, L"笔刷大小 " + std::to_wstring(g_brushRadius) + L" px");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }
        break;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (g_createMenuMode != CMENU_NONE) {
                g_createMenuMode = CMENU_NONE;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (g_eyedropperActive) {
                g_eyedropperActive = false;
                ShowToast(hwnd, L"已取消吸管取色");
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (g_activeTab == 2 && g_regionView == RVIEW_MASK_EDIT) {
                ReturnToMaskListView();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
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
        // Lightroom-style quick mask creation / switch shortcuts on Tab 2
        if (g_activeTab == 2 && g_drag == CTL_NONE && !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) {
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            int createKind = -1;
            if (wp == 'K' && !shift) createKind = MASK_CREATE_BRUSH;
            else if (wp == 'W' && !shift) createKind = MASK_CREATE_WAND;
            else if (wp == 'M' && !shift) createKind = MASK_CREATE_GRADIENT;
            else if (wp == 'M' && shift)  createKind = MASK_CREATE_RADIAL;
            else if (wp == 'R' && !shift) createKind = MASK_CREATE_RECT;
            else if (wp == 'P' && !shift) createKind = MASK_CREATE_POLYGON;
            else if (wp == 'J' && shift)  createKind = MASK_CREATE_COLOR_RANGE;
            else if (wp == 'Q' && shift)  createKind = MASK_CREATE_LUMA_RANGE;
            if (createKind >= 0) {
                if (CreateTypedMaskLayer(createKind)) {
                    if (createKind >= MASK_CREATE_GRADIENT) SaveCurrentSettings();
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    ShowToast(hwnd, L"最多支持 8 个几何/范围蒙版");
                }
                return 0;
            }
        }
        if (g_activeTab == 2 && !IsBrushTool() && !IsWandTool() && wp == VK_DELETE && g_drag == CTL_NONE) {
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                if (g_cfg.regions.empty() && !g_cfg.regionBrushEnabled) g_cfg.regionEnabled = false;
                if (g_regionView == RVIEW_MASK_EDIT) ReturnToMaskListView();
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中蒙版");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        break;

    case WM_DESTROY:
        StopResizeAnimation(hwnd);
        KillTimer(hwnd, 1);
        SavePanelUiPrefs();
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
    LoadPanelUiPrefs();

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

    DWORD style = WS_OVERLAPPEDWINDOW;
    g_clientLogW = (float)g_uiPrefs.narrowW;
    g_clientLogH = (float)LogicalH();
    RECT wr = {0, 0, SI(g_clientLogW), SI(g_clientLogH)};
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
