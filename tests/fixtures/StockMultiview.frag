#version 450
layout(location=0) out float x;
void main() {
    x=gl_FragCoord.x;
}
