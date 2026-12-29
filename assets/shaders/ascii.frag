#version 450
// Material-aware ASCII pass: tonemaps the HDR scene color, maps each cell's
// material to a character ramp, and picks a glyph from the 16x8-slot atlas
// (slot ids match AsciiGlyphIndex in src/render/AsciiPass.hpp).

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
layout(set = 0, binding = 2) uniform sampler2D uMatTex;   // material id in .r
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
    int r[10] = int[10](0, 1, 2, 3, 13, 14, 10, 11, 12, 12);
    return r[level];
  }
  if (mat == MAT_GROUND) {
    // soil: very sparse specks only — the ground must never out-read the
    // tower/ruins/characters (contrast rule from the art direction).
    int r[10] = int[10](0, 0, 1, 2, 2, 3, 3, 4, 6, 8);
    return r[level];
  }
  if (mat == MAT_EMBER) {
    // fire sparks: tiny bright dots growing into '*'/'A' cinders
    int r[10] = int[10](0, 1, 17, 8, 21, 19, 16, 15, 11, 12);
    return r[level];
  }
  // default: stone / classic ramp
  int r[10] = int[10](0, 1, 3, 5, 6, 8, 9, 10, 11, 12);
  return r[level];
}

// Per-material organic parameters: how much each material's glyphs are
// rotated / scaled / offset. Metal reads as machined precision (small jitter),
// moss as untamed growth (big jitter), stone as weathered blocks (medium).
// `breath` adds a time-driven scale pulse (used by magic / water).
void organicParams(int mat, out float rotAmp, out float scMin, out float scSpan,
                   out float offAmp, out float breath) {
  // Readability pass (2026-12-29): rot/off amplitudes cut ~2x so glyphs stay
  // near-grid and legible; scale ranges tightened so glyphs never overlap
  // neighbouring cells into white blocks.
  if (mat == MAT_METAL) {
    rotAmp = 0.15; scMin = 0.85; scSpan = 0.12; offAmp = 0.08; breath = 0.0;
  } else if (mat == MAT_MOSS) {
    rotAmp = 0.45; scMin = 0.80; scSpan = 0.16; offAmp = 0.15; breath = 0.04;
  } else if (mat == MAT_WATER) {
    rotAmp = 0.35; scMin = 0.80; scSpan = 0.16; offAmp = 0.15; breath = 0.06;
  } else if (mat == MAT_MAGIC) {
    rotAmp = 0.40; scMin = 0.80; scSpan = 0.16; offAmp = 0.10; breath = 0.10;
  } else if (mat == MAT_WOOD) {
    rotAmp = 0.20; scMin = 0.85; scSpan = 0.12; offAmp = 0.08; breath = 0.0;
  } else if (mat == MAT_FLESH) {
    rotAmp = 0.35; scMin = 0.80; scSpan = 0.16; offAmp = 0.10; breath = 0.03;
  } else if (mat == MAT_GROUND) {
    rotAmp = 0.50; scMin = 0.78; scSpan = 0.18; offAmp = 0.15; breath = 0.0;
  } else if (mat == MAT_EMBER) {
    rotAmp = 0.25; scMin = 0.80; scSpan = 0.14; offAmp = 0.08; breath = 0.08;
  } else { // stone
    rotAmp = 0.25; scMin = 0.82; scSpan = 0.14; offAmp = 0.10; breath = 0.0;
  }
}

float hash12(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}

// Sample one glyph slot inside a cell with per-instance rotation / scale /
// position jitter. `rnd` holds four 0..1 hashes. Returns 0 outside the glyph's
// (rotated, scaled, offset) footprint, so instances crop at the cell edge.
float glyphAt(int slot, vec2 cellUV, vec4 rnd,
              float rotAmp, float scMin, float scSpan, float offAmp, float weight) {
  float ang = (rnd.x - 0.5) * 2.0 * rotAmp;
  float sc  = scMin + scSpan * rnd.y;
  vec2  off = (rnd.zw - 0.5) * 2.0 * offAmp;
  mat2 rot = mat2(cos(ang), -sin(ang), sin(ang), cos(ang));
  vec2 uv = rot * ((cellUV - 0.5) / sc) + 0.5 + off;
  if (uv.x < 0.02 || uv.x > 0.98 || uv.y < 0.02 || uv.y > 0.98) return 0.0;
  float col = mod(float(slot), kATLAS_COLS);
  float row = floor(float(slot) / kATLAS_COLS);
  vec2 atlasUV = (vec2(col, row) + uv) / vec2(kATLAS_COLS, kATLAS_ROWS);
  return texture(uAtlasTex, atlasUV).r * weight;
}

vec3 tonemap(vec3 c) {
  // Exposure + Reinhard with a gentle highlight rolloff. Output stays LINEAR:
  // the swapchain is an sRGB 8-bit format, so the driver applies the final
  // linear->sRGB encode when the render pass stores (doing pow() here too
  // would double-gamma the image).
  c *= 1.95; // readability lift: mid-tones must reach dense glyph levels
  c = c / (1.0 + c);
  return max(c, vec3(0.0));
}

void main() {
  // Vulkan NDC +y is up, so inUV.y==0 lands on the BOTTOM of the screen while
  // HDR row 0 is the top — flip Y when addressing the render targets.
  vec2 fragPx  = vec2(inUV.x, 1.0 - inUV.y) * uBO.resolution;
  vec2 cellIdx = floor(fragPx / uBO.cellSize);
  vec2 cellUV  = fract(fragPx / uBO.cellSize);          // 0..1 inside the cell

  // Average the scene color across the cell footprint for a stable read.
  vec2 texel = 1.0 / uBO.resolution;
  vec2 uvCenter = (cellIdx + 0.5) * uBO.cellSize * texel;
  vec2 off = uBO.cellSize * 0.25 * texel;
  vec3 c = texture(uColorTex, uvCenter).rgb;
  c += texture(uColorTex, uvCenter + vec2(off.x, off.y)).rgb;
  c += texture(uColorTex, uvCenter + vec2(-off.x, off.y)).rgb;
  c += texture(uColorTex, uvCenter + vec2(off.x, -off.y)).rgb;
  c += texture(uColorTex, uvCenter - off).rgb;
  c /= 5.0;

  // scene.frag packs the material id into .a (rgb = packed normal); reading .r
  // here used to feed random normal values into the ramp selector.
  int mat = int(round(clamp(texture(uMatTex, uvCenter).a, 0.0, 1.0) * 255.0));

  vec3 tinted = tonemap(c);
  if (uBO.pad1 > 0.5) { outColor = vec4(tinted, 1.0); return; } // TEMP DEBUG
  float lum = dot(tinted, vec3(0.2126, 0.7152, 0.0722));
  lum = pow(lum, 0.66); // gamma lift so mid/dark cells still read as glyphs

  if (mat == MAT_MAGIC) {
    lum = min(0.95, lum * 1.15 + 0.10); // FX read bright, but no longer clip to pure white
  } else if (mat == MAT_WATER) {
    // animated shimmer shifts the ramp up/down over time
    lum += 0.10 * sin(uBO.time * 2.0 + uvCenter.x * 37.0 + uvCenter.y * 23.0);
  } else if (mat == MAT_MOSS) {
    lum *= 1.15;
  } else if (mat == MAT_GROUND) {
    // Pushed-down ground: faint specks, characters and structures pop on top.
    lum *= 0.50;
  }

  // Ground dropout: a stable per-cell hash thins the ground into scattered
  // specks instead of a continuous sheet. Zoom LOD thins it further when the
  // camera pulls out (density-only LOD — the screen grid step itself NEVER
  // changes, which used to make glyphs crawl radially on every zoom tick).
  if (mat == MAT_GROUND) {
    float cellHash = hash12(cellIdx + 211.0);
    float density = mix(0.55, 0.30, clamp(uBO.zoomLod, 0.0, 1.0));
    if (cellHash > density) { outColor = vec4(0.0); return; }
  }

  int level = clamp(int(lum * 9.999), 0, 9);
  int slot = rampFor(mat, level);

  vec3 glyphColor = tinted;
  if (mat == MAT_MAGIC) glyphColor = mix(tinted, vec3(0.75, 0.95, 1.0), 0.45) * 1.05;
  if (mat == MAT_WATER) glyphColor = mix(tinted, vec3(0.35, 0.65, 0.9), 0.35);
  if (mat == MAT_EMBER) glyphColor = mix(tinted, vec3(1.0, 0.55, 0.18), 0.75) * 1.15;

  // Organic, non-grid glyph placement: every glyph instance gets its own
  // rotation, scale and position jitter from stable per-cell hashes. Two
  // instances per cell (a main one plus a fainter "ghost") overlap each
  // other, so the image reads as scattered characters instead of a spreadsheet
  // of identically-sized grid cells.
  // World-ish anchoring: hashes mix the cell index with the (quantized)
  // scene colour, so a cell keeps the same glyph identity while the camera
  // orbits, and only changes when the underlying surface actually changes.
  vec3 qCol = floor(tinted * 6.0);
  vec2 anch = cellIdx * 1.37 + vec2(qCol.r, qCol.g + qCol.b) * 0.61;
  float s0 = hash12(anch + 11.0);
  float s1 = hash12(anch + 37.0);
  float s2 = hash12(anch + 71.0);
  float s3 = hash12(anch + 103.0);
  float s4 = hash12(anch + 157.0);

  float rotAmp, scMin, scSpan, offAmp, breath;
  organicParams(mat, rotAmp, scMin, scSpan, offAmp, breath);

  // Per-material time motion: water drifts sideways like a current, magic
  // glyphs pulse (scale breath) — both from the stable per-cell hashes so the
  // motion stays coherent instead of flickering.
  vec4 rnd = vec4(s0, s1, s2, s3);
  vec2 uvJ = cellUV;
  if (mat == MAT_WATER) {
    float drift = sin(uBO.time * 1.6 + cellIdx.x * 0.31 - cellIdx.y * 0.17);
    uvJ.x -= 0.08 * drift * (0.5 + rnd.y);
  }
  float scPulse = 1.0 + breath * sin(uBO.time * 2.3 + s4 * 6.2831);

  float mask = glyphAt(slot, uvJ,
                       rnd,
                       rotAmp,
                       scMin * scPulse, scSpan * scPulse,
                       offAmp,
                       1.0);

  // Ghost layer DISABLED (readability pass, 2026-12-29): the second overlapping
  // instance at level >= 2 merged glyphs into white blocks / unreadable mush.
  // Kept in source (dead) for a possible re-enable once the main grid reads clean.
  // if (level >= 2) {
  //   int slot2 = rampFor(mat, clamp(level + (s4 < 0.5 ? -1 : 1), 0, 9));
  //   float g = glyphAt(slot2, uvJ,
  //                     vec4(s3, s4, s1, s0),
  //                     rotAmp * 1.6,
  //                     scMin * 1.8 * scPulse, scSpan * 0.7,
  //                     offAmp * 1.2,
  //                     0.55);
  //   mask = max(mask, g);
  // }
  // s4 remains used by the breath pulse above, so no (void) is required.

  outColor = vec4(glyphColor * clamp(mask, 0.0, 1.0), 1.0);
}
