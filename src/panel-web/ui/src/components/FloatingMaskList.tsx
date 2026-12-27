import React, { useEffect, useRef, useState } from 'react';
import {
  Brush,
  ChevronUp,
  Circle,
  Eye,
  EyeOff,
  GripHorizontal,
  GripVertical,
  Hexagon,
  Palette,
  Plus,
  SlidersHorizontal,
  Square,
  SunMedium,
  Trash2,
  Wand2,
  X,
} from 'lucide-react';
import {
  Config,
  HdrRegion,
  MASK_H,
  MASK_W,
  MaskCreateKind,
  MaskEditTarget,
  MAX_REGIONS,
} from '../types';
import { clamp, isRangeOnlyMask, maskDisplayName, modeColorHex, modeLabel } from '../lib/hdrMath';
import { FluentToggle, useAnimatedMount } from './FluentControls';

interface FloatingMaskListProps {
  closing?: boolean;
  config: Config;
  maskBuf: Uint8Array;
  maskRevision: number;
  hasBrushInk: boolean;
  maskTarget: MaskEditTarget;
  activeRegionIdx: number;
  onPatchConfig: (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => void;
  onCreateMask: (kind: MaskCreateKind) => void;
  onSelectEditLayer: (idx: number) => void;
  onEnterBrushEdit: () => void;
  onEnterWandEdit: () => void;
  onUpdateRegion: (idx: number, patch: Partial<HdrRegion>, commit?: boolean) => void;
  onDeleteRegion: (idx: number) => void;
  onReorderRegion: (fromIdx: number, toIdx: number) => void;
  onClearAllMasks: () => void;
}

/** Compact real-time monochrome mask thumbnail (30x18) */
const MiniRegionThumb: React.FC<{ region: HdrRegion }> = ({ region }) => {
  const ref = useRef<HTMLCanvasElement>(null);
  useEffect(() => {
    const cv = ref.current;
    if (!cv) return;
    const ctx = cv.getContext('2d');
    if (!ctx) return;
    const w = 30, h = 18;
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
      ctx.fillRect(1, 1, w - 2, h - 2);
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
        ctx.ellipse(0, 0, Math.max(1.5, region.w * w * 0.5), Math.max(1.5, region.h * h * 0.5), 0, 0, Math.PI * 2);
        ctx.fill();
      } else {
        ctx.fillRect(-region.w * w * 0.5, -region.h * h * 0.5, region.w * w, region.h * h);
      }
    }
    ctx.restore();
  }, [region]);

  return <canvas ref={ref} width={30} height={18} className="fmask-thumb" />;
};

const MiniBrushThumb: React.FC<{ buf: Uint8Array; rev: number }> = ({ buf, rev }) => {
  const ref = useRef<HTMLCanvasElement>(null);
  useEffect(() => {
    const cv = ref.current;
    if (!cv) return;
    const ctx = cv.getContext('2d');
    if (!ctx) return;
    const w = 30, h = 18;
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
  return <canvas ref={ref} width={30} height={18} className="fmask-thumb" />;
};

/**
 * Adobe Lightroom-style compact floating Mask List over the preview stage.
 * Anchored at top-right by default and freely draggable within the stage bounds.
 */
export const FloatingMaskList: React.FC<FloatingMaskListProps> = ({
  closing = false,
  config,
  maskBuf,
  maskRevision,
  hasBrushInk,
  maskTarget,
  activeRegionIdx,
  onPatchConfig,
  onCreateMask,
  onSelectEditLayer,
  onEnterBrushEdit,
  onEnterWandEdit,
  onUpdateRegion,
  onDeleteRegion,
  onReorderRegion,
  onClearAllMasks,
}) => {
  const panelRef = useRef<HTMLDivElement>(null);
  const [collapsed, setCollapsed] = useState(false);
  const [createMenuOpen, setCreateMenuOpen] = useState(false);
  const createMenuAnim = useAnimatedMount(createMenuOpen, 140);
  const [isDraggingPanel, setIsDraggingPanel] = useState(false);
  const [dragIdx, setDragIdx] = useState<number | null>(null);
  const [dragOverIdx, setDragOverIdx] = useState<number | null>(null);

  // Offset relative to default top-right anchor (right: 12px, top: 12px)
  const [offset, setOffset] = useState<{ x: number; y: number }>({ x: 0, y: 0 });
  const moveRef = useRef<{
    startX: number;
    startY: number;
    origX: number;
    origY: number;
    minX: number;
    maxX: number;
    minY: number;
    maxY: number;
  } | null>(null);

  // Close create menu on outside click
  useEffect(() => {
    if (!createMenuOpen) return;
    const onDown = (e: MouseEvent) => {
      if (panelRef.current && !panelRef.current.contains(e.target as Node)) {
        setCreateMenuOpen(false);
      }
    };
    window.addEventListener('mousedown', onDown);
    return () => window.removeEventListener('mousedown', onDown);
  }, [createMenuOpen]);

  const handleHeaderPointerDown = (e: React.PointerEvent<HTMLDivElement>) => {
    if (e.button !== 0) return;
    if ((e.target as HTMLElement).closest('button, input, label, .f-toggle')) return;
    const el = panelRef.current;
    const parent = el?.parentElement;
    if (!el || !parent) return;
    e.preventDefault();
    e.currentTarget.setPointerCapture(e.pointerId);

    const pRect = parent.getBoundingClientRect();
    const eRect = el.getBoundingClientRect();
    const pad = 8;
    // Default anchor sits at right:12, top:12
    const baseLeft = pRect.width - 12 - eRect.width;
    const baseTop = 12;
    const minX = pad - baseLeft;
    const maxX = pRect.width - pad - eRect.width - baseLeft;
    const minY = pad - baseTop;
    const maxY = Math.max(minY, pRect.height - 68 - eRect.height - baseTop);

    moveRef.current = {
      startX: e.clientX,
      startY: e.clientY,
      origX: offset.x,
      origY: offset.y,
      minX: Math.min(minX, maxX),
      maxX: Math.max(minX, maxX),
      minY,
      maxY,
    };
    setIsDraggingPanel(true);
  };

  const handleHeaderPointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const m = moveRef.current;
    if (!m) return;
    const nx = clamp(m.origX + (e.clientX - m.startX), m.minX, m.maxX);
    const ny = clamp(m.origY + (e.clientY - m.startY), m.minY, m.maxY);
    setOffset({ x: Math.round(nx), y: Math.round(ny) });
  };

  const handleHeaderPointerUp = (e: React.PointerEvent<HTMLDivElement>) => {
    if (!moveRef.current) return;
    moveRef.current = null;
    setIsDraggingPanel(false);
    if (e.currentTarget.hasPointerCapture(e.pointerId)) {
      e.currentTarget.releasePointerCapture(e.pointerId);
    }
  };

  const maskCount = config.regions.length + (config.regionBrushEnabled && hasBrushInk ? 1 : 0);

  return (
    <div
      ref={panelRef}
      className={`fmask-panel${collapsed ? ' collapsed' : ''}${closing ? ' closing' : ''}${
        isDraggingPanel ? ' dragging' : ''
      }${createMenuAnim.mounted ? ' menu-open' : ''}`}
      style={{ transform: `translate(${offset.x}px, ${offset.y}px)` }}
      onWheel={(e) => e.stopPropagation()}
    >
      {/* Draggable Title Bar */}
      <div
        className="fmask-head"
        title="按住拖动可移动蒙版列表位置 · 双击回到右上角"
        onPointerDown={handleHeaderPointerDown}
        onPointerMove={handleHeaderPointerMove}
        onPointerUp={handleHeaderPointerUp}
        onPointerCancel={handleHeaderPointerUp}
        onDoubleClick={() => setOffset({ x: 0, y: 0 })}
      >
        <div className="row-gap" style={{ gap: 5, minWidth: 0 }}>
          <GripHorizontal size={13} className="fmask-grip" />
          <span className="fmask-title">蒙版</span>
          <span className="fmask-count tabular">{maskCount}</span>
        </div>

        <div className="row-gap" style={{ gap: 4 }}>
          <FluentToggle
            checked={config.regionEnabled}
            hdrAccent
            small
            ariaLabel="区域蒙版总开关"
            onChange={(v) => onPatchConfig({ regionEnabled: v }, { commit: true, saveToWallpaper: true })}
          />
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon fmask-icon-btn"
            title={collapsed ? '展开蒙版列表' : '折叠蒙版列表'}
            onClick={() => {
              setCreateMenuOpen(false);
              setCollapsed((v) => !v);
            }}
          >
            <span className="fmask-chevron">
              <ChevronUp size={13} />
            </span>
          </button>
        </div>
      </div>

      <div className="fmask-body-collapse" aria-hidden={collapsed}>
        <div className="fmask-body-collapse-inner">
          <div className="fmask-body">
            {/* Compact Toolbar: + New, Base SDR/HDR toggle, Clear */}
            <div className="fmask-toolbar">
              <div className="f-popover-wrap" style={{ flex: 1 }}>
                <button
                  type="button"
                  className="f-btn f-btn-primary fmask-new-btn"
                  onClick={() => setCreateMenuOpen((v) => !v)}
                >
                  <Plus size={12} /> 新建
                </button>

                {createMenuAnim.mounted && (
                  <div className={`f-popover fmask-create-pop${createMenuAnim.closing ? ' closing' : ''}`}>
                  <span className="section-label" style={{ padding: '0 6px' }}>手绘与选区</span>
                  {(
                    [
                      ['brush', '画笔蒙版', 'K', <Brush size={12} key="b" />],
                      ['wand', '魔棒选区', 'W', <Wand2 size={12} key="w" />],
                    ] as const
                  ).map(([kind, label, kbd, icon]) => (
                    <button
                      key={kind}
                      type="button"
                      className="f-menu-item fmask-menu-item"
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
                    几何 ({config.regions.length}/{MAX_REGIONS})
                  </span>
                  {(
                    [
                      ['gradient', '线性渐变', 'M', <SlidersHorizontal size={12} key="g" />],
                      ['radial', '径向椭圆', 'Shift+M', <Circle size={12} key="r" />],
                      ['rect', '矩形选区', 'R', <Square size={12} key="sq" />],
                      ['polygon', '自由多边形', 'P', <Hexagon size={12} key="p" />],
                    ] as const
                  ).map(([kind, label, kbd, icon]) => (
                    <button
                      key={kind}
                      type="button"
                      className="f-menu-item fmask-menu-item"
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
                  <span className="section-label" style={{ padding: '0 6px' }}>范围</span>
                  {(
                    [
                      ['colorRange', '颜色范围', 'Shift+J', <Palette size={12} key="c" />],
                      ['lumaRange', '亮度范围', 'Shift+Q', <SunMedium size={12} key="l" />],
                    ] as const
                  ).map(([kind, label, kbd, icon]) => (
                    <button
                      key={kind}
                      type="button"
                      className="f-menu-item fmask-menu-item"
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
              className={`f-btn fmask-base-btn${config.regionBaseHdr ? ' f-btn-active' : ''}`}
              title="切换蒙版底色：原生 SDR（仅蒙版内增强）或全屏 HDR（蒙版用于局部排除/微调）"
              onClick={() =>
                onPatchConfig({ regionBaseHdr: !config.regionBaseHdr }, { commit: true, saveToWallpaper: true })
              }
            >
              {config.regionBaseHdr ? 'HDR底' : 'SDR底'}
            </button>

            <button
              type="button"
              className="f-btn f-btn-danger f-btn-icon fmask-icon-btn"
              disabled={config.regions.length === 0 && !hasBrushInk && !config.regionBrushEnabled}
              title="清空全部蒙版（回到 0 蒙版）"
              onClick={onClearAllMasks}
            >
              <Trash2 size={12} />
            </button>
          </div>

          {/* Compact Layer List */}
          <div className="fmask-list">
            {config.regions.length === 0 ? (
              <div className="fmask-empty">无几何蒙版 · 点「+ 新建」</div>
            ) : (
              config.regions.map((r, idx) => {
                const isSelected = maskTarget === 'layer' && idx === activeRegionIdx;
                return (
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
                    className={`fmask-row${isSelected ? ' active' : ''}${
                      !r.visible ? ' hidden-layer' : ''
                    }${dragOverIdx === idx && dragIdx !== idx ? ' drag-over' : ''}`}
                    onClick={() => onSelectEditLayer(idx)}
                  >
                    <span
                      className="fmask-row-grip"
                      title="拖拽调整层顺序"
                      onClick={(e) => e.stopPropagation()}
                    >
                      <GripVertical size={11} />
                    </span>
                    <MiniRegionThumb region={r} />
                    <div className="fmask-row-meta">
                      <div className="fmask-row-name">
                        <span
                          className="fmask-mode-dot"
                          style={{ background: modeColorHex(r.mode) }}
                        />
                        <span className="wp-title-ellipsis">{maskDisplayName(r, idx)}</span>
                      </div>
                      <span className="fmask-row-sub tabular">
                        {modeLabel(r.mode)} {Math.round(r.strength)}%{r.inverted ? ' · 反' : ''}
                      </span>
                    </div>
                    <button
                      type="button"
                      className="f-btn f-btn-ghost f-btn-icon fmask-mini-btn"
                      title={r.visible ? '隐藏此蒙版' : '显示此蒙版'}
                      onClick={(e) => {
                        e.stopPropagation();
                        onUpdateRegion(idx, { visible: !r.visible }, true);
                      }}
                    >
                      {r.visible ? <Eye size={12} /> : <EyeOff size={12} />}
                    </button>
                    <button
                      type="button"
                      className="f-btn f-btn-danger f-btn-icon fmask-mini-btn"
                      title="删除此蒙版"
                      onClick={(e) => {
                        e.stopPropagation();
                        onDeleteRegion(idx);
                      }}
                    >
                      <X size={11} />
                    </button>
                  </div>
                );
              })
            )}

            {/* Compact Brush / Magic Wand Row */}
            <div
              className={`fmask-row fmask-brush-row${
                maskTarget === 'brush' || maskTarget === 'wand' ? ' active' : ''
              }${!config.regionBrushEnabled ? ' hidden-layer' : ''}`}
              onClick={() => onEnterBrushEdit()}
            >
              <MiniBrushThumb buf={maskBuf} rev={maskRevision} />
              <div className="fmask-row-meta">
                <div className="fmask-row-name">
                  <span className="wp-title-ellipsis">画笔 / 魔棒</span>
                </div>
                <span className="fmask-row-sub">
                  {hasBrushInk ? '已绘制' : '空白'}
                </span>
              </div>
              <button
                type="button"
                className={`f-btn f-btn-ghost f-btn-icon fmask-mini-btn${
                  maskTarget === 'brush' ? ' f-btn-active' : ''
                }`}
                title="画笔参数与涂抹 (K)"
                onClick={(e) => {
                  e.stopPropagation();
                  onEnterBrushEdit();
                }}
              >
                <Brush size={12} />
              </button>
              <button
                type="button"
                className={`f-btn f-btn-ghost f-btn-icon fmask-mini-btn${
                  maskTarget === 'wand' ? ' f-btn-active' : ''
                }`}
                title="魔棒选区参数 (W)"
                onClick={(e) => {
                  e.stopPropagation();
                  onEnterWandEdit();
                }}
              >
                <Wand2 size={12} />
              </button>
            </div>
          </div>
        </div>
        </div>
      </div>
    </div>
  );
};
