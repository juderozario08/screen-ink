#version 330 core

layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;

uniform vec2 u_pan;
uniform float u_zoom;

out vec2 v_uv;

void main() {
    v_uv = u_pan + (a_uv / u_zoom);
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
