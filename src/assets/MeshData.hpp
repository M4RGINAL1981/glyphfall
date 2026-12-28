// MeshData.hpp — CPU-side mesh representation shared by the procedural mesh
// generators, the .glb/.gltf loader and the Vulkan render layer.
//
// Everything in Glyphfall is LOW-POLY by design: vertices are flat-shaded
// (face normals duplicated per triangle) and carry a MaterialId so the
// material-aware ASCII pass can pick glyph sets, colors and effects per
// surface class (stone / moss / water / magic / ...).
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace glyphfall::assets {

// Surface classes understood by the ASCII pass. Order is stable — the
// material-id texture in ScenePass stores these values directly.
enum class MaterialId : uint32_t {
  Stone  = 0, // tower, ruins, pillars, rock
  Moss   = 1, // mossy patches, grass tufts
  Water  = 2, // reflective water plane
  Magic  = 3, // emissive FX: beams, rings, glyph glows
  Metal  = 4, // weapons, dummy armor plates
  Wood   = 5, // planks, bonfire logs
  Flesh  = 6, // enemy / mannequin silhouette
  Ground = 7, // terrain floor
  Ember  = 8, // fire sparks / cinders (particles)
  Count  = 9
};

struct MeshVertex {
  glm::vec3 Position{0.0f, 0.0f, 0.0f};
  glm::vec3 Normal{0.0f, 1.0f, 0.0f};
  glm::vec2 UV{0.0f, 0.0f};
  MaterialId Material{MaterialId::Stone};
};

// Simple non-interleaved mesh: vertex list + 32-bit index list.
struct Mesh {
  std::vector<MeshVertex> Vertices;
  std::vector<uint32_t>   Indices;

  bool Empty() const { return Vertices.empty() || Indices.empty(); }
  uint32_t TriangleCount() const { return static_cast<uint32_t>(Indices.size()) / 3u; }

  void Clear() {
    Vertices.clear();
    Indices.clear();
  }

  // Axis-aligned bounds computed over all vertices. Valid for non-empty meshes.
  glm::vec3 MinBounds() const;
  glm::vec3 MaxBounds() const;
  glm::vec3 Extents() const; // (max - min)
  glm::vec3 Center() const;
};

// Small helper that accumulates triangles and expands them into flat-shaded
// vertices (face normal duplicated per corner). Used by every generator in
// ProceduralMesh and by the glTF loader fallback paths.
class MeshBuilder {
public:
  // Append one flat-shaded triangle. `normal` is optional; when it has zero
  // length the face normal is derived from the winding (CCW = front).
  void AddTriangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c,
                   MaterialId material, const glm::vec2& uvA = {0, 0},
                   const glm::vec2& uvB = {0, 0}, const glm::vec2& uvC = {0, 0},
                   const glm::vec3& normal = {0.0f, 0.0f, 0.0f});

  // Convenience: two triangles (a-b-c, a-c-d) forming a quad in CCW order.
  void AddQuad(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c,
               const glm::vec3& d, MaterialId material,
               const glm::vec3& normal = {0.0f, 0.0f, 0.0f});

  Mesh Finish() &&;
  const Mesh& GetMesh() const { return m_mesh; }
  size_t VertexCount() const { return m_mesh.Vertices.size(); }

private:
  Mesh m_mesh;
};

} // namespace glyphfall::assets
