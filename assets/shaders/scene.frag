// scene.frag — writes the HDR offscreen targets consumed by the ASCII pass:
//   attachment 0: HDR color (RGBA16F), tonemapped later by the ASCII pass
//   attachment 1: material info (RGBA8): rgb = packed normal, a = material id
// Material-aware shading: per-material base color / emissive / roughness, water
// gets animated waves, magic glows.
#version 450

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) flat in float inMat;

layout(location = 0) out vec4 outHDR;
layout(location = 1) out vec4 outMatInfo;

layout(set = 0, binding = 0) uniform SceneUBO {
  mat4 viewProj;
  vec4 cameraPos;
  vec4 lightDir;
  vec4 lightColor;
  float time;
  float pad0, pad1, pad2;
  mat4 mirrorViewProj;  // mirrored camera matrix for planar water reflections
} ubo;

layout(set = 0, binding = 1) uniform sampler2D reflTex;

const float MAT_STONE  = 0.0;
const float MAT_MOSS   = 1.0;
const float MAT_WATER  = 2.0;
const float MAT_MAGIC  = 3.0;
const float MAT_METAL  = 4.0;
const float MAT_WOOD   = 5.0;
const float MAT_FLESH  = 6.0;
const float MAT_GROUND = 7.0;
const float MAT_EMBER  = 8.0;

// Cheap hash-based surface breakup so flat facets still read as stone/moss.
float hash21(vec2 p) {
  p = fract(p * vec2(234.34, 435.345));
  p += dot(p, p + 34.23);
  return fract(p.x * p.y);
}

vec3 materialBase(float id, vec3 worldPos, vec2 uv) {
  if (id == MAT_STONE) {
    float n = hash21(floor(worldPos.xz * 2.0) + floor(worldPos.y * 2.0));
    // Readability pass: brighter stone so towers/pillars read as dense glyphs
    // against the dark ground instead of dissolving into it.
    return mix(vec3(0.62, 0.59, 0.55), vec3(0.44, 0.42, 0.40), n);
  }
  if (id == MAT_MOSS) {
    float n = hash21(floor(uv * 24.0));
    return mix(vec3(0.26, 0.52, 0.18), vec3(0.15, 0.38, 0.11), n);
  }
  if (id == MAT_WATER) {
    return vec3(0.05, 0.12, 0.18);
  }
  if (id == MAT_MAGIC) {
    return vec3(0.55, 0.25, 0.95); // will be boosted by emissive below
  }
  if (id == MAT_METAL) {
    return vec3(0.72, 0.74, 0.80);
  }
  if (id == MAT_WOOD) {
    float n = hash21(floor(uv * 12.0));
    return mix(vec3(0.48, 0.31, 0.14), vec3(0.36, 0.22, 0.10), n);
  }
  if (id == MAT_FLESH) {
    return vec3(0.82, 0.66, 0.54);
  }
  if (id == MAT_EMBER) {
    return vec3(1.00, 0.42, 0.10); // hot ember orange
  }
  // MAT_GROUND — deliberately dark and muted so the character/objects pop.
  float n = hash21(floor(worldPos.xz * 1.5));
  return mix(vec3(0.09, 0.11, 0.06), vec3(0.06, 0.08, 0.045), n);
}

float materialEmissive(float id) {
  if (id == MAT_MAGIC) return 2.5;
  if (id == MAT_WATER) return 0.05;
  if (id == MAT_EMBER) return 2.2;
  return 0.0;
}

float materialSpecular(float id) {
  if (id == MAT_WATER) return 0.9;
  if (id == MAT_METAL) return 0.7;
  if (id == MAT_STONE) return 0.15;
  return 0.05;
}

void main() {
  float id = inMat;
  vec3 N = normalize(inNormal);

  // Water: gentle animated ripple normal so reflections/spec sparkle.
  if (id == MAT_WATER) {
    float w1 = sin(inWorldPos.x * 0.9 + ubo.time * 1.7);
    float w2 = sin(inWorldPos.z * 1.1 - ubo.time * 1.3);
    N = normalize(N + vec3(w1 * 0.06, 0.0, w2 * 0.06));
  }

  vec3 L = normalize(ubo.lightDir.xyz);
  vec3 V = normalize(ubo.cameraPos.xyz - inWorldPos);
  vec3 H = normalize(L + V);

  vec3 albedo = materialBase(id, inWorldPos, inUV);
  float diff = max(dot(N, L), 0.0);
  float spec = pow(max(dot(N, H), 0.0), mix(16.0, 96.0, materialSpecular(id)));

  vec3 color = albedo * (ubo.lightColor.w + diff * ubo.lightColor.rgb)
             + spec * materialSpecular(id) * ubo.lightColor.rgb;

  // Magic emissive pulses over time; water gets a faint sky sheen.
  float emis = materialEmissive(id);
  if (emis > 0.0) {
    float pulse = 0.75 + 0.25 * sin(ubo.time * 3.0 + inWorldPos.y * 2.0);
    if (id == MAT_MAGIC) {
      // Arcane sweep: a dash of light rotating around the world Y axis (this
      // is what makes the rune ring look like it is turning) multiplied by a
      // wave climbing upward, so beams/rings shimmer instead of flashing.
      float ang = atan(inWorldPos.z, inWorldPos.x); // GLSL: atan(y, x)
      float sweep = 0.60 + 0.40 * sin(ang * 5.0 - ubo.time * 1.8);
      float rise  = 0.78 + 0.22 * sin(inWorldPos.y * 3.0 - ubo.time * 3.2);
      pulse *= sweep * rise;
    }
    if (id == MAT_EMBER) {
      // Per-cinder flicker: hash of the (moving) position so each spark
      // crackles independently instead of pulsing in unison.
      float fl = hash21(floor(inWorldPos.xz * 24.0) + floor(inWorldPos.y * 24.0));
      pulse *= 0.65 + 0.70 * fl;
    }
    color += albedo * emis * pulse;
  }
  if (id == MAT_WATER) {
    // Planar reflection: project the water fragment with the mirrored camera
    // and sample the half-res reflection pass. Ripple normal perturbs UVs so
    // the reflection shimmers with the waves.
    vec4 rc = ubo.mirrorViewProj * vec4(inWorldPos, 1.0);
    vec2 ruv = (rc.xy / max(abs(rc.w), 0.001)) * 0.5 + 0.5;
    ruv += N.xz * 0.05;
    vec3 refl = texture(reflTex, clamp(ruv, vec2(0.001), vec2(0.999))).rgb;
    // Slight over-brightening so mirrored silhouettes read through the tint.
    refl = refl * 1.35 + vec3(0.02, 0.04, 0.06);
    float fresnel = pow(1.0 - max(dot(N, V), 0.0), 2.0);
    // Cool, slightly darkened reflection tinted by the water albedo.
    vec3 reflCol = refl * vec3(0.70, 0.80, 0.90);
    color = mix(color, reflCol, 0.45 + 0.45 * fresnel);
    color += vec3(0.10, 0.16, 0.22) * fresnel * 0.5;
  }

  // Distance fog: cold night haze swallowing far geometry. Gives the ASCII
  // pass a depth cue (far glyphs dim toward the fog color) and softens the
  // horizon where the arena floor meets the moat.
  {
    float dist = length(ubo.cameraPos.xyz - inWorldPos);
    float fog = 1.0 - exp(-dist * 0.030);
    vec3 fogColor = vec3(0.045, 0.060, 0.105);
    color = mix(color, fogColor, fog);
  }

  outHDR = vec4(color, 1.0);

  // Material info: packed normal (0..1) + material id in alpha.
  outMatInfo = vec4(N * 0.5 + 0.5, id / 255.0);
}
