import { Config, HistogramData, MASK_H, MASK_W } from '../types';
import { bakeCurveLut256, clamp, ParsedCubeLut } from './hdrMath';

const VS_SRC = `#version 300 es
precision highp float;
const vec2 POS[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
out vec2 vUv;
void main() {
  vec2 p = POS[gl_VertexID];
  gl_Position = vec4(p, 0.0, 1.0);
  vUv = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
}
`;

const FS_SRC = `#version 300 es
precision highp float;

in vec2 vUv;
out vec4 fragColor;

uniform sampler2D uSrc;
uniform sampler2D uBrushMask;
uniform sampler2D uCurveTex;
uniform sampler2D uLutTex;

uniform vec4 uHdr;      // x: hdrEnabled, y: contrast, z: saturation, w: lumScale
uniform vec4 uPost0;    // x: postEnabled, y: shadowLift[-1..1], z: rolloff[0..1], w: vibrance[-1..1]
uniform vec4 uPost1;    // x: skinProtect, y: lutStrength, z: lutSize, w: curveEnabled
uniform vec4 uPost2;    // x: wbTemp[-1..1], y: wbTint[-1..1], z: bloomStrength[0..1], w: bloomThreshold[1..3]
uniform vec4 uPost3;    // x: bloomRadius[0.1..1], y: compareOriginal, z: showRedOverlay, w: activeLayerIdx
uniform vec4 uRegMeta;  // x: regionEnabled, y: count, z: baseHdr, w: brushEnabled
uniform vec4 uRegBrush; // x: brushStrength, y: brushLumaMin, z: hasBrush, w: excludeStrength
uniform vec4 uScreen;   // x: aspect, y: invHeight, z: peakRatio, w: sdrW

uniform vec4 uRects[8];
uniform vec4 uStyle[8];   // x: mode, y: shape, z: angleRad, w: radiusNorm
uniform vec4 uEffect[8];  // x: feather, y: strength, z: lumaMin, w: hueEnabled
uniform vec4 uHue[8];     // x: hueCenter, y: hueRange, z: polyOffset, w: polyCount
uniform vec4 uColor[8];   // x: temp, y: contrast, z: saturation, w: flags (bit0=hidden, bit1=inverted)
uniform vec4 uPolyPts[48];

vec3 srgbToLinear(vec3 c) {
  vec3 lo = c / 12.92;
  vec3 hi = pow(max((c + 0.055) / 1.055, 0.0), vec3(2.4));
  return mix(lo, hi, step(vec3(0.04045), c));
}

vec3 linearToSrgb(vec3 c) {
  c = max(c, 0.0);
  vec3 lo = c * 12.92;
  vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
  return mix(lo, hi, step(vec3(0.0031308), c));
}

vec2 rotateMinus(vec2 dp, float a) {
  float s = sin(a), c = cos(a);
  return vec2(dp.x * c + dp.y * s, -dp.x * s + dp.y * c);
}

float roundedBoxSdf(vec2 p, vec4 rect, float angleRad, float radiusNorm) {
  float aspect = max(uScreen.x, 1e-3);
  vec2 c = (rect.xy + rect.zw * 0.5) * vec2(aspect, 1.0);
  vec2 ha = max(rect.zw * 0.5 * vec2(aspect, 1.0), vec2(1e-4));
  vec2 dp = rotateMinus(p - c, angleRad);
  float rad = clamp(radiusNorm, 0.0, 1.0) * min(ha.x, ha.y);
  vec2 q = abs(dp) - (ha - rad);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
}

float ellipseSdf(vec2 p, vec4 rect, float angleRad) {
  float aspect = max(uScreen.x, 1e-3);
  vec2 c = (rect.xy + rect.zw * 0.5) * vec2(aspect, 1.0);
  vec2 ha = max(rect.zw * 0.5 * vec2(aspect, 1.0), vec2(1e-4));
  vec2 dp = rotateMinus(p - c, angleRad);
  vec2 invHa = 1.0 / ha;
  vec2 e = dp * invHa;
  float k0 = length(e);
  float k1 = length(e * invHa);
  return (k1 > 1e-6) ? (k0 - 1.0) / k1 : -min(ha.x, ha.y);
}

vec2 polyVertex(int idx) {
  int slot = clamp(idx >> 1, 0, 47);
  vec4 v = uPolyPts[slot];
  vec2 q = ((idx & 1) != 0) ? v.zw : v.xy;
  return q * vec2(max(uScreen.x, 1e-3), 1.0);
}

float polygonSdf(vec2 p, int polyOffset, int polyCount) {
  vec2 v0 = polyVertex(polyOffset);
  vec2 d0 = p - v0;
  float dist2 = dot(d0, d0);
  float sgn = 1.0;
  int j = polyCount - 1;
  for (int i = 0; i < 12; i++) {
    if (i >= polyCount) break;
    vec2 vi = polyVertex(polyOffset + i);
    vec2 vj = polyVertex(polyOffset + j);
    vec2 e = vj - vi;
    vec2 w = p - vi;
    vec2 b = w - e * clamp(dot(w, e) / max(dot(e, e), 1e-9), 0.0, 1.0);
    dist2 = min(dist2, dot(b, b));
    bool c1 = p.y >= vi.y;
    bool c2 = p.y < vj.y;
    bool c3 = e.x * w.y > e.y * w.x;
    if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) sgn = -sgn;
    j = i;
  }
  return sgn * sqrt(max(dist2, 0.0));
}

float layerSpatialMask(vec2 uv, int k, float aspect) {
  int shape = int(floor(uStyle[k].y + 0.5));
  vec2 p = uv * vec2(aspect, 1.0);
  if (shape == 2) {
    vec2 p0 = uRects[k].xy * vec2(aspect, 1.0);
    vec2 p1 = uRects[k].zw * vec2(aspect, 1.0);
    vec2 v = p1 - p0;
    float t = clamp(dot(p - p0, v) / max(dot(v, v), 1e-6), 0.0, 1.0);
    return 1.0 - smoothstep(0.0, 1.0, t);
  }
  float sdf = 0.0;
  if (shape == 1) {
    sdf = ellipseSdf(p, uRects[k], uStyle[k].z);
  } else if (shape == 3) {
    int off = int(floor(uHue[k].z + 0.5));
    int cnt = int(floor(uHue[k].w + 0.5));
    if (cnt >= 3 && off + cnt <= 96) sdf = polygonSdf(p, off, cnt);
    else sdf = roundedBoxSdf(p, uRects[k], 0.0, uStyle[k].w);
  } else {
    sdf = roundedBoxSdf(p, uRects[k], uStyle[k].z, uStyle[k].w);
  }
  float feather = clamp(uEffect[k].x, 0.0, 0.20);
  if (feather <= 1e-4) return (sdf <= 0.0) ? 1.0 : 0.0;
  return 1.0 - smoothstep(-feather * 0.5, feather * 0.5, sdf);
}

vec3 rgbToHsv(vec3 c) {
  vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
  vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
  vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
  float d = q.x - min(q.w, q.y);
  float e = 1.0e-10;
  return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

float layerGate(vec3 sdrSrgb, int k) {
  float gate = 1.0;
  float lumaMin = clamp(uEffect[k].z, 0.0, 0.95);
  if (lumaMin > 0.005) {
    float luma = dot(sdrSrgb, vec3(0.2126, 0.7152, 0.0722));
    gate *= smoothstep(lumaMin - 0.08, lumaMin + 0.08, luma);
  }
  if (uEffect[k].w > 0.5) {
    vec3 hsv = rgbToHsv(sdrSrgb);
    float hueDeg = hsv.x * 360.0;
    float dh = abs(hueDeg - uHue[k].x);
    dh = min(dh, 360.0 - dh);
    float hueRange = clamp(uHue[k].y, 5.0, 90.0);
    gate *= (1.0 - smoothstep(hueRange * 0.7, hueRange, dh)) * smoothstep(0.08, 0.22, hsv.y);
  }
  return gate;
}

vec3 evalHdrCandidate(vec3 sdrSrgb) {
  vec3 lin = srgbToLinear(sdrSrgb);
  if (uHdr.x < 0.5) return lin;
  float gamma = mix(0.84, 1.38, clamp(uHdr.y, 0.0, 1.0));
  vec3 c = pow(max(lin, vec3(1e-5)) / 0.18, vec3(gamma)) * 0.18;
  c *= uHdr.w;
  float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
  c = mix(vec3(y), c, 1.0 + (uHdr.z - 0.5) * 1.25);
  // Subtle highlight headroom expansion to visually approximate TrueHDR punch on SDR preview monitor
  float hi = smoothstep(0.55, 1.2, y);
  c *= 1.0 + hi * 0.22 * clamp(uScreen.z / 3.0, 0.4, 1.6);
  return max(c, 0.0);
}

vec3 evalHdrStrength(vec3 sdrLin, vec3 hdrCol, float strength, float peakW) {
  float s = max(strength, 0.0);
  if (s <= 1.0) return mix(sdrLin, hdrCol, s);
  return min(hdrCol + max(hdrCol - sdrLin, 0.0) * ((s - 1.0) * 1.2), vec3(peakW));
}

vec3 regionLocalColor(vec3 c, int k) {
  vec3 lc = uColor[k].xyz;
  if (max(max(abs(lc.x), abs(lc.y)), abs(lc.z)) < 1e-4) return c;
  if (abs(lc.x) > 1e-4) {
    vec3 gain = vec3(1.0 + lc.x * 0.18, 1.0, 1.0 - lc.x * 0.18);
    gain /= max(dot(gain, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
    c *= gain;
  }
  if (abs(lc.y) > 1e-4) {
    float pivot = 0.5;
    float slope = 1.0 + lc.y * 0.75;
    c = max((c - pivot) * slope + pivot, 0.0);
  }
  if (abs(lc.z) > 1e-4) {
    float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = max(mix(vec3(y), c, 1.0 + lc.z), 0.0);
  }
  return max(c, 0.0);
}

vec3 sampleLut3D(vec3 srgb01, float size) {
  float n = size;
  float maxIdx = n - 1.0;
  vec3 scaled = clamp(srgb01, 0.0, 1.0) * maxIdx;
  float b0 = floor(scaled.b);
  float b1 = min(b0 + 1.0, maxIdx);
  float bf = scaled.b - b0;
  float u0 = (b0 * n + scaled.r + 0.5) / (n * n);
  float u1 = (b1 * n + scaled.r + 0.5) / (n * n);
  float v = (scaled.g + 0.5) / n;
  vec3 c0 = texture(uLutTex, vec2(u0, v)).rgb;
  vec3 c1 = texture(uLutTex, vec2(u1, v)).rgb;
  return mix(c0, c1, bf);
}

vec3 sampleBloomGlow(vec2 uv) {
  float strength = uPost2.z;
  if (uPost0.x < 0.5 || strength < 0.002) return vec3(0.0);
  float thresh = clamp(uPost2.w, 1.0, 3.0) * 0.52;
  float rad = mix(0.005, 0.024, clamp(uPost3.x, 0.1, 1.0));
  vec2 aspectFix = vec2(1.0 / max(uScreen.x, 1e-3), 1.0);
  vec3 acc = vec3(0.0);
  const vec2 OFF[12] = vec2[12](
    vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0),
    vec2(0.707, 0.707), vec2(-0.707, 0.707), vec2(0.707, -0.707), vec2(-0.707, -0.707),
    vec2(1.8, 0.7), vec2(-1.8, -0.7), vec2(-0.7, 1.8), vec2(0.7, -1.8)
  );
  for (int i = 0; i < 12; i++) {
    vec2 suv = clamp(uv + OFF[i] * rad * aspectFix, 0.0, 1.0);
    vec3 s = evalHdrCandidate(texture(uSrc, suv).rgb);
    float br = max(s.r, max(s.g, s.b));
    float over = max(br - thresh, 0.0);
    float soft = clamp(over / max(thresh * 0.5, 0.05), 0.0, 1.0);
    float kw = soft * soft * (3.0 - 2.0 * soft);
    acc += s * (over * kw / max(br, 1e-4));
  }
  return (acc / 12.0) * (strength * 0.85);
}

void main() {
  vec3 sdrSrgb = clamp(texture(uSrc, vUv).rgb, 0.0, 1.0);
  if (uPost3.y > 0.5) {
    fragColor = vec4(sdrSrgb, 1.0);
    return;
  }

  vec3 sdrLin = srgbToLinear(sdrSrgb);
  vec3 hdrCol = evalHdrCandidate(sdrSrgb);
  float peakW = max(uScreen.z, 1.5);

  // 1. Selective HDR bloom on HDR candidate
  hdrCol += sampleBloomGlow(vUv);

  // 2. Region HDR compositing (same order & flags as proxy_shaders.h)
  vec3 cur = hdrCol;
  float overlayWeight = 0.0;
  int activeIdx = int(floor(uPost3.w + 0.5));
  if (uRegMeta.x > 0.5) {
    float aspect = max(uScreen.x, 1e-3);
    int count = int(clamp(floor(uRegMeta.y + 0.5), 0.0, 8.0));
    cur = (uRegMeta.z > 0.5) ? hdrCol : sdrLin;
    for (int k = 0; k < 8; k++) {
      if (k >= count) break;
      int flags = int(floor(uColor[k].w + 0.5));
      if ((flags & 1) != 0) continue;
      float w = layerSpatialMask(vUv, k, aspect) * layerGate(sdrSrgb, k);
      if ((flags & 2) != 0) w = 1.0 - w;
      if (k == activeIdx || activeIdx < 0) overlayWeight = max(overlayWeight, clamp(w, 0.0, 1.0));
      int mode = int(floor(uStyle[k].x + 0.5));
      float str = uEffect[k].y;
      vec3 target;
      if (mode == 0) target = evalHdrStrength(sdrLin, hdrCol, str, peakW);
      else if (mode == 1) { target = sdrLin; w *= clamp(str, 0.0, 1.0); }
      else target = sdrLin * (1.0 - clamp(str, 0.0, 0.85));
      target = regionLocalColor(target, k);
      cur = mix(cur, target, clamp(w, 0.0, 1.0));
    }
    if (uRegMeta.w > 0.5 && uRegBrush.z > 0.5) {
      vec2 b = texture(uBrushMask, vUv).rg;
      float lGate = 1.0;
      if (uRegBrush.y > 0.005) {
        float luma = dot(sdrSrgb, vec3(0.2126, 0.7152, 0.0722));
        lGate = smoothstep(uRegBrush.y - 0.08, uRegBrush.y + 0.08, luma);
      }
      float rw = clamp(b.r * lGate, 0.0, 1.0);
      float gw = clamp(b.g * uRegBrush.w, 0.0, 1.0);
      if (activeIdx == -2 || activeIdx < 0) overlayWeight = max(overlayWeight, max(rw, gw));
      cur = mix(cur, evalHdrStrength(sdrLin, hdrCol, uRegBrush.x, peakW), rw);
      cur = mix(cur, sdrLin, gw);
    }
  }

  // 3. Global post-processing on composited frame
  if (uPost0.x > 0.5) {
    // 3a. Shadow lift
    if (abs(uPost0.y) > 0.001) {
      float y = dot(cur, vec3(0.2126, 0.7152, 0.0722));
      float wShadow = 1.0 - smoothstep(0.0, 0.35, y);
      if (y > 1e-5 && wShadow > 0.001) {
        float g = (uPost0.y > 0.0) ? (1.0 - uPost0.y * 0.65) : (1.0 + (-uPost0.y) * 0.75);
        float yNew = mix(y, pow(max(y, 1e-5), g), wShadow * 0.85);
        cur *= (yNew / y);
      }
    }
    // 3b. Highlight rolloff
    if (uPost0.z > 0.001) {
      float mx = max(cur.r, max(cur.g, cur.b));
      float knee = mix(1.1, 0.65, uPost0.z);
      float targetMax = mix(peakW, max(1.15, peakW * 0.55), uPost0.z);
      if (mx > knee) {
        float over = mx - knee;
        float hr = max(targetMax - knee, 0.15);
        float comp = knee + hr * (over / (over + hr));
        cur *= (comp / mx);
      }
    }
    // 3c. Vibrance + skin protect
    if (abs(uPost0.w) > 0.001) {
      vec3 cn = cur / max(cur + 0.5, vec3(1e-5));
      float cMax = max(cn.r, max(cn.g, cn.b));
      float cMin = min(cn.r, min(cn.g, cn.b));
      float sat = (cMax > 1e-5) ? (cMax - cMin) / cMax : 0.0;
      float skinMask = 0.0;
      if (uPost1.x > 0.5 && cMax > 0.02) {
        vec3 nr = cn / cMax;
        float rDom = smoothstep(0.82, 0.98, nr.r);
        float gRng = smoothstep(0.35, 0.55, nr.g) * (1.0 - smoothstep(0.82, 0.96, nr.g));
        float bBel = smoothstep(0.03, 0.16, nr.g - nr.b);
        skinMask = rDom * gRng * bBel;
      }
      float vibW = (1.0 - sat * 0.75) * (1.0 - skinMask * 0.85);
      float satScale = max(0.0, 1.0 + uPost0.w * 0.75 * vibW);
      float y = dot(cur, vec3(0.2126, 0.7152, 0.0722));
      cur = max(mix(vec3(y), cur, satScale), 0.0);
    }
    // 3d. 3D LUT (.cube)
    if (uPost1.z > 1.5 && uPost1.y > 0.001) {
      float mx = max(cur.r, max(cur.g, cur.b));
      float scale = max(mx, 1.0);
      vec3 srgb01 = linearToSrgb(clamp(cur / scale, 0.0, 1.0));
      vec3 gradedSrgb = sampleLut3D(srgb01, uPost1.z);
      cur = mix(cur, srgbToLinear(gradedSrgb) * scale, uPost1.y);
    }
    // 3e. White balance
    if (abs(uPost2.x) + abs(uPost2.y) > 0.001) {
      float wbT = uPost2.x, wbTint = uPost2.y;
      vec3 gain = vec3(1.0 + wbT * 0.18 + wbTint * 0.06,
                       1.0 - wbTint * 0.12,
                       1.0 - wbT * 0.18 + wbTint * 0.06);
      gain /= max(dot(gain, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
      cur *= gain;
    }
    // 3f. 5-point luminance curve
    if (uPost1.w > 0.5) {
      float y = dot(cur, vec3(0.2126, 0.7152, 0.0722));
      if (y > 1e-5) {
        float denom = max(log2(1.0 + peakW * 4.0), 1e-5);
        float t = clamp(log2(1.0 + y * 4.0) / denom, 0.0, 1.0);
        float tNew = texture(uCurveTex, vec2(t, 0.5)).r;
        float yNew = max(pow(2.0, tNew * denom) - 1.0, 0.0) * 0.25;
        cur *= (yNew / y);
      }
    }
  }

  // Soft tone-compression into preview sRGB display
  vec3 displayLin = cur / (1.0 + max(cur - 1.0, 0.0) * 0.35);
  vec3 outSrgb = clamp(linearToSrgb(displayLin), 0.0, 1.0);

  // Lightroom-style ruby red mask overlay
  if (uPost3.z > 0.5 && overlayWeight > 0.01) {
    vec3 ruby = vec3(0.95, 0.22, 0.28);
    outSrgb = mix(outSrgb, ruby, clamp(overlayWeight * 0.48, 0.0, 0.58));
  }

  fragColor = vec4(outSrgb, 1.0);
}
`;

export interface PreviewRenderOptions {
  compareOriginal: boolean;
  showRedOverlay: boolean;
  /** >=0: specific layer, -2: brush mask, -1: all masks */
  activeOverlayTarget: number;
  hasBrushInk: boolean;
  peakNits?: number;
  sdrWhiteNits?: number;
}

export class WebGLPreviewEngine {
  private gl: WebGL2RenderingContext | null = null;
  private prog: WebGLProgram | null = null;
  private vao: WebGLVertexArrayObject | null = null;
  private srcTex: WebGLTexture | null = null;
  private maskTex: WebGLTexture | null = null;
  private curveTex: WebGLTexture | null = null;
  private lutTex: WebGLTexture | null = null;
  private lutSize = 0;

  // Offscreen small FBO for fast <0.3ms real-time histogram readback
  private histFbo: WebGLFramebuffer | null = null;
  private histTex: WebGLTexture | null = null;
  private histBuf = new Uint8Array(128 * 72 * 4);

  // 2D copy of source image for instant eyedropper sampling
  private srcSampleCanvas: HTMLCanvasElement;
  private srcSampleCtx: CanvasRenderingContext2D | null;
  private uniforms = new Map<string, WebGLUniformLocation | null>();

  constructor(private canvas: HTMLCanvasElement) {
    this.srcSampleCanvas = document.createElement('canvas');
    this.srcSampleCanvas.width = 320;
    this.srcSampleCanvas.height = 180;
    this.srcSampleCtx = this.srcSampleCanvas.getContext('2d', { willReadFrequently: true });
    this.initGL();
  }

  private initGL(): void {
    const gl = this.canvas.getContext('webgl2', {
      antialias: false,
      alpha: false,
      preserveDrawingBuffer: false,
      powerPreference: 'high-performance',
    });
    if (!gl) return;
    this.gl = gl;

    const vs = this.compile(gl.VERTEX_SHADER, VS_SRC);
    const fs = this.compile(gl.FRAGMENT_SHADER, FS_SRC);
    if (!vs || !fs) return;
    const prog = gl.createProgram()!;
    gl.attachShader(prog, vs);
    gl.attachShader(prog, fs);
    gl.linkProgram(prog);
    gl.deleteShader(vs);
    gl.deleteShader(fs);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
      console.error('WebGL2 link error:', gl.getProgramInfoLog(prog));
      gl.deleteProgram(prog);
      return;
    }
    this.prog = prog;
    this.vao = gl.createVertexArray();

    this.srcTex = this.createTex(gl.LINEAR, gl.CLAMP_TO_EDGE);
    this.maskTex = this.createTex(gl.LINEAR, gl.CLAMP_TO_EDGE);
    this.curveTex = this.createTex(gl.LINEAR, gl.CLAMP_TO_EDGE);
    this.lutTex = this.createTex(gl.LINEAR, gl.CLAMP_TO_EDGE);

    // Initialize empty textures
    this.uploadFallbackImage();
    this.uploadMask(new Uint8Array(MASK_W * MASK_H * 2));
    this.uploadCurve([0, 0.25, 0.5, 0.75, 1]);
    this.uploadLut(null);

    // Histogram FBO (128x72)
    this.histTex = this.createTex(gl.LINEAR, gl.CLAMP_TO_EDGE);
    gl.bindTexture(gl.TEXTURE_2D, this.histTex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 128, 72, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    this.histFbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.histFbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.histTex, 0);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  }

  private compile(type: number, src: string): WebGLShader | null {
    const gl = this.gl!;
    const sh = gl.createShader(type)!;
    gl.shaderSource(sh, src);
    gl.compileShader(sh);
    if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
      console.error('WebGL2 shader error:', gl.getShaderInfoLog(sh));
      gl.deleteShader(sh);
      return null;
    }
    return sh;
  }

  private createTex(filter: number, wrap: number): WebGLTexture {
    const gl = this.gl!;
    const t = gl.createTexture()!;
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, wrap);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, wrap);
    return t;
  }

  private uLoc(name: string): WebGLUniformLocation | null {
    if (!this.gl || !this.prog) return null;
    if (!this.uniforms.has(name)) {
      this.uniforms.set(name, this.gl.getUniformLocation(this.prog, name));
    }
    return this.uniforms.get(name) ?? null;
  }

  /** Generates a rich high-dynamic-range studio gradient fallback when no preview image exists. */
  public uploadFallbackImage(): void {
    const c = document.createElement('canvas');
    c.width = 640;
    c.height = 360;
    const ctx = c.getContext('2d')!;
    const bg = ctx.createLinearGradient(0, 0, 640, 360);
    bg.addColorStop(0, '#0b1021');
    bg.addColorStop(0.45, '#192a56');
    bg.addColorStop(0.75, '#4b2c5e');
    bg.addColorStop(1, '#121826');
    ctx.fillStyle = bg;
    ctx.fillRect(0, 0, 640, 360);

    // Horizon sun glow
    const sun = ctx.createRadialGradient(440, 145, 8, 440, 145, 195);
    sun.addColorStop(0, 'rgba(255, 246, 214, 0.98)');
    sun.addColorStop(0.22, 'rgba(255, 178, 86, 0.72)');
    sun.addColorStop(0.55, 'rgba(232, 93, 117, 0.25)');
    sun.addColorStop(1, 'rgba(0, 0, 0, 0)');
    ctx.fillStyle = sun;
    ctx.fillRect(0, 0, 640, 360);

    // Cool cyan rim light
    const cyan = ctx.createRadialGradient(165, 210, 12, 165, 210, 180);
    cyan.addColorStop(0, 'rgba(86, 224, 255, 0.55)');
    cyan.addColorStop(0.5, 'rgba(30, 112, 235, 0.22)');
    cyan.addColorStop(1, 'rgba(0, 0, 0, 0)');
    ctx.fillStyle = cyan;
    ctx.fillRect(0, 0, 640, 360);

    // Subtle mountain silhouettes for shadow/midtone reference
    ctx.fillStyle = '#0f172a';
    ctx.beginPath();
    ctx.moveTo(0, 360);
    ctx.lineTo(0, 275);
    ctx.lineTo(130, 218);
    ctx.lineTo(255, 265);
    ctx.lineTo(390, 195);
    ctx.lineTo(525, 250);
    ctx.lineTo(640, 210);
    ctx.lineTo(640, 360);
    ctx.closePath();
    ctx.fill();

    this.uploadSourceElement(c);
  }

  public uploadSourceElement(img: HTMLImageElement | HTMLCanvasElement): void {
    if (this.srcSampleCtx) {
      this.srcSampleCtx.clearRect(0, 0, 320, 180);
      this.srcSampleCtx.drawImage(img, 0, 0, 320, 180);
    }
    const gl = this.gl;
    if (!gl || !this.srcTex) return;
    gl.bindTexture(gl.TEXTURE_2D, this.srcTex);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, img);
  }

  public uploadMask(rg8: Uint8Array): void {
    const gl = this.gl;
    if (!gl || !this.maskTex || rg8.length !== MASK_W * MASK_H * 2) return;
    gl.bindTexture(gl.TEXTURE_2D, this.maskTex);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RG8, MASK_W, MASK_H, 0, gl.RG, gl.UNSIGNED_BYTE, rg8);
  }

  public uploadCurve(pts: readonly number[]): void {
    const gl = this.gl;
    if (!gl || !this.curveTex) return;
    const lut = bakeCurveLut256(pts);
    gl.bindTexture(gl.TEXTURE_2D, this.curveTex);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, 256, 1, 0, gl.RED, gl.UNSIGNED_BYTE, lut);
  }

  public uploadLut(parsed: ParsedCubeLut | null): void {
    const gl = this.gl;
    if (!gl || !this.lutTex) return;
    gl.bindTexture(gl.TEXTURE_2D, this.lutTex);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    if (!parsed) {
      this.lutSize = 0;
      const white = new Uint8Array([255, 255, 255, 255]);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, white);
      return;
    }
    this.lutSize = parsed.size;
    gl.texImage2D(
      gl.TEXTURE_2D,
      0,
      gl.RGBA8,
      parsed.atlasWidth,
      parsed.atlasHeight,
      0,
      gl.RGBA,
      gl.UNSIGNED_BYTE,
      parsed.data
    );
  }

  /** Instant 3x3 average RGB sampling from the loaded wallpaper image for eyedropper */
  public sampleSourceRgb(nx: number, ny: number): [number, number, number] {
    if (!this.srcSampleCtx) return [128, 128, 128];
    const cx = Math.round(clamp(nx, 0, 1) * 319);
    const cy = Math.round(clamp(ny, 0, 1) * 179);
    const x0 = Math.max(0, cx - 1);
    const y0 = Math.max(0, cy - 1);
    const w = Math.min(320 - x0, 3);
    const h = Math.min(180 - y0, 3);
    const d = this.srcSampleCtx.getImageData(x0, y0, w, h).data;
    let r = 0, g = 0, b = 0;
    const count = Math.max(1, w * h);
    for (let i = 0; i < d.length; i += 4) {
      r += d[i];
      g += d[i + 1];
      b += d[i + 2];
    }
    return [Math.round(r / count), Math.round(g / count), Math.round(b / count)];
  }

  private bindCommonUniforms(cfg: Config, opts: PreviewRenderOptions, width: number, height: number): void {
    const gl = this.gl!;
    gl.useProgram(this.prog);
    gl.bindVertexArray(this.vao);

    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.srcTex);
    gl.uniform1i(this.uLoc('uSrc'), 0);

    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, this.maskTex);
    gl.uniform1i(this.uLoc('uBrushMask'), 1);

    gl.activeTexture(gl.TEXTURE2);
    gl.bindTexture(gl.TEXTURE_2D, this.curveTex);
    gl.uniform1i(this.uLoc('uCurveTex'), 2);

    gl.activeTexture(gl.TEXTURE3);
    gl.bindTexture(gl.TEXTURE_2D, this.lutTex);
    gl.uniform1i(this.uLoc('uLutTex'), 3);

    const lumScale = cfg.middleGrayAuto ? 1.0 : clamp(cfg.middleGrayNits / 45.0, 0.45, 1.8);
    const sdrW = Math.max(80, opts.sdrWhiteNits ?? 240);
    const peakNits = cfg.peakAuto ? Math.max(opts.peakNits ?? 1000, 600) : cfg.peakNits;
    const peakRatio = clamp(peakNits / sdrW, 1.5, 8.0);

    gl.uniform4f(this.uLoc('uHdr'), cfg.hdrEnabled ? 1 : 0, cfg.contrast, cfg.saturation, lumScale);
    gl.uniform4f(
      this.uLoc('uPost0'),
      cfg.postEnabled ? 1 : 0,
      cfg.shadowLift / 50.0,
      cfg.highlightRolloff / 100.0,
      cfg.vibrance / 100.0
    );
    gl.uniform4f(
      this.uLoc('uPost1'),
      cfg.skinProtect ? 1 : 0,
      cfg.lutStrength / 100.0,
      this.lutSize,
      cfg.curveEnabled ? 1 : 0
    );
    gl.uniform4f(
      this.uLoc('uPost2'),
      cfg.whiteBalanceTemp / 50.0,
      cfg.whiteBalanceTint / 50.0,
      cfg.bloomStrength / 100.0,
      cfg.bloomThreshold / 100.0
    );
    gl.uniform4f(
      this.uLoc('uPost3'),
      cfg.bloomRadius / 100.0,
      opts.compareOriginal ? 1 : 0,
      opts.showRedOverlay ? 1 : 0,
      opts.activeOverlayTarget
    );

    const regs = cfg.regions.slice(0, 8);
    gl.uniform4f(
      this.uLoc('uRegMeta'),
      cfg.regionEnabled ? 1 : 0,
      regs.length,
      cfg.regionBaseHdr ? 1 : 0,
      cfg.regionBrushEnabled ? 1 : 0
    );
    gl.uniform4f(
      this.uLoc('uRegBrush'),
      cfg.regionBrushStrength / 100.0,
      cfg.regionBrushLumaMin / 100.0,
      opts.hasBrushInk ? 1 : 0,
      cfg.regionBrushExcludeStrength / 100.0
    );
    gl.uniform4f(this.uLoc('uScreen'), width / Math.max(1, height), 1 / Math.max(1, height), peakRatio, 1.0);

    const rects = new Float32Array(32);
    const styles = new Float32Array(32);
    const effects = new Float32Array(32);
    const hues = new Float32Array(32);
    const colors = new Float32Array(32);
    const polyPts = new Float32Array(48 * 4);
    let polyOffset = 0;

    for (let k = 0; k < regs.length; k++) {
      const r = regs[k];
      const o = k * 4;
      rects[o] = r.x;
      rects[o + 1] = r.y;
      rects[o + 2] = r.w;
      rects[o + 3] = r.h;

      styles[o] = r.mode;
      styles[o + 1] = r.shape;
      styles[o + 2] = (r.angle * Math.PI) / 180;
      styles[o + 3] = r.radius / 100.0;

      effects[o] = r.feather / 100.0;
      effects[o + 1] = r.strength / 100.0;
      effects[o + 2] = r.lumaMin / 100.0;
      effects[o + 3] = r.hueEnabled ? 1 : 0;

      let polyCount = 0;
      if (r.shape === 3 && r.pts && r.pts.length >= 3) {
        polyCount = Math.min(12, r.pts.length);
        if (polyOffset + polyCount <= 96) {
          for (let p = 0; p < polyCount; p++) {
            const slot = (polyOffset + p) >> 1;
            const hi = (polyOffset + p) & 1;
            polyPts[slot * 4 + hi * 2] = r.pts[p].x;
            polyPts[slot * 4 + hi * 2 + 1] = r.pts[p].y;
          }
        } else {
          polyCount = 0;
        }
      }
      hues[o] = r.hueCenter;
      hues[o + 1] = r.hueRange;
      hues[o + 2] = polyOffset;
      hues[o + 3] = polyCount;
      polyOffset += polyCount;

      const flags = (r.visible ? 0 : 1) | (r.inverted ? 2 : 0);
      colors[o] = r.temp / 50.0;
      colors[o + 1] = r.contrast / 50.0;
      colors[o + 2] = r.saturation / 50.0;
      colors[o + 3] = flags;
    }

    gl.uniform4fv(this.uLoc('uRects'), rects);
    gl.uniform4fv(this.uLoc('uStyle'), styles);
    gl.uniform4fv(this.uLoc('uEffect'), effects);
    gl.uniform4fv(this.uLoc('uHue'), hues);
    gl.uniform4fv(this.uLoc('uColor'), colors);
    gl.uniform4fv(this.uLoc('uPolyPts'), polyPts);
  }

  public render(cfg: Config, opts: PreviewRenderOptions, computeHistogram: boolean): HistogramData | null {
    const gl = this.gl;
    if (!gl || !this.prog) return null;

    // Upload current 5-point curve LUT
    this.uploadCurve(cfg.curvePoints);

    // Draw to main canvas
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, this.canvas.width, this.canvas.height);
    this.bindCommonUniforms(cfg, opts, this.canvas.width, this.canvas.height);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    if (!computeHistogram || !this.histFbo) return null;

    // Render tiny 128x72 frame (without red overlay) for accurate live histogram
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.histFbo);
    gl.viewport(0, 0, 128, 72);
    this.bindCommonUniforms(cfg, { ...opts, showRedOverlay: false }, 128, 72);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.readPixels(0, 0, 128, 72, gl.RGBA, gl.UNSIGNED_BYTE, this.histBuf);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);

    const bins = 64;
    const r = new Uint32Array(bins);
    const g = new Uint32Array(bins);
    const b = new Uint32Array(bins);
    const luma = new Uint32Array(bins);
    const d = this.histBuf;
    for (let i = 0; i < d.length; i += 4) {
      const rv = d[i];
      const gv = d[i + 1];
      const bv = d[i + 2];
      const yv = Math.round(0.2126 * rv + 0.7152 * gv + 0.0722 * bv);
      r[rv >> 2]++;
      g[gv >> 2]++;
      b[bv >> 2]++;
      luma[yv >> 2]++;
    }
    let maxBin = 1;
    // Ignore extreme edge spikes at 0 and 63 slightly so midtone shape stays readable
    for (let i = 1; i < bins - 1; i++) {
      if (luma[i] > maxBin) maxBin = luma[i];
      if (r[i] > maxBin) maxBin = r[i];
      if (g[i] > maxBin) maxBin = g[i];
      if (b[i] > maxBin) maxBin = b[i];
    }
    maxBin = Math.max(maxBin, Math.round((luma[0] + luma[bins - 1]) * 0.25), 1);
    return { r, g, b, luma, maxBin };
  }

  public dispose(): void {
    const gl = this.gl;
    if (!gl) return;
    if (this.srcTex) gl.deleteTexture(this.srcTex);
    if (this.maskTex) gl.deleteTexture(this.maskTex);
    if (this.curveTex) gl.deleteTexture(this.curveTex);
    if (this.lutTex) gl.deleteTexture(this.lutTex);
    if (this.histTex) gl.deleteTexture(this.histTex);
    if (this.histFbo) gl.deleteFramebuffer(this.histFbo);
    if (this.vao) gl.deleteVertexArray(this.vao);
    if (this.prog) gl.deleteProgram(this.prog);
    this.gl = null;
  }
}
