# RTX HDR for Wallpaper Engine 使用说明

本工具为 **Wallpaper Engine** 的动态壁纸（同时支持 **Scene 场景壁纸** 与 **Video 视频壁纸**）实时接入 **NVIDIA RTX HDR（TrueHDR）**，并提供 Windows 11 暗色控制面板、线性 scRGB 画面后处理与单壁纸独立参数记忆。

---

## 一、运行环境要求

| 项目 | 要求 |
|---|---|
| 操作系统 | Windows 10 / Windows 11（推荐 Windows 11，开启系统 HDR） |
| 显卡 | NVIDIA GeForce RTX 20 系及以上（支持 NGX TrueHDR） |
| 驱动 | 较新的 NVIDIA Game Ready / Studio 驱动 |
| 显示器 | 支持 HDR 并在「Windows 设置 → 系统 → 显示 → 使用 HDR」中已开启 |
| Wallpaper Engine | Steam 版 64 位（`wallpaper64.exe`） |

---

## 二、安装、修复与卸载

### 1. 安装（普通用户无需下载 SDK）
1. 下载并解压发布包 `RtxHdrWallpaper-v1.1.0.zip`。
2. 右键 **`install.ps1`** → 选择 **「使用 PowerShell 运行」**。
3. 脚本会自动请求管理员权限、查找 Steam 库中的 Wallpaper Engine 目录，并部署：
   - `dxgi.dll` 与 `nvngx_truehdr.dll` 到 Wallpaper Engine 目录；
   - `RtxHdrPanel.exe`（控制面板）到 `%LOCALAPPDATA%\Programs\RtxHdrWallpaper\`；
   - 桌面与开始菜单快捷方式 **「RTX HDR Wallpaper」**。
4. 安装末尾会询问是否自动添加 Windows Defender 排除路径（因未签名 `dxgi.dll` 代理放入 Steam 目录可能触发杀软启发式误报），按需输入 `y` 即可。

### 2. 修复安装（WE 更新或 Steam 校验后）
当 Wallpaper Engine 更新或执行「验证游戏文件完整性」时，`dxgi.dll` 可能被 Steam 还原。只需打开控制面板，点击左下角 **「修复安装」**（或右键运行 `repair.ps1`）即可一键恢复。

### 3. 卸载与恢复原版
- 方式一：打开 Windows **「设置 → 应用 → 安装的应用」**，找到 *RTX HDR for Wallpaper Engine* 点击卸载。
- 方式二：右键以管理员身份运行 **`uninstall.ps1`**。

卸载会自动删除代理与控制面板、清理快捷方式与注册表卸载项，并在存在原始备份时恢复原版 `dxgi.dll`。

---

## 三、控制面板功能详解

打开桌面快捷方式 **「RTX HDR Wallpaper」**，所有改动在 **500ms 内实时热生效**，无需重启 Wallpaper Engine。

### 1. 顶部状态栏
- **组件运行正常 / 缺少代理组件**：自动检测 Wallpaper Engine 目录中 `dxgi.dll` 与 `nvngx_truehdr.dll` 是否完整。
- **硬件读数**：实时读取当前主显示器的 **Windows SDR 内容亮度（SDR 白点）** 与 **显示器峰值亮度（EDID / DXGI MaxLuminance）**。

### 2. 「HDR 基础」页签
- **RTX HDR 实时增强（总开关）**：
  - 开启：实时运行 NVIDIA TrueHDR 模型将壁纸扩展至真 HDR；
  - 关闭：自动按当前 Windows SDR 白点做精确中性 sRGB → scRGB 映射，呈现原汁原味的 SDR（不会黑屏或发灰）。
- **画质风格 & 对比度 / 饱和度**：
  - 提供 **柔和（84 / 90）**、**自然（100 / 100）**、**鲜明（124 / 116）** 三档预设；
  - 也可直接拖动 **对比度（0–200）** 与 **饱和度（0–200）** 滑块自由微调（手动调整后自动显示「自定义」标签）。
- **中间灰亮度（10–100 nits）**：
  - 默认开启 **自动**（按 `Windows SDR 白点 × 0.18` 计算，使壁纸整体亮度与桌面窗口观感协调）；关闭「自动」后可手动拖动调整整体明暗。
- **峰值亮度（400–2000 nits）**：
  - 默认开启 **自动**（读取显示器峰值亮度）；关闭「自动」后可手动限制或拉高 HDR 高光上限。
- **当前壁纸卡片**：
  - 自动识别当前主显示器正在播放的壁纸名称与创意工坊 ID（每 2.5 秒自动同步，也可点「刷新」立即更新）；
  - **单壁纸 HDR 开关**：可单独关闭某张壁纸的 HDR（实时切回原生 SDR），不影响其他壁纸；
  - **存为当前壁纸独立配置 / 恢复全局默认**：可将当前这套「HDR 基础 + 画面后处理」参数单独绑定到当前壁纸；以后切回这张壁纸时自动载入独立配置，其他未单独配置的壁纸沿用全局默认。

### 3. 「画面后处理」页签
在 TrueHDR 输出线性 scRGB 画面之后实时叠加轻量级 GPU 着色器（**关闭或全部参数为 0 时自动直通，零额外性能开销**）：

- **启用后处理着色器**：后处理总开关；右上角 **「重置默认」** 可一键归零。
- **高光柔和压缩（0–100%）**：采用平滑 Reinhard 软拐点算法，专门压制大面积纯白背景的刺眼感，同时保留霓虹/粒子等高光层次与色相。
- **阴影提亮 / 黑位（-50 ~ +50）**：仅作用于暗部趾段；右移提亮暗部细节（如深色头发、夜景纹理），左移加深黑位增强 OLED / MiniLED 纵深感，不破坏纯黑。
- **自然饱和度（-100 ~ +100）+ 肤色保护**：优先增强低饱和度的环境色，避免高饱和区域过曝溢出；开启「肤色保护」可减弱暖桃/橙色区间的饱和度增幅，减少人物脸部发橙或发红。
- **3D LUT 调色（`.cube`）**：
  - 点击 **「选择 .cube」** 加载标准 Adobe `.cube` 3D LUT（支持最高 65³ 规格，硬件三线性插值）；
  - 采用 HDR 高光安全映射，在调色的同时完整保留 >1.0 的 HDR 高光动态范围，并通过 **LUT 混合强度（0–100%）** 精细控制叠加比例。

---

## 四、常见壁纸调参参考

| 壁纸类型 | 推荐配置思路 |
|---|---|
| **二次元亮色 / 纯白背景场景** | 风格选「柔和」或对比度 `85–95`；开启后处理，**高光柔和压缩 `25%–45%`** 防止背景刺眼 |
| **夜景 / 霓虹 / 赛博朋克壁纸** | 风格选「自然」或「鲜明」，峰值自动；如暗部死黑，可将 **阴影提亮调至 `+10 ~ +20`** |
| **实拍风景 / 电影感视频** | 风格「自然」+ 适当拉高 **自然饱和度 `+10 ~ +25`** 并开启「肤色保护」，可叠加电影感 `.cube` LUT（强度 `40%–70%`） |

---

## 五、配置文件、日志与应急开关

### 配置文件目录：`%LOCALAPPDATA%\RtxHdrWallpaper\`
- `config.json`：全局默认参数（HDR + 后处理）
- `wallpapers.json`：单壁纸 HDR 开关记录（`0` 禁用 / `1` 启用）
- `wallpaper-profiles.json`：单壁纸独立参数配置表
- `dxgi-proxy.log`：代理运行日志（交换链状态、帧计数、LUT 加载记录）
- `<Wallpaper Engine 目录>\ngx_hdr.log`：NVIDIA NGX 初始化与 TrueHDR 模型执行结果码

### 应急调试标志文件（在 `%LOCALAPPDATA%\RtxHdrWallpaper\` 下新建空文件即生效）
- `dxgi-proxy.off`：完全绕过代理，恢复原版 Wallpaper Engine 渲染（无需卸载）
- `dxgi-proxy-noexpand`：仅保留交换链包装，不做任何 HDR 处理

---

## 六、常见问题（FAQ）

1. **为什么感觉 HDR 没生效？**
   - 检查 Windows 系统设置中是否已开启 **HDR**；
   - 检查面板中「RTX HDR 实时增强」总开关与当前壁纸开关是否都处于开启状态；
   - 查看 `ngx_hdr.log` 确认 `TrueHDR.Available=1` 且 `EVALUATE -> 0x00000001`。
2. **切壁纸后面板里的壁纸名没有马上变？**
   - Wallpaper Engine 写入配置略有延迟，面板每 2.5 秒会自动刷新一次，也可直接点击「刷新」。
3. **为什么绝对不能把 `nvngx.dll` 放进 Wallpaper Engine 目录？**
   - `nvngx.dll` 会强制加载旧版 NGX 核心，导致 TrueHDR 初始化直接返回 `0xBAD00002 (PlatformError)`。目录中只需保留 `dxgi.dll` 与 `nvngx_truehdr.dll`。
4. **会显著影响玩游戏的性能吗？**
   - 在 Wallpaper Engine 设置中将「其他应用程序全屏 / 最大化时」设为 **暂停**（默认如此），玩游戏或看全屏视频时壁纸和 TrueHDR 都会自动停止渲染，零性能占用。

---

## 七、致谢与参考

- 本项目参考了 **[Luma HDR Photo Viewer](https://github.com/lueluelue12138/luma-hdr-photo-viewer)**。

