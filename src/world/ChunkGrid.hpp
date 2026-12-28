// ChunkGrid.hpp — open-world chunk skeleton (Elden Ring style, vertical slice).
//
// The world is split into a square grid of ChunkGridSize-meter cells around the
// player. Each cell has a lifecycle (Unloaded -> Pending -> Loading -> Loaded),
// a deterministic content seed and a list of world props (tower/ruins/bonfire)
// generated from that seed. Streaming policy: chunks within `ActiveRadius` of
// the player are requested for load, the first ring beyond that stays Loaded but
// flagged Idle (kept for hysteresis), everything farther than `UnloadRadius`
// is Unloaded. The central chunk always hosts the bonfire (respawn point).
//
// This module is renderer-agnostic: it produces plain `assets::Mesh` objects via
// ProceduralMesh generators; ScenePass consumes them later. Determinism: the
// same player path through the world always yields the same prop layout.
#pragma once

#include "assets/MeshData.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

namespace glyphfall::world {

// Per-chunk lifecycle. Pending chunks are queued for streaming; Loading means
// meshes have been requested this frame; Loaded chunks are resident.
enum class ChunkState : uint8_t {
  Unloaded = 0,
  Pending  = 1,
  Loading  = 2,
  Loaded   = 3,
};

// A world prop placed inside a chunk.
struct WorldProp {
  enum class Kind : uint8_t {
    Tower,
    RuinPillar,
    Column,
    MossPatch,
    Rock,
    Bonfire,
  };

  Kind        kind{Kind::Rock};
  glm::vec3   position{0.0f};
  float       yawRadians{0.0f};
  float       scale{1.0f};
  uint32_t    meshIndex{0}; // index into Chunk::Meshes for this prop
};

// One grid cell: its bounds plus resident meshes/props (only valid in Loaded).
struct Chunk {
  int64_t     x{0};
  int64_t     z{0};
  uint32_t    seed{0};
  ChunkState  state{ChunkState::Unloaded};

  glm::vec2   centerWorld{0.0f};  // XZ center of the cell
  float       halfExtent{0.0f};   // ChunkGridSize / 2

  // Resident assets for this chunk. Meshes are flat-shaded `Mesh` in local
  // space; WorldProp.meshIndex points into this array. Cleared on unload.
  std::vector<assets::Mesh>    Meshes;
  std::vector<WorldProp>       Props;

  bool ContainsXZ(const glm::vec2& worldXZ) const {
    return glm::abs(worldXZ.x - centerWorld.x) <= halfExtent &&
           glm::abs(worldXZ.y - centerWorld.y) <= halfExtent;
  }
};

class ChunkGrid {
public:
  struct Config {
    float chunkGridSize = 48.0f;       // meters per cell edge
    int   activeRadius  = 2;           // cells around player kept Loading/Loaded
    int   unloadRadius  = 4;           // cells beyond this are Unloaded
    int   maxLoadsPerFrame = 2;        // streaming budget (chunks/frame)
  };

  explicit ChunkGrid(Config config = {});

  // Move the streamer's focus point (player XZ) and advance streaming: marks
  // pending chunks, loads up to `maxLoadsPerFrame` per call, unloads distant.
  // Returns how many chunks were loaded this call (useful for tests/smoke).
  int  Update(const glm::vec2& playerXZ);

  // Force-load everything inside a radius immediately (used by smoke tests).
  void LoadAround(const glm::vec2& center, int radius);

  // Chunk coordinates / queries.
  glm::ivec2 WorldToChunk(const glm::vec2& worldXZ) const;
  const Chunk* FindChunk(int64_t cx, int64_t cz) const;
  Chunk*       FindChunkMutable(int64_t cx, int64_t cz);

  // All resident (Loaded) chunks — for the renderer.
  std::vector<const Chunk*> LoadedChunks() const;

  // Bonfire / respawn: the center chunk (0,0) always contains a bonfire at its
  // center. Returns its world position; respawning teleports the player here.
  glm::vec3 BonfirePosition() const;

  // Simple prop broad-phase: every WorldProp with its owning chunk, so combat
  // can build hitboxes later. Static list refreshed on Update.
  const std::vector<const WorldProp*>& AllResidentProps() const { return m_residentProps; }

  // Deterministic RNG shared by generators, seeded per chunk.
  static uint32_t ChunkSeed(int64_t cx, int64_t cz) noexcept;

  // Stats for the debug HUD.
  int LoadedCount() const { return m_loadedCount; }
  int PendingCount() const { return m_pendingCount; }
  size_t TotalChunks() const { return m_chunks.size(); }

  const Config& GetConfig() const { return m_config; }

private:
  // Build meshes+props for one chunk deterministically from its seed.
  void BuildChunkContent(Chunk& chunk);
  void UnloadChunk(Chunk& chunk);
  void RefreshResidentPropCache();

  uint64_t ChunkKey(int64_t cx, int64_t cz) const noexcept;

  Config m_config;
  std::unordered_map<uint64_t, Chunk> m_chunks;
  std::deque<uint64_t> m_loadQueue;         // keys ordered by distance
  int  m_loadedCount{0};
  int  m_pendingCount{0};
  mutable std::vector<const WorldProp*> m_residentProps; // cache for combat
  glm::vec2 m_lastPlayerXZ{0.0f};
  bool m_hasFocus{false};
};

} // namespace glyphfall::world
