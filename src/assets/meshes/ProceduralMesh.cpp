// ProceduralMesh.cpp — deterministic low-poly geometry generators.
//
// All shapes are built from scratch with MeshBuilder (flat-shaded triangles,
// material-tagged) so the vertical slice needs no external assets. A tiny
// deterministic LCG replaces RNG so every generator produces identical
// geometry on every machine / run (important for physics hits and saves).

#include "assets/meshes/ProceduralMesh.hpp"

#include "core/logging/Logger.hpp"

#include <algorithm>
#include <cmath>

namespace glyphfall::assets {
namespace {

// Deterministic LCG (same constants as MSVC rand / Numerical Recipes).
class Rng {
public:
  explicit Rng(uint32_t seed = 0x1DF3CU) : m_state(seed ? seed : 1u) {}

  float NextFloat() {
    m_state = m_state * 1664525u + 1013904223u;
    return static_cast<float>((m_state >> 8) & 0xFFFFFFu) / 16777216.0f; // [0,1)
  }
  float Range(float lo, float hi) { return lo + (hi - lo) * NextFloat(); }
  int RangeInt(int lo, int hi) { return lo + static_cast<int>(NextFloat() * static_cast<uint32_t>(hi - lo + 1)); }
  bool Chance(float p) { return NextFloat() < p; }

private:
  uint32_t m_state;
};

constexpr float kPi = 3.14159265358979323846f;

glm::vec3 RingPoint(float radius, float angle, float y) {
  return {radius * std::cos(angle), y, radius * std::sin(angle)};
}

// Side wall of a cylinder/ring prism between two height levels. `y0` -> `y1`.
// Capless: caller adds caps or stacks another generator. UV.x wraps around,
// UV.y follows height.
void AddCylinderSide(MeshBuilder& b, float radius, int segments, float y0,
                     float y1, MaterialId material, float topRadiusScale = 1.0f,
                     const glm::vec2& uvScale = {1.0f, 1.0f}) {
  const float step = (2.0f * kPi) / static_cast<float>(segments);
  for (int i = 0; i < segments; ++i) {
    const float a0 = step * static_cast<float>(i);
    const float a1 = step * static_cast<float>(i + 1);
    const glm::vec3 p00 = RingPoint(radius, a0, y0);
    const glm::vec3 p10 = RingPoint(radius, a1, y0);
    const glm::vec3 p01 = RingPoint(radius * topRadiusScale, a0, y1);
    const glm::vec3 p11 = RingPoint(radius * topRadiusScale, a1, y1);
    // Per-triangle normals derived from winding. Vertex order (p00, p01, p11,
    // p10) makes cross(b-a, c-a) point OUTWARD from the cylinder axis — the
    // previous (p00, p10, p11, p01) order produced inward normals, which made
    // every tower/pillar invisible under backface culling and lit them black.
    // UVs intentionally left at 0 for stone; ASCII pass derives surface
    // detail from world position. `uvScale` still tunes tiling for water.
    (void)uvScale;
    b.AddQuad(p00, p01, p11, p10, material);
  }
}

// Flat cap disc at height y (normal up if up=true).
void AddDiscCap(MeshBuilder& b, float radius, int segments, float y,
                MaterialId material, bool up = true) {
  const float step = (2.0f * kPi) / static_cast<float>(segments);
  const glm::vec3 center{0.0f, y, 0.0f};
  for (int i = 0; i < segments; ++i) {
    const float a0 = step * static_cast<float>(i);
    const float a1 = step * static_cast<float>(i + 1);
    const glm::vec3 p0 = RingPoint(radius, a0, y);
    const glm::vec3 p1 = RingPoint(radius, a1, y);
    if (up) {
      b.AddTriangle(center, p1, p0, material);
    } else {
      b.AddTriangle(center, p0, p1, material);
    }
  }
}

// Axis-aligned box, optionally sheared around X for ruined looks.
void AddBox(MeshBuilder& b, const glm::vec3& center, const glm::vec3& half,
            MaterialId material, float tiltZ = 0.0f) {
  auto xf = [&](const glm::vec3& local) {
    glm::vec3 v = local;
    if (tiltZ != 0.0f) {
      const float c = std::cos(tiltZ), s = std::sin(tiltZ);
      v = {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
    }
    return v + center;
  };
  const glm::vec3 p[8] = {{-1,-1,-1},{ 1,-1,-1},{ 1,-1, 1},{-1,-1, 1},
                          {-1, 1,-1},{ 1, 1,-1},{ 1, 1, 1},{-1, 1, 1}};
  glm::vec3 c[8];
  for (int i = 0; i < 8; ++i) c[i] = xf(glm::vec3{p[i].x * half.x, p[i].y * half.y, p[i].z * half.z});
  // Faces wound so cross(b-a, c-a) points OUTWARD (toward the camera side):
  // bottom, top, -z, +z, -x, +x. The old order produced inward normals — the
  // box was culled from outside and lit from inside.
  const int faces[6][4] = {{1,2,3,0},{7,6,5,4},{5,6,2,1},{7,4,0,3},{6,7,3,2},{4,5,1,0}};
  for (const auto& f : faces) b.AddQuad(c[f[0]], c[f[1]], c[f[2]], c[f[3]], material);
}

// A low moss tuft: two crossed quads (billboard-ish), both faces emitted by
// flipping the winding, so it reads from either side.
void AddTuft(MeshBuilder& b, const glm::vec3& base, float size, float yaw, Rng& rng) {
  const glm::vec3 right{std::cos(yaw), 0.0f, std::sin(yaw)};
  const glm::vec3 fwd{-std::sin(yaw), 0.0f, std::cos(yaw)};
  const glm::vec3 up{0.0f, 1.0f, 0.0f};
  const float h = size * rng.Range(0.8f, 1.4f);
  for (int k = 0; k < 2; ++k) {
    const glm::vec3 axis = (k == 0) ? right : fwd;
    const glm::vec3 a = base - axis * size;
    const glm::vec3 c = base + axis * size;
    const glm::vec3 t1 = a + up * h;
    const glm::vec3 t2 = c + up * h * rng.Range(0.6f, 1.0f);
    b.AddTriangle(a, c, t2, MaterialId::Moss);
    b.AddTriangle(a, t2, t1, MaterialId::Moss);
    b.AddTriangle(c, a, t1, MaterialId::Moss);
    b.AddTriangle(t2, c, t1, MaterialId::Moss);
  }
}

} // namespace

Mesh MakeArenaFloor(float radius, int segments) {
  radius = std::max(4.0f, radius);
  segments = std::clamp(segments, 12, 48);
  Rng rng(0xA11E0u);
  MeshBuilder b;

  // Inner disc: ring of triangles from a center vertex with radial jitter.
  const float step = (2.0f * kPi) / static_cast<float>(segments);
  const int rings = 4;
  for (int r = 0; r < rings; ++r) {
    const float r0 = radius * static_cast<float>(r) / static_cast<float>(rings);
    const float r1 = radius * static_cast<float>(r + 1) / static_cast<float>(rings);
    for (int s = 0; s < segments; ++s) {
      const float a0 = step * static_cast<float>(s);
      const float a1 = step * static_cast<float>(s + 1);
      const float h0 = (r == 0) ? 0.0f : rng.Range(-0.08f, 0.08f) * radius * 0.05f;
      const float h1 = rng.Range(-0.08f, 0.08f) * radius * 0.05f;
      const glm::vec3 p00 = RingPoint(r0, a0, h0);
      const glm::vec3 p10 = RingPoint(r0, a1, h0);
      const glm::vec3 p01 = RingPoint(r1, a0, h1);
      const glm::vec3 p11 = RingPoint(r1, a1, h1);
      // Winding chosen so cross(b-a, c-a) points +Y (up toward the camera);
      // the reversed order made the whole floor face down and get culled.
      if (r > 0) b.AddTriangle(p00, p10, p11, MaterialId::Ground);
      if (r > 0) b.AddTriangle(p00, p11, p01, MaterialId::Ground);
    }
  }
  // Center fan (r == 0) needs a single apex vertex.
  {
    const float h0 = 0.0f;
    for (int s = 0; s < segments; ++s) {
      const float a0 = step * static_cast<float>(s);
      const float a1 = step * static_cast<float>(s + 1);
      const float r1 = radius / static_cast<float>(rings);
      const glm::vec3 p01 = RingPoint(r1, a0, 0.0f);
      const glm::vec3 p11 = RingPoint(r1, a1, 0.0f);
      b.AddTriangle({0.0f, h0, 0.0f}, p11, p01, MaterialId::Ground);
    }
  }

  // Kerb stones around the rim.
  for (int s = 0; s < segments; ++s) {
    const float a = step * (static_cast<float>(s) + 0.5f);
    const glm::vec3 pos = RingPoint(radius + 0.4f, a, 0.0f);
    const float hgt = rng.Range(0.25f, 0.45f);
    AddBox(b, pos + glm::vec3{0.0f, hgt, 0.0f},
           {radius * step * 0.45f, hgt, 0.35f}, MaterialId::Stone,
           rng.Range(-0.06f, 0.06f));
  }

  // Moss near the rim between kerb stones.
  for (int t = 0; t < segments / 2; ++t) {
    const float a = rng.Range(0.0f, 2.0f * kPi);
    const float rr = radius * rng.Range(0.55f, 0.95f);
    AddTuft(b, RingPoint(rr, a, 0.02f), rng.Range(0.18f, 0.35f), rng.Range(0.0f, kPi), rng);
  }

  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Arena floor r=%.1f tris=%u verts=%u", radius, m.TriangleCount(), (uint32_t)m.Vertices.size());
  return m;
}

Mesh MakeTower(float radius, float height) {
  radius = std::max(1.0f, radius);
  height = std::max(3.0f, height);
  Rng rng(0x70F05Du);
  const int sides = 8;
  MeshBuilder b;

  // Stone drum in 3 stacked bands; lower band gets moss material for the
  // stone/moss contrast the render pass relies on.
  const int bands = 3;
  const float bandH = height / static_cast<float>(bands);
  for (int band = 0; band < bands; ++band) {
    const float y0 = bandH * static_cast<float>(band);
    const float y1 = y0 + bandH;
    AddCylinderSide(b, radius, sides, y0, y1,
                    band == 0 ? MaterialId::Moss : MaterialId::Stone,
                    band == 0 ? 0.96f : 0.98f);
  }

  // Slightly wider crenellation ring.
  const float yTop = height;
  AddCylinderSide(b, radius * 1.12f, sides, yTop - 0.15f, yTop + 0.55f, MaterialId::Stone);

  // Merlons: skip some deterministically for a ruined silhouette.
  const int merlons = sides * 2;
  for (int i = 0; i < merlons; ++i) {
    if (rng.Chance(0.3f)) continue; // broken gap
    const float a = (2.0f * kPi / static_cast<float>(merlons)) * static_cast<float>(i) + 0.1f;
    const glm::vec3 pos = RingPoint(radius * 1.12f, a, yTop + 0.55f);
    const float hgt = rng.Chance(0.25f) ? rng.Range(0.2f, 0.4f) : rng.Range(0.6f, 0.85f);
    AddBox(b, pos + glm::vec3{0.0f, hgt * 0.5f, 0.0f}, {0.28f, hgt * 0.5f, 0.22f},
           MaterialId::Stone, rng.Range(-0.08f, 0.08f));
  }

  // Dark doorway cut: just an inset box face so the ASCII pass reads depth.
  {
    const glm::vec3 door{0.0f, 1.1f, radius * 0.98f};
    AddBox(b, door, {0.55f, 1.1f, 0.15f}, MaterialId::Stone);
  }

  // Moss tufts clinging to the base.
  for (int t = 0; t < 14; ++t) {
    const float a = rng.Range(0.0f, 2.0f * kPi);
    AddTuft(b, RingPoint(radius * 1.05f, a, 0.02f), rng.Range(0.2f, 0.4f), rng.Range(0.0f, kPi), rng);
  }

  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Tower r=%.1f h=%.1f tris=%u", radius, height, m.TriangleCount());
  return m;
}

Mesh MakeRuinPillar(float radius, float height) {
  radius = std::max(0.2f, radius);
  height = std::max(0.5f, height);
  Rng rng(0x911A1u);
  MeshBuilder b;

  // Jagged broken top: vary segment heights around the rim.
  const int sides = 7;
  const float step = (2.0f * kPi) / static_cast<float>(sides);
  std::vector<float> topY(static_cast<size_t>(sides));
  for (auto& y : topY) y = height * rng.Range(0.65f, 1.0f);

  for (int i = 0; i < sides; ++i) {
    const int j = (i + 1) % sides;
    const float a0 = step * static_cast<float>(i);
    const float a1 = step * static_cast<float>(i + 1);
    const glm::vec3 p00 = RingPoint(radius, a0, 0.0f);
    const glm::vec3 p10 = RingPoint(radius, a1, 0.0f);
    const glm::vec3 p01 = RingPoint(radius, a0, topY[static_cast<size_t>(i)]);
    const glm::vec3 p11 = RingPoint(radius, a1, topY[static_cast<size_t>(j)]);
    // Outward-facing winding (same convention as AddCylinderSide).
    b.AddTriangle(p00, p01, p11, MaterialId::Stone);
    b.AddTriangle(p00, p11, p10, MaterialId::Stone);
    // Sloped cap triangle between the two ragged tops (approximate break).
    const glm::vec3 mid{(p01.x + p11.x) * 0.5f * 0.7f,
                        std::max(topY[static_cast<size_t>(i)], topY[static_cast<size_t>(j)]) + 0.08f,
                        (p01.z + p11.z) * 0.5f * 0.7f};
    b.AddTriangle(p01, p11, mid, MaterialId::Stone);
  }
  AddDiscCap(b, radius, sides, 0.0f, MaterialId::Stone, false);

  // Moss creeping up one side.
  for (int t = 0; t < 5; ++t) {
    const float a = rng.Range(0.0f, 2.0f * kPi);
    AddTuft(b, RingPoint(radius * 1.1f, a, 0.02f), rng.Range(0.15f, 0.3f), rng.Range(0.0f, kPi), rng);
  }

  Mesh m = std::move(b).Finish();
  GF_LOG_DEBUG("Mesh", "Ruin pillar tris=%u", m.TriangleCount());
  return m;
}

Mesh MakeWaterPlane(float extent, int subdivisions) {
  extent = std::max(2.0f, extent);
  subdivisions = std::clamp(subdivisions, 2, 32);
  MeshBuilder b;
  const float half = extent * 0.5f;
  const float cell = extent / static_cast<float>(subdivisions);
  Rng rng(0x4A7E5u);
  (void)rng;
  for (int z = 0; z < subdivisions; ++z) {
    for (int x = 0; x < subdivisions; ++x) {
      const float x0 = -half + cell * static_cast<float>(x);
      const float x1 = x0 + cell;
      const float z0 = -half + cell * static_cast<float>(z);
      const float z1 = z0 + cell;
      b.AddQuad({x0, 0.0f, z0}, {x0, 0.0f, z1}, {x1, 0.0f, z1}, {x1, 0.0f, z0},
                MaterialId::Water, {0.0f, 1.0f, 0.0f});
    }
  }
  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Water plane %.0fx%.0f tris=%u", extent, extent, m.TriangleCount());
  return m;
}

Mesh MakeMannequin(float height) {
  height = std::max(0.8f, height);
  const float s = height / 1.8f; // scale factor around a 1.8 m reference
  MeshBuilder b;

  // Torso: tapered box (shoulders wider than hips).
  {
    const float hip = 0.95f * s, shoulder = 1.45f * s;
    const glm::vec3 c{0.0f, (hip + shoulder) * 0.5f, 0.0f};
    const glm::vec3 half{0.26f * s, (shoulder - hip) * 0.5f, 0.14f * s};
    AddBox(b, c, half, MaterialId::Flesh);
  }
  // Head.
  AddBox(b, {0.0f, 1.62f * s, 0.0f}, {0.12f * s, 0.14f * s, 0.12f * s}, MaterialId::Flesh);
  // Arms (slightly out from the body).
  for (float side : {-1.0f, 1.0f}) {
    AddBox(b, {side * 0.38f * s, 1.2f * s, 0.0f}, {0.07f * s, 0.32f * s, 0.07f * s}, MaterialId::Flesh);
  }
  // Legs.
  for (float side : {-1.0f, 1.0f}) {
    AddBox(b, {side * 0.14f * s, 0.47f * s, 0.0f}, {0.09f * s, 0.47f * s, 0.09f * s}, MaterialId::Flesh);
  }
  // Shoulder plates: Metal accents so the ASCII pass can flash on parry.
  for (float side : {-1.0f, 1.0f}) {
    AddBox(b, {side * 0.34f * s, 1.5f * s, 0.0f}, {0.10f * s, 0.05f * s, 0.12f * s}, MaterialId::Metal);
  }

  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Mannequin h=%.2f tris=%u", height, m.TriangleCount());
  return m;
}

Mesh MakeBonfire() {
  MeshBuilder b;
  Rng rng(0x80FU);
  // Stone ring.
  const int stones = 9;
  for (int i = 0; i < stones; ++i) {
    const float a = (2.0f * kPi / static_cast<float>(stones)) * static_cast<float>(i);
    const glm::vec3 pos = RingPoint(0.65f, a, 0.0f);
    const float hgt = rng.Range(0.12f, 0.2f);
    AddBox(b, pos + glm::vec3{0.0f, hgt * 0.5f, 0.0f}, {0.16f, hgt, 0.12f},
           MaterialId::Stone, rng.Range(-0.15f, 0.15f));
  }
  // Crossed logs leaning into a point (bonfire silhouette).
  for (int i = 0; i < 4; ++i) {
    const float a = (kPi * 0.5f) * static_cast<float>(i) + 0.3f;
    const glm::vec3 dir{std::cos(a), 0.0f, std::sin(a)};
    const glm::vec3 base{dir.x * 0.35f, 0.02f, dir.z * 0.35f};
    const glm::vec3 tip{0.0f, 0.75f, 0.0f};
    const glm::vec3 side{-dir.z, 0.0f, dir.x};
    const glm::vec3 mid{(base.x + tip.x) * 0.5f, (base.y + tip.y) * 0.5f, (base.z + tip.z) * 0.5f};
    const glm::vec3 w{side.x * 0.05f, 0.0f, side.z * 0.05f};
    // Two triangles forming a log quad (base-left, base-right, tip-right, tip-left).
    b.AddTriangle(mid - w, mid + w, tip + w * 0.4f, MaterialId::Wood);
    b.AddTriangle(mid - w, tip + w * 0.4f, tip - w * 0.4f, MaterialId::Wood);
  }
  // Embers core (Magic so it glows in the ASCII pass).
  AddBox(b, {0.0f, 0.18f, 0.0f}, {0.10f, 0.10f, 0.10f}, MaterialId::Magic);

  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Bonfire tris=%u", m.TriangleCount());
  return m;
}

Mesh MakeColumn(float radius, float height) {
  radius = std::max(0.15f, radius);
  height = std::max(0.5f, height);
  MeshBuilder b;
  const int sides = 8;
  AddCylinderSide(b, radius, sides, 0.15f, height - 0.15f, MaterialId::Stone);
  AddDiscCap(b, radius, sides, 0.15f, MaterialId::Stone, false);
  AddDiscCap(b, radius, sides, height - 0.15f, MaterialId::Stone, true);
  // Base and capital slabs.
  AddBox(b, {0.0f, 0.075f, 0.0f}, {radius * 1.5f, 0.075f, radius * 1.5f}, MaterialId::Stone);
  AddBox(b, {0.0f, height - 0.075f, 0.0f}, {radius * 1.45f, 0.075f, radius * 1.45f}, MaterialId::Stone);
  Mesh m = std::move(b).Finish();
  GF_LOG_DEBUG("Mesh", "Column tris=%u", m.TriangleCount());
  return m;
}

Mesh MakeMossPatch(float radius, int tufts) {
  radius = std::max(0.5f, radius);
  tufts = std::clamp(tufts, 1, 64);
  Rng rng(0x3055u);
  MeshBuilder b;
  for (int t = 0; t < tufts; ++t) {
    const float a = rng.Range(0.0f, 2.0f * kPi);
    const float rr = radius * std::sqrt(rng.NextFloat()); // uniform in disc
    AddTuft(b, RingPoint(rr, a, 0.0f), rng.Range(0.2f, 0.45f), rng.Range(0.0f, kPi), rng);
  }
  Mesh m = std::move(b).Finish();
  GF_LOG_DEBUG("Mesh", "Moss patch r=%.1f tufts=%u tris=%u", radius, (uint32_t)tufts, m.TriangleCount());
  return m;
}

// Magic rune ring: a flat annulus of glowing dash segments on the XZ plane
// (material = Magic). Dashes have gaps and slight radius jitter so the ring
// reads as an arcane circle rather than a solid band. `y` lifts it above the
// floor to avoid z-fighting.
Mesh MakeRuneRing(float radius, int dashes, float y, float width) {
  MeshBuilder b;
  Rng rng(0x4D0A5u);
  const int n = std::max(6, dashes);
  const float step = 6.2831853f / static_cast<float>(n);
  const float fill = 0.55f; // fraction of each step occupied by a dash
  for (int i = 0; i < n; ++i) {
    const float a0 = static_cast<float>(i) * step;
    const float a1 = a0 + step * fill;
    const float jitter = (rng.NextFloat() - 0.5f) * 0.12f;
    const float rIn = radius - width * 0.5f + jitter;
    const float rOut = radius + width * 0.5f + jitter;
    const glm::vec3 p0{std::cos(a0) * rIn, y, std::sin(a0) * rIn};
    const glm::vec3 p1{std::cos(a0) * rOut, y, std::sin(a0) * rOut};
    const glm::vec3 p2{std::cos(a1) * rOut, y, std::sin(a1) * rOut};
    const glm::vec3 p3{std::cos(a1) * rIn, y, std::sin(a1) * rIn};
    b.AddQuad(p0, p1, p2, p3, MaterialId::Magic, {0.0f, 1.0f, 0.0f});
  }
  Mesh m = std::move(b).Finish();
  GF_LOG_INFO("Mesh", "Rune ring r=%.1f dashes=%d tris=%u", radius, n, m.TriangleCount());
  return m;
}

} // namespace glyphfall::assets
