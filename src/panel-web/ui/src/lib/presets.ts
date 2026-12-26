import { Config } from '../types';

export interface StylePreset {
  id: string;
  name: string;
  subtitle: string;
  gradient: string;
  accent: string;
  patch: Partial<Config>;
}

/**
 * 6 curated presets: the original 3 (柔和 / 自然 / 鲜明) + 3 one-click looks
 * for casual users (通透 / 电影感 / 夜间护眼).
 */
export const STYLE_PRESETS: StylePreset[] = [
  {
    id: 'soft',
    name: '柔和',
    subtitle: '克制耐看 · 日常办公',
    gradient: 'linear-gradient(135deg, #3b4b63 0%, #64748b 100%)',
    accent: '#94A3B8',
    patch: {
      preset: 0,
      contrast: 0.35,
      saturation: 0.42,
      middleGrayAuto: true,
      peakAuto: true,
      postEnabled: false,
      highlightRolloff: 0,
      shadowLift: 0,
      vibrance: 0,
      whiteBalanceTemp: 0,
      whiteBalanceTint: 0,
      curveEnabled: false,
      curvePoints: [0, 0.25, 0.5, 0.75, 1],
      bloomStrength: 0,
    },
  },
  {
    id: 'natural',
    name: '自然',
    subtitle: '均衡真实 · 默认推荐',
    gradient: 'linear-gradient(135deg, #1d6f42 0%, #38a169 100%)',
    accent: '#76B900',
    patch: {
      preset: 1,
      contrast: 0.5,
      saturation: 0.5,
      middleGrayAuto: true,
      peakAuto: true,
      postEnabled: false,
      highlightRolloff: 0,
      shadowLift: 0,
      vibrance: 0,
      whiteBalanceTemp: 0,
      whiteBalanceTint: 0,
      curveEnabled: false,
      curvePoints: [0, 0.25, 0.5, 0.75, 1],
      bloomStrength: 0,
    },
  },
  {
    id: 'vivid',
    name: '鲜明',
    subtitle: '高反差通亮 · 惊艳冲击',
    gradient: 'linear-gradient(135deg, #0078d4 0%, #00b7c3 100%)',
    accent: '#00B7C3',
    patch: {
      preset: 2,
      contrast: 0.68,
      saturation: 0.62,
      middleGrayAuto: true,
      peakAuto: true,
      postEnabled: false,
      highlightRolloff: 0,
      shadowLift: 0,
      vibrance: 0,
      whiteBalanceTemp: 0,
      whiteBalanceTint: 0,
      curveEnabled: false,
      curvePoints: [0, 0.25, 0.5, 0.75, 1],
      bloomStrength: 0,
    },
  },
  {
    id: 'airy',
    name: '通透',
    subtitle: '微提暗部 · 清透光感',
    gradient: 'linear-gradient(135deg, #2563eb 0%, #38bdf8 100%)',
    accent: '#38BDF8',
    patch: {
      preset: -1,
      contrast: 0.52,
      saturation: 0.5,
      middleGrayAuto: true,
      peakAuto: true,
      postEnabled: true,
      shadowLift: 12,
      highlightRolloff: 24,
      vibrance: 22,
      skinProtect: true,
      whiteBalanceTemp: -4,
      whiteBalanceTint: 0,
      curveEnabled: true,
      curvePoints: [0.02, 0.28, 0.53, 0.78, 0.99],
      bloomStrength: 18,
      bloomThreshold: 155,
      bloomRadius: 48,
    },
  },
  {
    id: 'cinema',
    name: '电影感',
    subtitle: '胶片高光 · 暖调层次',
    gradient: 'linear-gradient(135deg, #b45309 0%, #d97706 55%, #0f766e 100%)',
    accent: '#F59E0B',
    patch: {
      preset: -1,
      contrast: 0.58,
      saturation: 0.46,
      middleGrayAuto: true,
      peakAuto: true,
      postEnabled: true,
      shadowLift: -6,
      highlightRolloff: 40,
      vibrance: 14,
      skinProtect: true,
      whiteBalanceTemp: 10,
      whiteBalanceTint: 2,
      curveEnabled: true,
      curvePoints: [0.03, 0.22, 0.5, 0.77, 0.94],
      bloomStrength: 24,
      bloomThreshold: 145,
      bloomRadius: 62,
    },
  },
  {
    id: 'night',
    name: '夜间护眼',
    subtitle: '低刺眼 · 柔和暖光',
    gradient: 'linear-gradient(135deg, #312e81 0%, #6d28d9 100%)',
    accent: '#A78BFA',
    patch: {
      preset: -1,
      contrast: 0.36,
      saturation: 0.44,
      middleGrayAuto: false,
      middleGrayNits: 32,
      peakAuto: false,
      peakNits: 600,
      postEnabled: true,
      shadowLift: 6,
      highlightRolloff: 55,
      vibrance: -10,
      skinProtect: true,
      whiteBalanceTemp: 14,
      whiteBalanceTint: 0,
      curveEnabled: true,
      curvePoints: [0.02, 0.25, 0.48, 0.7, 0.88],
      bloomStrength: 0,
    },
  },
];

export const CURVE_PRESETS: Array<{
  id: string;
  label: string;
  pts: [number, number, number, number, number];
}> = [
  { id: 'linear', label: '线性', pts: [0, 0.25, 0.5, 0.75, 1] },
  { id: 'softS', label: '柔和 S', pts: [0, 0.21, 0.5, 0.79, 1] },
  { id: 'film', label: '胶片暗脚', pts: [0.04, 0.24, 0.51, 0.77, 0.94] },
  { id: 'punch', label: '高光爆发', pts: [0, 0.22, 0.52, 0.84, 1] },
];

export function matchActivePreset(c: Config): string | null {
  for (const p of STYLE_PRESETS) {
    const pt = p.patch;
    const close = (a: number, b: number | undefined, eps = 0.015) =>
      b === undefined || Math.abs(a - b) <= eps;
    if (
      close(c.contrast, pt.contrast) &&
      close(c.saturation, pt.saturation) &&
      (pt.postEnabled === undefined || c.postEnabled === pt.postEnabled) &&
      (pt.shadowLift === undefined || c.shadowLift === pt.shadowLift) &&
      (pt.highlightRolloff === undefined || c.highlightRolloff === pt.highlightRolloff) &&
      (pt.vibrance === undefined || c.vibrance === pt.vibrance) &&
      (pt.whiteBalanceTemp === undefined || c.whiteBalanceTemp === pt.whiteBalanceTemp) &&
      (pt.bloomStrength === undefined || c.bloomStrength === pt.bloomStrength)
    ) {
      return p.id;
    }
  }
  return null;
}
