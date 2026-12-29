import React, { useState } from 'react';
import {
  CopyCheck,
  Cpu,
  FolderOpen,
  Layers,
  Minimize2,
  Monitor,
  Palette,
  Redo2,
  RotateCcw,
  Save,
  Settings,
  Share2,
  Sliders,
  Sparkles,
  Sun,
  Trash2,
  Undo2,
} from 'lucide-react';
import {
  BrushToolState,
  Config,
  HdrRegion,
  HistogramData,
  HostState,
  MaskCreateKind,
  MaskEditTarget,
  StudioInspectorTab,
  ThemeMode,
  WandToolState,
} from '../types';
import { ParsedCubeLut } from '../lib/hdrMath';
import { matchActivePreset, STYLE_PRESETS } from '../lib/presets';
import { FluentAccordion, FluentSegmented, FluentSlider, FluentToggle, useAnimatedMount } from './FluentControls';
import { FloatingMaskList } from './FloatingMaskList';
import { HistogramCurve } from './HistogramCurve';
import { MaskPanel } from './MaskPanel';
import { SettingsPopover } from './SettingsPopover';
import { StudioCanvas } from './StudioCanvas';

interface StudioViewProps {
  state: HostState;
  previewUrl: string | null;
  maskBuf: Uint8Array;
  maskRevision: number;
  hasBrushInk: boolean;
  parsedLut: ParsedCubeLut | null;
  inspectorTab: StudioInspectorTab;
  maskTarget: MaskEditTarget;
  activeRegionIdx: number;
  brushTool: BrushToolState;
  wandTool: WandToolState;
  eyedropperActive: boolean;
  compareOriginal: boolean;
  showRedOverlay: boolean;
  canUndo: boolean;
  canRedo: boolean;
  onUndo: () => void;
  onRedo: () => void;
  onSetInspectorTab: (tab: StudioInspectorTab) => void;
  onPatchConfig: (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => void;
  onSelectMonitor: (idx: number) => void;
  onCopyToOtherMonitors: () => void;
  onSetWallpaperHdr: (enabled: boolean) => void;
  onSaveWallpaperProfile: () => void;
  onClearWallpaperProfile: () => void;
  onPickLutFile: () => void;
  onOpenCompact: () => void;
  onOpenShareModal: () => void;
  onSetTheme: (theme: ThemeMode) => void;
  onSetGhostDrag: (enabled: boolean) => void;
  onOpenDataDir: () => void;
  onRunRepair: () => void;
  onDragStateChange: (dragging: boolean) => void;
  onCompareHold: (active: boolean) => void;
  onToggleRedOverlay: () => void;
  onRefreshBackbuffer: () => void;
  onOpenNativeOverlay: (tool?: number) => void;
  onCreateMask: (kind: MaskCreateKind) => void;
  onSelectRegion: (idx: number) => void;
  onSelectEditLayer: (idx: number) => void;
  onEnterBrushEdit: () => void;
  onEnterWandEdit: () => void;
  onUpdateRegion: (idx: number, patch: Partial<HdrRegion>, commit?: boolean) => void;
  onDeleteRegion: (idx: number) => void;
  onDuplicateRegion: (idx: number) => void;
  onReorderRegion: (fromIdx: number, toIdx: number) => void;
  onClearAllMasks: () => void;
  onClearBrushChannels: (channels: 1 | 2 | 3) => void;
  onBrushStrokePreview: (nextBuf: Uint8Array) => void;
  onBrushStrokeCommit: (nextBuf: Uint8Array) => void;
  onWandClick: (nx: number, ny: number) => void;
  onBrushToolChange: (patch: Partial<BrushToolState>) => void;
  onWandToolChange: (patch: Partial<WandToolState>) => void;
  onToggleEyedropper: () => void;
  onEyedropperPick: (hueDeg: number) => void;
}

function basename(path: string): string {
  if (!path) return '';
  const parts = path.split(/[/\\]/);
  return parts[parts.length - 1] || path;
}

export const StudioView: React.FC<StudioViewProps> = ({
  state,
  previewUrl,
  maskBuf,
  maskRevision,
  hasBrushInk,
  parsedLut,
  inspectorTab,
  maskTarget,
  activeRegionIdx,
  brushTool,
  wandTool,
  eyedropperActive,
  compareOriginal,
  showRedOverlay,
  canUndo,
  canRedo,
  onUndo,
  onRedo,
  onSetInspectorTab,
  onPatchConfig,
  onSelectMonitor,
  onCopyToOtherMonitors,
  onSetWallpaperHdr,
  onSaveWallpaperProfile,
  onClearWallpaperProfile,
  onPickLutFile,
  onOpenCompact,
  onOpenShareModal,
  onSetTheme,
  onSetGhostDrag,
  onOpenDataDir,
  onRunRepair,
  onDragStateChange,
  onCompareHold,
  onToggleRedOverlay,
  onRefreshBackbuffer,
  onOpenNativeOverlay,
  onCreateMask,
  onSelectRegion,
  onSelectEditLayer,
  onEnterBrushEdit,
  onEnterWandEdit,
  onUpdateRegion,
  onDeleteRegion,
  onDuplicateRegion,
  onReorderRegion,
  onClearAllMasks,
  onClearBrushChannels,
  onBrushStrokePreview,
  onBrushStrokeCommit,
  onWandClick,
  onBrushToolChange,
  onWandToolChange,
  onToggleEyedropper,
  onEyedropperPick,
}) => {
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [histogram, setHistogram] = useState<HistogramData | null>(null);
  const floatingMaskAnim = useAnimatedMount(inspectorTab === 'masks', 155);
  const [tiers, setTiers] = useState({
    l1: true,
    l2: true,
    l3: false, // L3 Hardware & Advanced collapsed by default for clean hierarchy
  });

  const { config, wallpaper, monitors, activeMonitor, uiPrefs } = state;
  const activePresetId = matchActivePreset(config);
  const activeMonObj = monitors.find((m) => m.key === activeMonitor) ?? monitors[0];
  const maskCount = config.regions.length + (config.regionBrushEnabled && hasBrushInk ? 1 : 0);

  return (
    <div className="studio-shell">
      {/* Top Win11 Command Bar */}
      <header className="studio-topbar">
        <div className="studio-topbar-group">
          <div className="brand-mark">
            <div className="brand-dot">HDR</div>
            <span className="brand-title">RTX HDR Studio</span>
            <span className="brand-ver">v{state.version}</span>
          </div>

          {monitors.length > 1 && (
            <>
              <div className="stage-dock-sep" />
              <FluentSegmented
                value={activeMonitor}
                onChange={(key) => {
                  const idx = monitors.findIndex((m) => m.key === key);
                  if (idx >= 0) onSelectMonitor(idx);
                }}
                itemStyle={{ height: 24, padding: '0 8px' }}
                options={monitors.map((m, idx) => ({
                  value: m.key || String(idx),
                  label: (
                    <>
                      <Monitor size={12} /> {m.primary ? '主屏' : `屏 ${idx + 1}`}
                    </>
                  ),
                }))}
              />
              <button
                type="button"
                className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
                title="将当前显示器参数同步复制到其他显示器"
                onClick={onCopyToOtherMonitors}
              >
                <CopyCheck size={14} />
              </button>
            </>
          )}

          <div className="stage-dock-sep" />
          <div className="wp-meta-line" style={{ maxWidth: 230 }}>
            <span className={`status-dot ${state.proxyInstalled ? 'ok' : 'warn'}`} />
            <span className="wp-title-ellipsis" title={wallpaper.title || '未检测到壁纸'}>
              {wallpaper.title || '等待壁纸…'}
            </span>
            {wallpaper.id && wallpaper.hasProfile && (
              <span className="badge accent" title="当前壁纸已保存独立预设">独立配置</span>
            )}
          </div>

          <button
            type="button"
            className="f-btn f-btn-primary f-btn-sm"
            disabled={!wallpaper.id}
            title={
              wallpaper.id
                ? '保存当前所有调色与蒙版参数为该壁纸的独立预设'
                : '未检测到当前 Wallpaper Engine 壁纸'
            }
            onClick={onSaveWallpaperProfile}
          >
            <Save size={13} /> {wallpaper.hasProfile ? '更新壁纸预设' : '保存壁纸预设'}
          </button>

          {wallpaper.id && wallpaper.hasProfile && (
            <button
              type="button"
              className="f-btn f-btn-ghost f-btn-sm"
              title="当前壁纸已启用独立预设，点击清除并恢复全局默认"
              onClick={onClearWallpaperProfile}
            >
              <RotateCcw size={12} /> 恢复全局
            </button>
          )}
        </div>

        <div className="studio-topbar-group">
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
            disabled={!canUndo}
            title="撤销 (Ctrl+Z)"
            onClick={onUndo}
          >
            <Undo2 size={15} />
          </button>
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
            disabled={!canRedo}
            title="重做 (Ctrl+Y / Ctrl+Shift+Z)"
            onClick={onRedo}
          >
            <Redo2 size={15} />
          </button>

          <div className="stage-dock-sep" />

          <button
            type="button"
            className="f-btn f-btn-sm"
            title="导出或导入 RTX1- 调色分享码"
            onClick={onOpenShareModal}
          >
            <Share2 size={13} /> 分享码
          </button>

          <div className="f-popover-wrap">
            <button
              type="button"
              className={`f-btn f-btn-ghost f-btn-icon f-btn-sm${settingsOpen ? ' f-btn-active' : ''}`}
              title="外观主题、Ghost Drag 与组件修复"
              onClick={() => setSettingsOpen((v) => !v)}
            >
              <Settings size={15} />
            </button>
            <SettingsPopover
              open={settingsOpen}
              onClose={() => setSettingsOpen(false)}
              uiPrefs={uiPrefs}
              version={state.version}
              proxyInstalled={state.proxyInstalled}
              weRunning={state.weRunning}
              onSetTheme={onSetTheme}
              onSetGhostDrag={onSetGhostDrag}
              onOpenDataDir={onOpenDataDir}
              onRunRepair={onRunRepair}
            />
          </div>

          <button
            type="button"
            className="f-btn f-btn-sm"
            title="切回不挡壁纸的精简悬浮模式"
            onClick={onOpenCompact}
          >
            <Minimize2 size={13} /> 精简模式
          </button>
        </div>
      </header>

      {/* Main Split Workspace: Left WebGL Preview + Right Unified Layered Inspector */}
      <div className="studio-workspace">
        <StudioCanvas
          config={config}
          previewUrl={previewUrl}
          previewRev={wallpaper.previewRev}
          maskBuf={maskBuf}
          maskRevision={maskRevision}
          hasBrushInk={hasBrushInk}
          parsedLut={parsedLut}
          peakNits={activeMonObj?.maxLum}
          sdrWhiteNits={activeMonObj?.sdrWhite}
          inspectorTab={inspectorTab}
          maskTarget={maskTarget}
          activeRegionIdx={activeRegionIdx}
          brushTool={brushTool}
          wandTool={wandTool}
          eyedropperActive={eyedropperActive}
          compareOriginal={compareOriginal}
          showRedOverlay={showRedOverlay}
          overlaySlot={
            floatingMaskAnim.mounted ? (
              <FloatingMaskList
                closing={floatingMaskAnim.closing}
                config={config}
                maskBuf={maskBuf}
                maskRevision={maskRevision}
                hasBrushInk={hasBrushInk}
                maskTarget={maskTarget}
                activeRegionIdx={activeRegionIdx}
                onPatchConfig={onPatchConfig}
                onCreateMask={onCreateMask}
                onSelectEditLayer={onSelectEditLayer}
                onEnterBrushEdit={onEnterBrushEdit}
                onEnterWandEdit={onEnterWandEdit}
                onUpdateRegion={onUpdateRegion}
                onDeleteRegion={onDeleteRegion}
                onReorderRegion={onReorderRegion}
                onClearAllMasks={onClearAllMasks}
              />
            ) : null
          }
          onCompareHold={onCompareHold}
          onToggleRedOverlay={onToggleRedOverlay}
          onToggleBorder={() =>
            onPatchConfig(
              { regionShowBorder: !config.regionShowBorder },
              { commit: true, saveToWallpaper: true }
            )
          }
          onRefreshBackbuffer={onRefreshBackbuffer}
          onOpenNativeOverlay={() => onOpenNativeOverlay()}
          onSelectRegion={onSelectRegion}
          onUpdateRegion={onUpdateRegion}
          onBrushStrokePreview={onBrushStrokePreview}
          onBrushStrokeCommit={onBrushStrokeCommit}
          onWandClick={onWandClick}
          onEyedropperPick={onEyedropperPick}
          onHistogram={setHistogram}
        />

        {/* Right Unified Inspector */}
        <aside className="studio-inspector">
          <div className="inspector-head">
            <FluentSegmented
              value={inspectorTab}
              onChange={onSetInspectorTab}
              style={{ width: '100%' }}
              options={[
                {
                  value: 'grade',
                  label: (
                    <>
                      <Sliders size={13} /> 全局调色
                    </>
                  ),
                },
                {
                  value: 'masks',
                  label: (
                    <>
                      <Layers size={13} /> 区域蒙版
                      {maskCount > 0 && (
                        <span className="badge accent" style={{ padding: '0 5px', fontSize: 10 }}>
                          {maskCount}
                        </span>
                      )}
                    </>
                  ),
                },
              ]}
            />
          </div>

          <div className="inspector-scroll">
            {inspectorTab === 'masks' ? (
              <div key="tab-masks" className="fluent-tab-pane">
                <MaskPanel
                  config={config}
                  maskTarget={maskTarget}
                  activeRegionIdx={activeRegionIdx}
                  brushTool={brushTool}
                  wandTool={wandTool}
                  eyedropperActive={eyedropperActive}
                  onPatchConfig={onPatchConfig}
                  onCreateMask={onCreateMask}
                  onUpdateRegion={onUpdateRegion}
                  onDuplicateRegion={onDuplicateRegion}
                  onClearBrushChannels={onClearBrushChannels}
                  onBrushToolChange={onBrushToolChange}
                  onWandToolChange={onWandToolChange}
                  onToggleEyedropper={onToggleEyedropper}
                  onOpenNativeOverlay={(tool) => onOpenNativeOverlay(tool)}
                  onDragStateChange={onDragStateChange}
                />
              </div>
            ) : (
              <div key="tab-grade" className="fluent-tab-pane">
                {/* L1: Core Exposure, HDR & Tone Curve (Default Open) */}
                <FluentAccordion
                  title="核心光影与 HDR"
                  tier="L1"
                  icon={<Sun size={14} color="var(--hdr-green)" />}
                  open={tiers.l1}
                  onToggle={() => setTiers((t) => ({ ...t, l1: !t.l1 }))}
                  rightSlot={
                    <FluentToggle
                      checked={config.hdrEnabled}
                      hdrAccent
                      small
                      ariaLabel="RTX HDR 总开关"
                      onChange={(v) => onPatchConfig({ hdrEnabled: v }, { commit: true })}
                    />
                  }
                >
                  {wallpaper.id && (
                    <div className="row-between" style={{ paddingTop: 4 }}>
                      <span className="f-slider-label">对当前壁纸启用 HDR 放行</span>
                      <FluentToggle
                        checked={wallpaper.hdrOn}
                        small
                        onChange={onSetWallpaperHdr}
                      />
                    </div>
                  )}

                  {/* Real-time Histogram + Interactive 5-Point Spline Curve */}
                  <HistogramCurve
                    histogram={histogram}
                    enabled={config.postEnabled && config.curveEnabled}
                    points={config.curvePoints}
                    onDragStateChange={onDragStateChange}
                    onToggle={(en) =>
                      onPatchConfig({ postEnabled: en ? true : config.postEnabled, curveEnabled: en }, { commit: true })
                    }
                    onChange={(pts) =>
                      onPatchConfig({ postEnabled: true, curveEnabled: true, curvePoints: pts })
                    }
                    onCommit={(pts) =>
                      onPatchConfig({ postEnabled: true, curveEnabled: true, curvePoints: pts }, { commit: true })
                    }
                  />

                  <div style={{ height: 1, background: 'var(--stroke-subtle)', margin: '2px 0' }} />

                  {/* Compact Preset Strip */}
                  <div className="row-gap" style={{ flexWrap: 'wrap' }}>
                    {STYLE_PRESETS.map((p) => (
                      <button
                        key={p.id}
                        type="button"
                        className={`f-btn f-btn-sm${activePresetId === p.id ? ' f-btn-active' : ''}`}
                        style={{ flex: '1 1 30%' }}
                        onClick={() => onPatchConfig({ hdrEnabled: true, ...p.patch }, { commit: true })}
                      >
                        {p.name}
                      </button>
                    ))}
                  </div>

                  <FluentSlider
                    label="HDR 对比度"
                    value={Math.round(config.contrast * 100)}
                    min={0}
                    max={100}
                    step={1}
                    defaultValue={50}
                    unit="%"
                    disabled={!config.hdrEnabled}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ contrast: v / 100, preset: -1 })}
                    onCommit={(v) => onPatchConfig({ contrast: v / 100, preset: -1 }, { commit: true })}
                  />

                  <FluentSlider
                    label="HDR 饱和度"
                    value={Math.round(config.saturation * 100)}
                    min={0}
                    max={100}
                    step={1}
                    defaultValue={50}
                    unit="%"
                    disabled={!config.hdrEnabled}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ saturation: v / 100, preset: -1 })}
                    onCommit={(v) => onPatchConfig({ saturation: v / 100, preset: -1 }, { commit: true })}
                  />

                  <FluentSlider
                    label="阴影提亮 / 暗部压黑"
                    value={config.shadowLift}
                    min={-50}
                    max={50}
                    step={1}
                    defaultValue={0}
                    centerZero
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ postEnabled: true, shadowLift: v })}
                    onCommit={(v) => onPatchConfig({ postEnabled: true, shadowLift: v }, { commit: true })}
                  />

                  <FluentSlider
                    label="高光柔化（Highlight Roll-off）"
                    value={config.highlightRolloff}
                    min={0}
                    max={100}
                    step={1}
                    defaultValue={0}
                    unit="%"
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ postEnabled: true, highlightRolloff: v })}
                    onCommit={(v) => onPatchConfig({ postEnabled: true, highlightRolloff: v }, { commit: true })}
                  />
                </FluentAccordion>

                {/* L2: Color, 3D LUT & Selective Bloom */}
                <FluentAccordion
                  title="色彩、LUT 与光晕"
                  tier="L2"
                  icon={<Palette size={14} color="var(--accent)" />}
                  open={tiers.l2}
                  onToggle={() => setTiers((t) => ({ ...t, l2: !t.l2 }))}
                  rightSlot={
                    <FluentToggle
                      checked={config.postEnabled}
                      small
                      ariaLabel="全局画面后处理开关"
                      onChange={(v) => onPatchConfig({ postEnabled: v }, { commit: true })}
                    />
                  }
                >
                  <FluentSlider
                    label="白平衡 · 色温"
                    value={config.whiteBalanceTemp}
                    min={-50}
                    max={50}
                    step={1}
                    defaultValue={0}
                    centerZero
                    disabled={!config.postEnabled}
                    trackGradient="linear-gradient(90deg, #3b82f6, #94a3b8, #f59e0b)"
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ whiteBalanceTemp: v })}
                    onCommit={(v) => onPatchConfig({ whiteBalanceTemp: v }, { commit: true })}
                  />

                  <FluentSlider
                    label="白平衡 · 色调"
                    value={config.whiteBalanceTint}
                    min={-50}
                    max={50}
                    step={1}
                    defaultValue={0}
                    centerZero
                    disabled={!config.postEnabled}
                    trackGradient="linear-gradient(90deg, #22c55e, #94a3b8, #ec4899)"
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ whiteBalanceTint: v })}
                    onCommit={(v) => onPatchConfig({ whiteBalanceTint: v }, { commit: true })}
                  />

                  <FluentSlider
                    label="自然饱和度（Vibrance）"
                    value={config.vibrance}
                    min={-100}
                    max={100}
                    step={1}
                    defaultValue={0}
                    centerZero
                    disabled={!config.postEnabled}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ vibrance: v })}
                    onCommit={(v) => onPatchConfig({ vibrance: v }, { commit: true })}
                  />

                  <div className="row-between">
                    <span className="f-slider-label">人像肤色保护</span>
                    <FluentToggle
                      checked={config.skinProtect}
                      disabled={!config.postEnabled}
                      small
                      onChange={(v) => onPatchConfig({ skinProtect: v }, { commit: true })}
                    />
                  </div>

                  {/* 3D LUT Picker */}
                  <div
                    className="col-gap"
                    style={{
                      padding: '8px 9px',
                      borderRadius: 7,
                      background: 'var(--bg-surface-subtle)',
                      border: '1px solid var(--stroke-subtle)',
                    }}
                  >
                    <div className="row-between">
                      <span style={{ fontSize: 12, fontWeight: 600 }}>3D LUT (.cube)</span>
                      <div className="row-gap">
                        <button type="button" className="f-btn f-btn-sm" onClick={onPickLutFile}>
                          <FolderOpen size={12} /> 选择
                        </button>
                        {config.lutPath && (
                          <button
                            type="button"
                            className="f-btn f-btn-danger f-btn-icon f-btn-sm"
                            title="清除 3D LUT"
                            onClick={() => onPatchConfig({ lutPath: '' }, { commit: true })}
                          >
                            <Trash2 size={12} />
                          </button>
                        )}
                      </div>
                    </div>
                    <span className="hint-text wp-title-ellipsis" title={config.lutPath || '未加载'}>
                      {config.lutPath ? basename(config.lutPath) : '未加载 LUT 文件'}
                    </span>
                    {config.lutPath && (
                      <FluentSlider
                        label="LUT 混合强度"
                        value={config.lutStrength}
                        min={0}
                        max={100}
                        step={1}
                        defaultValue={100}
                        unit="%"
                        disabled={!config.postEnabled}
                        onDragStateChange={onDragStateChange}
                        onChange={(v) => onPatchConfig({ lutStrength: v })}
                        onCommit={(v) => onPatchConfig({ lutStrength: v }, { commit: true })}
                      />
                    )}
                  </div>

                  {/* Selective HDR Bloom */}
                  <div className="row-between" style={{ paddingTop: 2 }}>
                    <span className="row-gap" style={{ fontSize: 12, fontWeight: 600 }}>
                      <Sparkles size={13} color="var(--warn-amber)" /> 选择性 HDR 辉光 (Bloom)
                    </span>
                    <button
                      type="button"
                      className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
                      title="重置 Bloom"
                      onClick={() =>
                        onPatchConfig({ bloomStrength: 0, bloomThreshold: 150, bloomRadius: 50 }, { commit: true })
                      }
                    >
                      <RotateCcw size={12} />
                    </button>
                  </div>

                  <FluentSlider
                    label="辉光强度"
                    value={config.bloomStrength}
                    min={0}
                    max={100}
                    step={1}
                    defaultValue={0}
                    unit="%"
                    disabled={!config.postEnabled}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ bloomStrength: v })}
                    onCommit={(v) => onPatchConfig({ bloomStrength: v }, { commit: true })}
                  />
                  {config.bloomStrength > 0 && (
                    <div className="fluent-sub-reveal">
                      <FluentSlider
                        label="亮部起辉阈值"
                        value={config.bloomThreshold}
                        min={100}
                        max={300}
                        step={5}
                        defaultValue={150}
                        unit="%"
                        disabled={!config.postEnabled}
                        onDragStateChange={onDragStateChange}
                        onChange={(v) => onPatchConfig({ bloomThreshold: v })}
                        onCommit={(v) => onPatchConfig({ bloomThreshold: v }, { commit: true })}
                      />
                      <FluentSlider
                        label="辉光扩散半径"
                        value={config.bloomRadius}
                        min={10}
                        max={100}
                        step={1}
                        defaultValue={50}
                        unit="%"
                        disabled={!config.postEnabled}
                        onDragStateChange={onDragStateChange}
                        onChange={(v) => onPatchConfig({ bloomRadius: v })}
                        onCommit={(v) => onPatchConfig({ bloomRadius: v }, { commit: true })}
                      />
                    </div>
                  )}
                </FluentAccordion>

                {/* L3: Hardware & Advanced Parameters (Collapsed by Default!) */}
                <FluentAccordion
                  title="硬件与高级参数"
                  tier="L3"
                  icon={<Cpu size={14} />}
                  open={tiers.l3}
                  onToggle={() => setTiers((t) => ({ ...t, l3: !t.l3 }))}
                >
                  <div className="row-between" style={{ paddingTop: 4 }}>
                    <div className="col-gap" style={{ gap: 1 }}>
                      <span style={{ fontSize: 12.5, fontWeight: 500 }}>NVIDIA VSR 视频超分</span>
                      <span className="hint-text">对视频类壁纸启用 RTX 超分辨率</span>
                    </div>
                    <FluentToggle
                      checked={config.vsrEnabled}
                      small
                      onChange={(v) => onPatchConfig({ vsrEnabled: v }, { commit: true })}
                    />
                  </div>

                  <div className="row-between">
                    <span className="f-slider-label">中灰亮度自动跟随系统 SDR 滑块</span>
                    <FluentToggle
                      checked={config.middleGrayAuto}
                      small
                      onChange={(v) => onPatchConfig({ middleGrayAuto: v }, { commit: true })}
                    />
                  </div>
                  <FluentSlider
                    label="中灰亮度（Middle Gray）"
                    value={config.middleGrayNits}
                    min={10}
                    max={100}
                    step={1}
                    defaultValue={45}
                    unit=" nits"
                    disabled={config.middleGrayAuto}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ middleGrayNits: v })}
                    onCommit={(v) => onPatchConfig({ middleGrayNits: v }, { commit: true })}
                  />

                  <div className="row-between">
                    <span className="f-slider-label">峰值亮度自动读取显示器 EDID</span>
                    <FluentToggle
                      checked={config.peakAuto}
                      small
                      onChange={(v) => onPatchConfig({ peakAuto: v }, { commit: true })}
                    />
                  </div>
                  <FluentSlider
                    label="峰值亮度（Peak Nits）"
                    value={config.peakNits}
                    min={400}
                    max={2000}
                    step={10}
                    defaultValue={1260}
                    unit=" nits"
                    disabled={config.peakAuto}
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onPatchConfig({ peakNits: v })}
                    onCommit={(v) => onPatchConfig({ peakNits: v }, { commit: true })}
                  />

                  {activeMonObj && (
                    <div
                      style={{
                        padding: '8px 10px',
                        borderRadius: 7,
                        background: 'var(--bg-surface-subtle)',
                        border: '1px solid var(--stroke-subtle)',
                        fontSize: 11.5,
                        color: 'var(--text-secondary)',
                      }}
                      className="col-gap"
                    >
                      <div className="row-between">
                        <span>当前显示器</span>
                        <span className="tabular">{activeMonObj.w}×{activeMonObj.h}</span>
                      </div>
                      <div className="row-between">
                        <span>Windows HDR / SDR 白点</span>
                        <span className="tabular">
                          {activeMonObj.hdrOn ? '开启' : '关闭'} · {Math.round(activeMonObj.sdrWhite)} nits
                        </span>
                      </div>
                      <div className="row-between">
                        <span>报告最大亮度</span>
                        <span className="tabular">
                          {activeMonObj.maxLum > 0 ? `${Math.round(activeMonObj.maxLum)} nits` : '自动'}
                        </span>
                      </div>
                    </div>
                  )}
                </FluentAccordion>
              </div>
            )}
          </div>
        </aside>
      </div>
    </div>
  );
};
