export type ThemeMode = 'system' | 'dark' | 'light';
export type WindowMode = 'compact' | 'studio';

export interface PtNorm {
  x: number;
  y: number;
}

export interface HdrRegion {
  mode: number; // 0 = HDR enhance, 1 = SDR exclude, 2 = eye-care dim
  shape: number; // 0 = rounded/rotated rect, 1 = rotated ellipse, 2 = linear gradient, 3 = polygon
  x: number;
  y: number;
  w: number;
  h: number;
  angle: number; // -180..180 deg
  radius: number; // 0..100 %
  feather: number; // 0..20 %
  strength: number; // mode0: 0..150, mode1: 0..100, mode2: 0..80
  lumaMin: number; // 0..95 %
  hueEnabled: boolean;
  hueCenter: number; // 0..360 deg
  hueRange: number; // 5..90 deg
  pts: PtNorm[]; // 3..12 vertices
  temp: number; // -50..50
  contrast: number; // -50..50
  saturation: number; // -50..50
  visible: boolean;
  inverted: boolean;
}

export interface Config {
  hdrEnabled: boolean;
  vsrEnabled: boolean;
  preset: number; // 0 soft, 1 natural, 2 vivid, -1 custom
  middleGrayAuto: boolean;
  middleGrayNits: number; // 10..100
  peakAuto: boolean;
  peakNits: number; // 400..2000
  contrast: number; // 0..1
  saturation: number; // 0..1

  postEnabled: boolean;
  highlightRolloff: number; // 0..100
  shadowLift: number; // -50..50
  vibrance: number; // -100..100
  skinProtect: boolean;
  lutPath: string;
  lutStrength: number; // 0..100

  whiteBalanceTemp: number; // -50..50
  whiteBalanceTint: number; // -50..50
  curveEnabled: boolean;
  curvePoints: [number, number, number, number, number];
  bloomStrength: number; // 0..100
  bloomThreshold: number; // 100..300
  bloomRadius: number; // 10..100

  regionEnabled: boolean;
  regionBaseHdr: boolean;
  regionShowBorder: boolean;
  regionBrushEnabled: boolean;
  regionBrushStrength: number; // 0..150
  regionBrushLumaMin: number; // 0..95
  regionBrushExcludeStrength: number; // 0..100
  regionMaskFile: string;
  regionMaskRev: number;
  regionFeather: number; // 0..20
  regions: HdrRegion[];
}

export interface MonitorEntry {
  key: string;
  device: string;
  x: number;
  y: number;
  w: number;
  h: number;
  primary: boolean;
  hdrOn: boolean;
  sdrWhite: number;
  maxLum: number;
  wpId: string;
  wpTitle: string;
  hasPreview: boolean;
}

export interface WallpaperState {
  id: string;
  title: string;
  hasProfile: boolean;
  hdrOn: boolean;
  hasPreview: boolean;
  isDesktopCapture: boolean;
  previewSource?: 'backbuffer' | 'thumbnail' | 'none';
  previewRev: number;
}

export interface UiPrefs {
  theme: ThemeMode;
  mode: WindowMode;
  ghostDrag: boolean;
  compactW: number;
  compactH: number;
  studioW: number;
  studioH: number;
  narrowW: number;
  narrowH: number;
  wideW: number;
  wideH: number;
  showOverlay: boolean;
}

export interface HostState {
  type: 'state';
  version: string;
  systemDark: boolean;
  proxyInstalled: boolean;
  weRunning: boolean;
  activeMonitor: string;
  monitors: MonitorEntry[];
  wallpaper: WallpaperState;
  config: Config;
  uiPrefs: UiPrefs;
  maskHasInk: boolean;
  maskRev: number;
  changedPixels?: number;
}

export type MaskCreateKind =
  | 'brush'
  | 'wand'
  | 'gradient'
  | 'radial'
  | 'rect'
  | 'polygon'
  | 'colorRange'
  | 'lumaRange';

export type StudioInspectorTab = 'grade' | 'masks';
export type MaskEditTarget = 'none' | 'layer' | 'brush' | 'wand';

export interface BrushToolState {
  mode: 0 | 1 | 2; // 0=HDR paint, 1=SDR exclude, 2=Erase
  radius: number; // 6..64 mask px
  feather: number; // 0..1
}

export interface WandToolState {
  target: 0 | 1 | 2; // 0=HDR, 1=SDR, 2=Erase
  tolerance: number; // 4..80
  contiguous: boolean;
  feather: number; // 0..6
}

export interface HistogramData {
  r: Uint32Array;
  g: Uint32Array;
  b: Uint32Array;
  luma: Uint32Array;
  maxBin: number;
}

export const MASK_W = 512;
export const MASK_H = 288;
export const MASK_RAW_BYTES = MASK_W * MASK_H * 2;
export const MAX_REGIONS = 8;
export const MAX_POLY_PTS = 12;
