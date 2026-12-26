import React, { useState } from 'react';
import {
  Brush,
  Contrast,
  Copy,
  Eraser,
  Layers,
  Palette,
  Pipette,
  RotateCcw,
  Scan,
  SlidersHorizontal,
  Square,
  SunMedium,
  Trash2,
  Wand2,
} from 'lucide-react';
import {
  BrushToolState,
  Config,
  HdrRegion,
  MaskCreateKind,
  MaskEditTarget,
  MAX_REGIONS,
  WandToolState,
} from '../types';
import {
  defaultDiamondPts,
  maskDisplayName,
  maxRegionStrength,
  modeColorHex,
  modeLabel,
  polygonPresetPts,
} from '../lib/hdrMath';
import { FluentAccordion, FluentSlider, FluentToggle } from './FluentControls';

interface MaskPanelProps {
  config: Config;
  maskTarget: MaskEditTarget;
  activeRegionIdx: number;
  brushTool: BrushToolState;
  wandTool: WandToolState;
  eyedropperActive: boolean;
  onPatchConfig: (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => void;
  onCreateMask: (kind: MaskCreateKind) => void;
  onUpdateRegion: (idx: number, patch: Partial<HdrRegion>, commit?: boolean) => void;
  onDuplicateRegion: (idx: number) => void;
  onClearBrushChannels: (channels: 1 | 2 | 3) => void;
  onBrushToolChange: (patch: Partial<BrushToolState>) => void;
  onWandToolChange: (patch: Partial<WandToolState>) => void;
  onToggleEyedropper: () => void;
  onOpenNativeOverlay: (tool: number) => void;
  onDragStateChange: (dragging: boolean) => void;
}

/**
 * Lightroom-style right-inspector Mask Parameter Editor.
 * The compact Mask List itself lives as a draggable floating overlay over the
 * preview stage (FloatingMaskList), so this panel is dedicated purely to
 * adjusting parameters of the currently selected mask / tool.
 */
export const MaskPanel: React.FC<MaskPanelProps> = ({
  config,
  maskTarget,
  activeRegionIdx,
  brushTool,
  wandTool,
  eyedropperActive,
  onPatchConfig,
  onCreateMask,
  onUpdateRegion,
  onDuplicateRegion,
  onClearBrushChannels,
  onBrushToolChange,
  onWandToolChange,
  onToggleEyedropper,
  onOpenNativeOverlay,
  onDragStateChange,
}) => {
  const [openSec, setOpenSec] = useState({
    effect: true,
    shape: true,
    range: false,
    color: false,
  });

  const activeReg =
    maskTarget === 'layer' && activeRegionIdx >= 0 && activeRegionIdx < config.regions.length
      ? config.regions[activeRegionIdx]
      : null;

  // ---------------- Brush Tool Parameters ----------------
  if (maskTarget === 'brush') {
    return (
      <div className="col-gap">
        <section className="f-card col-gap" style={{ padding: 12, gap: 11 }}>
          <div className="row-between">
            <div className="row-gap">
              <Brush size={14} color="var(--hdr-green)" />
              <span style={{ fontWeight: 600 }}>手绘画笔参数</span>
            </div>
            <FluentToggle
              checked={config.regionBrushEnabled}
              hdrAccent
              small
              ariaLabel="启用画笔蒙版层"
              onChange={(v) =>
                onPatchConfig({ regionEnabled: true, regionBrushEnabled: v }, { commit: true, saveToWallpaper: true })
              }
            />
          </div>

          <div className="f-segmented">
            <button
              type="button"
              className={`f-seg-item${brushTool.mode === 0 ? ' active' : ''}`}
              onClick={() => onBrushToolChange({ mode: 0 })}
            >
              HDR 点亮
            </button>
            <button
              type="button"
              className={`f-seg-item${brushTool.mode === 1 ? ' active' : ''}`}
              onClick={() => onBrushToolChange({ mode: 1 })}
            >
              SDR 排除
            </button>
            <button
              type="button"
              className={`f-seg-item${brushTool.mode === 2 ? ' active' : ''}`}
              onClick={() => onBrushToolChange({ mode: 2 })}
            >
              <Eraser size={12} /> 橡皮
            </button>
          </div>

          <FluentSlider
            label="画笔大小（快捷键 [ / ]）"
            value={brushTool.radius}
            min={6}
            max={64}
            step={1}
            defaultValue={22}
            unit=" px"
            onChange={(v) => onBrushToolChange({ radius: v })}
          />
          <FluentSlider
            label="笔刷羽化"
            value={Math.round(brushTool.feather * 100)}
            min={0}
            max={100}
            step={1}
            defaultValue={55}
            unit="%"
            onChange={(v) => onBrushToolChange({ feather: v / 100 })}
          />
          <FluentSlider
            label="HDR 点亮强度"
            value={config.regionBrushStrength}
            min={0}
            max={150}
            step={1}
            defaultValue={100}
            unit="%"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onPatchConfig({ regionBrushStrength: v }, { saveToWallpaper: true })}
            onCommit={(v) => onPatchConfig({ regionBrushStrength: v }, { commit: true, saveToWallpaper: true })}
          />
          <FluentSlider
            label="SDR 排除强度"
            value={config.regionBrushExcludeStrength}
            min={0}
            max={100}
            step={1}
            defaultValue={100}
            unit="%"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onPatchConfig({ regionBrushExcludeStrength: v }, { saveToWallpaper: true })}
            onCommit={(v) => onPatchConfig({ regionBrushExcludeStrength: v }, { commit: true, saveToWallpaper: true })}
          />
          <FluentSlider
            label="画笔亮度门槛"
            value={config.regionBrushLumaMin}
            min={0}
            max={95}
            step={1}
            defaultValue={0}
            unit="%"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onPatchConfig({ regionBrushLumaMin: v }, { saveToWallpaper: true })}
            onCommit={(v) => onPatchConfig({ regionBrushLumaMin: v }, { commit: true, saveToWallpaper: true })}
          />

          <div className="row-gap">
            <button
              type="button"
              className="f-btn f-btn-sm"
              style={{ flex: 1 }}
              onClick={() => onOpenNativeOverlay(4)}
            >
              <Scan size={13} /> 全屏桌面手绘
            </button>
            <button
              type="button"
              className="f-btn f-btn-danger f-btn-sm"
              onClick={() => onClearBrushChannels(3)}
            >
              <Trash2 size={13} /> 清空画笔
            </button>
          </div>
          <span className="hint-text">提示：在左侧画布左键涂抹，右键临时橡皮擦</span>
        </section>
      </div>
    );
  }

  // ---------------- Magic Wand Tool Parameters ----------------
  if (maskTarget === 'wand') {
    return (
      <div className="col-gap">
        <section className="f-card col-gap" style={{ padding: 12, gap: 11 }}>
          <div className="row-between">
            <div className="row-gap">
              <Wand2 size={14} color="var(--accent)" />
              <span style={{ fontWeight: 600 }}>魔棒选区参数</span>
            </div>
            <FluentToggle
              checked={config.regionBrushEnabled}
              hdrAccent
              small
              ariaLabel="启用像素选区层"
              onChange={(v) =>
                onPatchConfig({ regionEnabled: true, regionBrushEnabled: v }, { commit: true, saveToWallpaper: true })
              }
            />
          </div>

          <div className="f-segmented">
            <button
              type="button"
              className={`f-seg-item${wandTool.target === 0 ? ' active' : ''}`}
              onClick={() => onWandToolChange({ target: 0 })}
            >
              点亮 HDR
            </button>
            <button
              type="button"
              className={`f-seg-item${wandTool.target === 1 ? ' active' : ''}`}
              onClick={() => onWandToolChange({ target: 1 })}
            >
              排除 SDR
            </button>
            <button
              type="button"
              className={`f-seg-item${wandTool.target === 2 ? ' active' : ''}`}
              onClick={() => onWandToolChange({ target: 2 })}
            >
              擦除
            </button>
          </div>

          <FluentSlider
            label="色彩容差"
            value={wandTool.tolerance}
            min={4}
            max={80}
            step={1}
            defaultValue={22}
            onChange={(v) => onWandToolChange({ tolerance: v })}
          />
          <FluentSlider
            label="边缘羽化次数"
            value={wandTool.feather}
            min={0}
            max={6}
            step={1}
            defaultValue={2}
            onChange={(v) => onWandToolChange({ feather: v })}
          />
          <div className="row-between">
            <span className="f-slider-label">仅选择连通区域</span>
            <FluentToggle
              checked={wandTool.contiguous}
              small
              onChange={(v) => onWandToolChange({ contiguous: v })}
            />
          </div>

          <div className="row-gap">
            <button
              type="button"
              className="f-btn f-btn-sm"
              style={{ flex: 1 }}
              onClick={() => onOpenNativeOverlay(5)}
            >
              <Scan size={13} /> 全屏桌面魔棒
            </button>
            <button
              type="button"
              className="f-btn f-btn-danger f-btn-sm"
              onClick={() => onClearBrushChannels(3)}
            >
              <Trash2 size={13} /> 清空
            </button>
          </div>
          <span className="hint-text">提示：直接点击左侧画布中想要提亮或排除的颜色区域</span>
        </section>
      </div>
    );
  }

  // ---------------- Selected Geometric / Range Layer Parameters ----------------
  if (activeReg) {
    const maxStr = maxRegionStrength(activeReg.mode);
    return (
      <div className="col-gap">
        <div className="f-card row-between" style={{ padding: '8px 10px' }}>
          <div className="row-gap" style={{ minWidth: 0 }}>
            <span
              style={{
                width: 8,
                height: 8,
                borderRadius: '50%',
                background: modeColorHex(activeReg.mode),
                flexShrink: 0,
              }}
            />
            <span
              style={{
                fontWeight: 650,
                fontSize: 13,
                overflow: 'hidden',
                textOverflow: 'ellipsis',
                whiteSpace: 'nowrap',
              }}
            >
              {maskDisplayName(activeReg, activeRegionIdx)}
            </span>
          </div>

          <div className="row-gap">
            <button
              type="button"
              className={`f-btn f-btn-sm${activeReg.inverted ? ' f-btn-active' : ''}`}
              title="反相此蒙版选区"
              onClick={() => onUpdateRegion(activeRegionIdx, { inverted: !activeReg.inverted }, true)}
            >
              <Contrast size={13} /> 反相
            </button>
            <button
              type="button"
              className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
              title="复制此蒙版"
              disabled={config.regions.length >= MAX_REGIONS}
              onClick={() => onDuplicateRegion(activeRegionIdx)}
            >
              <Copy size={13} />
            </button>
            <button
              type="button"
              className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
              title="重置此蒙版参数"
              onClick={() =>
                onUpdateRegion(
                  activeRegionIdx,
                  {
                    angle: 0,
                    radius: 0,
                    feather: 3,
                    strength: 100,
                    lumaMin: 0,
                    hueEnabled: false,
                    temp: 0,
                    contrast: 0,
                    saturation: 0,
                    inverted: false,
                  },
                  true
                )
              }
            >
              <RotateCcw size={13} />
            </button>
          </div>
        </div>

        {/* Shape Selector */}
        <div className="f-segmented">
          {[
            { id: 0, label: '矩形' },
            { id: 1, label: '椭圆' },
            { id: 2, label: '渐变' },
            { id: 3, label: '多边形' },
          ].map((s) => (
            <button
              key={s.id}
              type="button"
              className={`f-seg-item${activeReg.shape === s.id ? ' active' : ''}`}
              onClick={() => {
                const patch: Partial<HdrRegion> = { shape: s.id };
                if (s.id === 2 && activeReg.shape !== 2) {
                  patch.x = 0.5; patch.y = 0.15; patch.w = 0.5; patch.h = 0.85;
                } else if (s.id === 3 && activeReg.pts.length < 3) {
                  patch.pts = defaultDiamondPts(activeReg.x, activeReg.y, activeReg.w, activeReg.h);
                } else if ((s.id === 0 || s.id === 1) && activeReg.shape === 2) {
                  patch.x = 0.25; patch.y = 0.2; patch.w = 0.5; patch.h = 0.6;
                }
                onUpdateRegion(activeRegionIdx, patch, true);
              }}
            >
              {s.label}
            </button>
          ))}
        </div>

        {/* Section 1: Effect & Feather */}
        <FluentAccordion
          title="效果与羽化"
          open={openSec.effect}
          onToggle={() => setOpenSec((s) => ({ ...s, effect: !s.effect }))}
          icon={<SlidersHorizontal size={13} />}
        >
          <div className="f-segmented">
            {[0, 1, 2].map((m) => (
              <button
                key={m}
                type="button"
                className={`f-seg-item${activeReg.mode === m ? ' active' : ''}`}
                onClick={() =>
                  onUpdateRegion(
                    activeRegionIdx,
                    { mode: m, strength: Math.min(activeReg.strength, maxRegionStrength(m)) },
                    true
                  )
                }
              >
                <span
                  style={{
                    width: 7,
                    height: 7,
                    borderRadius: '50%',
                    background: modeColorHex(m),
                  }}
                />
                {modeLabel(m)}
              </button>
            ))}
          </div>

          <FluentSlider
            label="作用强度"
            value={Math.round(activeReg.strength)}
            min={0}
            max={maxStr}
            step={1}
            defaultValue={100}
            unit="%"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onUpdateRegion(activeRegionIdx, { strength: v })}
            onCommit={(v) => onUpdateRegion(activeRegionIdx, { strength: v }, true)}
          />
          {activeReg.shape !== 2 && (
            <FluentSlider
              label="边缘羽化"
              value={Number(activeReg.feather.toFixed(1))}
              min={0}
              max={20}
              step={0.5}
              defaultValue={3}
              unit="%"
              onDragStateChange={onDragStateChange}
              onChange={(v) => onUpdateRegion(activeRegionIdx, { feather: v })}
              onCommit={(v) => onUpdateRegion(activeRegionIdx, { feather: v }, true)}
            />
          )}
        </FluentAccordion>

        {/* Section 2: Shape Fine-tuning */}
        <FluentAccordion
          title="形状微调"
          open={openSec.shape}
          onToggle={() => setOpenSec((s) => ({ ...s, shape: !s.shape }))}
          icon={<Square size={13} />}
        >
          {activeReg.shape === 2 ? (
            <div className="row-gap" style={{ flexWrap: 'wrap' }}>
              <button
                type="button"
                className="f-btn f-btn-sm"
                onClick={() => onUpdateRegion(activeRegionIdx, { x: 0.5, y: 0.1, w: 0.5, h: 0.85 }, true)}
              >
                上 → 下
              </button>
              <button
                type="button"
                className="f-btn f-btn-sm"
                onClick={() => onUpdateRegion(activeRegionIdx, { x: 0.5, y: 0.9, w: 0.5, h: 0.15 }, true)}
              >
                下 → 上
              </button>
              <button
                type="button"
                className="f-btn f-btn-sm"
                onClick={() => onUpdateRegion(activeRegionIdx, { x: 0.1, y: 0.5, w: 0.85, h: 0.5 }, true)}
              >
                左 → 右
              </button>
              <button
                type="button"
                className="f-btn f-btn-sm"
                onClick={() =>
                  onUpdateRegion(
                    activeRegionIdx,
                    { x: activeReg.w, y: activeReg.h, w: activeReg.x, h: activeReg.y },
                    true
                  )
                }
              >
                反转方向
              </button>
            </div>
          ) : activeReg.shape === 3 ? (
            <div className="col-gap">
              <div className="row-gap" style={{ flexWrap: 'wrap' }}>
                {(
                  [
                    ['diamond', '菱形'],
                    ['triangle', '三角'],
                    ['trapezoid', '梯形'],
                    ['hex', '六边形'],
                  ] as const
                ).map(([k, lbl]) => (
                  <button
                    key={k}
                    type="button"
                    className="f-btn f-btn-sm"
                    style={{ flex: 1 }}
                    onClick={() => onUpdateRegion(activeRegionIdx, { pts: polygonPresetPts(k) }, true)}
                  >
                    {lbl}
                  </button>
                ))}
              </div>
              <span className="hint-text">画布拖拽顶点 · 双击加点（最多 12 点）· 右键删点</span>
            </div>
          ) : (
            <>
              <FluentSlider
                label="旋转角度"
                value={Math.round(activeReg.angle)}
                min={-180}
                max={180}
                step={1}
                defaultValue={0}
                unit="°"
                centerZero
                onDragStateChange={onDragStateChange}
                onChange={(v) => onUpdateRegion(activeRegionIdx, { angle: v })}
                onCommit={(v) => onUpdateRegion(activeRegionIdx, { angle: v }, true)}
              />
              {activeReg.shape === 0 && (
                <FluentSlider
                  label="圆角半径"
                  value={Math.round(activeReg.radius)}
                  min={0}
                  max={100}
                  step={1}
                  defaultValue={0}
                  unit="%"
                  onDragStateChange={onDragStateChange}
                  onChange={(v) => onUpdateRegion(activeRegionIdx, { radius: v })}
                  onCommit={(v) => onUpdateRegion(activeRegionIdx, { radius: v }, true)}
                />
              )}
              <div className="row-gap">
                <div style={{ flex: 1 }}>
                  <FluentSlider
                    label="宽"
                    value={Math.round(activeReg.w * 100)}
                    min={4}
                    max={100}
                    step={1}
                    defaultValue={50}
                    unit="%"
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onUpdateRegion(activeRegionIdx, { w: v / 100 })}
                    onCommit={(v) => onUpdateRegion(activeRegionIdx, { w: v / 100 }, true)}
                  />
                </div>
                <div style={{ flex: 1 }}>
                  <FluentSlider
                    label="高"
                    value={Math.round(activeReg.h * 100)}
                    min={4}
                    max={100}
                    step={1}
                    defaultValue={60}
                    unit="%"
                    onDragStateChange={onDragStateChange}
                    onChange={(v) => onUpdateRegion(activeRegionIdx, { h: v / 100 })}
                    onCommit={(v) => onUpdateRegion(activeRegionIdx, { h: v / 100 }, true)}
                  />
                </div>
              </div>
            </>
          )}
        </FluentAccordion>

        {/* Section 3: Luminance & Color Range Gate */}
        <FluentAccordion
          title="范围限定（亮度 / 色相）"
          open={openSec.range}
          onToggle={() => setOpenSec((s) => ({ ...s, range: !s.range }))}
          icon={<SunMedium size={13} />}
        >
          <FluentSlider
            label="亮度门槛（仅作用于亮于此值）"
            value={Math.round(activeReg.lumaMin)}
            min={0}
            max={95}
            step={1}
            defaultValue={0}
            unit="%"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onUpdateRegion(activeRegionIdx, { lumaMin: v })}
            onCommit={(v) => onUpdateRegion(activeRegionIdx, { lumaMin: v }, true)}
          />
          <div className="row-between">
            <span className="f-slider-label">按色相范围限定</span>
            <div className="row-gap">
              <button
                type="button"
                className={`f-btn f-btn-sm${eyedropperActive ? ' f-btn-active' : ''}`}
                title="在左侧画布点击直接拾取目标色相"
                onClick={onToggleEyedropper}
              >
                <Pipette size={13} /> 吸色
              </button>
              <FluentToggle
                checked={activeReg.hueEnabled}
                small
                onChange={(v) => onUpdateRegion(activeRegionIdx, { hueEnabled: v }, true)}
              />
            </div>
          </div>
          {activeReg.hueEnabled && (
            <>
              <FluentSlider
                label="目标色相"
                value={Math.round(activeReg.hueCenter)}
                min={0}
                max={360}
                step={1}
                defaultValue={180}
                unit="°"
                trackGradient="linear-gradient(90deg, #ff3b30, #ffcc00, #34c759, #00c7be, #007aff, #af52de, #ff3b30)"
                onDragStateChange={onDragStateChange}
                onChange={(v) => onUpdateRegion(activeRegionIdx, { hueCenter: v })}
                onCommit={(v) => onUpdateRegion(activeRegionIdx, { hueCenter: v }, true)}
              />
              <FluentSlider
                label="色相容差范围"
                value={Math.round(activeReg.hueRange)}
                min={5}
                max={90}
                step={1}
                defaultValue={35}
                unit="°"
                onDragStateChange={onDragStateChange}
                onChange={(v) => onUpdateRegion(activeRegionIdx, { hueRange: v })}
                onCommit={(v) => onUpdateRegion(activeRegionIdx, { hueRange: v }, true)}
              />
            </>
          )}
        </FluentAccordion>

        {/* Section 4: Local Grade */}
        <FluentAccordion
          title="局部调色"
          open={openSec.color}
          onToggle={() => setOpenSec((s) => ({ ...s, color: !s.color }))}
          icon={<Palette size={13} />}
        >
          <FluentSlider
            label="局部色温"
            value={activeReg.temp}
            min={-50}
            max={50}
            step={1}
            defaultValue={0}
            centerZero
            trackGradient="linear-gradient(90deg, #3b82f6, #94a3b8, #f59e0b)"
            onDragStateChange={onDragStateChange}
            onChange={(v) => onUpdateRegion(activeRegionIdx, { temp: v })}
            onCommit={(v) => onUpdateRegion(activeRegionIdx, { temp: v }, true)}
          />
          <FluentSlider
            label="局部对比度"
            value={activeReg.contrast}
            min={-50}
            max={50}
            step={1}
            defaultValue={0}
            centerZero
            onDragStateChange={onDragStateChange}
            onChange={(v) => onUpdateRegion(activeRegionIdx, { contrast: v })}
            onCommit={(v) => onUpdateRegion(activeRegionIdx, { contrast: v }, true)}
          />
          <FluentSlider
            label="局部饱和度"
            value={activeReg.saturation}
            min={-50}
            max={50}
            step={1}
            defaultValue={0}
            centerZero
            onDragStateChange={onDragStateChange}
            onChange={(v) => onUpdateRegion(activeRegionIdx, { saturation: v })}
            onCommit={(v) => onUpdateRegion(activeRegionIdx, { saturation: v }, true)}
          />
        </FluentAccordion>
      </div>
    );
  }

  // ---------------- Empty Parameter Placeholder (0 masks / none selected) ----------------
  return (
    <section
      className="f-card col-gap"
      style={{
        padding: '20px 14px',
        alignItems: 'center',
        textAlign: 'center',
        gap: 10,
      }}
    >
      <Layers size={24} color="var(--text-tertiary)" />
      <div className="col-gap" style={{ gap: 4 }}>
        <span style={{ fontWeight: 600, fontSize: 13.5 }}>蒙版参数调整区</span>
        <span className="hint-text">
          在预览图右上角的悬浮蒙版列表中选择或新建蒙版，参数将在此处显示。
        </span>
      </div>
      <div className="row-gap" style={{ flexWrap: 'wrap', justifyContent: 'center', marginTop: 2 }}>
        <button type="button" className="f-btn f-btn-sm" onClick={() => onCreateMask('gradient')}>
          渐变 (M)
        </button>
        <button type="button" className="f-btn f-btn-sm" onClick={() => onCreateMask('radial')}>
          径向 (Shift+M)
        </button>
        <button type="button" className="f-btn f-btn-sm" onClick={() => onCreateMask('brush')}>
          画笔 (K)
        </button>
        <button type="button" className="f-btn f-btn-sm" onClick={() => onCreateMask('wand')}>
          魔棒 (W)
        </button>
      </div>
    </section>
  );
};
