import React, { useEffect, useRef, useState } from 'react';
import {
  ArrowLeft,
  Brush,
  ChevronRight,
  Circle,
  Contrast,
  Copy,
  Eraser,
  Eye,
  EyeOff,
  GripVertical,
  Hexagon,
  Palette,
  Pipette,
  Plus,
  RotateCcw,
  Scan,
  SlidersHorizontal,
  Square,
  SunMedium,
  Trash2,
  Wand2,
  X,
} from 'lucide-react';
import {
  BrushToolState,
  Config,
  HdrRegion,
  MASK_H,
  MASK_W,
  MaskCreateKind,
  MaskEditTarget,
  MAX_REGIONS,
  WandToolState,
} from '../types';
import {
  defaultDiamondPts,
  isRangeOnlyMask,
  maskDisplayName,
  maxRegionStrength,
  modeColorHex,
  modeLabel,
  polygonPresetPts,
} from '../lib/hdrMath';
import { FluentAccordion, FluentSlider, FluentToggle } from './FluentControls';

interface MaskPanelProps {
  config: Config;
  maskBuf: Uint8Array;
  maskRevision: number;
  hasBrushInk: boolean;
  maskTarget: MaskEditTarget;
  activeRegionIdx: number;
  brushTool: BrushToolState;
  wandTool: WandToolState;
  eyedropperActive: boolean;
  onPatchConfig: (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => void;
  onCreateMask: (kind: MaskCreateKind) => void;
  onSelectEditLayer: (idx: number) => void;
  onEnterBrushEdit: () => void;
  onEnterWandEdit: () => void;
  onBackToList: () => void;
  onUpdateRegion: (idx: number, patch: Partial<HdrRegion>, commit?: boolean) => void;
  onDeleteRegion: (idx: number) => void;
  onDuplicateRegion: (idx: number) => void;
  onReorderRegion: (fromIdx: number, toIdx: number) => void;
  onClearAllMasks: () => void;
  onClearBrushChannels: (channels: 1 | 2 | 3) => void;
  onBrushToolChange: (patch: Partial<BrushToolState>) => void;
  onWandToolChange: (patch: Partial<WandToolState>) => void;
  onToggleEyedropper: () => void;
  onOpenNativeOverlay: (tool: number) => void;
  onDragStateChange: (dragging: boolean) => void;
}

/** Tiny real-time monochrome mask thumbnail (44x26) */
const RegionThumb: React.FC<{ region: HdrRegion }> = ({ region }) => {
  const ref = useRef<HTMLCanvasElement>(null);
  useEffect(() => {
    const cv = ref.current;
    if (!cv) return;
    const ctx = cv.getContext('2d');
    if (!ctx) return;
    const w = 44, h = 26;
    ctx.fillStyle = region.inverted ? '#e2e8f0' : '#111319';
    ctx.fillRect(0, 0, w, h);

    ctx.save();
    ctx.fillStyle = region.inverted ? '#111319' : '#f1f5f9';
    if (isRangeOnlyMask(region)) {
      const grad = ctx.createLinearGradient(0, 0, w, 0);
      grad.addColorStop(0, region.hueEnabled ? '#38bdf8' : '#334155');
      grad.addColorStop(0.5, '#f8fafc');
      grad.addColorStop(1, region.hueEnabled ? '#f59e0b' : '#f8fafc');
      ctx.fillStyle = grad;
      ctx.fillRect(2, 2, w - 4, h - 4);
    } else if (region.shape === 2) {
      const g = ctx.createLinearGradient(region.x * w, region.y * h, region.w * w, region.h * h);
      g.addColorStop(0, region.inverted ? '#111319' : '#f8fafc');
      g.addColorStop(1, region.inverted ? '#f8fafc' : '#111319');
      ctx.fillStyle = g;
      ctx.fillRect(0, 0, w, h);
    } else if (region.shape === 3 && region.pts.length >= 3) {
      ctx.beginPath();
      region.pts.forEach((p, i) => {
        if (i === 0) ctx.moveTo(p.x * w, p.y * h);
        else ctx.lineTo(p.x * w, p.y * h);
      });
      ctx.closePath();
      ctx.fill();
    } else {
      const cx = (region.x + region.w * 0.5) * w;
      const cy = (region.y + region.h * 0.5) * h;
      ctx.translate(cx, cy);
      ctx.rotate((region.angle * Math.PI) / 180);
      if (region.shape === 1) {
        ctx.beginPath();
        ctx.ellipse(0, 0, Math.max(2, region.w * w * 0.5), Math.max(2, region.h * h * 0.5), 0, 0, Math.PI * 2);
        ctx.fill();
      } else {
        ctx.fillRect(-region.w * w * 0.5, -region.h * h * 0.5, region.w * w, region.h * h);
      }
    }
    ctx.restore();
  }, [region]);

  return <canvas ref={ref} width={44} height={26} className="mask-thumb" />;
};

const BrushThumb: React.FC<{ buf: Uint8Array; rev: number }> = ({ buf, rev }) => {
  const ref = useRef<HTMLCanvasElement>(null);
  useEffect(() => {
    const cv = ref.current;
    if (!cv) return;
    const ctx = cv.getContext('2d');
    if (!ctx) return;
    const w = 44, h = 26;
    const img = ctx.createImageData(w, h);
    for (let y = 0; y < h; y++) {
      const sy = Math.min(MASK_H - 1, Math.floor((y / h) * MASK_H));
      for (let x = 0; x < w; x++) {
        const sx = Math.min(MASK_W - 1, Math.floor((x / w) * MASK_W));
        const si = (sy * MASK_W + sx) * 2;
        const r = buf[si] || 0;
        const g = buf[si + 1] || 0;
        const di = (y * w + x) * 4;
        img.data[di] = Math.min(255, 18 + Math.round(r * 0.65) + Math.round(g * 0.9));
        img.data[di + 1] = Math.min(255, 20 + Math.round(r * 0.85) + Math.round(g * 0.6));
        img.data[di + 2] = Math.min(255, 26 + Math.round(r * 0.1));
        img.data[di + 3] = 255;
      }
    }
    ctx.putImageData(img, 0, 0);
  }, [buf, rev]);
  return <canvas ref={ref} width={44} height={26} className="mask-thumb" />;
};

export const MaskPanel: React.FC<MaskPanelProps> = ({
  config,
  maskBuf,
  maskRevision,
  hasBrushInk,
  maskTarget,
  activeRegionIdx,
  brushTool,
  wandTool,
  eyedropperActive,
  onPatchConfig,
  onCreateMask,
  onSelectEditLayer,
  onEnterBrushEdit,
  onEnterWandEdit,
  onBackToList,
  onUpdateRegion,
  onDeleteRegion,
  onDuplicateRegion,
  onReorderRegion,
  onClearAllMasks,
  onClearBrushChannels,
  onBrushToolChange,
  onWandToolChange,
  onToggleEyedropper,
  onOpenNativeOverlay,
  onDragStateChange,
}) => {
  const [createMenuOpen, setCreateMenuOpen] = useState(false);
  const [dragIdx, setDragIdx] = useState<number | null>(null);
  const [dragOverIdx, setDragOverIdx] = useState<number | null>(null);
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

  // ---------------- Level 2: Brush Edit ----------------
  if (maskTarget === 'brush') {
    return (
      <div className="col-gap">
        <div className="row-between">
          <button type="button" className="f-btn f-btn-ghost f-btn-sm" onClick={onBackToList}>
            <ArrowLeft size={14} /> 蒙版列表
          </button>
          <span className="badge green">手绘画笔</span>
        </div>

        <section className="f-card col-gap" style={{ padding: 12, gap: 11 }}>
          <div className="row-between">
            <span style={{ fontWeight: 600 }}>启用画笔蒙版层</span>
            <FluentToggle
              checked={config.regionBrushEnabled}
              hdrAccent
              small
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

  // ---------------- Level 2: Magic Wand Edit ----------------
  if (maskTarget === 'wand') {
    return (
      <div className="col-gap">
        <div className="row-between">
          <button type="button" className="f-btn f-btn-ghost f-btn-sm" onClick={onBackToList}>
            <ArrowLeft size={14} /> 蒙版列表
          </button>
          <span className="badge accent">魔棒选区</span>
        </div>

        <section className="f-card col-gap" style={{ padding: 12, gap: 11 }}>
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

  // ---------------- Level 2: Geometric / Range Layer Edit ----------------
  if (activeReg) {
    const maxStr = maxRegionStrength(activeReg.mode);
    return (
      <div className="col-gap">
        <div className="row-between">
          <button type="button" className="f-btn f-btn-ghost f-btn-sm" onClick={onBackToList}>
            <ArrowLeft size={14} /> 蒙版列表
          </button>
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

  // ---------------- Level 1: Lightroom Mask List ----------------
  return (
    <div className="col-gap">
      {/* Master Region Toggle + Base Mode */}
      <section className="f-card col-gap" style={{ padding: '11px 12px' }}>
        <div className="row-between">
          <div className="col-gap" style={{ gap: 1 }}>
            <span style={{ fontWeight: 600 }}>区域 HDR 分层蒙版</span>
            <span className="hint-text">改动将自动存为当前壁纸独立配置</span>
          </div>
          <FluentToggle
            checked={config.regionEnabled}
            hdrAccent
            onChange={(v) => onPatchConfig({ regionEnabled: v }, { commit: true, saveToWallpaper: true })}
          />
        </div>

        <div className="f-segmented">
          <button
            type="button"
            className={`f-seg-item${!config.regionBaseHdr ? ' active' : ''}`}
            onClick={() => onPatchConfig({ regionBaseHdr: false }, { commit: true, saveToWallpaper: true })}
          >
            底色：原生 SDR
          </button>
          <button
            type="button"
            className={`f-seg-item${config.regionBaseHdr ? ' active' : ''}`}
            onClick={() => onPatchConfig({ regionBaseHdr: true }, { commit: true, saveToWallpaper: true })}
          >
            底色：全屏 HDR
          </button>
        </div>
      </section>

      {/* Create New Mask Popover + Clear All */}
      <div className="row-gap">
        <div className="f-popover-wrap" style={{ flex: 1 }}>
          <button
            type="button"
            className="f-btn f-btn-primary"
            style={{ width: '100%' }}
            onClick={() => setCreateMenuOpen((v) => !v)}
          >
            <Plus size={15} /> 创建新蒙版
          </button>

          {createMenuOpen && (
            <div className="f-popover left" style={{ width: '100%', minWidth: 260 }}>
              <span className="section-label" style={{ padding: '0 6px' }}>手绘与选区</span>
              {(
                [
                  ['brush', '画笔蒙版', 'K', <Brush size={14} key="b" />],
                  ['wand', '魔棒选区', 'W', <Wand2 size={14} key="w" />],
                ] as const
              ).map(([kind, label, kbd, icon]) => (
                <button
                  key={kind}
                  type="button"
                  className="f-menu-item"
                  onClick={() => {
                    setCreateMenuOpen(false);
                    onCreateMask(kind);
                  }}
                >
                  <span className="row-gap">{icon} {label}</span>
                  <span className="f-kbd">{kbd}</span>
                </button>
              ))}

              <div style={{ height: 1, background: 'var(--stroke-subtle)' }} />
              <span className="section-label" style={{ padding: '0 6px' }}>
                几何蒙版（{config.regions.length}/{MAX_REGIONS}）
              </span>
              {(
                [
                  ['gradient', '线性渐变', 'M', <SlidersHorizontal size={14} key="g" />],
                  ['radial', '径向椭圆', 'Shift+M', <Circle size={14} key="r" />],
                  ['rect', '矩形选区', 'R', <Square size={14} key="sq" />],
                  ['polygon', '自由多边形', 'P', <Hexagon size={14} key="p" />],
                ] as const
              ).map(([kind, label, kbd, icon]) => (
                <button
                  key={kind}
                  type="button"
                  className="f-menu-item"
                  disabled={config.regions.length >= MAX_REGIONS}
                  onClick={() => {
                    setCreateMenuOpen(false);
                    onCreateMask(kind);
                  }}
                >
                  <span className="row-gap">{icon} {label}</span>
                  <span className="f-kbd">{kbd}</span>
                </button>
              ))}

              <div style={{ height: 1, background: 'var(--stroke-subtle)' }} />
              <span className="section-label" style={{ padding: '0 6px' }}>范围蒙版</span>
              {(
                [
                  ['colorRange', '颜色范围', 'Shift+J', <Palette size={14} key="c" />],
                  ['lumaRange', '亮度范围', 'Shift+Q', <SunMedium size={14} key="l" />],
                ] as const
              ).map(([kind, label, kbd, icon]) => (
                <button
                  key={kind}
                  type="button"
                  className="f-menu-item"
                  disabled={config.regions.length >= MAX_REGIONS}
                  onClick={() => {
                    setCreateMenuOpen(false);
                    onCreateMask(kind);
                  }}
                >
                  <span className="row-gap">{icon} {label}</span>
                  <span className="f-kbd">{kbd}</span>
                </button>
              ))}
            </div>
          )}
        </div>

        <button
          type="button"
          className="f-btn f-btn-danger"
          disabled={config.regions.length === 0 && !hasBrushInk && !config.regionBrushEnabled}
          title="清空所有几何蒙版与画笔蒙版（回到 0 蒙版状态）"
          onClick={onClearAllMasks}
        >
          <Trash2 size={14} /> 清空
        </button>
      </div>

      {/* Geometric / Range Mask Layers (with Drag & Drop Reorder!) */}
      {config.regions.length === 0 ? (
        <div
          className="f-card"
          style={{
            padding: '18px 14px',
            textAlign: 'center',
            display: 'flex',
            flexDirection: 'column',
            alignItems: 'center',
            gap: 6,
          }}
        >
          <span style={{ fontWeight: 600, fontSize: 13 }}>当前无几何蒙版（0 层）</span>
          <span className="hint-text">
            点击上方「+ 创建新蒙版」或按快捷键 K / W / M / R 添加局部提亮或 SDR 排除区
          </span>
        </div>
      ) : (
        <div className="col-gap" style={{ gap: 6 }}>
          <div className="row-between" style={{ padding: '0 2px' }}>
            <span className="section-label">蒙版图层（拖拽左侧手柄可调顺序）</span>
            <span className="hint-text tabular">{config.regions.length} / {MAX_REGIONS}</span>
          </div>
          {config.regions.map((r, idx) => (
            <div
              key={idx}
              draggable
              onDragStart={() => setDragIdx(idx)}
              onDragOver={(e) => {
                e.preventDefault();
                if (dragOverIdx !== idx) setDragOverIdx(idx);
              }}
              onDragLeave={() => dragOverIdx === idx && setDragOverIdx(null)}
              onDrop={(e) => {
                e.preventDefault();
                if (dragIdx !== null && dragIdx !== idx) {
                  onReorderRegion(dragIdx, idx);
                }
                setDragIdx(null);
                setDragOverIdx(null);
              }}
              onDragEnd={() => {
                setDragIdx(null);
                setDragOverIdx(null);
              }}
              className={`mask-row${idx === activeRegionIdx ? ' active' : ''}${
                !r.visible ? ' hidden-layer' : ''
              }${dragOverIdx === idx && dragIdx !== idx ? ' drag-over' : ''}`}
            >
              <span className="mask-drag-handle" title="拖拽调整图层上下叠加顺序">
                <GripVertical size={14} />
              </span>
              <RegionThumb region={r} />
              <div
                style={{ flex: 1, minWidth: 0, cursor: 'pointer' }}
                onClick={() => onSelectEditLayer(idx)}
              >
                <div className="row-gap" style={{ gap: 5 }}>
                  <span
                    style={{
                      width: 7,
                      height: 7,
                      borderRadius: '50%',
                      background: modeColorHex(r.mode),
                      flexShrink: 0,
                    }}
                  />
                  <span
                    style={{
                      fontSize: 12.5,
                      fontWeight: 600,
                      overflow: 'hidden',
                      textOverflow: 'ellipsis',
                      whiteSpace: 'nowrap',
                    }}
                  >
                    {maskDisplayName(r, idx)}
                  </span>
                </div>
                <span className="hint-text tabular">
                  {modeLabel(r.mode)} {Math.round(r.strength)}%{r.inverted ? ' · 反相' : ''}
                </span>
              </div>

              <button
                type="button"
                className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
                title={r.visible ? '隐藏此蒙版' : '显示此蒙版'}
                onClick={() => onUpdateRegion(idx, { visible: !r.visible }, true)}
              >
                {r.visible ? <Eye size={14} /> : <EyeOff size={14} />}
              </button>
              <button
                type="button"
                className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
                title="编辑此蒙版"
                onClick={() => onSelectEditLayer(idx)}
              >
                <ChevronRight size={14} />
              </button>
              <button
                type="button"
                className="f-btn f-btn-danger f-btn-icon f-btn-sm"
                title="删除此蒙版"
                onClick={() => onDeleteRegion(idx)}
              >
                <X size={13} />
              </button>
            </div>
          ))}
        </div>
      )}

      {/* Independent Brush / Magic Wand Card */}
      <div className="col-gap" style={{ gap: 6, marginTop: 2 }}>
        <span className="section-label" style={{ padding: '0 2px' }}>手绘 / 魔棒蒙版层</span>
        <div className="mask-row">
          <BrushThumb buf={maskBuf} rev={maskRevision} />
          <div style={{ flex: 1, minWidth: 0 }}>
            <div style={{ fontSize: 12.5, fontWeight: 600 }}>画笔 / 魔棒蒙版</div>
            <span className="hint-text">
              {hasBrushInk ? '已绘制像素蒙版' : '空白 · 点击右侧工具绘制'}
            </span>
          </div>
          <FluentToggle
            checked={config.regionBrushEnabled}
            small
            onChange={(v) =>
              onPatchConfig({ regionEnabled: true, regionBrushEnabled: v }, { commit: true, saveToWallpaper: true })
            }
          />
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
            title="进入画笔绘制 (K)"
            onClick={onEnterBrushEdit}
          >
            <Brush size={13} />
          </button>
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
            title="进入魔棒选区 (W)"
            onClick={onEnterWandEdit}
          >
            <Wand2 size={13} />
          </button>
        </div>
      </div>
    </div>
  );
};
