import React, { useEffect, useRef, useState } from 'react';
import {
  Eye,
  Frame,
  Layers,
  Maximize2,
  RefreshCw,
  Scan,
  ZoomIn,
  ZoomOut,
} from 'lucide-react';
import {
  BrushToolState,
  Config,
  HdrRegion,
  HistogramData,
  MASK_H,
  MASK_W,
  MaskEditTarget,
  MAX_POLY_PTS,
  StudioInspectorTab,
  WandToolState,
} from '../types';
import {
  clamp,
  modeColorHex,
  ParsedCubeLut,
  rgbToHueDeg,
  stampMaskSegment,
} from '../lib/hdrMath';
import { PreviewRenderOptions, WebGLPreviewEngine } from '../lib/webglPreview';

interface StudioCanvasProps {
  config: Config;
  previewUrl: string | null;
  previewRev: number;
  maskBuf: Uint8Array;
  maskRevision: number;
  hasBrushInk: boolean;
  parsedLut: ParsedCubeLut | null;
  peakNits?: number;
  sdrWhiteNits?: number;
  inspectorTab: StudioInspectorTab;
  maskTarget: MaskEditTarget;
  activeRegionIdx: number;
  brushTool: BrushToolState;
  wandTool: WandToolState;
  eyedropperActive: boolean;
  compareOriginal: boolean;
  showRedOverlay: boolean;
  overlaySlot?: React.ReactNode;
  onCompareHold: (active: boolean) => void;
  onToggleRedOverlay: () => void;
  onToggleBorder: () => void;
  onRefreshBackbuffer: () => void;
  onOpenNativeOverlay: () => void;
  onSelectRegion: (idx: number) => void;
  onUpdateRegion: (idx: number, patch: Partial<HdrRegion>, commit?: boolean) => void;
  onBrushStrokePreview: (nextBuf: Uint8Array) => void;
  onBrushStrokeCommit: (nextBuf: Uint8Array) => void;
  onWandClick: (nx: number, ny: number) => void;
  onEyedropperPick: (hueDeg: number) => void;
  onHistogram: (hist: HistogramData) => void;
}

type DragHandle =
  | { kind: 'pan'; startX: number; startY: number; origX: number; origY: number }
  | { kind: 'move'; startNx: number; startNy: number; orig: HdrRegion }
  | { kind: 'corner'; corner: 0 | 1 | 2 | 3; orig: HdrRegion }
  | { kind: 'rotate'; orig: HdrRegion }
  | { kind: 'grad'; end: 0 | 1; orig: HdrRegion }
  | { kind: 'polyPt'; ptIdx: number; orig: HdrRegion }
  | { kind: 'brush'; lastMx: number; lastMy: number; mode: 0 | 1 | 2; working: Uint8Array };

export const StudioCanvas: React.FC<StudioCanvasProps> = ({
  config,
  previewUrl,
  previewRev,
  maskBuf,
  maskRevision,
  hasBrushInk,
  parsedLut,
  peakNits,
  sdrWhiteNits,
  inspectorTab,
  maskTarget,
  activeRegionIdx,
  brushTool,
  wandTool,
  eyedropperActive,
  compareOriginal,
  showRedOverlay,
  overlaySlot,
  onCompareHold,
  onToggleRedOverlay,
  onToggleBorder,
  onRefreshBackbuffer,
  onOpenNativeOverlay,
  onSelectRegion,
  onUpdateRegion,
  onBrushStrokePreview,
  onBrushStrokeCommit,
  onWandClick,
  onEyedropperPick,
  onHistogram,
}) => {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const frameRef = useRef<HTMLDivElement>(null);
  const engineRef = useRef<WebGLPreviewEngine | null>(null);
  const histTimerRef = useRef<number>(0);

  const [zoom, setZoom] = useState(1);
  const [pan, setPan] = useState({ x: 0, y: 0 });
  const [isPanning, setIsPanning] = useState(false);
  const [refreshSpin, setRefreshSpin] = useState(0);
  const [spaceDown, setSpaceDown] = useState(false);
  const [cursorNorm, setCursorNorm] = useState<{ x: number; y: number } | null>(null);
  const dragRef = useRef<DragHandle | null>(null);

  // Track Spacebar for Photoshop-style canvas panning
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.code === 'Space' && !e.repeat) {
        const tag = (e.target as HTMLElement | null)?.tagName;
        if (tag !== 'INPUT' && tag !== 'TEXTAREA') {
          setSpaceDown(true);
        }
      }
    };
    const onKeyUp = (e: KeyboardEvent) => {
      if (e.code === 'Space') setSpaceDown(false);
    };
    window.addEventListener('keydown', onKeyDown);
    window.addEventListener('keyup', onKeyUp);
    return () => {
      window.removeEventListener('keydown', onKeyDown);
      window.removeEventListener('keyup', onKeyUp);
    };
  }, []);

  // Initialize WebGL2 engine once
  useEffect(() => {
    const cv = canvasRef.current;
    if (!cv) return;
    cv.width = 960;
    cv.height = 540;
    const engine = new WebGLPreviewEngine(cv);
    engineRef.current = engine;
    return () => {
      engine.dispose();
      engineRef.current = null;
    };
  }, []);

  // Load wallpaper preview image whenever URL or previewRev changes
  useEffect(() => {
    const engine = engineRef.current;
    if (!engine) return;
    if (!previewUrl) {
      engine.uploadFallbackImage();
      const h = engine.render(
        config,
        {
          compareOriginal,
          showRedOverlay,
          activeOverlayTarget: -1,
          hasBrushInk,
          peakNits,
          sdrWhiteNits,
        },
        true
      );
      if (h) onHistogram(h);
      return;
    }
    let cancelled = false;
    const img = new Image();
    img.crossOrigin = 'anonymous';
    img.onload = () => {
      if (cancelled || !engineRef.current) return;
      engineRef.current.uploadSourceElement(img);
      const h = engineRef.current.render(
        config,
        {
          compareOriginal,
          showRedOverlay,
          activeOverlayTarget: -1,
          hasBrushInk,
          peakNits,
          sdrWhiteNits,
        },
        true
      );
      if (h) onHistogram(h);
    };
    img.onerror = () => {
      if (cancelled || !engineRef.current) return;
      engineRef.current.uploadFallbackImage();
    };
    img.src = previewUrl;
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [previewUrl, previewRev]);

  // Upload brush mask texture when changed
  useEffect(() => {
    engineRef.current?.uploadMask(maskBuf);
  }, [maskBuf, maskRevision]);

  // Upload 3D LUT texture when changed
  useEffect(() => {
    engineRef.current?.uploadLut(parsedLut);
  }, [parsedLut]);

  // Re-render WebGL preview + throttled histogram whenever state updates
  useEffect(() => {
    const engine = engineRef.current;
    if (!engine) return;
    const activeOverlayTarget =
      inspectorTab === 'masks'
        ? maskTarget === 'brush' || maskTarget === 'wand'
          ? -2
          : maskTarget === 'layer'
          ? activeRegionIdx
          : -1
        : -1;
    const opts: PreviewRenderOptions = {
      compareOriginal,
      showRedOverlay,
      activeOverlayTarget,
      hasBrushInk,
      peakNits,
      sdrWhiteNits,
    };
    const now = performance.now();
    const shouldHist = now - histTimerRef.current > 70;
    const hist = engine.render(config, opts, shouldHist);
    if (hist) {
      histTimerRef.current = now;
      onHistogram(hist);
    }
  }, [
    config,
    compareOriginal,
    showRedOverlay,
    inspectorTab,
    maskTarget,
    activeRegionIdx,
    hasBrushInk,
    maskRevision,
    parsedLut,
    peakNits,
    sdrWhiteNits,
    onHistogram,
  ]);

  const normFromEvent = (e: React.PointerEvent | React.MouseEvent): { nx: number; ny: number } => {
    const el = frameRef.current;
    if (!el) return { nx: 0.5, ny: 0.5 };
    const rc = el.getBoundingClientRect();
    return {
      nx: clamp((e.clientX - rc.left) / Math.max(1, rc.width), 0, 1),
      ny: clamp((e.clientY - rc.top) / Math.max(1, rc.height), 0, 1),
    };
  };

  const activeReg: HdrRegion | undefined =
    inspectorTab === 'masks' && activeRegionIdx >= 0 && activeRegionIdx < config.regions.length
      ? config.regions[activeRegionIdx]
      : undefined;

  const isBrushMode = inspectorTab === 'masks' && maskTarget === 'brush';
  const isWandMode = inspectorTab === 'masks' && maskTarget === 'wand';

  const handleStageWheel = (e: React.WheelEvent) => {
    e.preventDefault();
    const factor = e.deltaY < 0 ? 1.12 : 1 / 1.12;
    setZoom((z) => {
      const next = clamp(Number((z * factor).toFixed(2)), 0.75, 4);
      if (next <= 1.01) setPan({ x: 0, y: 0 });
      return next;
    });
  };

  const hitTestRegionHandles = (nx: number, ny: number): DragHandle | null => {
    if (!activeReg || !activeReg.visible) return null;
    const hitR = 0.028 / zoom;

    if (activeReg.shape === 2) {
      // Linear gradient p0=(x,y) -> p1=(w,h)
      if (Math.hypot(nx - activeReg.x, ny - activeReg.y) < hitR) {
        return { kind: 'grad', end: 0, orig: { ...activeReg } };
      }
      if (Math.hypot(nx - activeReg.w, ny - activeReg.h) < hitR) {
        return { kind: 'grad', end: 1, orig: { ...activeReg } };
      }
      return { kind: 'move', startNx: nx, startNy: ny, orig: { ...activeReg } };
    }

    if (activeReg.shape === 3) {
      // Polygon vertices
      for (let i = 0; i < activeReg.pts.length; i++) {
        const pt = activeReg.pts[i];
        if (Math.hypot(nx - pt.x, ny - pt.y) < hitR) {
          return { kind: 'polyPt', ptIdx: i, orig: { ...activeReg, pts: activeReg.pts.map((p) => ({ ...p })) } };
        }
      }
      return { kind: 'move', startNx: nx, startNy: ny, orig: { ...activeReg, pts: activeReg.pts.map((p) => ({ ...p })) } };
    }

    // Rect or Ellipse: check rotate handle and 4 corners
    const cx = activeReg.x + activeReg.w * 0.5;
    const cy = activeReg.y + activeReg.h * 0.5;
    const rad = (activeReg.angle * Math.PI) / 180;
    const cos = Math.cos(rad);
    const sin = Math.sin(rad);
    const asp = 16 / 9;

    const toScreen = (lx: number, ly: number) => {
      const rx = lx * asp * cos - ly * sin;
      const ry = lx * asp * sin + ly * cos;
      return { x: cx + rx / asp, y: cy + ry };
    };

    const rotHandle = toScreen(0, -activeReg.h * 0.5 - 0.065);
    if (Math.hypot(nx - rotHandle.x, ny - rotHandle.y) < hitR) {
      return { kind: 'rotate', orig: { ...activeReg } };
    }

    const corners: Array<[number, number]> = [
      [-activeReg.w * 0.5, -activeReg.h * 0.5],
      [activeReg.w * 0.5, -activeReg.h * 0.5],
      [activeReg.w * 0.5, activeReg.h * 0.5],
      [-activeReg.w * 0.5, activeReg.h * 0.5],
    ];
    for (let i = 0; i < 4; i++) {
      const p = toScreen(corners[i][0], corners[i][1]);
      if (Math.hypot(nx - p.x, ny - p.y) < hitR) {
        return { kind: 'corner', corner: i as 0 | 1 | 2 | 3, orig: { ...activeReg } };
      }
    }

    // Check inside bounds -> move
    const dx = (nx - cx) * asp;
    const dy = ny - cy;
    const lx = (dx * cos + dy * sin) / asp;
    const ly = -dx * sin + dy * cos;
    if (Math.abs(lx) <= activeReg.w * 0.5 + 0.02 && Math.abs(ly) <= activeReg.h * 0.5 + 0.02) {
      return { kind: 'move', startNx: nx, startNy: ny, orig: { ...activeReg } };
    }
    return null;
  };

  const handlePointerDown = (e: React.PointerEvent<HTMLDivElement>) => {
    const { nx, ny } = normFromEvent(e);

    // Spacebar or middle button -> Pan canvas
    if (spaceDown || e.button === 1) {
      e.currentTarget.setPointerCapture(e.pointerId);
      setIsPanning(true);
      dragRef.current = {
        kind: 'pan',
        startX: e.clientX,
        startY: e.clientY,
        origX: pan.x,
        origY: pan.y,
      };
      return;
    }

    // Eyedropper mode -> instant hue pick
    if (eyedropperActive && e.button === 0 && engineRef.current) {
      const [r, g, b] = engineRef.current.sampleSourceRgb(nx, ny);
      onEyedropperPick(rgbToHueDeg(r, g, b));
      return;
    }

    // Magic Wand mode -> trigger wand on backend
    if (isWandMode && e.button === 0) {
      onWandClick(nx, ny);
      return;
    }

    // Brush paint mode (left = active tool, right = quick eraser)
    if (isBrushMode && (e.button === 0 || e.button === 2)) {
      e.preventDefault();
      e.currentTarget.setPointerCapture(e.pointerId);
      const mode: 0 | 1 | 2 = e.button === 2 ? 2 : brushTool.mode;
      const working = new Uint8Array(maskBuf);
      const mx = nx * (MASK_W - 1);
      const my = ny * (MASK_H - 1);
      stampMaskSegment(working, mx, my, mx, my, mode, brushTool.radius, brushTool.feather);
      dragRef.current = { kind: 'brush', lastMx: mx, lastMy: my, mode, working };
      onBrushStrokePreview(working);
      return;
    }

    // Geometric mask editing handles
    if (inspectorTab === 'masks' && e.button === 0) {
      const handle = hitTestRegionHandles(nx, ny);
      if (handle) {
        e.currentTarget.setPointerCapture(e.pointerId);
        dragRef.current = handle;
        return;
      }
      // Click another region to select it
      for (let i = config.regions.length - 1; i >= 0; i--) {
        const r = config.regions[i];
        if (!r.visible || r.shape === 2) continue;
        if (nx >= r.x && nx <= r.x + r.w && ny >= r.y && ny <= r.y + r.h) {
          onSelectRegion(i);
          break;
        }
      }
    }
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const { nx, ny } = normFromEvent(e);
    setCursorNorm({ x: nx, y: ny });

    const d = dragRef.current;
    if (!d) return;

    if (d.kind === 'pan') {
      setPan({
        x: d.origX + (e.clientX - d.startX),
        y: d.origY + (e.clientY - d.startY),
      });
      return;
    }

    if (d.kind === 'brush') {
      const mx = nx * (MASK_W - 1);
      const my = ny * (MASK_H - 1);
      stampMaskSegment(d.working, d.lastMx, d.lastMy, mx, my, d.mode, brushTool.radius, brushTool.feather);
      d.lastMx = mx;
      d.lastMy = my;
      onBrushStrokePreview(d.working);
      return;
    }

    if (activeRegionIdx < 0) return;

    if (d.kind === 'move') {
      const dx = nx - d.startNx;
      const dy = ny - d.startNy;
      if (d.orig.shape === 2) {
        onUpdateRegion(activeRegionIdx, {
          x: clamp(d.orig.x + dx, 0, 1),
          y: clamp(d.orig.y + dy, 0, 1),
          w: clamp(d.orig.w + dx, 0, 1),
          h: clamp(d.orig.h + dy, 0, 1),
        });
      } else if (d.orig.shape === 3) {
        const nextPts = d.orig.pts.map((p) => ({
          x: clamp(p.x + dx, 0, 1),
          y: clamp(p.y + dy, 0, 1),
        }));
        onUpdateRegion(activeRegionIdx, { pts: nextPts });
      } else {
        onUpdateRegion(activeRegionIdx, {
          x: clamp(d.orig.x + dx, -0.4, 0.96),
          y: clamp(d.orig.y + dy, -0.4, 0.96),
        });
      }
      return;
    }

    if (d.kind === 'grad') {
      if (d.end === 0) onUpdateRegion(activeRegionIdx, { x: nx, y: ny });
      else onUpdateRegion(activeRegionIdx, { w: nx, h: ny });
      return;
    }

    if (d.kind === 'polyPt') {
      const pts = d.orig.pts.map((p, idx) => (idx === d.ptIdx ? { x: nx, y: ny } : p));
      onUpdateRegion(activeRegionIdx, { pts });
      return;
    }

    if (d.kind === 'rotate') {
      const cx = d.orig.x + d.orig.w * 0.5;
      const cy = d.orig.y + d.orig.h * 0.5;
      const ang = (Math.atan2(ny - cy, (nx - cx) * (16 / 9)) * 180) / Math.PI + 90;
      let normAng = ((ang + 180) % 360 + 360) % 360 - 180;
      if (e.shiftKey) normAng = Math.round(normAng / 15) * 15;
      onUpdateRegion(activeRegionIdx, { angle: Math.round(normAng) });
      return;
    }

    if (d.kind === 'corner') {
      const cx = d.orig.x + d.orig.w * 0.5;
      const cy = d.orig.y + d.orig.h * 0.5;
      const rad = (d.orig.angle * Math.PI) / 180;
      const cos = Math.cos(rad);
      const sin = Math.sin(rad);
      const asp = 16 / 9;
      const dx = (nx - cx) * asp;
      const dy = ny - cy;
      const lx = (dx * cos + dy * sin) / asp;
      const ly = -dx * sin + dy * cos;
      const newW = clamp(Math.abs(lx) * 2, 0.04, 1.4);
      const newH = clamp(Math.abs(ly) * 2, 0.04, 1.4);
      onUpdateRegion(activeRegionIdx, {
        x: cx - newW * 0.5,
        y: cy - newH * 0.5,
        w: newW,
        h: newH,
      });
    }
  };

  const finishPointer = (e: React.PointerEvent<HTMLDivElement>) => {
    const d = dragRef.current;
    if (!d) return;
    dragRef.current = null;
    if (d.kind === 'pan') setIsPanning(false);
    try {
      e.currentTarget.releasePointerCapture(e.pointerId);
    } catch {
      // ignore
    }
    if (d.kind === 'brush') {
      onBrushStrokeCommit(d.working);
    } else if (d.kind !== 'pan' && activeRegionIdx >= 0 && config.regions[activeRegionIdx]) {
      onUpdateRegion(activeRegionIdx, {}, true);
    }
  };

  const handleDoubleClick = (e: React.MouseEvent<HTMLDivElement>) => {
    // Polygon: double click adds vertex (up to 12)
    if (inspectorTab === 'masks' && activeReg && activeReg.shape === 3 && activeReg.pts.length < MAX_POLY_PTS) {
      const { nx, ny } = normFromEvent(e);
      let bestEdge = 0;
      let bestDist = 999;
      for (let i = 0; i < activeReg.pts.length; i++) {
        const a = activeReg.pts[i];
        const b = activeReg.pts[(i + 1) % activeReg.pts.length];
        const mx = (a.x + b.x) * 0.5;
        const my = (a.y + b.y) * 0.5;
        const dist = Math.hypot(nx - mx, ny - my);
        if (dist < bestDist) {
          bestDist = dist;
          bestEdge = i;
        }
      }
      const nextPts = [...activeReg.pts];
      nextPts.splice(bestEdge + 1, 0, { x: nx, y: ny });
      onUpdateRegion(activeRegionIdx, { pts: nextPts }, true);
      return;
    }
    // Otherwise reset zoom/pan
    setZoom(1);
    setPan({ x: 0, y: 0 });
  };

  const handleContextMenu = (e: React.MouseEvent<HTMLDivElement>) => {
    e.preventDefault();
    // Polygon: right-click a vertex to remove it (min 3)
    if (inspectorTab === 'masks' && activeReg && activeReg.shape === 3 && activeReg.pts.length > 3) {
      const { nx, ny } = normFromEvent(e);
      const hitIdx = activeReg.pts.findIndex((p) => Math.hypot(p.x - nx, p.y - ny) < 0.032 / zoom);
      if (hitIdx >= 0) {
        const nextPts = activeReg.pts.filter((_, idx) => idx !== hitIdx);
        onUpdateRegion(activeRegionIdx, { pts: nextPts }, true);
      }
    }
  };

  // Compute SVG overlay geometry (in 1600x900 viewBox)
  const renderRegionVectors = () => {
    if (inspectorTab !== 'masks' || !config.regionEnabled) return null;
    const VW = 1600;
    const VH = 900;
    return (
      <svg className="stage-overlay-svg" viewBox={`0 0 ${VW} ${VH}`}>
        {config.regions.map((r, idx) => {
          if (!r.visible) return null;
          const isActive = idx === activeRegionIdx && maskTarget !== 'brush' && maskTarget !== 'wand';
          const col = modeColorHex(r.mode);
          const strokeW = isActive ? 3.2 : 1.8;
          const opacity = isActive ? 1 : 0.45;

          if (r.shape === 2) {
            const x0 = r.x * VW, y0 = r.y * VH, x1 = r.w * VW, y1 = r.h * VH;
            const mx = (x0 + x1) * 0.5, my = (y0 + y1) * 0.5;
            return (
              <g key={idx} opacity={opacity}>
                <line x1={x0} y1={y0} x2={x1} y2={y1} stroke={col} strokeWidth={strokeW} strokeDasharray="8 6" />
                <circle cx={mx} cy={my} r={5} fill={col} />
                <circle cx={x0} cy={y0} r={isActive ? 11 : 7} fill="#111" stroke={col} strokeWidth={3} />
                <circle cx={x1} cy={y1} r={isActive ? 11 : 7} fill="none" stroke={col} strokeWidth={3} />
              </g>
            );
          }

          if (r.shape === 3 && r.pts.length >= 3) {
            const ptStr = r.pts.map((p) => `${(p.x * VW).toFixed(1)},${(p.y * VH).toFixed(1)}`).join(' ');
            return (
              <g key={idx} opacity={opacity}>
                <polygon points={ptStr} fill="none" stroke={col} strokeWidth={strokeW} />
                {isActive &&
                  r.pts.map((p, pi) => (
                    <circle
                      key={pi}
                      cx={p.x * VW}
                      cy={p.y * VH}
                      r={9}
                      fill="#14161c"
                      stroke={col}
                      strokeWidth={3}
                    />
                  ))}
              </g>
            );
          }

          // Rect or Ellipse
          const cx = (r.x + r.w * 0.5) * VW;
          const cy = (r.y + r.h * 0.5) * VH;
          const rw = r.w * VW;
          const rh = r.h * VH;
          const rx = (r.radius / 100) * Math.min(rw, rh) * 0.5;
          return (
            <g key={idx} opacity={opacity} transform={`rotate(${r.angle} ${cx} ${cy})`}>
              {r.shape === 1 ? (
                <ellipse
                  cx={cx}
                  cy={cy}
                  rx={rw * 0.5}
                  ry={rh * 0.5}
                  fill="none"
                  stroke={col}
                  strokeWidth={strokeW}
                />
              ) : (
                <rect
                  x={cx - rw * 0.5}
                  y={cy - rh * 0.5}
                  width={rw}
                  height={rh}
                  rx={rx}
                  ry={rx}
                  fill="none"
                  stroke={col}
                  strokeWidth={strokeW}
                />
              )}
              {isActive && (
                <>
                  {/* Rotate stem & knob */}
                  <line x1={cx} y1={cy - rh * 0.5} x2={cx} y2={cy - rh * 0.5 - 56} stroke={col} strokeWidth={2.5} />
                  <circle cx={cx} cy={cy - rh * 0.5 - 56} r={9} fill="#14161c" stroke={col} strokeWidth={3} />
                  {/* 4 corners */}
                  {[
                    [cx - rw * 0.5, cy - rh * 0.5],
                    [cx + rw * 0.5, cy - rh * 0.5],
                    [cx + rw * 0.5, cy + rh * 0.5],
                    [cx - rw * 0.5, cy + rh * 0.5],
                  ].map(([hx, hy], hi) => (
                    <rect
                      key={hi}
                      x={hx - 8}
                      y={hy - 8}
                      width={16}
                      height={16}
                      rx={4}
                      fill="#14161c"
                      stroke={col}
                      strokeWidth={3}
                    />
                  ))}
                </>
              )}
            </g>
          );
        })}

        {/* Live Brush Cursor Circle */}
        {isBrushMode && cursorNorm && (
          <circle
            cx={cursorNorm.x * VW}
            cy={cursorNorm.y * VH}
            r={(brushTool.radius / MASK_W) * VW}
            fill="none"
            stroke={brushTool.mode === 0 ? '#84CC16' : brushTool.mode === 1 ? '#F59E0B' : '#F87171'}
            strokeWidth={2.5}
            strokeDasharray={brushTool.mode === 2 ? '6 4' : undefined}
          />
        )}
      </svg>
    );
  };

  let cursor = 'default';
  if (spaceDown) cursor = 'grab';
  else if (eyedropperActive) cursor = 'crosshair';
  else if (isBrushMode) cursor = 'none';
  else if (isWandMode) cursor = 'crosshair';

  return (
    <main className="studio-stage" onWheel={handleStageWheel}>
      {compareOriginal && <div className="stage-compare-pill">原图对比（松开恢复）</div>}
      {overlaySlot}
      {eyedropperActive && (
        <div className="stage-compare-pill" style={{ background: 'rgba(0, 120, 212, 0.9)' }}>
          吸色器已激活 · 点击画布拾取目标色相
        </div>
      )}
      {isWandMode && !eyedropperActive && (
        <div className="stage-compare-pill" style={{ background: 'rgba(132, 204, 22, 0.85)', color: '#091119' }}>
          魔棒工具 · 点击画面选区（容差 {wandTool.tolerance}）
        </div>
      )}

      <div className="stage-viewport">
        <div
          ref={frameRef}
          className={`stage-canvas-frame${isPanning ? ' no-transition' : ''}`}
          style={{
            transform: `translate(${pan.x}px, ${pan.y}px) scale(${zoom})`,
            cursor,
          }}
          onPointerDown={handlePointerDown}
          onPointerMove={handlePointerMove}
          onPointerUp={finishPointer}
          onPointerCancel={finishPointer}
          onPointerLeave={() => setCursorNorm(null)}
          onDoubleClick={handleDoubleClick}
          onContextMenu={handleContextMenu}
        >
          <canvas ref={canvasRef} className="stage-webgl" />
          {renderRegionVectors()}
        </div>
      </div>

      {/* Floating Win11 Acrylic Bottom Stage Dock */}
      <div className="stage-dock">
        <button
          type="button"
          className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
          title="缩小"
          onClick={() => setZoom((z) => clamp(Number((z / 1.2).toFixed(2)), 0.75, 4))}
        >
          <ZoomOut size={14} />
        </button>
        <button
          type="button"
          className="f-btn f-btn-ghost f-btn-sm tabular"
          title="重置画布缩放（滚轮缩放 / Space+拖拽平移）"
          onClick={() => {
            setZoom(1);
            setPan({ x: 0, y: 0 });
          }}
          style={{ minWidth: 48 }}
        >
          {Math.round(zoom * 100)}%
        </button>
        <button
          type="button"
          className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
          title="放大"
          onClick={() => setZoom((z) => clamp(Number((z * 1.2).toFixed(2)), 0.75, 4))}
        >
          <ZoomIn size={14} />
        </button>

        <div className="stage-dock-sep" />

        <button
          type="button"
          className={`f-btn f-btn-ghost f-btn-sm${compareOriginal ? ' f-btn-active' : ''}`}
          title="按住实时对比原生未增强画面（松开恢复，快捷键 \ ）"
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
          onLostPointerCapture={() => compareOriginal && onCompareHold(false)}
        >
          <Eye size={13} /> {compareOriginal ? '松开恢复' : '按住对比原图'}
        </button>

        <button
          type="button"
          className={`f-btn f-btn-ghost f-btn-sm${showRedOverlay ? ' f-btn-active' : ''}`}
          title="在画布上显示红色蒙版覆盖层（快捷键 O）"
          onClick={onToggleRedOverlay}
        >
          <Layers size={13} /> 红膜
        </button>

        <button
          type="button"
          className={`f-btn f-btn-ghost f-btn-sm${config.regionShowBorder ? ' f-btn-active' : ''}`}
          title="在真实桌面上显示区域辅助边框"
          onClick={onToggleBorder}
        >
          <Frame size={13} /> 桌面线框
        </button>

        <div className="stage-dock-sep" />

        <button
          type="button"
          className="f-btn f-btn-ghost f-btn-sm"
          title="从渲染管线 backbuffer 抓取当前壁纸最新干净帧"
          onClick={() => {
            setRefreshSpin((n) => n + 1);
            onRefreshBackbuffer();
          }}
        >
          <RefreshCw key={refreshSpin} size={13} className={refreshSpin > 0 ? 'spin-once' : undefined} /> 刷新画面
        </button>

        <button
          type="button"
          className="f-btn f-btn-ghost f-btn-sm"
          title="打开全屏桌面交互叠加框，直接在桌面壁纸上绘制选区或画笔"
          onClick={onOpenNativeOverlay}
        >
          <Scan size={13} /> 桌面框选
        </button>

        {zoom > 1.01 && (
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-icon f-btn-sm"
            title="适应窗口"
            onClick={() => {
              setZoom(1);
              setPan({ x: 0, y: 0 });
            }}
          >
            <Maximize2 size={13} />
          </button>
        )}
      </div>
    </main>
  );
};
