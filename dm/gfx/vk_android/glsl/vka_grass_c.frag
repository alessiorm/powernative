#version 450
// DM_VK_GRASS_C (vka_grass_c.h): opaque, no discard, no blending (PowerVR's hidden surface removal stays on); the colour is the vertex shader's, one mediump varying
precision mediump float;
layout(location = 0) in vec3 v_col;
layout(location = 0) out vec4 o;
void main() { o = vec4(v_col, 1.0); }
