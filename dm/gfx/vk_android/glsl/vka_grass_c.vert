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
    // the 8 m step (near 16 blades, far 7): far blades are the near tuft's blades 0..4 and its last tall ones (same hashes, same places); in the near list the
    // others shrink away from 5 to 8 m and the kept ones widen to the far width (1.35), so a tuft crossing 8 m does not change
    float tdist = length(tf.pos_h.xz - p.np.xz), lodf = nb >= 12.0 ? smoothstep(5.0, 8.0, tdist) : 0.0;
    bool kept = b < 5 || b >= 14;   // (far list: DM_VK_GRASS_C_FAR, default 7 = blades 0..4 and 14, 15)
    if (nb < 8.0 && float(b) >= nb - 2.0) b += 16 - int(nb);
    float nbs = nb < 8.0 ? 16.0 : nb;   // (far blades take the near tuft's numbering)
    bool tall = float(b) >= nbs - (nbs >= 12.0 ? 4.0 : 2.0);
    bool clump = tf.flw.w > 0.5;
    uint hb = hash(uvec2(h, uint(b) * 7919u + 13u));
    float a = float(b) * 2.3999632 + h01(h, 13u) * 6.2831853 + (h01(hb, 1u) - 0.5) * 0.45;
    float r = p.ex.z * (clump ? 1.15 * sqrt(float(b + 1) / (nbs + 1.0)) : sqrt(h01(hb, 2u)));   // (spread a little over the cell: neighbours overlap, no rows)
    vec3 foot = tf.pos_h.xyz + vec3(cos(a) * r, 0.0, sin(a) * r);
    vec2 dir = normalize(foot.xz - p.np.xz + vec2(1e-4));
    vec2 fx = vec2(-dir.y, dir.x);
    float ta = (h01(hb, 3u) - 0.5) * 0.2;   // the game's blades face the camera (cylindrical billboard, SPIEL-GRAS-AUFBAU): only a slight twist
    vec2 side = fx * cos(ta) + dir * sin(ta);
    // heights (project lead 08.12.: not a mat of equal spikes): short blades 0.4..1x skewed low, tall 1.1..1.6x, one tall blade in eight a lone stalk 1.6x above the rest
    float ht = tf.pos_h.w * (clump ? (1.05 + 0.40 * h01(hb, 4u)) * (tall ? 1.18 : 0.88) : (tall ? (1.1 + 0.5 * h01(hb, 4u)) * (h01(hb, 15u) < 0.125 ? 1.6 : 1.0)
                                                                                                    : 0.4 + 0.6 * pow(h01(hb, 4u), 1.5)));
    // gaps: blades left out, more where the tuft is short (the rings' fading edges, the short islands): the density runs out instead of an edge
    float gap = (0.05 + 0.5 * (1.0 - smoothstep(0.12, 0.36, tf.pos_h.w))) * (tall ? 0.6 : 1.0);   // (5 % inside: a closed cover, project lead v5)
    if (!clump && h01(hb, 14u) < gap) ht = 0.0;
    if (!kept) ht *= 1.0 - lodf;
    float hw = (clump ? 0.068 + 0.028 * h01(hb, 8u) : (tall ? 0.017 : 0.026 + 0.012 * h01(hb, 8u))) * p.ex.w * (kept ? 1.0 + 0.35 * lodf : 1.0);   // half width (m); ex.w: far rings wider, fewer blades cover the same ground
    bool flower = tall && !clump && h01(hb, 9u) < 0.015;
    float y = k < 2 ? 0.0 : k < 4 ? 0.34 : k < 6 ? 0.70 : 1.0;           // foot, lower, upper, tip
    float wf = k < 2 ? 1.0 : k < 4 ? 0.6 : k < 6 ? 0.22 : 0.0;           // narrow blades on a wide foot (the feet close the ground), a thin tip
    if (clump) { y = k < 2 ? 0.0 : k < 4 ? 0.32 : k < 6 ? 0.68 : 1.0; wf = k < 2 ? 0.28 : k < 4 ? 1.05 : k < 6 ? 0.92 : 0.0; }   // rounded leafy bush paddle
    if (flower) { y = k < 2 ? 0.0 : k < 4 ? 0.84 : k < 6 ? 0.91 : 1.0; wf = k < 2 ? 0.35 : k < 4 ? 0.30 : k < 6 ? 1.15 : 0.0; ht *= 0.9; }
    float wdt = (k == 6 || ht <= 0.0 ? 0.0 : (k & 1) == 0 ? -1.0 : 1.0) * hw * wf;   // (a left-out blade: all its vertices on the foot, no area)
    float wv = sin(p.prm.w * 1.6 - dot(foot.xz, vec2(0.8, 0.6)) * 0.45 + h01(hb, 5u) * 0.8);   // one wave across the field
    vec2 lean_dir = vec2(cos(a), sin(a));
    float lean_sc = p.gx.w * (clump ? 1.15 : (tall ? 1.0 : 1.0)) * (0.6 + 0.4 * h01(hb, 11u));
    vec2 lean = ((vec2(h01(hb, 6u), h01(hb, 7u)) - 0.5) * 0.3 + lean_dir * lean_sc + vec2(0.8, 0.6) * (0.12 + 0.2 * wv)) * ht * y * y;
    float y_curve = clump ? (1.18 * y - 0.42 * y * y) : (1.12 * y - 0.32 * y * y);
    vec3 pos = foot + vec3(side.x * wdt, ht * y_curve, side.y * wdt) + vec3(lean.x, 0.0, lean.y);   // natural outward arch
    vec3 v = to_view(pos);
    float n = p.cf.w, f = p.np.w;
    gl_Position = vec4(v.x / (p.cr.w * p.cu.w), -v.y / p.cr.w, f * (v.z - n) / (f - n), v.z);   // the scene's depth convention (same stored value near-0 and GL)
    float yc = pow(y, 1.6);   // contrast: a dark foot, light tips (dark gaps between lit blades)
    // light as the game's turf (SPIEL-GRAS-AUFBAU: wrap diffuse, translucency, two-sided): the sun from the depth fog's average (mem's last slot, a = confidence);
    // without it the old fixed direction. The blade's normal: half up, half toward the camera (it faces the camera), so both sides light the same
    vec4 sun = mem.m[18432].t.col_seed;
    vec3 L = sun.w > 0.0 ? sun.xyz : normalize(vec3(0.55, 0.6, 0.83));
    vec3 vd = normalize(pos - p.np.xyz);
    vec3 N = normalize(vec3(0.0, 1.0, 0.0) - 0.8 * vec3(vd.x, 0.0, vd.z));
    float wrap = (dot(N, L) + 0.5) / 1.5;
    float trans = pow(max(dot(vd, L), 0.0), 4.0) * yc;   // looking toward the sun: the tips glow through
    float lit = mix(1.0, clamp(0.55 + 0.6 * wrap, 0.5, 1.15) + 0.9 * trans, sun.w);   // ~1 on average: the ground's own light (shadows, night) stays in the colour
    float sun_f = dot(lean_dir, normalize(L.xz + vec2(1e-4)));
    float shade = clump ? (0.55 + 0.35 * h01(hb, 10u)) * mix(0.24, 1.05, yc) : (0.74 + 0.52 * h01(hb, 10u)) * mix(p.gx.z, 1.48, yc);
    vec3 dir_tint = mix(vec3(1.0), mix(vec3(0.86, 0.95, 1.04), vec3(1.16, 1.12, 0.88), 0.5 + 0.5 * sun_f), y);
    vec3 tip_tint = clump ? mix(vec3(0.84, 0.98, 0.82), vec3(0.96, 1.05, 0.86), yc) : mix(vec3(1.0), vec3(1.10, 1.14, 0.78), yc * (0.65 + 0.35 * max(sun_f, 0.0)));
    vec3 col = tf.col_seed.rgb * shade * dir_tint * tip_tint * lit;
    col *= 1.0 + 0.25 * smoothstep(0.4, 1.0, wv) * y;   // the wave's crest: lighter tips
    v_col = flower && k >= 4 ? tf.flw.rgb * vec3(1.0, 0.82, 0.18) : col;   // sparse warm dandelion flowers
}
