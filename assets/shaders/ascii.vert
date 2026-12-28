#version 450
// Fullscreen triangle strip generated from vertex index — no vertex buffer.
// Vulkan clip space: +y points down, so uv.y == 0 is the top of the screen.
layout(location = 0) out vec2 outUV;

void main() {
  vec2 uv = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
  outUV = uv;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
