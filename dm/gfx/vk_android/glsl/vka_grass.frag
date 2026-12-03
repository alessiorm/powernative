#version 450

layout(location = 0) in float v_tip;
layout(location = 1) in vec3 v_tint;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 base_col = vec3(0.06, 0.16, 0.03);
    vec3 tip_col = vec3(0.32, 0.48, 0.09);
    vec3 col = mix(base_col, tip_col, clamp(v_tip, 0.0, 1.0)) * v_tint;
    out_color = vec4(col, 1.0);
}
