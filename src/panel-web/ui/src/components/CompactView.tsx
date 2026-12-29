import React, { useState } from 'react';
import {
  ArrowUpRight,
  ChevronDown,
  ChevronRight,
  Eye,
  Monitor,
  Settings,
  Share2,
  Sparkles,
} from 'lucide-react';
import { Config, HostState, ThemeMode } from '../types';
import { clampInt } from '../lib/hdrMath';
import { matchActivePreset, STYLE_PRESETS, StylePreset } from '../lib/presets';
import { FluentSegmented, FluentSlider, FluentToggle } from './FluentControls';
import { SettingsPopover } from './SettingsPopover';

interface CompactViewProps {
  state: HostState;
  comparing: boolean;
  onCompareHold: (active: boolean) => void;
  onPatchConfig: (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => void;
  onApplyPreset: (preset: StylePreset) => void;
  onSelectMonitor: (idx: number) => void;
  onSetWallpaperHdr: (enabled: boolean) => void;
  onOpenStudio: () => void;
  onOpenShareModal: () => void;
  onSetTheme: (theme: ThemeMode) => void;
  onSetGhostDrag: (enabled: boolean) => void;
  onOpenDataDir: () => void;
  onRunRepair: () => void;
  onDragStateChange: (dragging: boolean) => void;
}

export const CompactView: React.FC<CompactViewProps> = ({
  state,
  comparing,
  onCompareHold,
  onPatchConfig,
  onApplyPreset,
  onSelectMonitor,
  onSetWallpaperHdr,
  onOpenStudio,
  onOpenShareModal,
  onSetTheme,
  onSetGhostDrag,
  onOpenDataDir,
  onRunRepair,
  onDragStateChange,
}) => {
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [presetsOpen, setPresetsOpen] = useState(false);
  const { config, wallpaper, monitors, activeMonitor, uiPrefs } = state;
  const activePresetId = matchActivePreset(config);
  const activePresetObj = STYLE_PRESETS.find((p) => p.id === activePresetId);
  const activeMonObj = monitors.find((m) => m.key === activeMonitor) ?? monitors[0];

  // Intuitive Brightness slider (maps middleGrayNits 15..90; default auto ~45)
  const brightnessVal = config.middleGrayAuto ? 45 : config.middleGrayNits;
  const contrastPct = Math.round(config.contrast * 100);
  const satPct = Math.round(config.saturation * 100);

  return (
    <div className="compact-shell">
      {/* Top Bar */}
      <header className="compact-header">
        <div className="brand-mark">
          <div className="brand-dot">HDR</div>
          <div style={{ minWidth: 0 }}>
            <span className="brand-title">RTX HDR</span>
            <span className="brand-ver">v{state.version}</span>
          </div>
        </div>

        <div className="row-gap">
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon"
            title="导入 / 导出调色分享码"
            onClick={onOpenShareModal}
          >
            <Share2 size={15} />
          </button>

          <div className="f-popover-wrap">
            <button
              type="button"
              className={`f-btn f-btn-ghost f-btn-icon${settingsOpen ? ' f-btn-active' : ''}`}
              title="外观与偏好设置"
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
        </div>
      </header>

      {/* Multi-monitor switcher (only shown when >1 monitor) */}
      {monitors.length > 1 && (
        <FluentSegmented
          value={activeMonitor}
          onChange={(key) => {
            const idx = monitors.findIndex((m) => m.key === key);
            if (idx >= 0) onSelectMonitor(idx);
          }}
          options={monitors.map((m, idx) => ({
            value: m.key || String(idx),
            label: (
              <>
                <Monitor size={12} />
                {m.primary ? '主屏' : `副屏 ${idx + 1}`}
              </>
            ),
          }))}
        />
      )}

      {/* Hero Master Switch Card */}
      <section className="f-card hero-card">
        <div className="hero-top">
          <div className="col-gap" style={{ gap: 2, minWidth: 0 }}>
            <div className="row-gap">
              <span style={{ fontWeight: 650, fontSize: 14 }}>RTX TrueHDR 实时增强</span>
              {activeMonObj?.hdrOn ? (
                <span className="badge green">HDR 已开</span>
              ) : (
                <span className="badge">SDR 输出</span>
              )}
            </div>
            <div className="wp-meta-line">
              <span className={`status-dot ${state.proxyInstalled ? 'ok' : 'warn'}`} />
              <span className="wp-title-ellipsis" title={wallpaper.title || '未检测到壁纸'}>
                {wallpaper.title || '等待 Wallpaper Engine 壁纸…'}
              </span>
            </div>
          </div>

          <FluentToggle
            checked={config.hdrEnabled}
            hdrAccent
            ariaLabel="RTX HDR 总开关"
            onChange={(v) => onPatchConfig({ hdrEnabled: v }, { commit: true })}
          />
        </div>

        {wallpaper.id && (
          <div
            className="row-between"
            style={{
              paddingTop: 8,
              borderTop: '1px solid var(--stroke-subtle)',
              fontSize: 12,
            }}
          >
            <div className="row-gap">
              <span className="hint-text">当前壁纸启用 HDR</span>
              {wallpaper.hasProfile && <span className="badge accent">独立配置</span>}
            </div>
            <FluentToggle
              checked={wallpaper.hdrOn}
              small
              ariaLabel="当前壁纸 HDR 开关"
              onChange={onSetWallpaperHdr}
            />
          </div>
        )}
      </section>

      {/* One-Click Style Presets (collapsible drawer, collapsed by default) */}
      <section className="f-card" style={{ padding: '10px 12px' }}>
        <button
          type="button"
          className="row-between"
          onClick={() => setPresetsOpen((v) => !v)}
          style={{
            width: '100%',
            background: 'transparent',
            border: 'none',
            padding: 0,
            color: 'inherit',
            cursor: 'pointer',
          }}
        >
          <span className="row-gap" style={{ fontWeight: 600, fontSize: 12.5 }}>
            <Sparkles size={14} color="var(--accent)" /> 风格预设
            {!presetsOpen && (
              <span className="badge" style={{ fontWeight: 500 }}>
                {activePresetObj ? activePresetObj.name : '自定义'}
              </span>
            )}
          </span>
          <span className="row-gap hint-text" style={{ gap: 4 }}>
            {presetsOpen ? '收起' : '一键出片'}
            {presetsOpen ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
          </span>
        </button>

        {presetsOpen && (
          <div className="preset-grid fluent-sub-reveal" style={{ marginTop: 9 }}>
            {STYLE_PRESETS.map((p) => {
              const active = activePresetId === p.id;
              return (
                <button
                  key={p.id}
                  type="button"
                  className={`preset-tile${active ? ' active' : ''}`}
                  onClick={() => onApplyPreset(p)}
                >
                  <div className="preset-swatch" style={{ background: p.gradient }} />
                  <span className="preset-name">{p.name}</span>
                  <span className="preset-sub">{p.subtitle}</span>
                </button>
              );
            })}
          </div>
        )}
      </section>

      {/* 3 Intuitive High-Frequency Sliders */}
      <section className="f-card col-gap" style={{ padding: '10px 13px', gap: 9 }}>
        <div className="row-between">
          <span style={{ fontWeight: 600, fontSize: 12.5 }}>直觉微调</span>
          <span className="hint-text">点数字直输 · 双击复位</span>
        </div>

        <FluentSlider
          label={config.middleGrayAuto ? '画面亮度（自动中灰）' : '画面亮度'}
          value={brightnessVal}
          min={15}
          max={90}
          step={1}
          defaultValue={45}
          unit=" nits"
          disabled={!config.hdrEnabled}
          onDragStateChange={onDragStateChange}
          onChange={(v) =>
            onPatchConfig({
              middleGrayAuto: v === 45,
              middleGrayNits: clampInt(v, 10, 100),
            })
          }
          onCommit={(v) =>
            onPatchConfig(
              { middleGrayAuto: v === 45, middleGrayNits: clampInt(v, 10, 100) },
              { commit: true }
            )
          }
        />

        <FluentSlider
          label="对比质感"
          value={contrastPct}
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
          label="色彩鲜艳"
          value={satPct}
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
      </section>

      {/* Compact Footer Actions */}
      <footer className="row-gap" style={{ marginTop: 'auto', paddingTop: 2 }}>
        <button
          type="button"
          className={`f-btn${comparing ? ' f-btn-active' : ''}`}
          style={{ flex: 1 }}
          title="按住可实时旁路增强对比原生壁纸（松开恢复，快捷键 \ ）"
          onPointerDown={(e) => {
            if (e.button !== 0) return;
            e.preventDefault();
            e.currentTarget.setPointerCapture(e.pointerId);
            onCompareHold(true);
          }}
          onPointerUp={(e) => {
            if (e.currentTarget.hasPointerCapture(e.pointerId)) {
              e.currentTarget.releasePointerCapture(e.pointerId);
            }
            onCompareHold(false);
          }}
          onPointerCancel={() => onCompareHold(false)}
          onLostPointerCapture={() => comparing && onCompareHold(false)}
        >
          <Eye size={14} /> {comparing ? '松开恢复效果' : '按住对比原图'}
        </button>
        <button
          type="button"
          className="f-btn f-btn-primary"
          style={{ flex: 1.25 }}
          onClick={onOpenStudio}
        >
          展开专业工作台 <ArrowUpRight size={14} />
        </button>
      </footer>
    </div>
  );
};
