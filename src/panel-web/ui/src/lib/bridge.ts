import { Config, HdrRegion, HostState, MASK_RAW_BYTES, PtNorm, UiPrefs } from '../types';

declare global {
  interface Window {
    chrome?: {
      webview?: {
        postMessage: (msg: string) => void;
        addEventListener: (type: 'message', listener: (ev: { data: unknown }) => void) => void;
        removeEventListener: (type: 'message', listener: (ev: { data: unknown }) => void) => void;
      };
    };
  }
}

export type BridgeEvent =
  | HostState
  | { type: 'toast'; message: string }
  | { type: 'themeChanged'; systemDark: boolean; theme: string }
  | { type: 'compareChanged'; active: boolean; compareActive?: boolean }
  | { type: 'overlayClosed'; applied: boolean; message: string }
  | { type: 'error'; error: string }
  | { type: 'ok'; [k: string]: unknown };

export const isWebViewHost = (): boolean =>
  typeof window !== 'undefined' && Boolean(window.chrome?.webview?.postMessage);

// The C++ config serializer uses numeric pair arrays [[x, y], ...] for polygon
// vertices while the TypeScript UI uses { x, y } objects. Normalize at the
// bridge boundary so neither side needs to know about the other's representation.
function toWireRegions(regions: HdrRegion[]): unknown[] {
  return regions.map((r) => ({
    ...r,
    pts: (r.pts || []).map((p) => [p.x, p.y]),
  }));
}

function fromWireRegions(raw: unknown): HdrRegion[] {
  if (!Array.isArray(raw)) return [];
  return raw.map((item) => {
    const r = item as Record<string, unknown>;
    const pts = Array.isArray(r.pts) ? r.pts : [];
    return {
      ...(r as unknown as HdrRegion),
      pts: pts.map((p) =>
        Array.isArray(p)
          ? { x: Number(p[0]), y: Number(p[1]) }
          : (p as PtNorm)
      ),
    };
  });
}

function normalizeConfigToWire(payload: Record<string, unknown>): Record<string, unknown> {
  const cfg = payload.config as Partial<Config> | undefined;
  if (cfg && Array.isArray(cfg.regions)) {
    return { ...payload, config: { ...cfg, regions: toWireRegions(cfg.regions) } };
  }
  if (Array.isArray(payload.regions)) {
    return { ...payload, regions: toWireRegions(payload.regions as HdrRegion[]) };
  }
  return payload;
}

export function apiUrl(path: string): string {
  if (typeof window !== 'undefined' && window.location.origin === 'https://rtxhdr.local') {
    return path;
  }
  return `https://rtxhdr.local${path}`;
}

export function encodeMaskBase64(buf: Uint8Array): string {
  if (buf.length !== MASK_RAW_BYTES) {
    throw new Error(`Invalid mask buffer length: ${buf.length}`);
  }
  const chunkSize = 0x8000;
  let bin = '';
  for (let i = 0; i < buf.length; i += chunkSize) {
    const slice = buf.subarray(i, Math.min(i + chunkSize, buf.length));
    bin += String.fromCharCode(...slice);
  }
  return btoa(bin);
}

// ---------------- Fallback browser mock for standalone preview & dev ----------------
const defaultConfig = (): Config => ({
  hdrEnabled: true,
  vsrEnabled: false,
  preset: 1,
  middleGrayAuto: true,
  middleGrayNits: 45,
  peakAuto: true,
  peakNits: 1260,
  contrast: 0.5,
  saturation: 0.5,
  postEnabled: true,
  highlightRolloff: 18,
  shadowLift: 6,
  vibrance: 14,
  skinProtect: true,
  lutPath: '',
  lutStrength: 100,
  whiteBalanceTemp: 0,
  whiteBalanceTint: 0,
  curveEnabled: false,
  curvePoints: [0, 0.25, 0.5, 0.75, 1],
  bloomStrength: 15,
  bloomThreshold: 150,
  bloomRadius: 50,
  regionEnabled: false,
  regionBaseHdr: false,
  regionShowBorder: false,
  regionBrushEnabled: false,
  regionBrushStrength: 100,
  regionBrushLumaMin: 0,
  regionBrushExcludeStrength: 100,
  regionMaskFile: 'global.rhm',
  regionMaskRev: 0,
  regionFeather: 3,
  regions: [],
});

export function createMockState(): HostState {
  const prefersDark =
    typeof window !== 'undefined' &&
    window.matchMedia &&
    window.matchMedia('(prefers-color-scheme: dark)').matches;
  return {
    type: 'state',
    version: '1.2.6',
    systemDark: prefersDark,
    proxyInstalled: true,
    weRunning: true,
    activeMonitor: 'Monitor0',
    monitors: [
      {
        key: 'Monitor0',
        device: '\\\\.\\DISPLAY1',
        x: 0,
        y: 0,
        w: 2560,
        h: 1440,
        primary: true,
        hdrOn: true,
        sdrWhite: 240,
        maxLum: 1000,
        wpId: 'demo_neon_city',
        wpTitle: 'Cyberpunk Neon Rain · 4K',
        hasPreview: false,
      },
    ],
    wallpaper: {
      id: 'demo_neon_city',
      title: 'Cyberpunk Neon Rain · 4K',
      hasProfile: false,
      hdrOn: true,
      hasPreview: false,
      isDesktopCapture: false,
      previewSource: 'none',
      previewRev: 1,
    },
    config: defaultConfig(),
    uiPrefs: {
      theme: 'system',
      mode: 'studio',
      ghostDrag: true,
      compactW: 420,
      compactH: 600,
      studioW: 1120,
      studioH: 740,
      narrowW: 500,
      narrowH: 748,
      wideW: 860,
      wideH: 748,
      showOverlay: true,
    },
    maskHasInk: false,
    maskRev: 0,
  };
}

let mockState: HostState | null = null;
const listeners = new Set<(ev: BridgeEvent) => void>();

function emit(ev: BridgeEvent): void {
  listeners.forEach((fn) => fn(ev));
}

if (typeof window !== 'undefined' && window.chrome?.webview) {
  window.chrome.webview.addEventListener('message', (ev) => {
    try {
      const parsed = typeof ev.data === 'string' ? JSON.parse(ev.data) : ev.data;
      if (parsed && typeof parsed === 'object' && 'type' in parsed) {
        const msg = parsed as BridgeEvent;
        if (msg.type === 'state' && msg.config) {
          emit({
            ...msg,
            config: { ...msg.config, regions: fromWireRegions(msg.config.regions) },
          });
        } else {
          emit(msg);
        }
      }
    } catch {
      // ignore malformed host message
    }
  });
}

export function subscribeBridge(fn: (ev: BridgeEvent) => void): () => void {
  listeners.add(fn);
  return () => listeners.delete(fn);
}

export function sendBridge(type: string, payload?: Record<string, unknown>): void {
  if (isWebViewHost()) {
    const wire = payload && type === 'setConfig' ? normalizeConfigToWire(payload) : payload;
    window.chrome!.webview!.postMessage(JSON.stringify(wire ? { type, payload: wire } : { type }));
    return;
  }
  // Browser standalone mock fallback
  if (!mockState) mockState = createMockState();
  if (type === 'ready') {
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'setConfig' && payload) {
    const cfgPatch = (payload.config as Partial<Config> | undefined) ?? (payload as Partial<Config>);
    mockState = {
      ...mockState,
      wallpaper: {
        ...mockState.wallpaper,
        hasProfile: Boolean(payload.saveToWallpaper) || mockState.wallpaper.hasProfile,
      },
      config: { ...mockState.config, ...cfgPatch },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'setUiPrefs' && payload) {
    mockState = {
      ...mockState,
      uiPrefs: { ...mockState.uiPrefs, ...(payload as Partial<UiPrefs>) },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'setWindowMode' && payload && typeof payload.mode === 'string') {
    mockState = {
      ...mockState,
      uiPrefs: { ...mockState.uiPrefs, mode: payload.mode as 'compact' | 'studio' },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'setWallpaperHdr' && payload) {
    mockState = {
      ...mockState,
      wallpaper: { ...mockState.wallpaper, hdrOn: Boolean(payload.enabled) },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'clearWallpaperProfile') {
    mockState = {
      ...mockState,
      wallpaper: { ...mockState.wallpaper, hasProfile: false },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    return;
  }
  if (type === 'saveWallpaperProfile') {
    mockState = {
      ...mockState,
      wallpaper: { ...mockState.wallpaper, hasProfile: true },
    };
    queueMicrotask(() => emit({ ...mockState! }));
    queueMicrotask(() => emit({ type: 'toast', message: '✓ 已保存当前预设为该壁纸的独立预设' }));
    return;
  }
  if (type === 'setCompare' && payload) {
    const active = Boolean(payload.active);
    queueMicrotask(() => emit({ type: 'compareChanged', active, compareActive: active }));
    return;
  }
  if (type === 'captureBackbuffer' || type === 'captureDesktop') {
    mockState = {
      ...mockState,
      wallpaper: {
        ...mockState.wallpaper,
        previewRev: mockState.wallpaper.previewRev + 1,
      },
    };
    queueMicrotask(() => emit({ ...mockState! }));
  }
}

export async function fetchMaskBinary(rev: number): Promise<Uint8Array> {
  if (!isWebViewHost()) return new Uint8Array(MASK_RAW_BYTES);
  const res = await fetch(apiUrl(`/api/mask?rev=${rev}`), { cache: 'no-store' });
  if (!res.ok) return new Uint8Array(MASK_RAW_BYTES);
  const ab = await res.arrayBuffer();
  if (ab.byteLength !== MASK_RAW_BYTES) return new Uint8Array(MASK_RAW_BYTES);
  return new Uint8Array(ab);
}

export async function fetchLutText(lutPath: string): Promise<string | null> {
  if (!isWebViewHost() || !lutPath) return null;
  const res = await fetch(apiUrl(`/api/lut?p=${encodeURIComponent(lutPath)}`), {
    cache: 'no-store',
  });
  if (!res.ok) return null;
  return await res.text();
}
