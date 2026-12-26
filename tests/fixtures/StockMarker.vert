#version 450
// A depth-tested UI quad: two color rows, then four clip transform rows.
layout(set=0,binding=0,std140) uniform Transform { vec4 bias, gain, rows[4]; };
layout(location=0) in vec4 vertex;
layout(location=1) in vec4 tint;
layout(location=2) in vec2 uv;
layout(location=0) out vec4 cpos;
layout(location=1) out vec2 tc;
layout(location=2) out vec4 color;
void main() {
    gl_Position.x = dot(vertex,rows[0]);
    gl_Position.y = -dot(vertex,rows[1]);
    gl_Position.z = dot(vertex,rows[2]);
    gl_Position.w = dot(vertex,rows[3]);
    tc = uv;
    color = tint * gain + bias;
    cpos = gl_Position;
}
