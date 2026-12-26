import { Config } from '../types';
import { clamp, clampInt, normalizeCurvePoints } from './hdrMath';

const SHARE_PREFIX = 'RTX1-';

export interface ShareRecipePayload {
  v: 1;
  n?: string; // optional recipe label
  c: number; // contrast 0..100
  s: number; // saturation 0..100
  ma?: number; // middleGrayAuto 0/1
  mn?: number; // middleGrayNits 10..100
  pa?: number; // peakAuto 0/1
  pn?: number; // peakNits 400..2000
  pe: number; // postEnabled 0/1
  hr?: number; // highlightRolloff
  sl?: number; // shadowLift
  vb?: number; // vibrance
  sp?: number; // skinProtect 0/1
  wt?: number; // whiteBalanceTemp
  wn?: number; // whiteBalanceTint
  ce?: number; // curveEnabled 0/1
  cp?: [number, number, number, number, number]; // curvePoints * 100
  bs?: number; // bloomStrength
  bt?: number; // bloomThreshold
  br?: number; // bloomRadius
}

export interface DecodedShareRecipe {
  name: string;
  patch: Partial<Config>;
  summary: string[];
}

function toBase64Url(str: string): string {
  const bytes = new TextEncoder().encode(str);
  let bin = '';
  for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
  return btoa(bin).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/g, '');
}

function fromBase64Url(b64u: string): string {
  let b64 = b64u.replace(/-/g, '+').replace(/_/g, '/');
  while (b64.length % 4 !== 0) b64 += '=';
  const bin = atob(b64);
  const bytes = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
  return new TextDecoder().decode(bytes);
}

/**
 * Encodes global HDR + post-processing parameters into a compact RTX1-... share code.
 * Deliberately excludes local file paths (lutPath) and wallpaper-specific masks.
 */
export function encodeShareCode(cfg: Config, name?: string): string {
  const payload: ShareRecipePayload = {
    v: 1,
    c: clampInt(cfg.contrast * 100, 0, 100),
    s: clampInt(cfg.saturation * 100, 0, 100),
    pe: cfg.postEnabled ? 1 : 0,
  };
  if (name && name.trim()) payload.n = name.trim().slice(0, 24);
  if (!cfg.middleGrayAuto) {
    payload.ma = 0;
    payload.mn = clampInt(cfg.middleGrayNits, 10, 100);
  }
  if (!cfg.peakAuto) {
    payload.pa = 0;
    payload.pn = clampInt(cfg.peakNits, 400, 2000);
  }
  if (cfg.postEnabled) {
    if (cfg.highlightRolloff !== 0) payload.hr = clampInt(cfg.highlightRolloff, 0, 100);
    if (cfg.shadowLift !== 0) payload.sl = clampInt(cfg.shadowLift, -50, 50);
    if (cfg.vibrance !== 0) payload.vb = clampInt(cfg.vibrance, -100, 100);
    if (!cfg.skinProtect) payload.sp = 0;
    if (cfg.whiteBalanceTemp !== 0) payload.wt = clampInt(cfg.whiteBalanceTemp, -50, 50);
    if (cfg.whiteBalanceTint !== 0) payload.wn = clampInt(cfg.whiteBalanceTint, -50, 50);
    if (cfg.curveEnabled) {
      payload.ce = 1;
      const pts = normalizeCurvePoints(cfg.curvePoints);
      payload.cp = [
        Math.round(pts[0] * 100),
        Math.round(pts[1] * 100),
        Math.round(pts[2] * 100),
        Math.round(pts[3] * 100),
        Math.round(pts[4] * 100),
      ];
    }
    if (cfg.bloomStrength > 0) {
      payload.bs = clampInt(cfg.bloomStrength, 0, 100);
      payload.bt = clampInt(cfg.bloomThreshold, 100, 300);
      payload.br = clampInt(cfg.bloomRadius, 10, 100);
    }
  }
  return SHARE_PREFIX + toBase64Url(JSON.stringify(payload));
}

export function decodeShareCode(rawInput: string): DecodedShareRecipe | { error: string } {
  const trimmed = rawInput.trim();
  if (!trimmed.startsWith(SHARE_PREFIX)) {
    return { error: '分享码格式不正确（应以 RTX1- 开头）' };
  }
  let parsed: Partial<ShareRecipePayload>;
  try {
    const json = fromBase64Url(trimmed.slice(SHARE_PREFIX.length));
    parsed = JSON.parse(json) as Partial<ShareRecipePayload>;
  } catch {
    return { error: '分享码已损坏或无法解码' };
  }
  if (!parsed || parsed.v !== 1 || typeof parsed.c !== 'number' || typeof parsed.s !== 'number') {
    return { error: '不支持的分享码版本或缺少核心参数' };
  }

  const postEnabled = parsed.pe === 1;
  const curvePts =
    Array.isArray(parsed.cp) && parsed.cp.length === 5
      ? normalizeCurvePoints(parsed.cp.map((n) => clamp(Number(n) / 100, 0, 1)))
      : ([0, 0.25, 0.5, 0.75, 1] as [number, number, number, number, number]);

  const patch: Partial<Config> = {
    hdrEnabled: true,
    preset: -1,
    contrast: clamp(parsed.c / 100, 0, 1),
    saturation: clamp(parsed.s / 100, 0, 1),
    middleGrayAuto: parsed.ma !== 0,
    middleGrayNits: clampInt(parsed.mn ?? 45, 10, 100),
    peakAuto: parsed.pa !== 0,
    peakNits: clampInt(parsed.pn ?? 1260, 400, 2000),
    postEnabled,
    highlightRolloff: postEnabled ? clampInt(parsed.hr ?? 0, 0, 100) : 0,
    shadowLift: postEnabled ? clampInt(parsed.sl ?? 0, -50, 50) : 0,
    vibrance: postEnabled ? clampInt(parsed.vb ?? 0, -100, 100) : 0,
    skinProtect: parsed.sp !== 0,
    whiteBalanceTemp: postEnabled ? clampInt(parsed.wt ?? 0, -50, 50) : 0,
    whiteBalanceTint: postEnabled ? clampInt(parsed.wn ?? 0, -50, 50) : 0,
    curveEnabled: postEnabled && parsed.ce === 1,
    curvePoints: curvePts,
    bloomStrength: postEnabled ? clampInt(parsed.bs ?? 0, 0, 100) : 0,
    bloomThreshold: clampInt(parsed.bt ?? 150, 100, 300),
    bloomRadius: clampInt(parsed.br ?? 50, 10, 100),
  };

  const summary: string[] = [
    `对比度 ${Math.round((patch.contrast ?? 0.5) * 100)}%`,
    `饱和度 ${Math.round((patch.saturation ?? 0.5) * 100)}%`,
  ];
  if (!patch.middleGrayAuto) summary.push(`中灰 ${patch.middleGrayNits} nits`);
  if (!patch.peakAuto) summary.push(`峰值 ${patch.peakNits} nits`);
  if (postEnabled) {
    if (patch.shadowLift) summary.push(`阴影 ${patch.shadowLift > 0 ? '+' : ''}${patch.shadowLift}`);
    if (patch.highlightRolloff) summary.push(`高光柔化 ${patch.highlightRolloff}%`);
    if (patch.vibrance) summary.push(`自然饱和 ${patch.vibrance > 0 ? '+' : ''}${patch.vibrance}`);
    if (patch.whiteBalanceTemp || patch.whiteBalanceTint) {
      summary.push(`白平衡 ${patch.whiteBalanceTemp}/${patch.whiteBalanceTint}`);
    }
    if (patch.curveEnabled) summary.push('5 点曲线已启用');
    if ((patch.bloomStrength ?? 0) > 0) summary.push(`Bloom ${patch.bloomStrength}%`);
  } else {
    summary.push('纯 HDR 调校（未开后处理）');
  }

  return {
    name: typeof parsed.n === 'string' && parsed.n.trim() ? parsed.n.trim() : '自定义调色配方',
    patch,
    summary,
  };
}
