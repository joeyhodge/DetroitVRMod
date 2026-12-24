#version 450
// Position fetch for the captured rigid/deformed readers, with the original
// B52 row resolved per draw. Keep indexing independent of the eye instance.
layout(std430, binding=0) readonly buffer Matrices { mat4 field[]; };
layout(std430, binding=1) readonly buffer Vertices { float position[]; };
layout(std430, binding=2) readonly buffer Tangents { int packed[]; };
layout(std430, binding=3) readonly buffer Previous { float prevPosition[]; };
// Only the per-pass scalars and clipping plane are shared. The desktop
// projection in B53 is not an eye projection.
layout(std140, binding=4) uniform Pass {
    layout(offset=1728) vec4 screen;
    layout(offset=1816) vec2 jitter;
    layout(offset=2032) vec4 plane;
    layout(offset=4008) float nearZ;
    layout(offset=4012) float farZ;
    layout(offset=4040) uint depthClamp;
};
layout(std140, binding=5) uniform Lenses { mat4 projection[2]; };
layout(std430, binding=6) readonly buffer Material { layout(offset=16) float depthBias; };
layout(push_constant) uniform Row {
    uint lane, base, reference, tag;
    uint normalBase, normalStride, prevBase, history;
    uint kind; // 0: model, 1: biased, 2: cloth with tangents, 3: compact cloth
} row;
layout(location=0) flat out uint eye;
layout(location=1) out vec3 viewPosition;
layout(location=2) flat out uint identity;
layout(location=3) out vec3 viewNormal;
layout(location=4) out vec4 current;
layout(location=5) out vec4 previous;
layout(location=6) flat out vec4 motionParams;
out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[1]; };
invariant gl_Position;

void main() {
    eye = uint(gl_InstanceIndex);
    identity = row.tag;
    uint vertex = uint(gl_VertexIndex);
    uint i = vertex + row.base;
    uint k = vertex + row.prevBase;
    uint normal = vertex + row.normalBase;
    bool cloth = row.kind >= 2u;
    uint stride = cloth ? (row.kind == 3u ? 6u : 12u) : 3u;
    viewNormal = vec3(0);
    current = previous = vec4(0,0,0,1);
    motionParams = vec4(0);
    gl_ClipDistance[0] = -1;
    if (i < vertex || i >= uint(position.length()) / stride || eye > 1u ||
        (row.history != 0u && (k < vertex || k >= uint(prevPosition.length()) / stride)) ||
        (row.normalStride > 0u && (normal < vertex || normal >= uint(packed.length()) / row.normalStride))) {
        gl_Position = vec4(0, 0, -1, 1);
        viewPosition = vec3(0);
        return;
    }
    uint address = i * stride;
    vec4 p = vec4(position[address], position[address+1u], position[address+2u], 1);
    // Cloth binds the private camera row, not the generated model table.
    // Its mono controls have a two-matrix stride and the chosen eye in slot zero.
    uint fields = (cloth || row.reference == 0u) ? 2u : 1u;
    uint index = (cloth ? 0u : row.lane * fields * 4u) + (row.reference == 0u ? eye : 0u);
    vec4 clip = field[index] * p;
    mat4 mv = field[index + fields * 2u];
    viewPosition = (mv * p).xyz;
    if (cloth) {
        viewNormal = mat3(mv) * vec3(position[address+3u], position[address+4u], position[address+5u]);
    } else if (row.normalStride > 0u) {
        int n = packed[normal * row.normalStride];
        viewNormal = mat3(mv) * (vec3(bitfieldExtract(n,0,10), bitfieldExtract(n,10,10),
                                    bitfieldExtract(n,20,10)) / 511.0);
    }
    if (row.kind == 1u) {
        float bias = depthBias * 1e-6;
        clip.z *= 1.0 + (-farZ) * (bias / (viewPosition.z + bias));
    }
    if (depthClamp == 0xffffffffu && clip.z / clip.w > 1.0 && viewPosition.z > nearZ)
        clip.z = clip.w;
    gl_ClipDistance[0] = -dot(plane,vec4(viewPosition,1));
    if (row.history != 0u) {
        uint a = k * stride;
        previous = field[index + fields] * vec4(prevPosition[a],prevPosition[a+1u],prevPosition[a+2u],1);
        current = projection[eye] * vec4(viewPosition,1);
        motionParams = vec4(screen.xy,jitter);
    }
    // One atlas draw without requiring multiview or a geometry-shader feature.
    // The fragment half check is necessary for triangles crossing the middle.
    clip.x = 0.5 * (clip.x + (eye == 0u ? -clip.w : clip.w));
    // Detroit's eye matrices are Y-up. Our positive-height Vulkan viewport
    // starts at the top, unlike the game's render path. Keep velocity in
    // the original projection convention, and invert only raster Y.
    clip.y = -clip.y;
    gl_Position = clip;
}
