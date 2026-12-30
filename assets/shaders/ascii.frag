#version 450
// Material-aware ASCII pass (readability build): tonemaps the HDR scene
// color, maps each cell's material to a character ramp, and samples one
// glyph from the 16x8 atlas per cell on a HARD grid — each glyph lives
// exactly inside its own cell (no rotation, no jitter, no scale, no ghost
// layers), so neighboring symbols never merge into noise/blocks.

layout(set = 0, binding = 0) uniform AsciiUBO {
  vec2  cellSize;    // pixels per ASCII cell
  vec2  resolution;  // swapchain extent
  float time;
  float pad0;
  float zoomLod;     // 0..1, future LOD crossfade weight
  float pad1;
  float pad2;
  float pad3;
} uBO;

layout(set = 0, binding = 1) uniform sampler2D uColorTex; // HDR scene color
layout(set = 0, binding = 2) uniform sampler2D uMatTex;   // material id in .a
layout(set = 0, binding = 3) uniform sampler2D uAtlasTex; // glyph atlas, R8

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

const float kATLAS_COLS = 16.0;
const float kATLAS_ROWS = 8.0;

// Material ids (assets: MeshData.hpp MaterialId).
const int MAT_STONE = 0;
const int MAT_MOSS  = 1;
const int MAT_WATER = 2;
const int MAT_MAGIC = 3;
const int MAT_METAL = 4;
const int MAT_WOOD  = 5;
const int MAT_FLESH = 6;
const int MAT_GROUND = 7;
const int MAT_EMBER  = 8;

// Per-material luminance -> glyph-slot ramps (slot ids, see AsciiGlyphIndex).
int rampFor(int mat, int level) {
  if (mat == MAT_MOSS) {
    // organic: commas, carets, small 'o'/'s'/'&'
    int r[10] = int[10](0, 1, 3, 20, 26, 13, 30, 14, 9, 12);
    return r[level];
  }
  if (mat == MAT_WATER) {
    int r[10] = int[10](0, 1, 2, 7, 7, 6, 6, 13, 14, 12);
    return r[level];
  }
  if (mat == MAT_MAGIC) {
    // bright, arcane: '!', '*', 'A', 'x', 'E', then denser blocks
    int r[10] = int[10](0, 17, 8, 21, 19, 16, 15, 11, 9, 12);
    return r[level];
  }
  if (mat == MAT_METAL) {
    int r[10] = int[10](0, 1, 5, 28, 29, 10, 11, 16, 12, 12);
    return r[level];
  }
  if (mat == MAT_WOOD) {
    int r[10] = int[10](0, 1, 2, 5, 29, 30, 13, 14, 9, 12);
    return r[level];
  }
  if (mat == MAT_FLESH) {
    int r[10] = int[10](0, 1, 2, 3, 13, 20, 26, 14, 9, 12);
    return r[level];
  }
  if (mat == MAT_GROUND) {
    // earth: sparse dots then light speckle, denser grit on top
    int r[10] = int[10](0, 20, 3, 20, 26, 30, 13, 9, 12, 12);
    return r[level];
  }
  if (mat == MAT_EMBER) {
    // fire: sparse sparks rising into dense blocks
    int r[10] = int[10](0, 20, 17, 8, 21, 16, 15, 11, 9, 12);
    return r[level];
  }
  // Default / stone / anything unknown: dots -> hash -> blocks
  int r[10] = int[10](0, 20, 26, 5, 10, 11, 16, 15, 9, 12);
  return r[level];
}

vec3 glyphColor(int mat) {
  if (mat == MAT_MOSS)  return vec3(0.45, 0.85, 0.45);
  if (mat == MAT_WATER) return vec3(0.40, 0.70, 0.95);
  if (mat == MAT_MAGIC) return vec3(0.75, 0.50, 1.00);
  if (mat == MAT_METAL) return vec3(0.75, 0.80, 0.90);
  if (mat == MAT_WOOD)  return vec3(0.72, 0.55, 0.35);
  if (mat == MAT_FLESH) return vec3(0.90, 0.55, 0.50);
  if (mat == MAT_GROUND) return vec3(0.55, 0.48, 0.38);
  if (mat == MAT_EMBER) return vec3(1.00, 0.62, 0.25);
  return vec3(0.65, 0.70, 0.80);
}

// Fixed-grid glyph lookup: cellUV (0..1 inside the cell) maps 1:1 onto the
// glyph slot, so a symbol can never spill into a neighboring cell.
float glyphAt(vec2 cellUV, float slot) {
  vec2 slotUV = vec2(mod(slot, kATLAS_COLS), floor(slot / kATLAS_COLS));
  vec2 uv = (slotUV + cellUV) / vec2(kATLAS_COLS, kATLAS_ROWS);
  return texture(uAtlasTex, uv).r;
}

float hash12(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}

float valueNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float a = hash12(i);
  float b = hash12(i + vec2(1, 0));
  float c = hash12(i + vec2(0, 1));
  float d = hash12(i + vec2(1, 1));
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
  vec2 p = inUV * uBO.resolution;
  vec2 cell = floor(p / uBO.cellSize);
  vec2 cellUV = fract(p / uBO.cellSize);

  // Sample the scene at the cell center so one color/material drives the
  // whole cell. scene.frag packs the material id into .a (rgb = packed
  // normal); reading .r here would feed random normal values into the ramp.
  vec2 uvCenter = (cell + 0.5) * uBO.cellSize / uBO.resolution;
  vec3 c = texture(uColorTex, uvCenter).rgb;
  c *= 1.6;  // exposure (was 1.95: bright spots blew out to white blocks)

  int mat = int(round(clamp(texture(uMatTex, uvCenter).a, 0.0, 1.0) * 255.0));

  float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));

  // Mild vignette: dims the frame edges so border speckle and silhouettes
  // stay readable instead of dissolving into background noise.
  vec2 q = (cell + 0.5) * 2.0 / uBO.resolution - 1.0;
  lum *= 1.0 - 0.25 * clamp(dot(q, q), 0.0, 1.0);

  // Magic: lift so it reads bright against the dark arena, but clamp hard
  // (was min(0.95, lum*1.15+0.10) + color boost -> burned-out purple blocks).
  if (mat == MAT_MAGIC) {
    lum = min(0.80, lum * 1.05 + 0.04);
  }

  float lumC = pow(clamp(lum, 0.0, 1.0), 0.66);
  int level = int(clamp(lumC * 9.999, 0.0, 9.0));

  // Ground dropout: a stable per-cell hash thins the ground into scattered
  // specks (denser toward the horizon) instead of a solid field of '#' that
  // reads as wallpaper. Static — no time term, no shimmer.
  if (mat == MAT_GROUND) {
    float groundKeep = mix(0.50, 0.25, smoothstep(0.30, 0.85, uvCenter.y));
    if (hash12(cell) > groundKeep) { level = 0; lumC = 0.0; }
  }

  // Material accents on top of the tonemapped luminance.
  if (mat == MAT_MOSS)  lumC *= 1.10;
  if (mat == MAT_MAGIC) lumC *= 1.05;

  int slot = rampFor(mat, level);
  float glyph = glyphAt(cellUV, float(slot));
  if (glyph < 0.02) { level = 0; }

  outColor = vec4(glyphColor(mat) * lumC * glyph, 1.0);

  // TEMP DEBUG: force raw scene color on screen via pad1 (F10 cycles 0..3
  // in App::update). 1 = raw color only, 2 = raw color + material tint,
  // 3 = material tint only. 0 = normal ASCII. Temporary, to be removed.
  if (uBO.pad1 > 0.5 && uBO.pad1 < 3.5) {
    vec3 scene = texture(uColorTex, inUV).rgb;
    vec3 tint = glyphColor(mat);
    if (uBO.pad1 < 1.5) {
      outColor = vec4(scene, 1.0);
    } else if (uBO.pad1 < 2.5) {
      outColor = vec4(scene * tint, 1.0);
    } else {
      outColor = vec4(tint, 1.0);
    }
  }
}
