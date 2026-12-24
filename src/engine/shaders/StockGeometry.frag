#version 450
layout(constant_id=0) const uint width = 512;
layout(location=0) flat in uint eye;
layout(location=1) in vec3 viewPosition;
layout(location=2) flat in uint identity;
layout(location=3) in vec3 viewNormal;
layout(location=4) in vec4 current;
layout(location=5) in vec4 previous;
layout(location=6) flat in vec4 motionParams;
layout(location=0) out vec4 outColor;
layout(location=1) out vec2 velocity;
void main() {
    vec3 n = cross(dFdx(viewPosition), dFdy(viewPosition));
    if (dot(viewNormal,viewNormal)>1e-10) n = viewNormal;
    float light = abs(dot(n, vec3(0.4, 0.48, 0.78))) * inversesqrt(max(dot(n,n), 1e-24));
    if (uint(gl_FragCoord.x) / width != eye) discard;
    // Screen velocity in the eye's coordinates, not in atlas coordinates.
    velocity = vec2(0);
    if (previous.w>1e-6 && current.w>1e-6)
        velocity = 0.5 * motionParams.xy * (current.xy/current.w - previous.xy/previous.w) - motionParams.zw;
    // Diagnostic colors identify surfaces. This is not the game's material shader.
    outColor = vec4((0.35 + 0.65*light) * (0.5 + 0.5*unpackUnorm4x8(identity).rgb), 1);
}
