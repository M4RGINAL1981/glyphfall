// scene.vert — low-poly geometry pass vertex stage.
// Interleaved MeshVertex layout (36 bytes): pos(12) normal(12) uv(8) matId(4).
#version 450

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in float inMat;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) flat out float outMat;

layout(set = 0, binding = 0) uniform SceneUBO {
  mat4 viewProj;
  vec4 cameraPos;      // xyz = world position, w = unused
  vec4 lightDir;       // xyz = direction TO the light (normalized)
  vec4 lightColor;     // rgb intensity, w = ambient intensity
  float time;
  float pad0, pad1, pad2;
  mat4 mirrorViewProj;  // mirrored camera matrix for planar water reflections
} ubo;

void main() {
  outWorldPos = inPos;
  outNormal   = inNormal;
  outUV       = inUV;
  outMat      = inMat;
  gl_Position = ubo.viewProj * vec4(inPos, 1.0);
}
