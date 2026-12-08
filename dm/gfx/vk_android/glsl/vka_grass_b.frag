#version 450
// DM_VK_GRASS_B (vka_grass.h): opaque, no discard, no blending (PowerVR's hidden surface removal stays on); depth test and write in the pass
precision mediump float;
layout(location = 0) in vec3 v_col;
layout(location = 1) in float v_h;
layout(location = 0) out vec4 o;
void main() { o = vec4(v_col * mix(0.45, 1.15, v_h) * vec3(mix(1.0, 1.04, v_h), mix(1.0, 1.08, v_h), 1.0), 1.0); }
