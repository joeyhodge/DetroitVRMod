#version 450
#ifdef BATCH
layout(location=0) in vec4 tint;
layout(location=1) in vec4 cpos;
layout(location=2) in vec4 coverage;
#else
layout(location=0) in vec4 cpos;
#endif
layout(location=0) out vec2 depthLookup;
void main() {
    depthLookup = cpos.xy / cpos.w;
#ifdef BATCH
    depthLookup += tint.xy * coverage.xy;
#endif
}
