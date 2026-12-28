// ProceduralMesh.hpp — deterministic low-poly geometry generators.
//
// Every generator returns a ready-to-upload `Mesh` (flat-shaded, material
// tagged) so the vertical slice runs with zero external assets. Generators
// are deliberately cheap: a handful of hundreds of triangles each.
#pragma once

#include "assets/MeshData.hpp"

#include <glm/glm.hpp>

namespace glyphfall::assets {

// Arena floor: an uneven disc of Ground material with a subtle radial
// height variation, plus a ring of stone kerb stones around the rim.
// `radius` in meters, `segments` around the rim (clamped to [12, 48]).
Mesh MakeArenaFloor(float radius = 24.0f, int segments = 32);

// Ruined tower: octagonal stone drum with broken crenellations on top and
// moss patches on the lower band. Height ~ `height` meters.
Mesh MakeTower(float radius = 3.0f, float height = 10.0f);

// A single collapsed ruin pillar (short stone cylinder with a tilted cap).
Mesh MakeRuinPillar(float radius = 0.6f, float height = 2.2f);

// Water plane: flat quad at y=0 sized `extent`, subdivided lightly so the
// reflection pass can do per-vertex ripples. Material = Water.
Mesh MakeWaterPlane(float extent = 60.0f, int subdivisions = 8);

// Low-poly humanoid silhouette used for the player and the dummy enemy:
// capsule torso, head cube, stub limbs. `height` total meters, material Flesh.
Mesh MakeMannequin(float height = 1.8f);

// Bonfire: ring of stones + crossed wooden logs. Material Wood/Stone.
Mesh MakeBonfire();

// Simple straight stone column (clean, for portals/gates).
Mesh MakeColumn(float radius = 0.5f, float height = 3.0f);

// A mossy grass tuft patch: crossed quads tinted Moss, placed around origin.
Mesh MakeMossPatch(float radius = 2.0f, int tufts = 12);

// Magic rune ring: flat annulus of glowing dashes (Magic material) lying on
// the XZ plane at height `y`, centred on the origin. `dashes` is the segment
// count (clamped to >= 6), `width` the band thickness in meters.
Mesh MakeRuneRing(float radius = 5.0f, int dashes = 24, float y = 0.06f, float width = 0.6f);

} // namespace glyphfall::assets
