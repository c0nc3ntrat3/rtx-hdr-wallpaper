// RTX HDR for Wallpaper Engine — shared panel data model and module interface.
// The control panel is split into six translation units; every declaration
// shared across those units (and by tests/test_panel.cpp) lives here.
#pragma once

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <utility>

#include "hdr_math.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

using namespace Gdiplus;

// The panel and proxy share the same sanitisation and 5-point spline helpers.
using rtxhdr::ClampF;
using rtxhdr::ClampD;
using rtxhdr::ClampI;

// ---------------- Constants ----------------
constexpr int kMaxRegions = 8;
constexpr int kMaxPolyPts = 12;
constexpr double kMinRegionSize = 0.02;
constexpr double kDefaultFeather = 3.0;
constexpr int kMaskW = 512;
constexpr int kMaskH = 288;
constexpr int kMaskCh = 2;
constexpr int kMaskHeaderBytes = 16;
constexpr size_t kMaskPixels = (size_t)kMaskW * (size_t)kMaskH * (size_t)kMaskCh;
constexpr size_t kMaskFileBytes = (size_t)kMaskHeaderBytes + kMaskPixels;

constexpr int LOGICAL_W = 500;
constexpr int LOGICAL_W_WIDE = 860;
constexpr int LOGICAL_H = 748;
constexpr UINT_PTR kTimerResizeAnim = 3;
constexpr DWORD kResizeAnimMs = 210;
constexpr float kTabShift = 10.0f;
constexpr float kMonShift = 38.0f;

// Window size / overlay preferences persisted separately in panel-ui.json so
// they never touch config.json (which the DXGI proxy hot-reloads).
struct PanelUiPrefs {
    // v1.2.5 WebView2 host preferences (theme / mode / ghost drag / per-mode sizes).
    std::string theme = "system";   // "system" | "dark" | "light"
    std::string mode = "compact";   // "compact" | "studio"
    bool ghostDrag = true;
    int compactW = 420;
    int compactH = 680;
    int studioW = 1120;
    int studioH = 740;
    // Legacy GDI panel geometry kept for backward compatibility.
    int narrowW = LOGICAL_W;
    int narrowH = LOGICAL_H;
    int wideW = LOGICAL_W_WIDE;
    int wideH = LOGICAL_H;
    bool showOverlay = true;
};
extern PanelUiPrefs g_uiPrefs;

// State needed by the inline scale helpers below (full state declarations follow
// the data model definitions).
extern UINT g_dpi;
extern int g_activeTab;
extern bool g_animActive;
extern float g_animCurW;
extern float g_animCurH;
extern float g_clientLogW;
extern float g_clientLogH;
extern bool g_multiMon;

// ---------------- Scale / layout helpers ----------------
inline int CurrentLogicalW() {
    if (g_animActive) return (int)std::lround(g_animCurW);
    if (g_clientLogW > 0.0f) return (int)std::lround(g_clientLogW);
    return (g_activeTab == 2) ? g_uiPrefs.wideW : g_uiPrefs.narrowW;
}
inline int LogicalH() {
    const int baseH = (g_activeTab == 2) ? g_uiPrefs.wideH : g_uiPrefs.narrowH;
    return baseH + (g_multiMon ? 38 : 0);
}
inline int CurrentLogicalH() {
    if (g_animActive && g_animCurH > 0.0f) return (int)std::lround(g_animCurH);
    if (g_clientLogH > 0.0f) return (int)std::lround(g_clientLogH);
    return LogicalH();
}
inline float Tab01OffsetX() {
    return 0.0f;
}

inline float S(float v) { return v * (g_dpi / 96.0f); }
inline int SI(float v) { return (int)std::round(S(v)); }
inline float U(int px) { return px * (96.0f / g_dpi); }

// ---------------- Data model ----------------
struct PtNorm {
    double x, y;
    PtNorm(double x_ = 0.0, double y_ = 0.0) : x(x_), y(y_) {}
};

// One independently composited HDR layer. Array order = bottom -> top.
struct HdrRegion {
    int mode = 0;      // 0 = HDR enhance, 1 = SDR exclude, 2 = eye-care dim
    int shape = 0;     // 0 = rounded/rotated rect, 1 = rotated ellipse, 2 = linear gradient, 3 = polygon
    double x = 0.0, y = 0.0, w = 0.5, h = 1.0;
    double angle = 0.0;                 // [-180,180] degrees, clockwise on screen
    double radius = 0.0;                // [0,100] % of the short half-side (100% = capsule)
    double feather = kDefaultFeather;   // per-layer feather, [0,20] % of screen height
    double strength = 100.0;            // mode 0 [0,150], mode 1 [0,100], mode 2 [0,80]
    double lumaMin = 0.0;               // [0,95] %, 0 = off
    bool hueEnabled = false;
    double hueCenter = 180.0;           // [0,360] degrees
    double hueRange = 35.0;             // [5,90] degrees
    std::vector<PtNorm> pts;            // polygon vertices 3..12
    // v1.2.1 per-layer local colour grade, all [-50, +50], 0 = neutral
    int temp = 0;                       // local colour temperature
    int contrast = 0;                   // local contrast
    int saturation = 0;                 // local saturation
    // Phase 1 per-layer mask flags (mirrored in the proxy's HdrRegion)
    bool visible = true;
    bool inverted = false;
};

struct Config {
    bool hdrEnabled = true;
    bool vsrEnabled = false;
    int preset = 1;            // 0 柔和 / 1 自然 / 2 鲜明 / -1 自定义
    int middleGrayAuto = 1;
    int middleGrayNits = 45;
    int peakAuto = 1;
    int peakNits = 1260;
    double contrast = 0.50;    // 0..1 -> NGX 0..200
    double saturation = 0.50;  // 0..1 -> NGX 0..200

    // Post-processing parameters
    bool postEnabled = false;
    int highlightRolloff = 0;  // 0..100
    int shadowLift = 0;        // -50..+50
    int vibrance = 0;          // -100..+100
    bool skinProtect = true;
    std::string lutPath;       // UTF-8 path to .cube file
    int lutStrength = 100;     // 0..100

    // Region HDR v2 (shared schema with dxgi_proxy.cpp and wallpaper-profiles.json)
    bool regionEnabled = false;
    bool regionBaseHdr = true;        // false = native SDR base, true = full-screen HDR base
    bool regionShowBorder = false;    // mode-coloured outline preview on the wallpaper
    bool regionBrushEnabled = false;  // free-hand brush mask layer
    int regionBrushStrength = 100;    // 0..150 %
    int regionBrushLumaMin = 0;       // 0..95 %, 0 = off
    int regionBrushExcludeStrength = 100; // 0..100 %, exclude brush blend strength
    std::string regionMaskFile;       // safe basename relative to ...\masks\ (global.rhm / wp_<id>.rhm)
    int regionMaskRev = 0;            // bumped after every atomic mask save (proxy hot reload key)
    int regionFeather = 3;            // legacy top-level feather: only inherited by old layers lacking "feather"
    std::vector<HdrRegion> regions = std::vector<HdrRegion>(1);

    // v1.2.1 professional grade / selective bloom
    int whiteBalanceTemp = 0;         // -50..+50 (negative = cool blue, positive = warm gold)
    int whiteBalanceTint = 0;         // -50..+50 (negative = green, positive = magenta)
    bool curveEnabled = false;        // 5-point HDR luminance curve enabled
    double curvePoints[5] = { 0.0, 0.25, 0.50, 0.75, 1.0 }; // black/shadow/mid/highlight/peak
    int bloomStrength = 0;            // 0..100 %, 0 = completely off
    int bloomThreshold = 150;         // 100..300 % of SDR white
    int bloomRadius = 50;             // 10..100 %
};

struct MonitorEntry {
    std::string key;          // "MonitorN" from WE monitormap ("" = no match)
    std::wstring device;      // \\.\DISPLAY1 (GDI device name)
    std::string devicePath;   // normalized CCD monitorDevicePath
    int x = 0, y = 0, w = 0, h = 0;
    bool primary = false;
    bool hdrOn = false;
    double sdrWhite = 80.0;
    double maxLum = 0.0;
    std::string wpId;
    std::wstring wpTitle;
    std::wstring previewPath;
};

struct RectL {
    float x, y, w, h;
    bool Contains(float px, float py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
    RectF Scaled() const { return RectF(S(x), S(y), S(w), S(h)); }
};

enum RegionView {
    RVIEW_MASK_LIST = 0,
    RVIEW_MASK_EDIT = 1
};

enum MaskEditTarget {
    MTARGET_LAYER = 0,
    MTARGET_BRUSH = 1,
    MTARGET_WAND  = 2
};

enum CreateMenuMode {
    CMENU_NONE = 0,
    CMENU_NEW_MASK = 1,
    CMENU_CHANGE_SHAPE = 2
};

enum MaskCreateKind {
    MASK_CREATE_BRUSH = 0,
    MASK_CREATE_WAND = 1,
    MASK_CREATE_GRADIENT = 2,
    MASK_CREATE_RADIAL = 3,
    MASK_CREATE_RECT = 4,
    MASK_CREATE_POLYGON = 5,
    MASK_CREATE_COLOR_RANGE = 6,
    MASK_CREATE_LUMA_RANGE = 7
};

enum RegionTool {
    TOOL_SELECT = 0,
    TOOL_RECT = 1,
    TOOL_ELLIPSE = 2,
    TOOL_GRADIENT = 3,
    TOOL_POLYGON = 4,
    TOOL_WAND = 5,
    TOOL_BRUSH_HDR = 6,
    TOOL_BRUSH_SDR = 7,
    TOOL_BRUSH_ERASE = 8
};

enum OverlayTool {
    OT_RECT = 0,
    OT_ELLIPSE = 1,
    OT_GRADIENT = 2,
    OT_POLYGON = 3,
    OT_BRUSH = 4,
    OT_WAND = 5,
    OT_EYEDROPPER = 6
};

enum CanvasDragMode {
    CD_NONE = 0,
    CD_MOVE,
    CD_RESIZE,
    CD_ROTATE,
    CD_GRAD_P0,
    CD_GRAD_P1,
    CD_VERTEX,
    CD_DRAW,
    CD_DRAW_GRAD,
    CD_BRUSH
};

enum ControlId {
    CTL_NONE = 0,
    CTL_TAB_HDR,
    CTL_TAB_POST,
    CTL_TAB_REGION,
    CTL_MONITOR_0,
    CTL_MONITOR_1,
    CTL_MONITOR_2,
    CTL_MONITOR_3,
    CTL_MONITOR_4,
    CTL_MONITOR_5,
    CTL_MONITOR_6,
    CTL_MONITOR_7,
    CTL_MON_COPY,

    // Tab 0: HDR Basic
    CTL_TOGGLE_HDR,
    CTL_PRESET_0,
    CTL_PRESET_1,
    CTL_PRESET_2,
    CTL_SLIDER_CONTRAST,
    CTL_SLIDER_SAT,
    CTL_AUTO_MG,
    CTL_SLIDER_MG,
    CTL_AUTO_PEAK,
    CTL_SLIDER_PEAK,
    CTL_BTN_REFRESH_WP,
    CTL_TOGGLE_WP_HDR,
    CTL_BTN_SAVE_PROFILE,
    CTL_BTN_CLEAR_PROFILE,

    // Tab 1: Post-Processing
    CTL_TOGGLE_POST,
    CTL_BTN_RESET_POST,
    CTL_SLIDER_ROLLOFF,
    CTL_SLIDER_SHADOW,
    CTL_SLIDER_VIBRANCE,
    CTL_TOGGLE_SKIN,
    CTL_BTN_PICK_LUT,
    CTL_BTN_CLEAR_LUT,
    CTL_SLIDER_LUT_STR,
    CTL_POST_SUB_BASIC,
    CTL_POST_SUB_PRO,
    CTL_CURVE_TOGGLE,
    CTL_CURVE_PRESET_0,
    CTL_CURVE_PRESET_1,
    CTL_CURVE_PRESET_2,
    CTL_CURVE_PRESET_3,
    CTL_CURVE_GRAPH,
    CTL_SLIDER_WB_TEMP,
    CTL_SLIDER_WB_TINT,
    CTL_SLIDER_BLOOM_STRENGTH,
    CTL_SLIDER_BLOOM_THRESHOLD,
    CTL_SLIDER_BLOOM_RADIUS,

    // Tab 2: Region HDR Studio (Hierarchical Two-Level Masking + Resizable Canvas)
    CTL_REG_BASE_SDR,
    CTL_REG_BASE_HDR,
    CTL_REG_BORDER,
    CTL_TOGGLE_REGION,
    CTL_BTN_SCREEN_DRAW,
    CTL_BTN_GRAB_DESKTOP,
    CTL_CHIP_SHOW_BG,
    CTL_CHIP_SHOW_OVERLAY,
    CTL_BTN_RESET_REGION,
    CTL_CANVAS,

    // Level 1: Mask List & Popover Creation Menu
    CTL_BTN_CREATE_MASK,
    CTL_POPOVER_DISMISS,
    CTL_CMENU_BRUSH,
    CTL_CMENU_WAND,
    CTL_CMENU_GRADIENT,
    CTL_CMENU_RADIAL,
    CTL_CMENU_RECT,
    CTL_CMENU_POLYGON,
    CTL_CMENU_COLOR_RANGE,
    CTL_CMENU_LUMA_RANGE,
    CTL_SMENU_RECT,
    CTL_SMENU_RADIAL,
    CTL_SMENU_GRADIENT,
    CTL_SMENU_POLYGON,
    CTL_LAYER_0,
    CTL_LAYER_1,
    CTL_LAYER_2,
    CTL_LAYER_3,
    CTL_LAYER_4,
    CTL_LAYER_5,
    CTL_LAYER_6,
    CTL_LAYER_7,
    CTL_LAYER_EDIT_0,
    CTL_LAYER_EDIT_1,
    CTL_LAYER_EDIT_2,
    CTL_LAYER_EDIT_3,
    CTL_LAYER_EDIT_4,
    CTL_LAYER_EDIT_5,
    CTL_LAYER_EDIT_6,
    CTL_LAYER_EDIT_7,
    CTL_LAYER_EYE_0,
    CTL_LAYER_EYE_1,
    CTL_LAYER_EYE_2,
    CTL_LAYER_EYE_3,
    CTL_LAYER_EYE_4,
    CTL_LAYER_EYE_5,
    CTL_LAYER_EYE_6,
    CTL_LAYER_EYE_7,
    CTL_LAYER_DEL_0,
    CTL_LAYER_DEL_1,
    CTL_LAYER_DEL_2,
    CTL_LAYER_DEL_3,
    CTL_LAYER_DEL_4,
    CTL_LAYER_DEL_5,
    CTL_LAYER_DEL_6,
    CTL_LAYER_DEL_7,
    CTL_BRUSH_ROW,
    CTL_BRUSH_EDIT,
    CTL_BRUSH_EYE,
    CTL_BRUSH_DEL,
    CTL_BTN_DUP_LAYER,
    CTL_BTN_DEL_LAYER,
    CTL_BTN_LAYER_UP,
    CTL_BTN_LAYER_DOWN,

    // Level 2: Mask Edit Drill-Down Header & Collapsible Sections
    CTL_BTN_BACK_MASKS,
    CTL_TOGGLE_INVERT,
    CTL_BTN_RESET_LAYER,
    CTL_BTN_SHAPE_MENU,
    CTL_EDIT_EYE,
    CTL_BTN_SWITCH_TO_BRUSH,
    CTL_BTN_SWITCH_TO_WAND,
    CTL_SEC_EFFECT,
    CTL_SEC_SHAPE,
    CTL_SEC_RANGE,
    CTL_SEC_COLOR,

    // Layer Inspector Controls
    CTL_MODE_0,
    CTL_MODE_1,
    CTL_MODE_2,
    CTL_SLIDER_STRENGTH,
    CTL_SLIDER_FEATHER,
    CTL_SLIDER_RADIUS,
    CTL_SLIDER_ANGLE,
    CTL_GRAD_UP,
    CTL_GRAD_DOWN,
    CTL_GRAD_RIGHT,
    CTL_GRAD_DIAG,
    CTL_GRAD_INVERT,
    CTL_POLY_TRI,
    CTL_POLY_DIAMOND,
    CTL_POLY_HEX,
    CTL_BTN_POLY_PICK,
    CTL_SLIDER_LUMA,
    CTL_TOGGLE_HUE,
    CTL_SLIDER_HUE_CENTER,
    CTL_SLIDER_HUE_RANGE,
    CTL_SLIDER_REG_TEMP,
    CTL_SLIDER_REG_CONTRAST,
    CTL_SLIDER_REG_SATURATION,
    CTL_BTN_RESET_REG_COLOR,
    CTL_BTN_EYEDROPPER,

    // Brush & Magic Wand Inspector Controls
    CTL_TOGGLE_BRUSH_ENABLED,
    CTL_BTN_FULLSCREEN_BRUSH,
    CTL_BRUSH_MODE_0,
    CTL_BRUSH_MODE_1,
    CTL_BRUSH_MODE_2,
    CTL_SLIDER_BRUSH_SIZE,
    CTL_SLIDER_BRUSH_FEATHER,
    CTL_SLIDER_BRUSH_STRENGTH,
    CTL_SLIDER_BRUSH_LUMA,
    CTL_SLIDER_BRUSH_EXCLUDE,
    CTL_BTN_CLEAR_BRUSH_ALL,
    CTL_BTN_CLEAR_BRUSH_CHANNEL,
    CTL_WAND_TARGET_HDR,
    CTL_WAND_TARGET_SDR,
    CTL_WAND_CONTIGUOUS,
    CTL_WAND_GLOBAL,
    CTL_SLIDER_WAND_TOL,
    CTL_SLIDER_WAND_FEATHER,
    CTL_BTN_WAND_UNDO,
    CTL_BTN_WAND_FULLSCREEN,

    // Footer
    CTL_BTN_REPAIR,
    CTL_BTN_SAVE,
    CTL_BTN_CLOSE
};

struct Layout {
    bool wideMode        = false; // true when CurrentLogicalW() >= 820 (2-column adaptive layout)

    // Top Tab Bar (kept for compatibility; live rendering uses DynTabBarRect)
    RectL tabBar         = {20, 72, 440, 34};
    RectL tabHdr         = {23, 75, 144, 28};
    RectL tabPost        = {168, 75, 144, 28};
    RectL tabRegion      = {313, 75, 144, 28};

    // Tab 0: HDR Basic
    RectL cardEnhance    = {20, 118, 440, 228};
    RectL cardLum        = {20, 358, 440, 148};
    RectL cardWp         = {20, 518, 440, 126};
    RectL wpPreview      = {0, 0, 0, 0}; // live 16:9 wallpaper preview box (shown in wide mode)

    RectL toggleHdr      = {400, 166, 44, 24};
    RectL presetSeg      = {210, 212, 234, 30};
    RectL preset0        = {212, 214, 76, 26};
    RectL preset1        = {289, 214, 76, 26};
    RectL preset2        = {366, 214, 76, 26};
    RectL sliderContrast = {36, 270, 408, 22};
    RectL sliderSat      = {36, 314, 408, 22};

    RectL autoMg         = {310, 396, 52, 22};
    RectL sliderMg       = {36, 422, 408, 22};
    RectL autoPeak       = {310, 450, 52, 22};
    RectL sliderPeak     = {36, 476, 408, 22};

    RectL btnRefreshWp   = {394, 530, 50, 22};
    RectL toggleWpHdr    = {400, 566, 44, 24};
    RectL btnSaveProf    = {36, 606, 154, 26};
    RectL btnClearProf   = {198, 606, 110, 26};

    // Tab 1: Post-Processing
    RectL cardPostMaster = {20, 118, 440, 96};
    RectL cardPostGrade  = {20, 226, 440, 246};
    RectL cardPostLut    = {20, 484, 440, 160};

    RectL btnResetPost   = {372, 130, 72, 22};
    RectL togglePost     = {400, 170, 44, 24};

    RectL sliderRolloff  = {36, 294, 408, 22};
    RectL sliderShadow   = {36, 362, 408, 22};
    RectL toggleSkin     = {298, 404, 78, 22};
    RectL sliderVibrance = {36, 432, 408, 22};

    RectL lutBox         = {36, 526, 408, 36};
    RectL btnPickLut     = {298, 531, 82, 26};
    RectL btnClearLut    = {386, 531, 52, 26};
    RectL sliderLutStr   = {36, 604, 408, 22};

    // Tab 1: 基础调色 | 专业光影 (v1.2.1)
    RectL postSubSeg     = {148, 130, 176, 24};
    RectL postSubBasic   = {150, 131, 84, 22};
    RectL postSubPro     = {236, 131, 86, 22};
    RectL cardPostCurve  = {20, 226, 440, 206};
    RectL curveToggle    = {380, 235, 44, 22};
    RectL curveChip[4]   = { {36, 260, 96, 22}, {138, 260, 96, 22}, {240, 260, 96, 22}, {342, 260, 96, 22} };
    RectL curveGraph     = {46, 288, 388, 112};
    RectL cardPostWb     = {20, 440, 440, 110};
    RectL sliderWbTemp   = {36, 489, 408, 16};
    RectL sliderWbTint   = {36, 527, 408, 16};
    RectL cardPostBloom  = {20, 558, 440, 128};
    RectL sliderBloomStrength  = {36, 610, 408, 14};
    RectL sliderBloomThreshold = {36, 640, 408, 14};
    RectL sliderBloomRadius    = {36, 670, 408, 14};

    // Shared Footer (inside the +10 logical shift)
    RectL btnRepair      = {20, 698, 86, 34};
    RectL btnSave        = {286, 698, 102, 34};
    RectL btnClose       = {396, 698, 64, 34};
};

// Tab 2 dynamic Studio layout: recomputed by ComputeStudioLayout() from the
// live client size, scroll offset and collapsible section states.
struct LayoutV2 {
    // Left Column: Pure Giant Live Canvas Workspace
    RectL cardCanvas      = {20, 114, 496, 574};
    RectL canvasHeader    = {32, 122, 472, 26};
    RectL regionCanvas    = {32, 156, 472, 266};
    RectL btnScreenDraw   = {32, 650, 108, 28};
    RectL btnGrabDesktop  = {146, 650, 66, 28};
    RectL chipShowBg      = {218, 650, 68, 28};
    RectL chipShowOverlay = {292, 650, 68, 28};
    RectL chipBorder      = {366, 650, 68, 28};
    RectL btnResetRegion  = {440, 650, 64, 28};

    // Right Column Card 1: Master Switch & Default Background
    RectL cardMaster      = {528, 114, 312, 96};
    RectL toggleRegion    = {782, 123, 44, 24};
    RectL baseSeg         = {542, 172, 284, 28};
    RectL baseSdr         = {544, 174, 139, 24};
    RectL baseHdr         = {685, 174, 139, 24};

    // Right Column Card 2: Hierarchical Two-Level Mask Panel
    RectL cardInspector   = {528, 218, 312, 470};
    RectL scrollViewport  = {529, 300, 310, 344};
    RectL scrollTrack     = {832, 302, 5, 340};

    // ---- Level 1: Mask Layer List ----
    RectL btnCreateMask   = {542, 256, 284, 34};
    RectL layerRow[kMaxRegions]   = {};
    RectL layerThumb[kMaxRegions] = {};
    RectL layerEye[kMaxRegions]   = {};
    RectL layerEdit[kMaxRegions]  = {};
    RectL layerDel[kMaxRegions]   = {};
    RectL emptyMaskBox    = {};
    RectL brushDivider    = {};
    RectL brushRow        = {};
    RectL brushThumb      = {};
    RectL brushEye        = {};
    RectL brushEdit       = {};
    RectL brushDel        = {};
    RectL btnDupLayer     = {};
    RectL btnLayerUp      = {};
    RectL btnLayerDown    = {};
    RectL btnDelLayer     = {};

    // ---- Floating Popover Menus (drawn & hit-tested on top) ----
    RectL popoverBox        = {};
    RectL createMenuItem[8] = {};
    RectL shapeMenuItem[4]  = {};

    // ---- Level 2: Sticky Header ----
    RectL btnBackMasks       = {};
    RectL editTitleRect      = {};
    RectL chkInvert          = {};
    RectL btnResetLayer      = {};
    RectL btnShapeMenu       = {};
    RectL btnEditEye         = {};
    RectL btnClearChannel    = {};
    RectL btnClearAll        = {};
    RectL btnWandUndo        = {};
    RectL btnSwitchBrushWand = {};
    RectL brushModeSeg       = {};
    RectL brushModeOpt[3]    = {};
    RectL brushSwitch        = {};
    RectL brushToggleHit     = {};

    // ---- Level 2: Collapsible Section Headers (Layer Edit) ----
    RectL secEffectHdr = {};
    RectL secShapeHdr  = {};
    RectL secRangeHdr  = {};
    RectL secColorHdr  = {};

    // Section 1: Effect & Feather
    RectL modeSeg        = {};
    RectL modeOpt[3]     = {};
    RectL strengthLabel  = {};
    RectL strengthPill   = {};
    RectL sliderStrength = {};
    RectL featherLabel   = {};
    RectL featherPill    = {};
    RectL sliderFeather  = {};

    // Section 2: Shape Fine-Tuning
    RectL radiusLabel  = {};
    RectL radiusPill   = {};
    RectL sliderRadius = {};
    RectL rotateLabel  = {};
    RectL rotatePill   = {};
    RectL sliderAngle  = {};
    RectL gradDir[4]   = {};
    RectL gradInvert   = {};
    RectL polyQuick[3] = {};
    RectL btnPolyPick  = {};
    RectL polyInfo     = {};

    // Section 3: Range Gating (Luma + Hue)
    RectL lumaLabel      = {};
    RectL lumaPill       = {};
    RectL sliderLuma     = {};
    RectL hueSwitch      = {};
    RectL hueToggleHit   = {};
    RectL hueLabel       = {};
    RectL btnEyedropper  = {};
    RectL huePill        = {};
    RectL rainbowBar     = {};
    RectL hueRangeLabel  = {};
    RectL hueRangePill   = {};
    RectL sliderHueRange = {};

    // Section 4: Local Color Grade
    RectL sliderLcTemp       = {};
    RectL sliderLcContrast   = {};
    RectL sliderLcSaturation = {};
    RectL btnResetLc         = {};

    // Brush Inspector Controls
    RectL brushSizeLabel      = {};
    RectL brushSizePill       = {};
    RectL sliderBrushSize     = {};
    RectL brushFeatherLabel   = {};
    RectL brushFeatherPill    = {};
    RectL sliderBrushFeather  = {};
    RectL brushStrengthLabel  = {};
    RectL brushStrengthPill   = {};
    RectL sliderBrushStrength = {};
    RectL brushLumaLabel      = {};
    RectL brushLumaPill       = {};
    RectL sliderBrushLuma     = {};
    RectL btnBrushFullscreen  = {};
    RectL brushTipBox         = {};

    // Magic Wand Inspector Controls
    RectL wandTargetSeg     = {};
    RectL wandTargetHdr     = {};
    RectL wandTargetSdr     = {};
    RectL wandScopeSeg      = {};
    RectL wandScopeContig   = {};
    RectL wandScopeGlobal   = {};
    RectL sliderWandTol     = {};
    RectL sliderWandFeather = {};
    RectL btnWandFullscreen = {};
    RectL wandTipBox        = {};
};

// ---------------- Shared state (definitions live in the owning module) ----------------
extern Config g_cfg;
extern std::string g_activeMonKey;   // "MonitorN" of the monitor currently being edited ("" if unmapped)
extern int g_postSubTab;             // Tab 1: 0 = 基础调色, 1 = 专业光影
extern int g_inspSubTab;             // Tab 2 layer inspector: 0 = 常规, 1 = 局部调色
extern int g_curveDragPoint;         // control point being dragged in the 5-point curve editor
extern double g_sdrWhite;
extern double g_maxLum;
extern std::string g_wpId;
extern std::wstring g_wpTitle;
extern std::wstring g_wpPreviewPath;
extern bool g_wpHdrOn;
extern bool g_wpHasProfile;
extern bool g_installOk;
extern std::wstring g_weDir;

extern std::wstring g_toastText;
extern DWORD g_toastExpire;

// Smooth Ease-Out Cubic window resize animation
extern float g_animStartW;
extern float g_animTargetW;
extern float g_animStartH;
extern float g_animTargetH;
extern DWORD g_animStartTick;
extern int g_animAnchorCenterX;
extern int g_animTop;
extern RECT g_animWork;

// Hierarchical Region HDR studio state (Tab 2)
extern int g_regionView;         // RVIEW_MASK_LIST (0) or RVIEW_MASK_EDIT (1)
extern int g_maskTarget;         // MTARGET_LAYER (0), MTARGET_BRUSH (1), MTARGET_WAND (2)
extern int g_createMenuMode;     // CMENU_NONE (0), CMENU_NEW_MASK (1), CMENU_CHANGE_SHAPE (2)
extern float g_inspScrollY;      // right-panel vertical scroll offset (logical px)
extern float g_inspMaxScrollY;   // maximum scroll offset computed by ComputeStudioLayout()
extern bool g_secEffectOpen;     // Level 2 collapsible section: 效果与羽化
extern bool g_secShapeOpen;      // Level 2 collapsible section: 形状微调
extern bool g_secRangeOpen;      // Level 2 collapsible section: 范围限定
extern bool g_secColorOpen;      // Level 2 collapsible section: 局部调色
extern DWORD g_layerLastClickTick;
extern int g_layerLastClickId;

// Region editor state (Tab 2)
extern int g_activeRegion;       // 0..RegionCount()-1
extern int g_regionTool;
extern int g_inspTab;            // kept in sync: 3 when brush tool active, 0 otherwise
extern int g_brushMode;          // 0 HDR 点亮 / 1 SDR 排除 / 2 橡皮擦
extern int g_brushRadius;        // mask pixels (4..120), session-only brush setting
extern int g_brushFeather;       // 0..100 % soft edge, session-only brush setting
extern bool g_showCanvasBg;      // show real wallpaper preview / desktop capture inside canvas
extern Bitmap* g_wpBgBmp;        // cached 640x360 wallpaper backdrop for canvas
extern std::wstring g_wpBgLoadedPath;
extern bool g_wpBgIsDesktopCapture;
extern float g_canvasMouseLx;
extern float g_canvasMouseLy;
extern bool g_canvasMouseIn;

// v1.2.1 Stage B: Smart Eyedropper & Magic Wand state
extern bool g_eyedropperActive;
extern int g_wandTarget;         // 0 = 点亮 HDR (R), 1 = 排除 SDR (G)
extern int g_wandTolerance;      // 5..60
extern bool g_wandContiguous;    // true = 仅相邻连通, false = 全图同色
extern int g_wandFeather;        // 0..4 px soft blur passes
extern std::vector<std::vector<uint8_t>> g_canvasMaskUndo; // up to 16 undo snapshots for canvas wand/brush

// Free-hand brush mask (512x288 RG8, interleaved R/G, 294,912 bytes).
extern std::vector<uint8_t> g_brushMask;
extern std::wstring g_brushLoadedFile;   // basename currently loaded (empty = none)

extern std::vector<MonitorEntry> g_monitors;
extern Layout g_L;
extern LayoutV2 g_R;
extern ControlId g_hover;
extern ControlId g_drag;
extern bool g_trackingMouse;
extern DWORD g_lastDragSave;

extern float g_monShift;
extern RectL g_monPills[8];
extern int g_monPillCount;
extern RectL g_monCopyRect;

// Canvas editor interaction state
extern int g_canvasMode;
extern int g_canvasHandle;       // handle / vertex / gradient-end index
extern int g_canvasHoverCode;    // code returned by HitCanvasControl()
extern float g_canvasStartNx;
extern float g_canvasStartNy;
extern float g_canvasStartLx;
extern float g_canvasStartLy;
extern HdrRegion g_canvasOrig;
extern DWORD g_canvasLastSave;
extern bool g_canvasMoved;
extern DWORD g_canvasLastClickTick;
extern float g_canvasLastClickLx;
extern float g_canvasLastClickLy;
extern int g_canvasBrushMode;
extern float g_canvasBrushLastX;
extern float g_canvasBrushLastY;

extern HICON g_appIcon;

inline bool IsWandTool() { return g_regionTool == TOOL_WAND; }
inline bool IsBrushTool() { return g_regionTool >= TOOL_BRUSH_HDR; }

// ---------------- Shared config / JSON / mask helpers (panel_config.cpp) ----------------
extern const double kCurvePreset[4][5];
extern const wchar_t* const kCurvePresetName[4];

// Small strict JSON value reader shared with the WebView2 bridge so config patches
// and bridge messages reuse the exact same parser without duplicating logic.
struct JVal {
    enum Kind { K_NULL, K_BOOL, K_NUM, K_STR, K_ARR, K_OBJ };
    Kind kind = K_NULL;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;

    const JVal* Get(const char* key) const {
        if (kind != K_OBJ) return nullptr;
        for (const auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    bool GetBool(const char* key, bool* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_BOOL) return false;
        *out = v->boolean;
        return true;
    }
    bool GetNum(const char* key, double* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_NUM || !std::isfinite(v->number)) return false;
        *out = v->number;
        return true;
    }
    bool GetStr(const char* key, std::string* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_STR) return false;
        *out = v->str;
        return true;
    }
};
bool ParseJson(const std::string& text, JVal& out);

std::wstring DataDir();
std::wstring ConfigPath();
std::wstring CachePath();
std::wstring ProfilesPath();
std::wstring MaskDir();
std::wstring UiPrefsPath();
void SanitizePanelUiPrefs(PanelUiPrefs& p);
void LoadPanelUiPrefs();
void SavePanelUiPrefs();
bool FileExistsW(const std::wstring& p);
std::string ReadAll(const std::wstring& p);
void WriteAll(const std::wstring& p, const std::string& s);
std::wstring Utf8ToWide(const std::string& u8);
std::string WideToUtf8(const std::wstring& w);
std::string JsonEscape(const std::string& s);
bool JsonNum(const std::string& j, const char* key, double* out);
bool JsonStrOpt(const std::string& j, const char* key, std::string* out);
std::string JsonStr(const std::string& j, const char* key);
std::string ExtractBraceBlock(const std::string& s, size_t openBrace);

double MaxRegionStrength(int mode);
void NormalizeCurvePoints(double pts[5]);
double EvalCurve(const double in[5], double t);
bool ProLookNonDefault(const Config& c);
int DetectPreset(double c, double s);
void ApplyPreset(Config& c, int p);
int MiddleGrayFromWhite(double whiteNits);
HdrRegion SanitizeRegion(const HdrRegion& in);
void NormalizeRegions(std::vector<HdrRegion>& regs);
void ParseConfigFields(const std::string& j, Config& c, bool includeMaster);
void ParseConfigFields(const JVal& root, Config& c, bool includeMaster);

std::wstring EnsureMaskFileNameW();
void EnsureBrushLoaded(bool force = false);
bool MaskHasInk(const std::vector<uint8_t>& b);
bool ReadMaskFile(const std::wstring& path, std::vector<uint8_t>& out);
bool WriteMaskFileAtomic(const std::wstring& finalPath, const std::vector<uint8_t>& buf);
void StampMaskCircle(std::vector<uint8_t>& buf, float cx, float cy, int mode, float radius, float featherFrac);
void StampMaskSegment(std::vector<uint8_t>& buf, float x0, float y0, float x1, float y1,
                      int mode, float radius, float featherFrac);
std::string SerializeConfigBody(const Config& c, bool includeMaster, const char* indent);
std::map<std::string, std::string> ReadProfilesMap();
void WriteProfilesMap(const std::map<std::string, std::string>& m);
void LoadConfigForCurrentWallpaper();
std::map<std::string, std::string> ReadMonitorBlockMap(const std::string& cfgJson);
std::string SerializeMonitorBlock(const Config& c);
void SaveConfigWithMonitors(const Config& top, const std::map<std::string, std::string>& monitors);
void SaveCurrentSettings();
void SaveAsWallpaperProfile();
void ClearWallpaperProfile();
void NotifyProxyConfigChanged();
LONG GetPanelLiveConfigSeq();
bool WriteMaskAndCommit(const std::vector<uint8_t>& buf, bool enableBrush);
bool CommitBrushMask();
bool ClearBrushMaskChannels(int channels);
bool ClearBrushMask();

// ---------------- Display / Wallpaper Engine helpers (panel_display.cpp) ----------------
void QueryDisplay();
void SetWallpaperHdr(const std::string& id, int on);
void RefreshWallpaperAndInstall(bool reloadProfileIfChanged);
void ReleaseWallpaperBackdrop();
void EnsureWallpaperBackdrop();
Bitmap* CapturePrimaryDesktopToBitmap(int dstW, int dstH);
bool CaptureDesktopBackdrop(HWND hwnd);
void CopySettingsToOtherMonitors();

// ---------------- Canvas geometry / magic wand / eyedropper (panel_canvas.cpp) ----------------
double RgbToHueDeg(uint8_t r8, uint8_t g8, uint8_t b8, double* satOut = nullptr);
bool SampleBitmapAvgRgb(Bitmap* bmp, double nx, double ny, uint8_t& rOut, uint8_t& gOut, uint8_t& bOut);
void PushCanvasMaskUndo();
int ApplyMagicWandOnBitmap(Bitmap* srcBmp, std::vector<uint8_t>& mask,
                           double nx, double ny, int target, int tolerance,
                           bool contiguous, int featherPasses);
int RegionCount();
void ClampActiveRegion();
void EnsureRegions();
double DegToRad(double d);
void RotateVec(float& x, float& y, double angleDeg);
void RotateVecInv(float& x, float& y, double angleDeg);
void CanvasNormToLog(double nx, double ny, float& lx, float& ly);
PointF CanvasNormToDev(double nx, double ny);
void RegionCenterNorm(const HdrRegion& r, double& cx, double& cy);
void HandlePointLog(const HdrRegion& r, int idx, float& lx, float& ly);
void GradientPointLog(const HdrRegion& r, bool endPoint, float& lx, float& ly);
void PolygonVertexLog(const HdrRegion& r, int idx, float& lx, float& ly);
int HitCanvasControl(const HdrRegion& r, float lx, float ly);
bool PointInRegionLog(const HdrRegion& r, float lx, float ly);
int HitPolygonEdgeLog(const HdrRegion& r, float lx, float ly);
LPCWSTR CanvasCursorId(float lx, float ly);
int CanvasHoverCode(float lx, float ly);
void CanvasMouseDown(HWND hwnd, float lx, float ly, bool right);
void CanvasMouseMove(float lx, float ly);
void CanvasMouseUp(HWND hwnd);
bool AddRegionLayer();
bool DuplicateActiveRegion();
bool DeleteRegionAt(int idx);
bool DeleteActiveRegion();
bool MoveActiveLayer(int dir);
void ClearAllMasks();
void ResetRegionLayers();
void SetActiveLayerMode(int mode);
void SetActiveRegionShape(int newShape);
void SetActiveGradientDir(int dir);
void InvertActiveGradient();
void SetActivePolygonPreset(int kind);
bool CreateTypedMaskLayer(int kind);
void ResetActiveMaskLayer();
bool IsRangeOnlyMask(const HdrRegion& r);
std::wstring MaskKindDisplayName(const HdrRegion& r);

// ---------------- GDI+ rendering primitives / full panel (panel_render.cpp) ----------------
void AddRoundedRect(GraphicsPath& path, const RectF& r, float radius);
void FillRoundRect(Graphics& g, const RectF& r, float radius, const Color& fill);
void StrokeRoundRect(Graphics& g, const RectF& r, float radius, const Color& stroke, float width = 1.0f);
void DrawTextLeft(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                  float lx, float ly, float lw, float lh, bool ellipsis = false);
void DrawTextCenter(Graphics& g, const std::wstring& txt, const Font& font, const Color& col, const RectL& r);
void DrawToggleSwitch(Graphics& g, const RectL& r, bool on, bool hovered, bool disabled = false);
void DrawToggleChip(Graphics& g, const RectL& r, const std::wstring& label, const Font& font, bool active, bool hovered);
void DrawSlider(Graphics& g, const RectL& r, float frac, bool disabled, bool hovered, bool dragging, bool centerZero = false);
void DrawButton(Graphics& g, const RectL& r, const std::wstring& txt, const Font& font,
                bool primary, bool hovered, bool disabled = false);
std::wstring BasenameW(const std::string& utf8Path);
void DrawTextRight(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                   float lx, float ly, float lw, float lh);
Color ModeColor(int mode);
const wchar_t* ModeNameLong(int mode);
const wchar_t* ShapeName(int shape);
void PaintMaskPreview(Graphics& g, const RectF& dst, const std::vector<uint8_t>& buf, float opacityMul = 1.0f);
void RenderPanelToDC(HDC hdc, int cw, int ch);
void ReleasePanelRenderCache();
void PaintWindow(HWND hwnd);
HICON CreateAppIcon();

// ---------------- Fullscreen overlay (panel_overlay.cpp) ----------------
void CloseOverlay(bool applied, const std::wstring& msg, bool restorePanel = true);
void SetOverlayClosedHook(void (*fn)(bool, const std::wstring&));
bool StartRegionOverlay(HWND panel, int tool);
bool IsOverlayActive();

// ---------------- Window / UI message routing (panel_main.cpp) ----------------
RectL DynTabBarRect();
RectL DynTabItemRect(int i);
float DynFooterY();
RectL DynFooterRepairRect();
RectL DynFooterSaveRect();
RectL DynFooterCloseRect();
void ComputeMonitorStrip();
void ComputeTab01Layout();
void ComputeStudioLayout();
void EnterMaskEditView(int target);
void ReturnToMaskListView();
ControlId HitTest(float lx, float ly);
void UpdateSliderFromX(ControlId ctl, float lx, bool liveSave);
int CurvePointHitTest(float ox, float cy);
void CurveDragMove(float ox, float cy);
void StopResizeAnimation(HWND hwnd);
void StepResizeAnimation(HWND hwnd);
void ResizePanelForTab(HWND hwnd, bool animate = true);
void ShowToast(HWND hwnd, const std::wstring& msg);
void ApplyWindowStyle(HWND hwnd);
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
