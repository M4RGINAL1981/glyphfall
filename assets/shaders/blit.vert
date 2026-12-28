#version 450
// Fullscreen-triangle vertex shader for the HDR -> swapchain presentation blit.
// Emits one oversized triangle (covers the viewport with 3 vertices, no buffer).
layout(location = 0) out vec2 outUV;

const vec2 kPositions[3] = vec2[3](
    vec2(-1.0, -1.0),
    vec2( 3.0, -1.0),
    vec2(-1.0,  3.0)
);

void main() {
    vec2 pos = kPositions[gl_VertexIndex];
    gl_Position = vec4(pos, 0.0, 1.0);
    // Vulkan NDC +y is up, but image row 0 is the top edge, so the sampled
    // V coordinate must be flipped to keep the blit upright.
    outUV = vec2(pos.x * 0.5 + 0.5, 0.5 - pos.y * 0.5);
}
