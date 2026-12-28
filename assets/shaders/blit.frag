#version 450
// Fullscreen blit of the HDR offscreen target to the swapchain image.
// Placeholder path until the material-aware ASCII pass takes over presentation.
layout(set = 0, binding = 0) uniform sampler2D uScene;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = vec4(texture(uScene, inUV).rgb, 1.0);
}
