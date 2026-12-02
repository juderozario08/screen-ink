#version 330 core

in float v_edge_dist;

uniform vec4 u_color;
uniform int u_aa_enabled;

out vec4 frag_color;

void main() {
    float alpha_aa = (u_aa_enabled != 0)
        ? smoothstep(1.0, 0.85, abs(v_edge_dist))
        : 1.0;
    frag_color = vec4(u_color.rgb, u_color.a * alpha_aa);
}
