#version 450
// Two layouts used by parts of the same depth-tested prompt. A batch
// selects four transform rows using the normalized blue channel.
layout(location=0) in vec4 pos;
#ifdef BATCH
layout(set=0,binding=0,std140) uniform Batch { vec4 matrixRows[96]; };
layout(location=1) in vec4 colour;
layout(location=2) in vec4 factors;
layout(location=0) out vec4 tint;
layout(location=1) out vec4 cpos;
layout(location=2) out vec4 coverage;
#else
layout(set=0,binding=0,std140) uniform Single { vec4 matrixRows[4]; };
layout(location=0) out vec4 cpos;
#endif
void main() {
#ifdef BATCH
    int i = 4 * int(round(factors.b * 255.0));
    tint = colour;
    coverage = factors;
#else
    int i = 0;
#endif
    gl_Position.x = dot(pos,matrixRows[i]);
    gl_Position.y = -dot(pos,matrixRows[i+1]);
    gl_Position.z = dot(pos,matrixRows[i+2]);
    gl_Position.w = dot(pos,matrixRows[i+3]);
    cpos = gl_Position;
}
