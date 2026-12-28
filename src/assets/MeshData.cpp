// MeshData.cpp — out-of-line Mesh helpers (bounds) and MeshBuilder.
#include "assets/MeshData.hpp"

#include <limits>

namespace glyphfall::assets {

glm::vec3 Mesh::MinBounds() const {
  glm::vec3 min = glm::vec3(std::numeric_limits<float>::max());
  for (const MeshVertex& v : Vertices) {
    min = glm::min(min, v.Position);
  }
  return min;
}

glm::vec3 Mesh::MaxBounds() const {
  glm::vec3 max = glm::vec3(std::numeric_limits<float>::lowest());
  for (const MeshVertex& v : Vertices) {
    max = glm::max(max, v.Position);
  }
  return max;
}

glm::vec3 Mesh::Extents() const { return MaxBounds() - MinBounds(); }

glm::vec3 Mesh::Center() const { return (MinBounds() + MaxBounds()) * 0.5f; }

void MeshBuilder::AddTriangle(const glm::vec3& a, const glm::vec3& b,
                              const glm::vec3& c, MaterialId material,
                              const glm::vec2& uvA, const glm::vec2& uvB,
                              const glm::vec2& uvC, const glm::vec3& normal) {
  glm::vec3 n = normal;
  if (glm::dot(n, n) < 1e-12f) {
    n = glm::normalize(glm::cross(b - a, c - a));
  }
  const uint32_t base = static_cast<uint32_t>(m_mesh.Vertices.size());
  m_mesh.Vertices.push_back({a, n, uvA, material});
  m_mesh.Vertices.push_back({b, n, uvB, material});
  m_mesh.Vertices.push_back({c, n, uvC, material});
  m_mesh.Indices.insert(m_mesh.Indices.end(), {base, base + 1u, base + 2u});
}

void MeshBuilder::AddQuad(const glm::vec3& a, const glm::vec3& b,
                          const glm::vec3& c, const glm::vec3& d,
                          MaterialId material, const glm::vec3& normal) {
  AddTriangle(a, b, c, material, {0, 0}, {1, 0}, {1, 1}, normal);
  AddTriangle(a, c, d, material, {0, 0}, {1, 1}, {0, 1}, normal);
}

Mesh MeshBuilder::Finish() && { return std::move(m_mesh); }

} // namespace glyphfall::assets
