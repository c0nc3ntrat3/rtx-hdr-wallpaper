import { describe, expect, it, vi } from 'vitest';
import {
  bakeCurveLut256,
  evalCurve,
  maskHasInk,
  normalizeCurvePoints,
  parseCubeLut,
  rgbToHueDeg,
  stampMaskCircle,
} from '../lib/hdrMath';
import { decodeShareCode, encodeShareCode } from '../lib/shareCode';
import { createMockState } from '../lib/bridge';
import { matchActivePreset, STYLE_PRESETS } from '../lib/presets';
import { MASK_RAW_BYTES } from '../types';

describe('hdrMath — curve, LUT, and brush parity', () => {
  it('enforces monotonicity on 5-point curve and matches linear identity', () => {
    const norm = normalizeCurvePoints([0.2, 0.1, 0.5, 0.4, 1.2]);
    expect(norm).toEqual([0.2, 0.2, 0.5, 0.5, 1]);

    const lut = bakeCurveLut256([0, 0.25, 0.5, 0.75, 1]);
    expect(lut[0]).toBe(0);
    expect(lut[128]).toBe(128);
    expect(lut[255]).toBe(255);
    expect(evalCurve([0, 0.25, 0.5, 0.75, 1], 0.37)).toBeCloseTo(0.37, 2);
    // Arithmetic-mean Fritsch-Carlson tangent parity with src/shared/hdr_math.h
    expect(evalCurve([0, 0.2, 0.5, 0.8, 1], 0.125)).toBeCloseTo(0.09375, 6);
  });

  it('parses valid 2x2x2 .cube 3D LUT and rejects malformed files', () => {
    const cube = [
      'TITLE "Identity2"',
      'LUT_3D_SIZE 2',
      '0 0 0',
      '1 0 0',
      '0 1 0',
      '1 1 0',
      '0 0 1',
      '1 0 1',
      '0 1 1',
      '1 1 1',
    ].join('\n');
    const parsed = parseCubeLut(cube);
    expect(parsed).not.toBeNull();
    expect(parsed!.size).toBe(2);
    expect(parsed!.atlasWidth).toBe(4);
    expect(parsed!.atlasHeight).toBe(2);
    // (r=1, g=1, b=1) -> x = 1*2 + 1 = 3, y = 1 -> idx = (1*4 + 3)*4 = 28
    expect(parsed!.data[28]).toBe(255);
    expect(parsed!.data[29]).toBe(255);
    expect(parsed!.data[30]).toBe(255);

    expect(parseCubeLut('LUT_1D_SIZE 256')).toBeNull();
    expect(parseCubeLut('LUT_3D_SIZE 2\n0 0 0')).toBeNull();

    // DOMAIN_MAX defines the input domain, not an output divisor
    const hdrCube = parseCubeLut(
      ['DOMAIN_MIN 0 0 0', 'DOMAIN_MAX 100 100 100', 'LUT_3D_SIZE 2', ...cube.split('\n').slice(1)].join('\n')
    );
    expect(hdrCube?.data[28]).toBe(255);
    expect(hdrCube?.data[29]).toBe(255);
    expect(hdrCube?.data[30]).toBe(255);
  });

  it('stamps RG8 brush circle cleanly and converts RGB to hue degrees', () => {
    const buf = new Uint8Array(MASK_RAW_BYTES);
    expect(maskHasInk(buf)).toBe(false);
    stampMaskCircle(buf, 100, 100, 0, 12, 0.5);
    expect(maskHasInk(buf)).toBe(true);
    expect(buf[(100 * 512 + 100) * 2]).toBe(255);
    expect(rgbToHueDeg(255, 0, 0)).toBe(0);
    expect(rgbToHueDeg(0, 255, 0)).toBe(120);
    expect(rgbToHueDeg(0, 0, 255)).toBe(240);
  });
});

describe('shareCode — RTX1 encode/decode', () => {
  it('round-trips global HDR + post-processing parameters while excluding lutPath and regions', () => {
    const cfg = createMockState().config;
    cfg.contrast = 0.64;
    cfg.saturation = 0.58;
    cfg.postEnabled = true;
    cfg.shadowLift = 14;
    cfg.highlightRolloff = 35;
    cfg.vibrance = 20;
    cfg.whiteBalanceTemp = -12;
    cfg.whiteBalanceTint = 6;
    cfg.curveEnabled = true;
    cfg.curvePoints = [0.02, 0.24, 0.52, 0.78, 0.96];
    cfg.bloomStrength = 28;
    cfg.bloomThreshold = 160;
    cfg.bloomRadius = 60;
    cfg.lutPath = 'C:\\secret\\local.cube';

    const code = encodeShareCode(cfg, '赛博通透');
    expect(code.startsWith('RTX1-')).toBe(true);
    expect(code).not.toContain('secret');

    const decoded = decodeShareCode(code);
    expect('error' in decoded).toBe(false);
    if (!('error' in decoded)) {
      expect(decoded.name).toBe('赛博通透');
      expect(decoded.patch.contrast).toBeCloseTo(0.64, 2);
      expect(decoded.patch.shadowLift).toBe(14);
      expect(decoded.patch.highlightRolloff).toBe(35);
      expect(decoded.patch.whiteBalanceTemp).toBe(-12);
      expect(decoded.patch.bloomStrength).toBe(28);
      expect(decoded.patch.curveEnabled).toBe(true);
      expect(decoded.patch.lutPath).toBeUndefined();
      expect(decoded.summary.length).toBeGreaterThan(3);
    }
  });

  it('rejects invalid or tampered share codes gracefully', () => {
    expect('error' in decodeShareCode('INVALID')).toBe(true);
    expect('error' in decodeShareCode('RTX1-%%%notbase64%%%')).toBe(true);
  });
});

describe('presets', () => {
  it('matches each curated style preset after applying its patch', () => {
    for (const p of STYLE_PRESETS) {
      const cfg = { ...createMockState().config, ...p.patch };
      expect(matchActivePreset(cfg)).toBe(p.id);
    }
  });
});

describe('bridge — polygon pts wire format', () => {
  it('converts polygon vertices {x,y} <-> [x,y] at the WebView2 boundary', async () => {
    const posted: string[] = [];
    let listener: ((ev: { data: unknown }) => void) | null = null;
    const fakeWindow = {
      chrome: {
        webview: {
          postMessage: (msg: string) => posted.push(msg),
          addEventListener: (_type: 'message', fn: (ev: { data: unknown }) => void) => {
            listener = fn;
          },
          removeEventListener: () => {},
        },
      },
    };
    (globalThis as Record<string, unknown>).window = fakeWindow;
    try {
      // Import after window is stubbed so the module-level WebView listener registers.
      vi.resetModules();
      const { sendBridge, subscribeBridge } = await import('../lib/bridge');
      const region = {
        mode: 0, shape: 3, x: 0, y: 0, w: 1, h: 1, angle: 0, radius: 0,
        feather: 0, strength: 100, lumaMin: 0, hueEnabled: false, hueCenter: 180,
        hueRange: 35, temp: 0, contrast: 0, saturation: 0, visible: true, inverted: false,
        pts: [
          { x: 0.25, y: 0.2 },
          { x: 0.75, y: 0.8 },
          { x: 0.25, y: 0.8 },
        ],
      };
      sendBridge('setConfig', { config: { regions: [region] } });
      const sent = JSON.parse(posted[0]);
      expect(sent.type).toBe('setConfig');
      expect(sent.payload.config.regions[0].pts).toEqual([
        [0.25, 0.2],
        [0.75, 0.8],
        [0.25, 0.8],
      ]);

      expect(listener).not.toBeNull();
      const received: unknown[] = [];
      const unsub = subscribeBridge((ev) => received.push(ev));
      listener!({
        data: JSON.stringify({
          type: 'state',
          config: { regions: [{ shape: 3, pts: [[0.25, 0.2], [0.75, 0.8], [0.25, 0.8]] }] },
        }),
      });
      unsub();
      const state = received[0] as { config: { regions: Array<{ pts: Array<{ x: number; y: number }> }> } };
      expect(state.config.regions[0].pts).toEqual([
        { x: 0.25, y: 0.2 },
        { x: 0.75, y: 0.8 },
        { x: 0.25, y: 0.8 },
      ]);
    } finally {
      delete (globalThis as Record<string, unknown>).window;
      vi.resetModules();
    }
  });
});
