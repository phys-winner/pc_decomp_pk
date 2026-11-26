#version 450
// Present pass of the Vulkan backend: the back buffer, opaque.
layout(binding = 0) uniform sampler2D bb;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
void main() { color = vec4(texture(bb, uv).rgb, 1.0); }
