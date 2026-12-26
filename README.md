# RTX HDR for Wallpaper Engine

给 Wallpaper Engine 的动态壁纸（**Scene 场景壁纸 & Video 视频壁纸**）实时接入 **NVIDIA RTX HDR（TrueHDR）**，并提供现代 Windows 11 暗色控制面板、线性 scRGB 画面后处理、**多区域分层自定义 HDR 工作室**与单壁纸独立配置。

## 实拍效果对比（左：原生 SDR / 右：RTX HDR）

> 以下 5 组对比为同一 HDR 显示器屏摄实拍（左侧为原版 SDR，右侧为开启本工具后的 RTX HDR 实时渲染效果）。详细功能与调参教程见 **[图文操作说明](docs/USER_GUIDE.md)**。

![五组实拍效果对比：左 SDR / 右 RTX HDR](docs/images/comparison-sdr-vs-hdr.jpg)

## 核心特性（v1.2.1）

- **Shadow Back Buffer 架构**：通过完整 `IDXGISwapChain4` 包装向 Wallpaper Engine 暴露原格式 SDR 背缓冲，真实交换链以 `R16G16B16A16_FLOAT + scRGB` 呈现，解决此前部分场景/视频壁纸强制 16F 导致的黑屏问题。
- **全实时热生效（250ms）与系统 HDR 自动跟随**：开启/关闭 HDR、调节画质/后处理/区域参数均无需重启 Wallpaper Engine；每秒自动追踪 Windows 系统 HDR 开关（`Win+Alt+B`）与「SDR 内容亮度」滑块（各壁纸按其所在显示器独立判断），关闭系统 HDR 时自动切回 `1.0×` 原生中性 SDR，杜绝过曝或黑屏。
- **多显示器独立配置（v1.2.1）**：双屏/多屏环境下顶部自动显示显示器切换条（单屏自动隐藏），每块屏幕独立保存 HDR 亮度、后处理与区域设置，支持一键「复制到其他屏」。
- **Windows 11 Fluent 暗色三页签面板**（纯 Win32 + GDI+，零外部依赖，Per-Monitor DPI v2 清晰渲染，页签切换自带 **210ms Ease-Out 丝滑伸缩动画**）：
  - **HDR 基础**：总开关、柔和/自然/鲜明三档风格、对比度/饱和度独立微调、中间灰/峰值自动读取显示器参数、当前壁纸标题识别与**按壁纸保存独立配置**。
  - **画面后处理（基础调色 | 专业光影）**：
    - **基础调色**：高光柔和压缩、阴影提亮/黑位、自然饱和度 + 肤色保护、HDR 高光安全 3D LUT（`.cube`）。
    - **专业光影（v1.2.1）**：交互式 **5 点 HDR 光影曲线**（单调三次样条 + 256 级 1D LUT，内置电影 S / 柔和 / 夜景爆发预设）、能量守恒全局**白平衡（色温/色调）**、轻量 4-Pass **选择性高光泛光（Bloom）**（强度为 0 时零开销）。
  - **区域 HDR（宽屏双栏工作室）**：
    - **最多 8 个独立图层共存**：支持在「保持原生 SDR」或「全屏开启 HDR」默认画布上逐层叠加 **HDR 增强（0–150%）**、**SDR 排除**、**护眼压暗（0–80%）**，每层独立羽化、调整覆盖顺序，并支持**单层独立局部调色（色温 / 对比度 / 饱和度）**。
    - **魔棒智能选区 + 自由画笔蒙版（v1.2.1）**：支持**圆角/旋转矩形**、**旋转椭圆**、**任意方向线性渐变**、**自定义多边形（最多 12 顶点）**、**魔棒按颜色一键选区**（连通/全图、容差与边缘柔化，支持 `Ctrl+Z` 16 步撤销）与 **`512×288 RG8` 自由画笔**（点亮笔 / 排除笔 / 橡皮擦，右侧面板严格按所选工具隔离参数并支持点亮/排除独立强度调节）。
    - **内容感知智能限定 + 吸管取色（v1.2.1）**：每层可单独开启**亮度门槛（仅高光自发光）**与 **HSV 色相锁定**，支持画布或全屏**吸管取色**一键拾取目标色相。
    - **所见即所得交互**：画布自动加载当前壁纸预览图（支持一键「抓取桌面底图」实现 1:1 对齐），并内置**全屏透明覆盖层**直接对着桌面壁纸框选、拉渐变、逐点绘多边形、魔棒点选、吸管取色或自由涂抹。

---

## 普通用户安装（无需下载 SDK）

直接前往 **GitHub Releases** 下载预编译成品包 `RtxHdrWallpaper-v1.2.1.zip`（已内置运行时 `nvngx_truehdr.dll` 与许可声明）：

1. 确保系统为 **Windows 10/11**、配备 **NVIDIA RTX 20 系及以上显卡**，且已在系统显示设置中开启 **HDR**。
2. 解压 `RtxHdrWallpaper-v1.2.1.zip`。
3. 右键 `install.ps1` → **使用 PowerShell 运行**（会自动申请管理员权限并定位 Steam 中的 Wallpaper Engine）。
4. 双击桌面快捷方式 **RTX HDR Wallpaper** 打开控制面板调节参数。
5. **卸载**：可在 Windows「应用和功能」中卸载 *RTX HDR for Wallpaper Engine*，或管理员运行 `uninstall.ps1`。

> 若 Wallpaper Engine 更新或 Steam 校验完整性覆盖了 `dxgi.dll`，打开面板点击左下角 **「修复安装」** 即可一键恢复。

---

## 开发者自行编译

本仓库不包含 NVIDIA 专有 SDK 文件（已通过 `.gitignore` 排除）。如需从源码自行编译：

1. 安装 **Visual Studio 2022 Build Tools**（勾选「使用 C++ 的桌面开发」）。
2. 前往 [NVIDIA Developer](https://developer.nvidia.com/rtx-video-sdk) 同意许可协议并下载 **NVIDIA RTX Video SDK**，将其中的头文件、静态库与运行时放入仓库的 `sdk/` 目录：
   ```text
   sdk/
   ├─ include/   (nvsdk_ngx*.h)
   ├─ lib/x64/   (nvsdk_ngx_s.lib 等)
   └─ bin/x64/   (nvngx_truehdr.dll)
   ```
3. 执行构建与回归测试脚本：
   ```powershell
   cd src\proxy ; cmd /c build.bat    # 生成 dxgi.dll（/W4 零告警）
   cd ..\panel  ; cmd /c build.bat    # 生成 RtxHdrPanel.exe（/W4 /WX 零告警）
   cd ..\..     ; cmd /c tests\run_tests.bat  # 运行 proxy + panel 全套自动化回归测试
   ```

---

## 工作原理

```text
Wallpaper Engine 调用 CreateSwapChainForHwnd / CreateSwapChain（仅桌面壁纸窗口）
   └─ dxgi.dll 代理将真实交换链升级为 R16G16B16A16_FLOAT + scRGB (G10_NONE_P709)
        └─ 返回完整 IDXGISwapChain4 包装体（ScWrapper）
             ├─ GetBuffer() 向 WE 暴露原格式 SDR Shadow Back Buffer（如 R8G8B8A8_UNORM）
             └─ 每帧 Present 前：保存/恢复 D3D11 状态 → Shadow → NGX TrueHDR → 可选线性后处理/3D LUT/多区域 SDF 与 RG8 画笔蒙版合成 → 真实 FP16 背缓冲
```

---

## 已知说明

- 未做商业代码签名，杀毒软件可能对注入游戏目录的 `dxgi.dll` 产生启发式提醒（安装脚本支持一键添加 Defender 排除路径）。
- 配置文件位于 `%LOCALAPPDATA%\RtxHdrWallpaper\`（`config.json`、`wallpapers.json`、`wallpaper-profiles.json`、画笔蒙版位于 `masks\*.rhm`），日志为 `dxgi-proxy.log` 与 Wallpaper Engine 目录下的 `ngx_hdr.log`。
- **请勿**将旧版 `nvngx.dll` 放入 Wallpaper Engine 目录，否则会导致 NGX 初始化失败。

## 致谢与参考

- 本项目的 NVIDIA RTX Video SDK（TrueHDR）接入思路与参数交互设计参考了 **[Luma HDR Photo Viewer](https://github.com/lueluelue12138/luma-hdr-photo-viewer)**。

## 许可与第三方声明

- 本仓库原创源码与脚本采用 **MIT License**（见 [LICENSE](LICENSE)）。
- 预编译 Release 包中附带的 `nvngx_truehdr.dll` 属于 **NVIDIA Corporation** 专有组件，受 **NVIDIA RTX SDKs License** 约束，不适用 MIT 开源协议（详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
- 本项目为独立社区开源工具，与 NVIDIA Corporation 及 Wallpaper Engine 无官方关联或背书。
