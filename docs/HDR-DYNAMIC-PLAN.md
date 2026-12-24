# 让 WE 动态壁纸吃上 RTX HDR —— 方案设计

> 目标：Wallpaper Engine 里的**动态壁纸**（视频 / 场景 / Web）在 HDR 显示器上以真 HDR 输出，
> 并复用 RTX HDR（TrueHDR）与 VSR 的模型参数（中间灰 / 峰值 / 对比度 / 饱和度）。

---

## 0. 实测到的 WE 渲染架构（决定方案的前提）

| 事实 | 证据 |
| --- | --- |
| 壁纸由独立进程渲染 | `wallpaper64.exe`（视频/场景）、`bin\webwallpaper64.exe`（Web/CEF）、`bin\edgewallpaper64.exe`（WebView2）、`bin\applicationwallpaperinject64.exe`（Application 类型） |
| 壁纸窗口类名 | 顶层 `WPEEventWindow`，子窗口 **`WPEVideoWallpaper` 2560×1440**（场景壁纸应是同族 `WPE*Wallpaper`） |
| 窗口挂在桌面层 | 子窗口父链最终是 WorkerW / Progman，位于桌面图标之下 |
| 现有捕获手段被堵 | `PrintWindow(PW_RENDERFULLCONTENT)` 返回 **err=5 ACCESS_DENIED**；`BitBlt(GetWindowDC)` 成功但**全黑**（D3D 窗口无重定向位图） |
| 这些进程都没有 HDR 输出 | 交换链是 8bit BGRA，颜色空间是默认 sRGB，没调用 `SetColorSpace1(scRGB)` |

结论：**GDI 抓屏这条路走不通**，要想拿到动态壁纸的像素，只有两条技术路线。

---

## 1. 三条候选路线

### 路线 A：DXGI 交换链注入（真 HDR，零拷贝，最优但最重）

把 `<WE>\dxgi.dll` 换成一个**代理 DLL**（转发到 System32 的原版），截获：

```
IDXGIFactory2::CreateSwapChainForHwnd
  → 改成 DXGI_FORMAT_R16G16B16A16_FLOAT + DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
  → 返回包装过的 IDXGISwapChain
IDXGISwapChain::Present
  → 先在 backbuffer 上跑一遍 TrueHDR（NGX）或等价 HLSL，再真 Present
```

- **优点**：真 HDR、零拷贝、零延迟、对视频/场景/Web 全部生效；WE 内部完全不知道被改了。
- **缺点**：注入路径要稳（dxgi.dll 应用目录优先加载 + 版本兼容）；WE 换版本可能改 swapchain 创建方式；
  一旦写错会把 WE 搞崩（我们在插件那条路上已经吃过一次亏，但这次包装的是 COM 接口，不是 WE 的私有 ABI，风险低一个量级）。
- **工作量**：代理层 2–3 天，HDR 后处理 1–2 天，回归测试 1 天。

### 路线 B：Windows.Graphics.Capture 抓帧 + 外部 HDR 覆盖窗（不碰 WE 进程）

```
WPEVideoWallpaper (SDR)
   └─ WGC 窗口捕获 → D3D11 纹理 (BGRA8)
        └─ NGX TrueHDR（+ 可选 VSR）→ scRGB 纹理
             └─ 我们的 16F 交换链窗口，贴同一个 WorkerW，z 序压住 WE 的窗口
```

- **优点**：不注入、不改 WE 文件、WE 更新基本不受影响；复用现成的 `native/` HDR 渲染器（已验证 scRGB 交换链可用）。
- **缺点**：1–2 帧延迟（动态壁纸可接受）、每帧一次 GPU 拷贝、WE 仍在后台渲染（双份 GPU 开销）；
  WGC 在 MinGW 下需要手写 WinRT ABI（C++/WinRT 头文件更省事，但要 MSVC 或 NuGet）。
- **工作量**：WGC 绑定 2–3 天，管线打通 1–2 天。

### 路线 C：只做视频壁纸（最快落地）

把视频流交给我们的 HDR 播放器（D3D11 + NGX），作为 WE 的 **Application 类型壁纸**运行；
WE 只负责挑视频。场景/Web 壁纸不支持。

- **优点**：1 天出可用效果，完全绕开 WE 渲染。
- **缺点**：只覆盖视频；失去 WE 的场景交互/属性面板体验。

---

## 2. 推荐：B 先行，A 收口

| 阶段 | 内容 | 产出 | 估时 |
| --- | --- | --- | --- |
| **P0** | WGC 抓帧可行性验证（拿 `WPEVideoWallpaper` 的帧率/延迟，确认非黑） | 抓帧 demo，帧率数据 | 0.5 天 |
| **P1** | 抓帧 → TrueHDR(CPU 等价) → scRGB 覆盖窗，单屏跑通 | `HdrOverlay.exe`，可看效果 | 2 天 |
| **P2** | 接入 NGX 真模型（需要 RTX Video SDK）；VSR 可选 | 参数面板联动 | 1–2 天 |
| **P3** | 多屏、暂停联动（WE 暂停时停抓）、进程自愈 | 稳定版 | 1–2 天 |
| **P4** | 若延迟/开销不可接受 → 转 A（DXGI 代理），P1/P2 的 HDR 后处理代码可直接复用 | 真 HDR 零拷贝 | 3–4 天 |

关键复用点：`native/` 已经验证了 **scRGB 交换链 + 参数模型 + 配置热更新**，P1 只需要把「读图片」换成「读 WGC 帧」。

---

## 3. P0/P1 的技术要点（可直接照做）

### 3.1 找目标窗口

```cpp
// 进程名匹配 wallpaper64.exe / webwallpaper64.exe
// 顶层枚举 → 子窗口类名匹配 ^WPE.*Wallpaper$ 或 Chrome_WidgetWin_1
// 记录 HWND + 尺寸；每 2 秒重新枚举一次（切壁纸会换窗口）
```

### 3.2 WGC 抓帧（ABI 要点）

- `RoInitialize(RO_INIT_MULTITHREADED)`
- `RoGetActivationFactory("Windows.Graphics.Capture.GraphicsCaptureItem", IID_IGraphicsCaptureItemInterop)`
- `interop->CreateForWindow(hwnd, IID_IGraphicsCaptureItem, &item)`
- `IDirect3D11CaptureFramePoolStatics::Create(device, DXGI_FORMAT_B8G8R8A8_UNORM, 2, size, &pool)`
- `pool->CreateCaptureSession(item, &session); session->StartCapture();`
- `pool->TryGetNextFrame(&frame); auto surface = frame->Surface(); …` （QId 到 `IDirect3D11Texture2D`）
- 帧纹理拿 D3D11 设备：`IDirect3DDxgiInterfaceAccess::GetInterface`

### 3.3 HDR 后处理

```
BGRA8 (sRGB, 0..1) → 线性化 → 中间灰/峰值/对比度/饱和度 → scRGB(HDR) → Present
与 Web 面板的 GLSL、native/rtx_pipeline.cpp 的 CPU 实现是同一套公式，直接复用。
```

NGX 版：`NGX_CUDA_CREATE_TRUEHDR` / `EVALUATE_TRUEHDR`，参数 `Contrast/Saturation/MiddleGray/MaxLuminance`。

### 3.4 覆盖窗层级

```cpp
// 与 WE 壁纸窗口同一个父（WorkerW），SetWindowPos(HWND_TOP) 压在它上面
SetParent(ourHwnd, GetParent(weHwnd));
SetWindowPos(ourHwnd, HWND_TOP, 0, 0, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
```

### 3.5 与 WE 的联动

- 读 WE 配置 `%WE%/config.json` 的 `wallpaperconfig` 判断当前壁纸类型；
- WE 暂停（`playbacksleep` 等）时，把抓帧频率降到 1fps 或停；
- 目标窗口消失（切壁纸 / 退出 WE）→ 自动重找，找不到就退出。

---

## 4. 风险清单

| 风险 | 影响 | 缓解 |
| --- | --- | --- |
| WGC 抓 D3D11 窗口可能给黑帧（受保护内容） | P1 直接失败 | P0 先验证，黑帧则转路线 A |
| MinGW 缺 C++/WinRT | 绑定工作量翻倍 | 手写 ABI（我们已经在 DisplayConfig 上干过同类事） |
| NGX 需要 NVIDIA 官方 SDK | 只能 CPU 等价实现 | P1 先用 CPU 版（已验证出图），P2 再接 |
| 双份 GPU 渲染（WE 照跑 + 我们抓） | 功耗/温度 | 覆盖窗做全屏遮挡后，WE 的 Present 仍在跑；长期靠路线 A 消除 |
| 延迟 1–2 帧 | 鼠标跟随感 | 动态壁纸通常不跟鼠标，可接受；不行就转 A |

---

## 5. 已排除的方案（有实测证据，别再走）

1. **WE 插件接口实现**（`plugins/<key>/<key>extensions64.dll`）：接口闭源，返回对象会导致 `wallpaper64.exe` 崩溃
   （dump 见 `docs/`，崩溃点 `call [rax+18h]`）。
2. **NVIDIA 游戏滤镜**：hook 的是 `wallpaperui.exe`（CEF），不是壁纸窗口；白名单 355 条里没有 WE。
3. **PrintWindow / BitBlt 抓壁纸窗口**：err=5 / 全黑（本轮实测）。
4. **WE 内部 HDR 输出**：`displayhdr` 只是场景材质的内部参数，最终仍输出 SDR 表面。

---

## 6. 下一步（需要你点头的只有一个点）

P0 我可以立刻做：写一个 WGC 抓帧 demo，验证 `WPEVideoWallpaper` 能不能抓到非黑画面、帧率多少、延迟多少。
这个结果决定 P1 是走「抓帧重放」（路线 B）还是直接上「DXGI 注入」（路线 A）。

NGX 真模型那一步需要 RTX Video SDK（NVIDIA 开发者账号申请），你有账号的话给我路径，我直接接。
