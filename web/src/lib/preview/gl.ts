// WebGL2 preview: the stages of stages.ts as a fragment shader, "before" left of the divider and
// "after" right of it. The shader mirrors develop() line by line; change both together.
import { type LinearImage, halve } from "../raw/bin";
import { MAT_ONE, SECTOR_ANGLES, SECTOR_NEXT, type StageParams } from "./stages";
import { CBCR_ONE, GAMMA_N, LEVEL_MAX, SIX_A1_K_MINUS, SIX_A1_K_PLUS, SIX_D0_K, TONE_N, wbFineGains } from "./stock";

// The gamma LUT is stored as a GAMMA_SIDE x GAMMA_SIDE texture (WebGL2 only guarantees 2048 wide).
const GAMMA_SIDE = Math.sqrt(GAMMA_N);

const VERT = `#version 300 es
in vec2 aPos;
void main() { gl_Position = vec4(aPos, 0.0, 1.0); }
`;

const FRAG = `#version 300 es
precision highp float;
precision highp int;
uniform sampler2D uImage;
uniform highp sampler2D uGamma;
uniform highp sampler2D uTone;
// Canvas pixel to image uv: uv = (fragCoord.xy * uUvScale + uUvOffset), y down.
uniform vec2 uUvScale;
uniform vec2 uUvOffset;
uniform vec3 uWbGain;
uniform mat3 uBase;
uniform mat3 uLook;
uniform float uA1[6];
uniform float uD0[6];
uniform float uSector[6];
uniform int uSectorNext[6];
uniform vec2 uCbCr;
uniform float uA1KPlus;
uniform float uA1KMinus;
uniform float uD0K;
out vec4 outColor;

const float LEVEL_MAX = ${LEVEL_MAX.toFixed(1)};
const int GAMMA_N = ${GAMMA_N};
const int GAMMA_SIDE = ${GAMMA_SIDE};
const int TONE_N = ${TONE_N};
const float TAU = 6.283185307179586;
const float KR = 0.299;
const float KB = 0.114;
const float KG = 1.0 - KR - KB;
const float CB_SCALE = 0.5 / (1.0 - KB);
const float CR_SCALE = 0.5 / (1.0 - KR);

float gammaAt(int i) { return texelFetch(uGamma, ivec2(i % GAMMA_SIDE, i / GAMMA_SIDE), 0).r; }

float gammaLut(float x) {
  float f = clamp(x, 0.0, 1.0) * float(GAMMA_N - 1);
  int i = min(int(floor(f)), GAMMA_N - 2);
  float a = gammaAt(i);
  return (a + (gammaAt(i + 1) - a) * (f - float(i))) / LEVEL_MAX;
}

float toneLut(float y) {
  float f = min(clamp(y, 0.0, 1.0) * LEVEL_MAX / 4.0, float(TONE_N - 1));
  int i = min(int(floor(f)), TONE_N - 2);
  float a = texelFetch(uTone, ivec2(i, 0), 0).r;
  float b = texelFetch(uTone, ivec2(i + 1, 0), 0).r;
  return (a + (b - a) * (f - float(i))) / LEVEL_MAX;
}

float wrapAngle(float a) { return a - TAU * floor(a / TAU); }

vec2 sixAxis(vec2 c) {
  if (c.x == 0.0 && c.y == 0.0) return c;
  float hue = atan(c.y, c.x);
  int i = 0;
  int j = uSectorNext[0];
  float t = 0.0;
  for (int k = 0; k < 6; k++) {
    int n = uSectorNext[k];
    float span = wrapAngle(uSector[n] - uSector[k]);
    float d = wrapAngle(hue - uSector[k]);
    if (d <= span) { i = k; j = n; t = d / span; break; }
  }
  float a = uA1[i] + (uA1[j] - uA1[i]) * t;
  float d = uD0[i] + (uD0[j] - uD0[i]) * t;
  float gain = max(0.0, 1.0 + a / (a > 0.0 ? uA1KPlus : uA1KMinus));
  float rot = atan(-d / uD0K);
  float cs = cos(rot);
  float sn = sin(rot);
  return gain * vec2(c.x * cs - c.y * sn, c.x * sn + c.y * cs);
}

void main() {
  vec2 uv = gl_FragCoord.xy * uUvScale + uUvOffset;
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
    outColor = vec4(0.024, 0.024, 0.027, 1.0);
    return;
  }
  vec3 cam = texture(uImage, uv).rgb;
  vec3 wb = clamp(cam * uWbGain, 0.0, 1.0);
  vec3 lin = uLook * (uBase * wb);
  vec3 g = vec3(gammaLut(lin.r), gammaLut(lin.g), gammaLut(lin.b));
  float y = KR * g.r + KG * g.g + KB * g.b;
  vec2 c = sixAxis(vec2((g.b - y) * CB_SCALE, (g.r - y) * CR_SCALE)) * uCbCr;
  float yt = toneLut(y);
  float r = yt + c.y / CR_SCALE;
  float b = yt + c.x / CB_SCALE;
  outColor = vec4(clamp(vec3(r, (yt - KR * r - KB * b) / KG, b), 0.0, 1.0), 1.0);
}
`;

function compile(gl: WebGL2RenderingContext, type: number, src: string): WebGLShader {
  const s = gl.createShader(type)!;
  gl.shaderSource(s, src);
  gl.compileShader(s);
  if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(`shader: ${gl.getShaderInfoLog(s)}`);
  return s;
}

// GLSL mat3 is column-major; ours are row-major.
function colMajor(m: ArrayLike<number>, s: number): Float32Array {
  return Float32Array.from([m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]], (v) => v * s);
}

export type FitMode = "cover" | "contain";

export interface ViewTransform {
  fit: FitMode;
  zoom: number;
  // Pan offset in normalized image coordinates (0, 0 = centred).
  panX: number;
  panY: number;
}

export const DEFAULT_VIEW: ViewTransform = { fit: "cover", zoom: 1, panX: 0, panY: 0 };

// Maps canvas fragment coordinates to image UVs (y down) for fit/fill, zoom and pan.
export function computeViewUv(
  cw: number,
  ch: number,
  iw: number,
  ih: number,
  view: ViewTransform = DEFAULT_VIEW,
): { sx: number; sy: number; ox: number; oy: number; maxPanX: number; maxPanY: number } {
  const base = view.fit === "contain" ? Math.min(cw / iw, ch / ih) : Math.max(cw / iw, ch / ih);
  const k = base * Math.max(1, view.zoom);
  const sx = 1 / (k * iw);
  const sy = 1 / (k * ih);
  const visW = cw * sx;
  const visH = ch * sy;
  const maxPanX = Math.max(0, (1 - visW) / 2);
  const maxPanY = Math.max(0, (1 - visH) / 2);
  const panX = Math.max(-maxPanX, Math.min(maxPanX, view.panX));
  const panY = Math.max(-maxPanY, Math.min(maxPanY, view.panY));
  return {
    sx,
    sy,
    ox: 0.5 - (cw / 2) * sx + panX,
    oy: 0.5 + (ch / 2) * sy + panY,
    maxPanX,
    maxPanY,
  };
}

interface ParamSet {
  gamma: WebGLTexture;
  tone: WebGLTexture;
  params: StageParams;
}

export class PreviewRenderer {
  readonly gl: WebGL2RenderingContext;
  #prog: WebGLProgram;
  #uni = new Map<string, WebGLUniformLocation | null>();
  #image: WebGLTexture | null = null;
  #imageSize: [number, number] = [0, 0];
  #sets: { before: ParamSet | null; after: ParamSet | null } = { before: null, after: null };
  #buffer: WebGLBuffer | null = null;

  constructor(readonly canvas: HTMLCanvasElement) {
    const gl = canvas.getContext("webgl2");
    if (!gl) throw new Error("this browser has no WebGL2");
    this.gl = gl;
    const prog = gl.createProgram()!;
    gl.attachShader(prog, compile(gl, gl.VERTEX_SHADER, VERT));
    gl.attachShader(prog, compile(gl, gl.FRAGMENT_SHADER, FRAG));
    gl.linkProgram(prog);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) throw new Error(`program: ${gl.getProgramInfoLog(prog)}`);
    this.#prog = prog;
    const buf = gl.createBuffer();
    this.#buffer = buf;
    gl.bindBuffer(gl.ARRAY_BUFFER, buf);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    const loc = gl.getAttribLocation(prog, "aPos");
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, 2, gl.FLOAT, false, 0, 0);
  }

  #u(name: string): WebGLUniformLocation | null {
    if (!this.#uni.has(name)) this.#uni.set(name, this.gl.getUniformLocation(this.#prog, name));
    return this.#uni.get(name)!;
  }

  #texture(w: number, h: number, internal: number, format: number, data: ArrayBufferView, filter: number): WebGLTexture {
    const gl = this.gl;
    const t = gl.createTexture()!;
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    gl.texImage2D(gl.TEXTURE_2D, 0, internal, w, h, 0, format, gl.FLOAT, data);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    return t;
  }

  // Uploads the image with a full mipmap chain, so a shrunk view does not alias.
  setImage(img: LinearImage) {
    const gl = this.gl;
    if (this.#image) gl.deleteTexture(this.#image);
    const t = this.#texture(img.width, img.height, gl.RGB16F, gl.RGB, img.rgb, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
    let level = img;
    for (let i = 1; level.width > 1 || level.height > 1; i++) {
      level = halve(level);
      gl.texImage2D(gl.TEXTURE_2D, i, gl.RGB16F, level.width, level.height, 0, gl.RGB, gl.FLOAT, level.rgb);
    }
    this.#image = t;
    this.#imageSize = [img.width, img.height];
  }

  #paramSet(p: StageParams): ParamSet {
    const gl = this.gl;
    return {
      gamma: this.#texture(GAMMA_SIDE, GAMMA_SIDE, gl.R32F, gl.RED, Float32Array.from(p.gamma), gl.NEAREST),
      tone: this.#texture(TONE_N, 1, gl.R32F, gl.RED, Float32Array.from(p.tone), gl.NEAREST),
      params: p,
    };
  }

  // Uploads the tables of each side whose parameters changed (compared by identity).
  setParams(before: StageParams, after: StageParams) {
    for (const [side, p] of [["before", before], ["after", after]] as const) {
      const old = this.#sets[side];
      if (old?.params === p) continue;
      if (old) this.#deleteSet(old);
      this.#sets[side] = this.#paramSet(p);
    }
  }

  #deleteSet(s: ParamSet) {
    this.gl.deleteTexture(s.gamma);
    this.gl.deleteTexture(s.tone);
  }

  dispose() {
    const gl = this.gl;
    for (const s of [this.#sets.before, this.#sets.after]) if (s) this.#deleteSet(s);
    this.#sets = { before: null, after: null };
    if (this.#image) gl.deleteTexture(this.#image);
    this.#image = null;
    gl.deleteBuffer(this.#buffer);
    gl.deleteProgram(this.#prog);
  }

  #draw(s: ParamSet) {
    const gl = this.gl;
    const p = s.params;
    const fine = wbFineGains(p.wbFine.ab, p.wbFine.gm);
    gl.uniform3f(this.#u("uWbGain"), p.wb[0] * fine[0], p.wb[1] * fine[1], p.wb[2] * fine[2]);
    gl.uniformMatrix3fv(this.#u("uBase"), false, colMajor(p.base, p.exposure));
    gl.uniformMatrix3fv(this.#u("uLook"), false, colMajor(p.matrix, 1 / MAT_ONE));
    gl.uniform1fv(this.#u("uA1"), Float32Array.from(p.sixA1));
    gl.uniform1fv(this.#u("uD0"), Float32Array.from(p.sixD0));
    gl.uniform2f(this.#u("uCbCr"), p.cbcr[0] / CBCR_ONE, p.cbcr[1] / CBCR_ONE);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, s.gamma);
    gl.activeTexture(gl.TEXTURE2);
    gl.bindTexture(gl.TEXTURE_2D, s.tone);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
  }

  // Draws the image with the given view transform, before left of `split` (0..1), after right of it.
  render(split: number, view: ViewTransform = DEFAULT_VIEW) {
    const gl = this.gl;
    const { before, after } = this.#sets;
    if (!this.#image || !before || !after) return;
    const cw = this.canvas.width;
    const ch = this.canvas.height;
    const [iw, ih] = this.#imageSize;
    const uv = computeViewUv(cw, ch, iw, ih, view);
    gl.viewport(0, 0, cw, ch);
    gl.useProgram(this.#prog);
    gl.uniform2f(this.#u("uUvScale"), uv.sx, -uv.sy);
    gl.uniform2f(this.#u("uUvOffset"), uv.ox, uv.oy);
    gl.uniform1i(this.#u("uImage"), 0);
    gl.uniform1i(this.#u("uGamma"), 1);
    gl.uniform1i(this.#u("uTone"), 2);
    gl.uniform1fv(this.#u("uSector"), Float32Array.from(SECTOR_ANGLES));
    gl.uniform1iv(this.#u("uSectorNext"), Int32Array.from(SECTOR_NEXT));
    gl.uniform1f(this.#u("uA1KPlus"), SIX_A1_K_PLUS);
    gl.uniform1f(this.#u("uA1KMinus"), SIX_A1_K_MINUS);
    gl.uniform1f(this.#u("uD0K"), SIX_D0_K);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.#image);
    const at = Math.round(Math.max(0, Math.min(1, split)) * cw);
    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(0, 0, at, ch);
    this.#draw(before);
    gl.scissor(at, 0, cw - at, ch);
    this.#draw(after);
    gl.disable(gl.SCISSOR_TEST);
  }
}
