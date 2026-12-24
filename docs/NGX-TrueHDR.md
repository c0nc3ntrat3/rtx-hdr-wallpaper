# NGX TrueHDR 接入说明（真模型版）

## 现状
`dxgi.dll` 已用 **MSVC 编译**并链接官方 `nvsdk_ngx_s.lib`，壁纸走 **RTX Video HDR 真模型**。

```
[14:21:42] ngx setup in=... out=... ps=... ctx=000001E6315DE7E0
[14:22:03] model frames=600 ok=1 c=100 s=100 mg=50 ml=1000
[14:22:27] model frames=1200 ok=1 c=100 s=100 mg=50 ml=1000
```

帧率约 24 fps（2560x1440），GPU 3D 引擎 ~13%，wallpaper64 内存 ~247 MB。

## 必需文件（WE 根目录）
```
dxgi.dll              代理（MSVC + NGX）
nvngx_truehdr.dll     模型运行时（来自 RTX Video SDK bin/Windows/x64/rel）
nvngx_vsr.dll         同上（VSR 用，当前未启用）
```
**绝对不要放 `nvngx.dll`** —— 它会让 SDK 加载到过时的 NGX 核心，`Init` 直接返回
`0xBAD00002 (PlatformError)`。

## 关键实现要点
1. 武器：`NVSDK_NGX_D3D11_Init(0, exeDir, device)` → `GetCapabilityParameters` →
   `NGX_D3D11_CREATE_TRUEHDR_EXT` → 每帧 `NGX_D3D11_EVALUATE_TRUEHDR_EXT`。
2. 输出纹理必须带 `D3D11_BIND_UNORDERED_ACCESS`，否则 Evaluate 返回
   `0xBAD0000E (UnsupportedFormat)`。
3. 换设备要重新 Init（WE 会为不同壁纸建不同 device，第二块设备上不重新 Init
   会得到 `0xBAD00007 NotInitialized`，此时自动回退到手写曲线）。
4. 每帧链路：16F 背缓冲 → `PSCopy` 转 RGBA8(SDR) → NGX → RGBA16F(scRGB) → 背缓冲。

## 参数映射（config.json → NGX）
| 配置 | NGX 参数 | 范围 |
|---|---|---|
| `contrast` 0..1 | `TrueHDR.Contrast` | ×200，0..200 |
| `saturation` 0..1 | `TrueHDR.Saturation` | ×200，0..200 |
| `middleGrayNits` | `TrueHDR.MiddleGray` | 10..100 |
| `peakNits` | `TrueHDR.MaxLuminance` | 400..2000 |

## 回退
| 开关文件（%LOCALAPPDATA%\RtxHdrWallpaper\） | 效果 |
|---|---|
| `dxgi-proxy.off` | 完全不生效（原版 WE） |
| `dxgi-proxy-noexpand` | 只改格式，不做任何扩展 |
| `dxgi-proxy-hdr10` | 用 HDR10 交换链代替 scRGB |

NGX 初始化失败或 CreateFeature 失败时，自动回退到手写曲线，壁纸不会消失。

## 排障
- `ngx_hdr.log`：NGX 初始化/创建/每次 Evaluate 的结果码。
- `%LOCALAPPDATA%\RtxHdrWallpaper\dxgi-proxy.log`：代理侧（`model frames=` 表示走模型，
  `expanded` 表示走手写曲线）。