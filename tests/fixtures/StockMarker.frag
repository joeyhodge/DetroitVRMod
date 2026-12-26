#version 450
layout(location=0) in vec4 cpos;
layout(location=1) in vec2 tc;
layout(location=2) in vec4 color;
layout(location=0) out vec2 depthLookup;
void main() {
    // Export the coordinates the marker would use to look up scene depth.
    depthLookup = cpos.xy / cpos.w + tc * color.xy;
}
