import React, { useMemo, useRef, useState } from 'react';
import { HistogramData } from '../types';
import { clamp, evalCurve, normalizeCurvePoints } from '../lib/hdrMath';
import { CURVE_PRESETS } from '../lib/presets';
import { FluentToggle } from './FluentControls';

interface HistogramCurveProps {
  histogram: HistogramData | null;
  enabled: boolean;
  points: [number, number, number, number, number];
  onToggle: (enabled: boolean) => void;
  onChange: (pts: [number, number, number, number, number]) => void;
  onCommit: (pts: [number, number, number, number, number]) => void;
  onDragStateChange?: (dragging: boolean) => void;
}

const POINT_LABELS = ['黑场', '暗部', '中灰', '高光', '峰值'];

function buildHistogramPath(bins: Uint32Array, maxBin: number, w: number, h: number): string {
  const n = bins.length;
  if (n === 0) return '';
  let d = `M 0 ${h}`;
  for (let i = 0; i < n; i++) {
    const x = (i / (n - 1)) * w;
    // Mild sqrt compression makes shadow/highlight tails clearly legible like Lightroom
    const norm = Math.sqrt(clamp(bins[i] / Math.max(1, maxBin), 0, 1));
    const y = h - norm * (h - 6);
    d += ` L ${x.toFixed(1)} ${y.toFixed(1)}`;
  }
  d += ` L ${w} ${h} Z`;
  return d;
}

export const HistogramCurve: React.FC<HistogramCurveProps> = ({
  histogram,
  enabled,
  points,
  onToggle,
  onChange,
  onCommit,
  onDragStateChange,
}) => {
  const boxRef = useRef<HTMLDivElement>(null);
  const [dragIdx, setDragIdx] = useState<number | null>(null);
  const latestPtsRef = useRef(points);
  latestPtsRef.current = points;

  const W = 320;
  const H = 144;
  const PAD = 10;
  const plotW = W - PAD * 2;
  const plotH = H - PAD * 2;

  const normPts = useMemo(() => normalizeCurvePoints(points), [points]);

  const curvePath = useMemo(() => {
    const steps = 64;
    let d = '';
    for (let i = 0; i <= steps; i++) {
      const t = i / steps;
      const v = evalCurve(normPts, t);
      const x = PAD + t * plotW;
      const y = PAD + (1 - v) * plotH;
      d += i === 0 ? `M ${x.toFixed(1)} ${y.toFixed(1)}` : ` L ${x.toFixed(1)} ${y.toFixed(1)}`;
    }
    return d;
  }, [normPts, plotW, plotH]);

  const histPaths = useMemo(() => {
    if (!histogram) return null;
    return {
      r: buildHistogramPath(histogram.r, histogram.maxBin, W, H),
      g: buildHistogramPath(histogram.g, histogram.maxBin, W, H),
      b: buildHistogramPath(histogram.b, histogram.maxBin, W, H),
      luma: buildHistogramPath(histogram.luma, histogram.maxBin, W, H),
    };
  }, [histogram]);

  const yFromClient = (clientY: number): number => {
    const el = boxRef.current;
    if (!el) return 0.5;
    const rect = el.getBoundingClientRect();
    const frac = clamp((clientY - rect.top - PAD) / Math.max(1, rect.height - PAD * 2), 0, 1);
    return Number((1 - frac).toFixed(3));
  };

  const applyDragPoint = (idx: number, clientY: number) => {
    const val = yFromClient(clientY);
    const next: [number, number, number, number, number] = [...latestPtsRef.current] as [
      number,
      number,
      number,
      number,
      number,
    ];
    const lo = idx > 0 ? next[idx - 1] : 0;
    const hi = idx < 4 ? next[idx + 1] : 1;
    next[idx] = clamp(val, lo, hi);
    latestPtsRef.current = next;
    onChange(next);
  };

  const handlePointerDown = (e: React.PointerEvent<HTMLDivElement>) => {
    if (e.button !== 0 || !boxRef.current) return;
    const rect = boxRef.current.getBoundingClientRect();
    const fx = clamp((e.clientX - rect.left - PAD) / Math.max(1, rect.width - PAD * 2), 0, 1);
    let best = 0;
    let bestDist = 999;
    for (let i = 0; i < 5; i++) {
      const dist = Math.abs(fx - i * 0.25);
      if (dist < bestDist) {
        bestDist = dist;
        best = i;
      }
    }
    if (!enabled) onToggle(true);
    e.currentTarget.setPointerCapture(e.pointerId);
    setDragIdx(best);
    onDragStateChange?.(true);
    applyDragPoint(best, e.clientY);
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    if (dragIdx === null) return;
    applyDragPoint(dragIdx, e.clientY);
  };

  const handlePointerUp = (e: React.PointerEvent<HTMLDivElement>) => {
    if (dragIdx === null) return;
    try {
      e.currentTarget.releasePointerCapture(e.pointerId);
    } catch {
      // ignore
    }
    setDragIdx(null);
    onDragStateChange?.(false);
    onCommit(latestPtsRef.current);
  };

  const resetLinear = () => {
    const lin: [number, number, number, number, number] = [0, 0.25, 0.5, 0.75, 1];
    onChange(lin);
    onCommit(lin);
  };

  return (
    <div className="col-gap">
      <div className="row-between">
        <span className="f-slider-label" style={{ fontWeight: 500, color: 'var(--text-primary)' }}>
          色调曲线与实时直方图
        </span>
        <div className="row-gap">
          <button
            type="button"
            className="f-btn f-btn-ghost f-btn-sm"
            onClick={resetLinear}
            title="重置曲线为线性"
          >
            重置
          </button>
          <FluentToggle checked={enabled} onChange={onToggle} small ariaLabel="启用 5 点亮度曲线" />
        </div>
      </div>

      <div
        ref={boxRef}
        className="curve-box"
        title="拖拽 5 个控制点调整亮度响应 · 双击重置线性"
        onPointerDown={handlePointerDown}
        onPointerMove={handlePointerMove}
        onPointerUp={handlePointerUp}
        onPointerCancel={handlePointerUp}
        onDoubleClick={resetLinear}
      >
        <svg className="curve-svg" viewBox={`0 0 ${W} ${H}`} preserveAspectRatio="none">
          {/* Real-time RGB + Luma Histogram backdrop */}
          {histPaths && (
            <g opacity={0.9}>
              <path d={histPaths.r} fill="rgba(239, 68, 68, 0.22)" />
              <path d={histPaths.g} fill="rgba(34, 197, 94, 0.22)" />
              <path d={histPaths.b} fill="rgba(59, 130, 246, 0.24)" />
              <path d={histPaths.luma} fill="rgba(226, 232, 240, 0.16)" stroke="rgba(226, 232, 240, 0.28)" strokeWidth="0.8" />
            </g>
          )}

          {/* Quarter grid lines */}
          {[0.25, 0.5, 0.75].map((t) => (
            <g key={t} stroke="rgba(255,255,255,0.09)" strokeWidth="1">
              <line x1={PAD + t * plotW} y1={PAD} x2={PAD + t * plotW} y2={H - PAD} />
              <line x1={PAD} y1={PAD + t * plotH} x2={W - PAD} y2={PAD + t * plotH} />
            </g>
          ))}

          {/* Linear identity reference */}
          <line
            x1={PAD}
            y1={H - PAD}
            x2={W - PAD}
            y2={PAD}
            stroke="rgba(255,255,255,0.16)"
            strokeDasharray="4 4"
            strokeWidth="1"
          />

          {/* Monotone cubic Hermite spline */}
          <path
            d={curvePath}
            fill="none"
            stroke={enabled ? 'var(--accent)' : 'rgba(160,170,185,0.55)'}
            strokeWidth={enabled ? 2.2 : 1.5}
          />

          {/* 5 control handles */}
          {normPts.map((y, idx) => {
            const cx = PAD + idx * 0.25 * plotW;
            const cy = PAD + (1 - y) * plotH;
            const active = dragIdx === idx;
            return (
              <g key={idx}>
                <circle
                  cx={cx}
                  cy={cy}
                  r={active ? 6.5 : 4.8}
                  fill={enabled ? 'var(--bg-surface-solid)' : '#2b2d34'}
                  stroke={enabled ? 'var(--accent)' : '#8a919e'}
                  strokeWidth={active ? 2.6 : 2}
                />
              </g>
            );
          })}
        </svg>
        {dragIdx !== null && (
          <div
            style={{
              position: 'absolute',
              top: 6,
              right: 8,
              fontSize: 11,
              padding: '2px 7px',
              borderRadius: 999,
              background: 'rgba(15, 23, 42, 0.78)',
              color: '#fff',
              pointerEvents: 'none',
            }}
            className="tabular"
          >
            {POINT_LABELS[dragIdx]} {Math.round(normPts[dragIdx] * 100)}%
          </div>
        )}
      </div>

      {/* Curve preset chips */}
      <div className="row-gap" style={{ flexWrap: 'wrap' }}>
        {CURVE_PRESETS.map((cp) => (
          <button
            key={cp.id}
            type="button"
            className="f-btn f-btn-sm"
            style={{ flex: 1, fontSize: 11.5 }}
            onClick={() => {
              if (!enabled) onToggle(true);
              onChange(cp.pts);
              onCommit(cp.pts);
            }}
          >
            {cp.label}
          </button>
        ))}
      </div>
    </div>
  );
};
