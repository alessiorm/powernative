#version 450
// DM_VK_FERN_CACHE (vka_fern.h): one triangle over the viewport
void main() { vec2 u = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); gl_Position = vec4(u * 2.0 - 1.0, 0.0, 1.0); }
