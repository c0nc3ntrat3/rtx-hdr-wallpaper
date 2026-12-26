import { HdrRegion, MASK_H, MASK_W, PtNorm } from '../types';

export function clamp(v: number, lo: number, hi: number): number {
  if (!Number.isFinite(v)) return lo;
  return v < lo ? lo : v > hi ? hi : v;
}

export function clampInt(v: number, lo: number, hi: number): number {
  return Math.round(clamp(v, lo, hi));
}

export function maxRegionStrength(mode: number): number {
  if (mode === 1) return 100;
  if (mode === 2) return 80;
  return 150;
}

/**
 * Normalize 5 curve points identically to src/shared/hdr_math.h:
 * clamped to [0, 1] and forced monotonically non-decreasing.
 */
export function normalizeCurvePoints(
  pts: readonly number[]
): [number, number, number, number, number] {
  const out: [number, number, number, number, number] = [0, 0.25, 0.5, 0.75, 1];
  for (let i = 0; i < 5; i++) {
    const v = Number.isFinite(pts[i]) ? pts[i] : i * 0.25;
    out[i] = clamp(v, 0, 1);
  }
  for (let i = 1; i < 5; i++) {
    if (out[i] < out[i - 1]) out[i] = out[i - 1];
  }
  return out;
}

/**
 * Fritsch-Carlson monotone cubic Hermite spline evaluation matching hdr_math.h.
 */
export function evalCurve(rawPts: readonly number[], tIn: number): number {
  const y = normalizeCurvePoints(rawPts);
  const t = clamp(tIn, 0, 1);
  const d = [
    (y[1] - y[0]) * 4,
    (y[2] - y[1]) * 4,
    (y[3] - y[2]) * 4,
    (y[4] - y[3]) * 4,
  ];
  const m = [d[0], 0, 0, 0, d[3]];
  for (let i = 1; i < 4; i++) {
    // Match src/shared/hdr_math.h ComputeCurveTangents exactly (arithmetic mean).
    m[i] = d[i - 1] * d[i] <= 0 ? 0 : (d[i - 1] + d[i]) * 0.5;
  }
  for (let i = 0; i < 4; i++) {
    if (Math.abs(d[i]) < 1e-7) {
      m[i] = 0;
      m[i + 1] = 0;
    } else {
      const a = m[i] / d[i];
      const b = m[i + 1] / d[i];
      const h = a * a + b * b;
      if (h > 9) {
        const s = 3 / Math.sqrt(h);
        m[i] = s * a * d[i];
        m[i + 1] = s * b * d[i];
      }
    }
  }
  const seg = Math.min(3, Math.floor(t * 4));
  const u = clamp(t * 4 - seg, 0, 1);
  const u2 = u * u;
  const u3 = u2 * u;
  const h00 = 2 * u3 - 3 * u2 + 1;
  const h10 = u3 - 2 * u2 + u;
  const h01 = -2 * u3 + 3 * u2;
  const h11 = u3 - u2;
  return clamp(
    h00 * y[seg] + h10 * 0.25 * m[seg] + h01 * y[seg + 1] + h11 * 0.25 * m[seg + 1],
    0,
    1
  );
}

export function bakeCurveLut256(pts: readonly number[]): Uint8Array {
  const lut = new Uint8Array(256);
  for (let i = 0; i < 256; i++) {
    lut[i] = clampInt(evalCurve(pts, i / 255) * 255, 0, 255);
  }
  return lut;
}

export interface ParsedCubeLut {
  size: number;
  /** Packed into a 2D atlas of width = size * size, height = size (RGBA8) for universal WebGL sampling */
  atlasWidth: number;
  atlasHeight: number;
  data: Uint8Array;
}

/**
 * Parses a standard Adobe .cube 3D LUT into a 2D slice strip (width = N*N, height = N, RGBA8).
 * In .cube files, R varies fastest, then G, then B.
 */
export function parseCubeLut(text: string): ParsedCubeLut | null {
  const lines = text.split(/\r?\n/);
  let size = 0;
  let domMin: [number, number, number] = [0, 0, 0];
  let domMax: [number, number, number] = [1, 1, 1];
  const entries: number[] = [];

  for (const rawLine of lines) {
    const line = rawLine.replace(/#.*$/, '').trim();
    if (!line) continue;
    if (line.startsWith('TITLE')) continue;
    if (line.startsWith('LUT_1D_SIZE')) return null;
    if (line.startsWith('LUT_3D_SIZE')) {
      const n = parseInt(line.split(/\s+/)[1] || '', 10);
      if (!Number.isFinite(n) || n < 2 || n > 65) return null;
      size = n;
      continue;
    }
    if (line.startsWith('DOMAIN_MIN')) {
      const p = line.split(/\s+/).slice(1).map(Number);
      if (p.length >= 3 && p.every(Number.isFinite)) domMin = [p[0], p[1], p[2]];
      continue;
    }
    if (line.startsWith('DOMAIN_MAX')) {
      const p = line.split(/\s+/).slice(1).map(Number);
      if (p.length >= 3 && p.every(Number.isFinite)) domMax = [p[0], p[1], p[2]];
      continue;
    }
    const parts = line.split(/\s+/);
    if (parts.length >= 3) {
      const r = Number(parts[0]);
      const g = Number(parts[1]);
      const b = Number(parts[2]);
      if (Number.isFinite(r) && Number.isFinite(g) && Number.isFinite(b)) {
        entries.push(r, g, b);
      }
    }
  }

  if (size < 2) return null;
  const expected = size * size * size;
  if (entries.length < expected * 3) return null;

  // DOMAIN_MIN/MAX describe the LUT's *input* domain; normalized [0,1] shader
  // inputs already map linearly onto that domain, so data rows are normalized
  // outputs and must NOT be rescaled by the domain span.
  void domMin;
  void domMax;

  const atlasWidth = size * size;
  const atlasHeight = size;
  const data = new Uint8Array(atlasWidth * atlasHeight * 4);

  let idx = 0;
  for (let b = 0; b < size; b++) {
    for (let g = 0; g < size; g++) {
      for (let r = 0; r < size; r++) {
        const rr = clamp(entries[idx++], 0, 1);
        const gg = clamp(entries[idx++], 0, 1);
        const bb = clamp(entries[idx++], 0, 1);
        // x = b * size + r, y = g
        const dst = (g * atlasWidth + (b * size + r)) * 4;
        data[dst] = Math.round(rr * 255);
        data[dst + 1] = Math.round(gg * 255);
        data[dst + 2] = Math.round(bb * 255);
        data[dst + 3] = 255;
      }
    }
  }

  return { size, atlasWidth, atlasHeight, data };
}

export function createDefaultRegion(overrides?: Partial<HdrRegion>): HdrRegion {
  return {
    mode: 0,
    shape: 0,
    x: 0.25,
    y: 0.2,
    w: 0.5,
    h: 0.6,
    angle: 0,
    radius: 0,
    feather: 3,
    strength: 100,
    lumaMin: 0,
    hueEnabled: false,
    hueCenter: 180,
    hueRange: 35,
    pts: [],
    temp: 0,
    contrast: 0,
    saturation: 0,
    visible: true,
    inverted: false,
    ...overrides,
  };
}

export function defaultDiamondPts(x = 0.25, y = 0.2, w = 0.5, h = 0.6): PtNorm[] {
  const cx = x + w * 0.5;
  const cy = y + h * 0.5;
  return [
    { x: cx, y },
    { x: x + w, y: cy },
    { x: cx, y: y + h },
    { x, y: cy },
  ];
}

export function polygonPresetPts(kind: 'diamond' | 'hex' | 'triangle' | 'trapezoid'): PtNorm[] {
  switch (kind) {
    case 'triangle':
      return [
        { x: 0.5, y: 0.16 },
        { x: 0.82, y: 0.82 },
        { x: 0.18, y: 0.82 },
      ];
    case 'hex': {
      const pts: PtNorm[] = [];
      for (let i = 0; i < 6; i++) {
        const a = (i * Math.PI) / 3 - Math.PI / 6;
        pts.push({ x: 0.5 + Math.cos(a) * 0.26, y: 0.5 + Math.sin(a) * 0.34 });
      }
      return pts;
    }
    case 'trapezoid':
      return [
        { x: 0.32, y: 0.2 },
        { x: 0.68, y: 0.2 },
        { x: 0.84, y: 0.82 },
        { x: 0.16, y: 0.82 },
      ];
    default:
      return defaultDiamondPts(0.24, 0.18, 0.52, 0.64);
  }
}

export function isRangeOnlyMask(r: HdrRegion): boolean {
  return (
    r.shape === 0 &&
    r.x <= 0.01 &&
    r.y <= 0.01 &&
    r.w >= 0.99 &&
    r.h >= 0.99 &&
    (r.hueEnabled || r.lumaMin > 0.5)
  );
}

export function maskDisplayName(r: HdrRegion, idx: number): string {
  if (isRangeOnlyMask(r)) {
    if (r.hueEnabled && r.lumaMin > 0.5) return `色相+亮度范围 ${idx + 1}`;
    if (r.hueEnabled) return `颜色范围 ${idx + 1}`;
    return `亮度范围 ${idx + 1}`;
  }
  const names = ['矩形蒙版', '径向椭圆', '线性渐变', '多边形蒙版'];
  return `${names[r.shape] ?? '蒙版'} ${idx + 1}`;
}

export function modeColorHex(mode: number): string {
  if (mode === 1) return '#F59E0B';
  if (mode === 2) return '#60A5FA';
  return '#76B900';
}

export function modeLabel(mode: number): string {
  if (mode === 1) return 'SDR 排除';
  if (mode === 2) return '护眼压暗';
  return 'HDR 点亮';
}

/**
 * Stamps a soft brush circle into a 512x288 RG8 buffer (matching panel_config.cpp).
 * mode: 0 = HDR paint (R↑, G↓), 1 = SDR exclude (G↑, R↓), 2 = Erase (R↓, G↓)
 */
export function stampMaskCircle(
  buf: Uint8Array,
  cx: number,
  cy: number,
  mode: 0 | 1 | 2,
  radius: number,
  featherFrac: number
): void {
  const r = clamp(radius, 2, 128);
  const f = clamp(featherFrac, 0, 1);
  const inner = r * (1 - f);
  const x0 = Math.max(0, Math.floor(cx - r - 1));
  const x1 = Math.min(MASK_W - 1, Math.ceil(cx + r + 1));
  const y0 = Math.max(0, Math.floor(cy - r - 1));
  const y1 = Math.min(MASK_H - 1, Math.ceil(cy + r + 1));

  for (let y = y0; y <= y1; y++) {
    const dy = y - cy;
    for (let x = x0; x <= x1; x++) {
      const dx = x - cx;
      const dist = Math.hypot(dx, dy);
      if (dist > r) continue;
      let w = 1;
      if (dist > inner && r - inner > 1e-4) {
        const t = clamp((dist - inner) / (r - inner), 0, 1);
        w = 1 - t * t * (3 - 2 * t);
      }
      const val = Math.round(w * 255);
      const i = (y * MASK_W + x) * 2;
      if (mode === 0) {
        if (val > buf[i]) buf[i] = val;
        buf[i + 1] = Math.round(buf[i + 1] * (1 - w));
      } else if (mode === 1) {
        if (val > buf[i + 1]) buf[i + 1] = val;
        buf[i] = Math.round(buf[i] * (1 - w));
      } else {
        buf[i] = Math.round(buf[i] * (1 - w));
        buf[i + 1] = Math.round(buf[i + 1] * (1 - w));
      }
    }
  }
}

export function stampMaskSegment(
  buf: Uint8Array,
  x0: number,
  y0: number,
  x1: number,
  y1: number,
  mode: 0 | 1 | 2,
  radius: number,
  featherFrac: number
): void {
  const dist = Math.hypot(x1 - x0, y1 - y0);
  const step = Math.max(1.2, radius * 0.22);
  const steps = Math.max(1, Math.ceil(dist / step));
  for (let s = 0; s <= steps; s++) {
    const t = s / steps;
    stampMaskCircle(buf, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, mode, radius, featherFrac);
  }
}

export function maskHasInk(buf: Uint8Array): boolean {
  for (let i = 0; i < buf.length; i++) {
    if (buf[i] > 2) return true;
  }
  return false;
}

export function rgbToHueDeg(r8: number, g8: number, b8: number): number {
  const r = r8 / 255;
  const g = g8 / 255;
  const b = b8 / 255;
  const max = Math.max(r, g, b);
  const min = Math.min(r, g, b);
  const d = max - min;
  if (d < 1e-5) return 0;
  let h = 0;
  if (max === r) h = ((g - b) / d) % 6;
  else if (max === g) h = (b - r) / d + 2;
  else h = (r - g) / d + 4;
  h *= 60;
  if (h < 0) h += 360;
  return Math.round(h);
}
