// MeshLoader.hpp — minimal but complete .glb / .gltf loader for the
// Glyphfall vertical slice. No external dependencies: it parses the binary
// GLB container (magic/version/chunks), the JSON chunk with a small
// recursive-descent parser, POSITION/NORMAL/TEXCOORD_0 accessors and
// 16/32-bit indices, and merges every primitive of the first mesh into a
// single flat-shaded `Mesh`. .gltf files are supported when their buffers
// are embedded (base64 data URIs) or live next to the .gltf as relative
// files. Missing files and malformed assets never throw — they log and
// return false.
#pragma once

#include "assets/MeshData.hpp"

#include <string>

namespace glyphfall::assets {

struct MeshLoadResult {
  Mesh mesh;
  bool ok = false;
  // Non-empty when ok == false; describes why the load failed.
  std::string error;
  // True when the file was a .gltf whose buffers had to be resolved.
  bool wasExternalBuffers = false;
};

class MeshLoader {
public:
  // Loads `path` (any case extension .glb or .gltf). When fallback is not
  // empty and the file is missing/unreadable, the loader tries to build the
  // named procedural generator ("arena", "tower", "pillar", "water",
  // "mannequin", "bonfire", "column", "mosspot") instead.
  static MeshLoadResult Load(const std::string& path,
                             const std::string& fallback = std::string());

  // Low-poly policy: meshes above this triangle budget are accepted but
  // flagged in the log so hi-poly imports get caught early.
  static constexpr uint32_t kPolyBudget = 30000;

private:
  // The procedural fallback generator (TryFallback) lives in the .cpp's
  // anonymous namespace; members resolve it by unqualified lookup.
};

} // namespace glyphfall::assets
