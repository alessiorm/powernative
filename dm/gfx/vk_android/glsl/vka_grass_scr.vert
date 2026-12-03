#version 450
// DM_OOT_GRASS=3 (vka_grass.h): grass placed from the frame itself, no list of the game's. One instance = one cell of a world-fixed grid around the camera (cell and
// radius in the push block), one blade = one triangle. The cell's jittered point (hash of the cell: nothing moves while the camera turns) is looked up on the vertical
// line through it: the line's screen segment is searched in the scene depth for where the visible ground crosses the point (sign change of the along-view distance,
// then bisection). A blade grows only where that ground is found, is not hidden (the depth there is the ground itself) and the scene copy is grass green there.
layout(set = 0, binding = 0) uniform sampler2D depth;   // the scene's depth (the fog's)
layout(set = 0, binding = 1) uniform sampler2D scene;   // half-size copy of the scene colour before the fog
layout(set = 0, binding = 2) uniform U {                // the fog's camera block (vka_nebel.frag)
    vec4 cr;   // camera right, w tan(fovy / 2)
    vec4 cu;   // camera up, w aspect
    vec4 cf;   // camera forward
    vec4 cs;   // x far plane to decode the depth with
    vec4 ck, cn;
    vec4 np;   // camera world position
} pq;
layout(push_constant) uniform P {
    float n, gl, time_s, cell, radius, side;   // side: cells along x and z
} p;
layout(location = 0) out vec3 v_col;
layout(location = 1) out float v_z;   // view depth of the vertex (the fragment's own depth test)

float view_z(float w) {
    float fd = pq.cs.x;
    return p.gl > 0.5 ? 2.0 * p.n * fd / (fd + p.n - (2.0 * w - 1.0) * (fd - p.n)) : p.n * fd / (fd - w * (fd - p.n));
}
vec3 to_view(vec3 q) { vec3 v = q - pq.np.xyz; return vec3(dot(v, pq.cr.xyz), dot(v, pq.cu.xyz), dot(v, pq.cf.xyz)); }
vec2 to_uv(vec3 v) { return vec2(0.5 + 0.5 * v.x / (v.z * pq.cr.w * pq.cu.w), 0.5 - 0.5 * v.y / (v.z * pq.cr.w)); }
vec3 world_at(vec2 uv, out float ok) {   // the scene's point at uv (ok 0: sky / nothing)
    float w = textureLod(depth, uv, 0.0).r;
    ok = w < 1.0 ? 1.0 : 0.0;
    vec3 ray = pq.cf.xyz + pq.cr.xyz * ((uv.x * 2.0 - 1.0) * pq.cr.w * pq.cu.w) + pq.cu.xyz * ((1.0 - 2.0 * uv.y) * pq.cr.w);
    return pq.np.xyz + ray * (ok > 0.5 ? view_z(w) : 1e5);
}
uint hash(uvec2 c) { uint h = c.x * 0x8da6b343u ^ c.y * 0xd8163841u; h ^= h >> 13; h *= 0x5bd1e995u; return h ^ (h >> 15); }
float h01(uint h, uint k) { return float((h * (k * 2u + 1u) * 0x9e3779b9u) >> 8) / 16777216.0; }

void main() {
    gl_Position = vec4(0.0, 0.0, -1.0, 1.0);   // culled unless a blade is found (outside the clip volume)
    v_col = vec3(0.0); v_z = 0.0;
    if (pq.cf.w < 0.5) return;
    uint side = uint(p.side);
    ivec2 base = ivec2(floor(pq.np.xz / p.cell)) - ivec2(side / 2u);
    ivec2 ci = base + ivec2(gl_InstanceIndex % int(side), gl_InstanceIndex / int(side));
    uint h = hash(uvec2(ci));
    vec2 xz = (vec2(ci) + vec2(h01(h, 1u), h01(h, 2u))) * p.cell;
    vec2 rel = xz - pq.np.xz;
    float dist = length(rel);
    if (dist > p.radius || dist < 1.0) return;   // (nearer: blades as tall as the screen)
    // the vertical line through the point, from above the camera down: its ends in view space
    vec3 vt = to_view(vec3(xz.x, pq.np.y + 4.0, xz.y)), vb = to_view(vec3(xz.x, pq.np.y - 14.0, xz.y));
    float zmin = p.n * 1.05;
    if (vt.z < zmin && vb.z < zmin) return;
    if (vt.z < zmin) vt = mix(vb, vt, (vb.z - zmin) / (vb.z - vt.z));   // clip the segment at the near plane
    if (vb.z < zmin) vb = mix(vt, vb, (vt.z - zmin) / (vt.z - vb.z));
    vec2 ut = to_uv(vt), ub = to_uv(vb);
    if ((ut.x < 0.0 && ub.x < 0.0) || (ut.x > 1.0 && ub.x > 1.0) || (ut.y > 1.0 && ub.y > 1.0) || (ut.y < 0.0 && ub.y < 0.0)) return;
    vec2 dir = rel / dist;
    // s(t): how far beyond the point (along camera -> point) the scene's point at that screen place lies; + above the ground (or sky), - below
    float t0 = 0.0, t1 = -1.0, ok;
    for (int i = 1; i <= 8; i++) {
        float t = float(i) / 8.0;
        vec3 q = world_at(clamp(mix(ut, ub, t), vec2(0.0), vec2(1.0)), ok);
        float s = ok > 0.5 ? dot(q.xz - pq.np.xz, dir) - dist : 1e5;
        if (s < 0.0) { t1 = t; break; }
        t0 = t;
    }
    if (t1 < 0.0) return;   // no crossing: hidden behind something nearer, or no ground in range
    vec3 g = vec3(0.0); vec2 gu = ut, gr = ut;
    for (int i = 0; i < 5; i++) {
        float t = 0.5 * (t0 + t1);
        gr = mix(ut, ub, t); gu = clamp(gr, vec2(0.0), vec2(1.0));
        g = world_at(gu, ok);
        float s = ok > 0.5 ? dot(g.xz - pq.np.xz, dir) - dist : 1e5;
        if (s < 0.0) t1 = t; else t0 = t;
    }
    float tol = 0.25 + dist * 0.03;   // a depth texel's footprint grows with distance
    if (any(notEqual(gr, gu))) return;   // the ground off screen: the clamped edge texel is another place (the turquoise spikes at the bottom, nebel7 03.12.)
    if (ok < 0.5 || length(g.xz - xz) > tol) return;   // an edge (a trunk, a wall) between two samples, not ground
    vec3 c = textureLod(scene, gu, 0.0).rgb;
    float green = (c.g - max(c.r, c.b)) / max(c.g, 1e-4);
    if (c.g < 0.01 || green < 0.08) return;   // grass green only: no rock, path, water, wood
    float fade = 1.0 - smoothstep(p.radius * 0.6, p.radius, dist);
    float ht = (0.22 + 0.30 * h01(h, 3u)) * fade * smoothstep(0.08, 0.2, green);
    // the blade faces the camera within +-40 degrees, leans a little, sways in the wind (more at the tip)
    vec2 fx = vec2(-dir.y, dir.x);
    float a = (h01(h, 4u) - 0.5) * 1.4;
    vec2 sd = fx * cos(a) + dir * sin(a);
    int vid = gl_VertexIndex;
    float tip = vid == 2 ? 1.0 : 0.0;
    float wv = sin(p.time_s * 1.8 + xz.x * 0.4 + xz.y * 0.3) * 0.12 * ht;
    vec2 lean = (vec2(h01(h, 5u), h01(h, 6u)) - 0.5) * 0.25 * ht + vec2(0.8, 0.6) * wv;
    vec3 pos = vec3(xz.x, g.y, xz.y) + vec3(sd.x, 0.0, sd.y) * (vid == 0 ? -0.04 : vid == 1 ? 0.04 : 0.0) + vec3(lean.x, ht, lean.y) * tip;
    vec3 v = to_view(pos);
    vec2 nd = vec2(v.x / (pq.cr.w * pq.cu.w), -v.y / pq.cr.w);
    gl_Position = vec4(nd, v.z - p.n, v.z);   // z / w = 1 - n / z: in [0, 1) beyond the near plane (no depth attachment: only clipping)
    v_z = v.z;
    float sh = 0.55 + 0.25 * h01(h, 7u);
    v_col = c * mix(vec3(sh), vec3(1.25, 1.3, 1.0), tip);   // the ground's colour, darker at the root, lighter and a bit warmer at the tip
}
