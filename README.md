# RTX HDR for Wallpaper Engine

给 Wallpaper Engine 的动态壁纸（**Scene 场景壁纸 & Video 视频壁纸**）实时接入 **NVIDIA RTX HDR（TrueHDR）**，并提供全新 **Windows 11 Fluent 2 双模式控制面板**（精简悬浮模式 + Lightroom 风格专业工作台）、WebGL2 实时预览、线性 `scRGB` 后处理、分层蒙版与分享码。

## 实拍效果对比（左：原生 SDR / 右：RTX HDR）

> 以下 5 组对比为同一 HDR 显示器屏摄实拍（左侧为原版 SDR，右侧为开启本工具后的 RTX HDR 实时渲染效果）。完整图文教程见 **[图文操作说明](docs/USER_GUIDE.md)**。

![五组实拍效果对比：左 SDR / 右 RTX HDR](docs/images/comparison-sdr-vs-hdr.jpg)

## v1.2.7 界面预览

| 精简模式（浅色 / 深色） | 专业台 · 全局调色与实时直方图 |
| :---: | :---: |
| <img src="docs/images/v125_compact_dark.png" width="320" alt="精简模式（深色）" /> | <img src="docs/images/v125_studio_grade.png" width="540" alt="专业台 · 全局调色" /> |

![专业台 · 区域蒙版与右上角可拖拽悬浮蒙版列表](docs/images/v125_studio_masks.png)

## 核心特性（v1.2.7）

- **全新 Win11 Fluent 2 双模式面板（单文件 < 1 MB）**：
  - **精简模式**：窄窗不挡桌面，提供总开关、单壁纸开关、6 组一键风格预设（柔和 / 自然 / 鲜明 / 通透 / 电影感 / 夜间护眼）、3 条直觉微调滑块与按住对比原图。
  - **专业台（Studio）**：左侧直接从渲染管线 `backbuffer` 抓取纯净壁纸帧进行 **WebGL2 实时预览**（无桌面图标/窗口遮挡），右侧按 L1 核心光影 / L2 色彩 LUT 与辉光 / L3 硬件高级参数严格分层。
  - **主题与体验**：支持浅色 / 深色 / 跟随系统切换、Win11 风格启动加载动画、**Ghost Drag**（拖拽滑块时窗口自动半透明不挡壁纸）。
- **PS / Lightroom 级高效交互**：
  - 点击任意数值直接键盘输入、双击复位、滚轮精细步进、50 步 `Ctrl+Z` / `Ctrl+Y` 撤销重做。
  - **零延迟按住对比原图**：通过跨进程共享内存 IPC 在下一帧（~16ms）即刻直通原生 SDR，支持按钮按住或按住 `\` 键，不改写配置文件。
  - **实时 RGB + 亮度直方图 + 交互式 5 点单调曲线**、白平衡、自然饱和度 + 肤色保护、HDR 安全 `.cube` 3D LUT、选择性高光辉光（Bloom）。
- **Lightroom 风格分层蒙版**：
  - 预览图右上角小巧可拖拽悬浮**蒙版列表**（支持拖拽调序、显隐、反相、折叠、0 蒙版清空），右侧栏专注参数调节。
  - 最多 8 层几何/范围蒙版（矩形 / 椭圆 / 线性渐变 / 多边形 / 颜色范围 / 亮度范围，支持每层独立局部色温/对比度/饱和度）+ `512×288 RG8` 手绘画笔与魔棒选区 + 全屏桌面直接框选/绘制 + 红膜预览（`O`）。
- **分享码与独立预设**：
  - 支持导入/导出紧凑 **`RTX1-...`** 调色分享码（自动排除本机 LUT 路径与私有蒙版）。
  - 专业台一键 **「保存壁纸预设」**，将当前全套参数绑定到当前壁纸；多显示器各屏独立保存并支持一键同步。
- **稳定底层管线与完整诊断体系（v1.2.7 新增）**：Shadow Back Buffer 架构 + 完整 `IDXGISwapChain4` 包装，全实时热生效，自动跟随 Windows 系统 HDR（`Win+Alt+B`）与 SDR 内容亮度滑块；内置安装/修复全量日志（`install.log` / `repair.log`）、面板与代理运行日志轮转及自动崩溃报告（`crash-*.log` + `.dmp`），问题可一键定位。

---

## 普通用户安装（无需下载 SDK）

前往 **GitHub Releases** 下载预编译成品包 `RtxHdrWallpaper-v1.2.7.zip`（已内置运行时 `nvngx_truehdr.dll` 与许可声明）：

1. 环境要求：**Windows 10 / 11**（已自带 Edge WebView2 Runtime）、**NVIDIA RTX 20 系及以上显卡**，并在 Windows 显示设置中开启 **HDR**。
2. 完整解压 `RtxHdrWallpaper-v1.2.7.zip` 到普通文件夹（不要在压缩包内直接运行）。
3. 双击 **`一键安装.bat`**（或右键 `install.ps1` → **使用 PowerShell 运行**），自动申请管理员权限并定位 Steam 中的 Wallpaper Engine；覆盖升级自动保留旧配置与蒙版。若安装异常，脚本会暂停显示具体报错并将日志保存到 `%LOCALAPPDATA%\RtxHdrWallpaper\logs\install.log` 与同目录 `install-error.log`。
4. 双击桌面快捷方式 **RTX HDR Wallpaper** 打开控制面板。
5. **卸载**：在 Windows「设置 → 应用」中卸载 *RTX HDR for Wallpaper Engine*，或管理员运行 `uninstall.ps1`。

> 若 Steam 更新或校验完整性覆盖了 `dxgi.dll`，在面板右上角设置菜单点击 **「修复安装」** 即可一键恢复。

---

## 开发者自行编译

本仓库不包含 NVIDIA 专有 SDK 文件（已通过 `.gitignore` 排除）。如需从源码自行编译：

1. 安装 **Visual Studio 2022 Build Tools**（C++ 桌面开发）与 **Node.js 20+**。
2. 前往 [NVIDIA Developer](https://developer.nvidia.com/rtx-video-sdk) 下载 **NVIDIA RTX Video SDK**，放入 `sdk/` 目录：
   ```text
   sdk/
   ├─ include/   (nvsdk_ngx*.h)
   ├─ lib/x64/   (nvsdk_ngx_s.lib 等)
   └─ bin/x64/   (nvngx_truehdr.dll)
   ```
3. 构建与测试：
   ```powershell
   cd src\proxy        ; cmd /c build.bat         # 生成 dxgi.dll（/W4 零警告）
   cd ..\panel-web\ui  ; npm ci ; npm test ; npm run build
   cd ..\host          ; cmd /c build.bat         # 生成 RtxHdrPanelWeb.exe（/W4 /WX 零警告）
   cd ..\..\..         ; cmd /c tests\run_tests.bat
   ```

---

## 工作原理

```text
Wallpaper Engine 调用 CreateSwapChainForHwnd / CreateSwapChain（仅桌面壁纸窗口）
   └─ dxgi.dll 代理将真实交换链升级为 R16G16B16A16_FLOAT + scRGB (G10_NONE_P709)
        └─ 返回完整 IDXGISwapChain4 包装体（ScWrapper）
             ├─ GetBuffer() 向 WE 暴露原格式 SDR Shadow Back Buffer（并按需向面板输出纯净预览帧）
             └─ Present 前：D3D11 状态保护 → Shadow → NGX TrueHDR → 选择性 Bloom → 分层蒙版/RG8 画笔合成 → 全局线性后处理（阴影/高光/自然饱和度/3D LUT/白平衡/5 点曲线）→ 真实 FP16 背缓冲
```

---

## 已知说明

- 未做商业代码签名，杀毒软件可能对注入游戏目录的 `dxgi.dll` 产生启发式提醒。
- 配置文件位于 `%LOCALAPPDATA%\RtxHdrWallpaper\`（`config.json`、`wallpapers.json`、`wallpaper-profiles.json`、`panel-ui.json`、`masks\*.rhm`），日志为 `dxgi-proxy.log` 与 Wallpaper Engine 目录下的 `ngx_hdr.log`。
- **请勿**将旧版 `nvngx.dll` 放入 Wallpaper Engine 目录，否则会导致 NGX 初始化失败。

## 致谢与参考

- 本项目的 NVIDIA RTX Video SDK（TrueHDR）接入思路与参数交互设计参考了 **[Luma HDR Photo Viewer](https://github.com/lueluelue12138/luma-hdr-photo-viewer)**。

## 许可与第三方声明

- 本仓库原创源码与脚本采用 **MIT License**（见 [LICENSE](LICENSE)）。
- 预编译 Release 包中附带的 `nvngx_truehdr.dll` 属于 **NVIDIA Corporation** 专有组件，受 **NVIDIA RTX SDKs License** 约束，不适用 MIT 开源协议（详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
- 本项目为独立社区开源工具，与 NVIDIA Corporation 及 Wallpaper Engine 无官方关联或背书。
