#version 450
layout(set = 1, binding = 17) uniform sampler2D occlusion[12];
layout(location = 0) out vec4 color;
void main() { color = texture(occlusion[11], vec2(0.5)); }
