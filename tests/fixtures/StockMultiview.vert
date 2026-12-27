#version 450
// Declare the three reader signatures without needing any game resources.
layout(set=0,binding=52) uniform ObjectTable { vec4 object; };
layout(set=1,binding=24) uniform Matrices { mat4 mvp; };
layout(set=2,binding=53) uniform Camera { vec4 screen; };
layout(location=0) in vec4 position;
void main() {
    gl_Position=position;
}
