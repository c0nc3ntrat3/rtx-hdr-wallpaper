# RTX HDR for Wallpaper Engine (v1.1.0)

给 Wallpaper Engine 的动态壁纸（Scene 场景 & Video 视频）实时接入 **NVIDIA RTX HDR（TrueHDR）**，并附带 Windows 11 暗色控制面板、线性 scRGB 后处理与单壁纸独立配置。

## 安装与卸载

- **安装**：右键 `install.ps1` → 用 PowerShell 运行（自动请求管理员权限，自动定位 Steam 库中的 Wallpaper Engine）。
- **使用**：打开桌面快捷方式「RTX HDR Wallpaper」。所有参数、总开关、单壁纸开关与后处理均在 **500ms 内实时热生效**，无需重启 Wallpaper Engine。
- **修复**：Wallpaper Engine 更新或 Steam 验证文件后，在面板左下角点击「修复安装」即可。
- **卸载**：在 Windows「应用和功能」卸载 *RTX HDR for Wallpaper Engine*，或管理员运行 `uninstall.ps1`。

## 核心功能

1. **HDR 基础**：RTX HDR 总开关、`柔和 / 自然 / 鲜明` 预设与对比度/饱和度微调、自动读取显示器 SDR 白点与峰值亮度、多屏主显示器壁纸自动识别、按壁纸保存独立配置。
2. **画面后处理**：高光柔和压缩、阴影提亮/黑位微调、自然饱和度 + 肤色保护、HDR 安全 `.cube` 3D LUT 调色（关闭或全为 0 时零额外开销）。
3. **无黑屏兼容**：采用 Shadow Back Buffer 隔离机制，场景壁纸与视频壁纸均正常渲染；关闭 HDR 自动按系统 SDR 白点回退为准确原色 SDR。

## 重要提示与安全说明

- **要求**：Windows 10/11 已开启 HDR、NVIDIA RTX 20 系及以上显卡。
- **切勿放置 `nvngx.dll`**：不要把 `nvngx.dll` 放进 Wallpaper Engine 目录，否则 NGX 会加载过时核心导致初始化失败。
- **杀软误报说明**：未签名的 `dxgi.dll` 代理放入 Steam 目录可能触发 Defender 启发式提醒；安装脚本可选择自动添加 Defender 排除目录。
- **日志排障**：`%LOCALAPPDATA%\RtxHdrWallpaper\dxgi-proxy.log` 与 Wallpaper Engine 目录下的 `ngx_hdr.log`。

## 致谢与参考

本项目参考了 **[Luma HDR Photo Viewer](https://github.com/lueluelue12138/luma-hdr-photo-viewer)**。

## 第三方许可声明

本安装包包含来自 NVIDIA RTX Video SDK 的运行时文件 `nvngx_truehdr.dll`，该文件版权归 NVIDIA Corporation 所有并受随包附带的 `NVIDIA_RTX_Video_SDK_License.pdf` 约束（详见 `THIRD_PARTY_NOTICES.md`）。本项目非 NVIDIA 或 Wallpaper Engine 官方产品。
