#version 330 core

in vec2 v_uv;

uniform sampler2D u_tex;
uniform float u_opacity;

out vec4 frag_color;

void main() {
    vec3 rgb = texture(u_tex, v_uv).rgb;
    frag_color = vec4(rgb, u_opacity);
}
