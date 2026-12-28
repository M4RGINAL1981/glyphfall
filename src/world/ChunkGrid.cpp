// ChunkGrid.cpp — implementation of the chunked world skeleton.
#include "world/ChunkGrid.hpp"

#include "assets/meshes/ProceduralMesh.hpp"

#include <algorithm>
#include <cmath>

namespace glyphfall::world {

namespace {

// SplitMix64 — small, fast, fully deterministic PRNG (used for prop layout).
struct SplitMix64 {
  uint64_t state;
  explicit SplitMix64(uint64_t s) : state(s) {}
  uint32_t Next() {
    state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<uint32_t>((z ^ (z >> 31)) >> 0);
  }
  float NextFloat(float lo, float hi) {
    constexpr float scale = 1.0f / 4294967296.0f; // 2^-32
    return lo + (hi - lo) * (static_cast<float>(Next()) * scale);
  }
  int NextInt(int lo, int hiExclusive) {
    if (hiExclusive <= lo) return lo;
    return lo + static_cast<int>(Next() % static_cast<uint32_t>(hiExclusive - lo));
  }
};

// Keep a safe margin inside the cell so props never poke into neighbors' lanes
// in ways that break the broad-phase assumption.
constexpr float kPropMargin = 2.0f;

} // namespace

ChunkGrid::ChunkGrid(Config config)
    : m_config(config) {
  if (m_config.chunkGridSize < 8.0f) m_config.chunkGridSize = 8.0f;
  if (m_config.activeRadius < 0) m_config.activeRadius = 0;
  if (m_config.unloadRadius < m_config.activeRadius) m_config.unloadRadius = m_config.activeRadius;
  if (m_config.maxLoadsPerFrame < 1) m_config.maxLoadsPerFrame = 1;
}

uint64_t ChunkGrid::ChunkKey(int64_t cx, int64_t cz) const noexcept {
  // Hash-friendly mix of two int32-ish coordinates into a 64-bit key.
  const uint64_t ux = static_cast<uint64_t>(static_cast<int32_t>(cx));
  const uint64_t uz = static_cast<uint64_t>(static_cast<int32_t>(cz));
  return (ux << 32) | (uz & 0xFFFFFFFFULL);
}

uint32_t ChunkGrid::ChunkSeed(int64_t cx, int64_t cz) noexcept {
  SplitMix64 rng(static_cast<uint64_t>(cx) * 0x1000193ULL ^
                 static_cast<uint64_t>(cz) * 0x4D6E12C7ULL ^ 0xC0FFEEULL);
  return rng.Next();
}

glm::ivec2 ChunkGrid::WorldToChunk(const glm::vec2& worldXZ) const {
  const float inv = 1.0f / m_config.chunkGridSize;
  return glm::ivec2{
      static_cast<int64_t>(std::floor(worldXZ.x * inv + 0.5f)),
      static_cast<int64_t>(std::floor(worldXZ.y * inv + 0.5f)),
  };
}

const Chunk* ChunkGrid::FindChunk(int64_t cx, int64_t cz) const {
  auto it = m_chunks.find(ChunkKey(cx, cz));
  return it == m_chunks.end() ? nullptr : &it->second;
}

Chunk* ChunkGrid::FindChunkMutable(int64_t cx, int64_t cz) {
  auto it = m_chunks.find(ChunkKey(cx, cz));
  return it == m_chunks.end() ? nullptr : &it->second;
}

std::vector<const Chunk*> ChunkGrid::LoadedChunks() const {
  std::vector<const Chunk*> out;
  out.reserve(m_loadedCount);
  for (const auto& [key, chunk] : m_chunks) {
    if (chunk.state == ChunkState::Loaded) out.push_back(&chunk);
  }
  return out;
}

glm::vec3 ChunkGrid::BonfirePosition() const {
  const Chunk* center = FindChunk(0, 0);
  if (center && center->state == ChunkState::Loaded) {
    for (const auto& prop : center->Props) {
      if (prop.kind == WorldProp::Kind::Bonfire) return prop.position;
    }
  }
  // Fallback before the center chunk is resident: world origin on the floor.
  return glm::vec3{0.0f, 0.0f, 0.0f};
}

void ChunkGrid::BuildChunkContent(Chunk& chunk) {
  chunk.centerWorld = glm::vec2{
      static_cast<float>(chunk.x) * m_config.chunkGridSize,
      static_cast<float>(chunk.z) * m_config.chunkGridSize,
  };
  chunk.halfExtent = m_config.chunkGridSize * 0.5f;
  chunk.Meshes.clear();
  chunk.Props.clear();

  SplitMix64 rng(chunk.seed);
  const float placeMin = -chunk.halfExtent + kPropMargin;
  const float placeMax =  chunk.halfExtent - kPropMargin;

  // The origin chunk always carries the bonfire at its center — the respawn
  // anchor. No other props compete for that spot.
  if (chunk.x == 0 && chunk.z == 0) {
    chunk.Meshes.push_back(assets::MakeBonfire());
    chunk.Props.push_back(WorldProp{
        WorldProp::Kind::Bonfire,
        glm::vec3{chunk.centerWorld.x, 0.0f, chunk.centerWorld.y},
        0.0f, 1.0f, static_cast<uint32_t>(chunk.Meshes.size() - 1)});
  }

  // Prop budget scales with the cell: 4..9 features per chunk.
  const int propBudget = rng.NextInt(4, 10);
  for (int i = 0; i < propBudget; ++i) {
    const float px = chunk.centerWorld.x + rng.NextFloat(placeMin, placeMax);
    const float pz = chunk.centerWorld.y + rng.NextFloat(placeMin, placeMax);
    const float yaw = rng.NextFloat(0.0f, 6.28318530718f);

    // Weighted kind selection: rocks and moss dominate, landmarks are rare.
    const int roll = rng.NextInt(0, 100);
    WorldProp::Kind kind;
    uint32_t meshIndex = 0;
    float scale = 1.0f;

    if (roll < 34) {
      kind = WorldProp::Kind::Rock; // reused: ruined pillar silhouette
      chunk.Meshes.push_back(assets::MakeRuinPillar());
      scale = rng.NextFloat(0.5f, 1.4f);
    } else if (roll < 58) {
      kind = WorldProp::Kind::MossPatch;
      chunk.Meshes.push_back(assets::MakeMossPatch(2.0f, 10));
      scale = rng.NextFloat(0.8f, 1.6f);
    } else if (roll < 74) {
      kind = WorldProp::Kind::Column;
      chunk.Meshes.push_back(assets::MakeColumn());
      scale = rng.NextFloat(0.7f, 1.3f);
    } else if (roll < 84) {
      kind = WorldProp::Kind::RuinPillar;
      chunk.Meshes.push_back(assets::MakeRuinPillar());
      scale = rng.NextFloat(0.8f, 1.8f);
    } else if (roll < 96) {
      kind = WorldProp::Kind::Tower;
      chunk.Meshes.push_back(assets::MakeTower());
      scale = rng.NextFloat(0.8f, 1.5f);
    } else {
      // Rare bonus bonfire — a lit cosmetic waypoint.
      kind = WorldProp::Kind::Bonfire;
      chunk.Meshes.push_back(assets::MakeBonfire());
      scale = 1.0f;
    }

    // Skip props that would collide with the origin bonfire spot.
    if (glm::length(glm::vec2{px, pz}) < 3.0f && kind != WorldProp::Kind::Bonfire) continue;

    chunk.Props.push_back(WorldProp{
        kind,
        glm::vec3{px, 0.0f, pz},
        yaw, scale, meshIndex == 0 ? static_cast<uint32_t>(chunk.Meshes.size() - 1) : meshIndex});
  }

  chunk.state = ChunkState::Loaded;
  ++m_loadedCount;
}

void ChunkGrid::UnloadChunk(Chunk& chunk) {
  if (chunk.state != ChunkState::Loaded) return;
  chunk.Meshes.clear();
  chunk.Props.clear();
  chunk.state = ChunkState::Unloaded;
  --m_loadedCount;
}

void ChunkGrid::RefreshResidentPropCache() {
  m_residentProps.clear();
  for (const auto& [key, chunk] : m_chunks) {
    if (chunk.state != ChunkState::Loaded) continue;
    for (const auto& prop : chunk.Props) m_residentProps.push_back(&prop);
  }
}

int ChunkGrid::Update(const glm::vec2& playerXZ) {
  m_lastPlayerXZ = playerXZ;
  m_hasFocus = true;
  m_pendingCount = 0;

  const glm::ivec2 focus = WorldToChunk(playerXZ);
  const float activeDist = static_cast<float>(m_config.activeRadius);
  const float unloadDist = static_cast<float>(m_config.unloadRadius);

  // 1) Mark missing chunks inside the active radius as Pending (and queue the
  //    ones not yet queued). Chunks beyond the unload radius are dropped.
  for (int64_t dz = -m_config.unloadRadius; dz <= m_config.unloadRadius; ++dz) {
    for (int64_t dx = -m_config.unloadRadius; dx <= m_config.unloadRadius; ++dx) {
      const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
      if (dist > unloadDist + 0.001f) continue;
      const int64_t cx = focus.x + dx;
      const int64_t cz = focus.y + dz;
      Chunk* chunk = FindChunkMutable(cx, cz);
      if (chunk == nullptr) {
        chunk = &m_chunks[ChunkKey(cx, cz)];
        chunk->x = cx;
        chunk->z = cz;
        chunk->seed = ChunkSeed(cx, cz);
        chunk->state = ChunkState::Unloaded;
      }
      if (dist <= activeDist + 0.001f &&
          chunk->state == ChunkState::Unloaded) {
        chunk->state = ChunkState::Pending;
        m_loadQueue.push_back(ChunkKey(cx, cz));
      } else if (dist > unloadDist + 0.001f &&
                 (chunk->state == ChunkState::Loaded || chunk->state == ChunkState::Pending)) {
        UnloadChunk(*chunk);
      }
      if (chunk->state == ChunkState::Pending) ++m_pendingCount;
    }
  }

  // 2) Re-sort the load queue by distance to focus so the nearest chunks win.
  std::sort(m_loadQueue.begin(), m_loadQueue.end(),
            [this, focus](uint64_t a, uint64_t b) {
              auto keyToCoord = [](uint64_t k) {
                return glm::ivec2{static_cast<int32_t>(k >> 32), static_cast<int32_t>(k & 0xFFFFFFFFULL)};
              };
              const glm::ivec2 ca = keyToCoord(a);
              const glm::ivec2 cb = keyToCoord(b);
              const float da = glm::length(glm::vec2{static_cast<float>(ca.x - focus.x),
                                                     static_cast<float>(ca.y - focus.y)});
              const float db = glm::length(glm::vec2{static_cast<float>(cb.x - focus.x),
                                                     static_cast<float>(cb.y - focus.y)});
              return da < db;
            });

  // 3) Stream a bounded number of chunks per frame.
  int loadsThisFrame = 0;
  while (!m_loadQueue.empty() && loadsThisFrame < m_config.maxLoadsPerFrame) {
    const uint64_t key = m_loadQueue.front();
    m_loadQueue.pop_front();
    auto it = m_chunks.find(key);
    if (it == m_chunks.end()) continue;
    Chunk& chunk = it->second;
    if (chunk.state != ChunkState::Pending) continue;
    chunk.state = ChunkState::Loading;
    BuildChunkContent(chunk);
    ++loadsThisFrame;
    if (m_pendingCount > 0) --m_pendingCount;
  }

  RefreshResidentPropCache();
  return loadsThisFrame;
}

void ChunkGrid::LoadAround(const glm::vec2& center, int radius) {
  const glm::ivec2 focus = WorldToChunk(center);
  for (int dz = -radius; dz <= radius; ++dz) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int64_t cx = focus.x + dx;
      const int64_t cz = focus.y + dz;
      Chunk* chunk = FindChunkMutable(cx, cz);
      if (chunk == nullptr) {
        chunk = &m_chunks[ChunkKey(cx, cz)];
        chunk->x = cx;
        chunk->z = cz;
        chunk->seed = ChunkSeed(cx, cz);
        chunk->state = ChunkState::Unloaded;
      }
      if (chunk->state != ChunkState::Loaded) BuildChunkContent(*chunk);
    }
  }
  RefreshResidentPropCache();
}

} // namespace glyphfall::world
