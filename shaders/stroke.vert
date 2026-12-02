#version 330 core

layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_normal;
layout(location = 2) in float a_edge_dist;

uniform vec2 u_pan;
uniform float u_zoom;
uniform vec2 u_viewport_size;
uniform float u_half_width;
uniform int u_screen_space;

out float v_edge_dist;

void main() {
    vec2 screen_pos;
    if (u_screen_space != 0) {
        screen_pos = a_pos + a_normal * (a_edge_dist * u_half_width);
    } else {
        vec2 center_px = (a_pos - u_pan) * u_zoom * u_viewport_size;
        float half_width_px = u_half_width * u_zoom * u_viewport_size.y;
        screen_pos = center_px + a_normal * (a_edge_dist * half_width_px);
    }

    vec2 ndc = (screen_pos / u_viewport_size) * 2.0 - 1.0;
    ndc.y = -ndc.y;

    v_edge_dist = a_edge_dist;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
