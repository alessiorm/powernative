#version 450
// DM_VK_GRASS_C (vka_grass_c.h): one instance a tuft, one triangle strip of p.ctr.w blades (12 near, 5 far, 8 outer; one tuft in ten a darker, taller bush), each blade a leaf of 7 vertices (3 pairs + tip: widest a
// third up, then to a point) and two degenerate ones to the next. Two layers in a tuft: broad short blades as a carpet, the last ones (4 near, 2 far) tall, narrow and more
// bent. A blade faces the camera within +-35 degrees. Wind: one slow wave across the field, the tips in its crest lighter. About 5 % of the tall blades are flowers (thin
// stem, a small light head: no extra geometry). Colour: the tuft's stylised colour (compute), dark at the foot, light and yellow-green at the tip.
#extension GL_GOOGLE_include_directive : require
#define TUFT_RO readonly   // (no stores in the vertex stage)
#include "vka_grass_c.glsl"
layout(location = 0) out mediump vec3 v_col;

void main() {
    Tuft tf = tufts.t[uint(p.ctr.z) + uint(gl_InstanceIndex)];
    uint h = floatBitsToUint(tf.col_seed.w);
    int b = gl_VertexIndex / 9, k = gl_VertexIndex % 9;
    if (k == 7) k = 6;                                  // degenerate: the tip again
    else if (k == 8) { b++; k = 0; }                   // degenerate: the next blade's first foot vertex
    float nb = p.ctr.w;
    bool tall = float(b) >= nb - (nb >= 12.0 ? 4.0 : 2.0);
    bool clump = tf.flw.w > 0.5;
    uint hb = hash(uvec2(h, uint(b) * 7919u + 13u));
    float a = h01(hb, 1u) * 6.2831853, r = p.ex.z * (clump ? 1.3 : 1.0) * sqrt(h01(hb, 2u));   // (spread a little over the cell: neighbours overlap, no rows)
    vec3 foot = tf.pos_h.xyz + vec3(cos(a) * r, 0.0, sin(a) * r);
    vec2 dir = normalize(foot.xz - p.np.xz + vec2(1e-4));
    vec2 fx = vec2(-dir.y, dir.x);
    float ta = (h01(hb, 3u) - 0.5) * 1.2;
    vec2 side = fx * cos(ta) + dir * sin(ta);
    float ht = tf.pos_h.w * (tall ? 1.15 + 0.4 * h01(hb, 4u) : 0.55 + 0.35 * h01(hb, 4u)) * (clump ? 1.7 : 1.0);
    float hw = (tall ? 0.03 : 0.045 + 0.02 * h01(hb, 8u)) * p.ex.w * (clump ? 1.4 : 1.0);   // half width (m); ex.w: far rings wider, fewer blades cover the same ground
    bool flower = tall && !clump && h01(hb, 9u) < 0.05;
    float y = k < 2 ? 0.0 : k < 4 ? 0.35 : k < 6 ? 0.72 : 1.0;           // foot, lower, upper, tip
    float wf = k < 2 ? 0.8 : k < 4 ? 1.0 : k < 6 ? 0.55 : 0.0;           // leaf: widest a third up
    if (flower) { y = k < 2 ? 0.0 : k < 4 ? 0.82 : k < 6 ? 0.9 : 1.0; wf = k < 2 ? 0.35 : k < 4 ? 0.3 : k < 6 ? 2.0 : 0.0; ht *= 0.9; }
    float wdt = (k == 6 ? 0.0 : (k & 1) == 0 ? -1.0 : 1.0) * hw * wf;
    float wv = sin(p.prm.w * 1.6 - dot(foot.xz, vec2(0.8, 0.6)) * 0.45 + h01(hb, 5u) * 0.8);   // one wave across the field
    vec2 lean = ((vec2(h01(hb, 6u), h01(hb, 7u)) - 0.5) * 0.3 + vec2(cos(a), sin(a)) * p.gx.w * (tall ? 1.0 : 0.75) * (0.6 + 0.4 * h01(hb, 11u))   // a rosette: blades lean out (default 0.9: tips ~30-60 degrees)
                 + vec2(0.8, 0.6) * (0.12 + 0.2 * wv)) * ht * y * y;
    vec3 pos = foot + vec3(side.x * wdt, ht * y * (1.0 - 0.15 * y * y), side.y * wdt) + vec3(lean.x, 0.0, lean.y);   // (a bent blade is a little lower)
    vec3 v = to_view(pos);
    float n = p.cf.w, f = p.np.w;
    gl_Position = vec4(v.x / (p.cr.w * p.cu.w), -v.y / p.cr.w, f * (v.z - n) / (f - n), v.z);   // the scene's depth convention (same stored value near-0 and GL)
    float yc = pow(y, 1.6);   // contrast: a dark foot, light tips (dark gaps between lit blades)
    vec3 col = tf.col_seed.rgb * (0.7 + 0.6 * h01(hb, 10u)) * mix(p.gx.z, 1.5, yc) * mix(vec3(1.0), vec3(1.05, 1.05, 0.82), yc) * (clump ? 0.6 : 1.0);   // a fresh green tip, not yellow
    col *= 1.0 + 0.25 * smoothstep(0.4, 1.0, wv) * y;   // the wave's crest: lighter tips
    v_col = flower && k >= 4 ? tf.flw.rgb * (h01(hb, 12u) < 0.5 ? vec3(1.0, 0.85, 0.25) : vec3(1.0)) : col;   // flowers white or yellow
}
