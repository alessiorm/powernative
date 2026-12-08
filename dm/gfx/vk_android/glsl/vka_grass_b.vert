#version 450
// DM_VK_GRASS_B (vka_grass.h): one instance a tuft, one triangle strip of p.ctr.w blades (8 near, 4 far), each blade 5 vertices (3 triangles) and two degenerate ones
// to the next. Blades stand within 0.35 m of the tuft's point, face the camera within +-40 degrees (half billboard), bend in the wind (time + position).
// The foot takes the ground's colour from the scene (lit and shadowed by the game: right at any time of day), darker at the foot, lighter at the tip.
#extension GL_GOOGLE_include_directive : require
#define TUFT_RO readonly   // (no stores in the vertex stage: vertexPipelineStoresAndAtomics not needed)
#include "vka_grass_b.glsl"
layout(location = 0) out mediump vec3 v_col;
layout(location = 1) out mediump float v_h;

void main() {
    Tuft tf = tufts.t[uint(p.ctr.z) + uint(gl_InstanceIndex)];
    uint h = floatBitsToUint(tf.col_seed.w);
    int b = gl_VertexIndex / 7, k = gl_VertexIndex % 7;
    if (k == 5) k = 4;                                  // degenerate: the tip again
    else if (k == 6) { b++; k = 0; }                   // degenerate: the next blade's first foot vertex
    uint hb = hash(uvec2(h, uint(b) * 7919u + 13u));
    float a = h01(hb, 1u) * 6.2831853, r = 0.35 * sqrt(h01(hb, 2u));
    vec3 foot = tf.pos_h.xyz + vec3(cos(a) * r, 0.0, sin(a) * r);
    vec2 dir = normalize(foot.xz - p.np.xz + vec2(1e-4));
    vec2 fx = vec2(-dir.y, dir.x);
    float ta = (h01(hb, 3u) - 0.5) * 1.4;
    vec2 side = fx * cos(ta) + dir * sin(ta);
    float ht = tf.pos_h.w * (0.7 + 0.6 * h01(hb, 4u));
    float y = k < 2 ? 0.0 : k < 4 ? 0.5 : 1.0;           // foot, middle, tip
    float wdt = (k == 4 ? 0.0 : (k & 1) == 0 ? -1.0 : 1.0) * 0.022 * (1.0 - 0.6 * y);
    float wv = sin(p.prm.w * 1.8 + foot.x * 0.4 + foot.z * 0.3 + h01(hb, 5u) * 1.5);
    vec2 lean = ((vec2(h01(hb, 6u), h01(hb, 7u)) - 0.5) * 0.35 + vec2(0.8, 0.6) * wv * 0.25) * ht * y * y;
    vec3 pos = foot + vec3(side.x * wdt, ht * y, side.y * wdt) + vec3(lean.x, 0.0, lean.y);
    vec3 v = to_view(pos);
    float n = p.cf.w, f = p.np.w;
    gl_Position = vec4(v.x / (p.cr.w * p.cu.w), -v.y / p.cr.w, f * (v.z - n) / (f - n), v.z);   // the scene's depth convention (same stored value near-0 and GL)
    v_col = tf.col_seed.rgb;
    v_h = y;
}
