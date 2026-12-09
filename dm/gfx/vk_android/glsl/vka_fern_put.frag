#version 450
// DM_VK_FERN_CACHE (vka_fern.h): the far layer into the scene's colour and depth, before its translucent draws, fog and post; premultiplied (blend ONE,
// ONE_MINUS_SRC_ALPHA), depth test off, the depth written by the shader (it knows this frame's view distance from the old layer's depth image, which mode 2 of vka_fern.comp refilled).
//   - The layer's sample stands where nothing was drawn there this frame or what was drawn lies behind it; a pixel without a sample takes the farthest of its
//     neighbours when at least 5 of 8 have one (a gap the splat left).
//   - The band B0..D (180..220 m): models there are drawn every frame and kept from B0 on, so the cached land beyond D meets them without a seam.
//   - DM_VK_FERN_KANTE_DUNST (p.b.z): a light haze only in the band, in DM_VK_NEBEL's look (vka_nebel.frag, branch nebel 731dc31e: air haze + streaky wisps, cream to gold
//     by day, blue-white by night) from the depth fog's light average (texel 0 horizon, 1 sky, 2 sun); wisps from world-anchored value noise drifting slowly.
//   - DM_VK_FERN_KANTE_FLIMMERN (p.b.w): heat shimmer only in the band: the layer (which holds this frame's band pixels too) read at a small offset from slow,
//     world-anchored noise (never new dice a frame: the old A9 shimmer's flicker).
#extension GL_GOOGLE_include_directive : require
layout(binding = 4, rgba16f) uniform readonly image2D ncol;
layout(binding = 5, r32f) uniform readonly image2D ndep;
layout(binding = 3, r32f) uniform readonly image2D zsi;   // this frame's view distance (mode 2 of vka_fern.comp), 0 = sky
layout(binding = 9) uniform sampler2D avg_tex;
#include "vka_fern.glsl"
layout(location = 0) out vec4 o;
const vec3 LUM = vec3(0.2126, 0.7152, 0.0722);
float hash(vec2 q) { return fract(sin(dot(q, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 q) { vec2 i = floor(q), f = fract(q); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y); }
void main() {
    ivec2 g = ivec2(gl_FragCoord.xy), wh = ivec2(p.a.w, p.b.x);
    float zs = imageLoad(zsi, g).r;
    float z = imageLoad(ndep, g).r;
    ivec2 cq = g;
    if (!(z > 0.0)) {
        int k = 0; float bz = 0.0;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            ivec2 q = g + ivec2(dx, dy);
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, wh))) continue;
            float qz = imageLoad(ndep, q).r;
            if (qz > 0.0) { k++; if (qz > bz) { bz = qz; cq = q; } }
        }
        z = k >= 5 ? bz : 0.0;
    }
    float B0 = p.b.y, D = p.a.x;
    float ac = 0.0; vec3 c = vec3(0.0);
    vec2 px = vec2(g) + 0.5, ndc = px / vec2(wh) * 2.0 - 1.0;
    vec3 ray = p.c.f.xyz + p.c.r.xyz * (ndc.x * p.c.r.w * p.c.u.w) - p.c.u.xyz * (ndc.y * p.c.r.w);
    if (z > 0.0) {
        if (!(zs > 0.0) || zs > z * 1.01) { ac = 1.0; c = imageLoad(ncol, cq).rgb; }   // nothing drawn there, or behind the kept surface
        else if (p.b.w > 0.0 && abs(zs - z) <= 0.01 * z && z < D + 20.0) {           // the same surface in the band: shimmer
            vec3 wp = p.c.p.xyz + ray * z;
            float ts = p.t.x;
            vec2 nq = wp.xz * 0.5 + vec2(0.0, ts * 0.7);
            vec2 off = (vec2(vnoise(nq), vnoise(nq + vec2(5.2, 1.3))) - 0.5) * 2.0 * p.b.w;
            float wb = smoothstep(B0, B0 + 10.0, z) * (1.0 - smoothstep(D, D + 20.0, z));
            ivec2 sq = clamp(ivec2(px + off * wb), ivec2(0), wh - 1);
            if (imageLoad(ndep, sq).r > 0.0) { ac = wb; c = imageLoad(ncol, sq).rgb; }
        }
    }
    float zf = ac >= 1.0 ? z : zs;
    // haze in the band (DM_VK_NEBEL's look)
    float h = 0.0; vec3 hc = vec3(0.0);
    if (p.b.z > 0.0 && p.t.y > 0.5 && zf > 0.0) {
        float bump = smoothstep(B0 - 10.0, B0 + 15.0, zf) * (1.0 - smoothstep(D - 5.0, D + 25.0, zf));
        if (bump > 0.0) {
            vec4 env = texelFetch(avg_tex, ivec2(0, 0), 0), skt = texelFetch(avg_tex, ivec2(1, 0), 0), sun = texelFetch(avg_tex, ivec2(2, 0), 0);
            vec3 hor = max(env.rgb, vec3(0.02));
            float day_f = smoothstep(0.12, 0.45, env.a);
            vec3 skyc = mix(hor, max(skt.rgb, vec3(0.02)), smoothstep(0.03, 0.08, skt.a));
            float hl = dot(hor, LUM);
            vec3 rd = normalize(ray);
            vec3 sd = normalize(sun.xyz + vec3(0.0, 1e-4, 0.0));
            float s_on = clamp(sun.a, 0.0, 1.0), low = 1.0 - smoothstep(0.04, 0.55, sd.y), mu = max(dot(rd, sd), 0.0);
            vec3 air = mix(hor * 0.97, mix(hor, skyc, 0.45), smoothstep(-0.05, 0.35, rd.y));
            air = mix(vec3(0.42, 0.50, 0.68) * max(hl * 1.4, 0.015), air, day_f);
            float gold = mix(0.35, 1.0, low * s_on);
            vec3 g_day = mix(vec3(1.0, 0.94, 0.82), vec3(1.0, 0.80, 0.55), gold) * hl * mix(1.05, 1.25, mu);
            vec3 g_night = vec3(0.72, 0.82, 1.0) * max(hl * 3.4, 0.055);
            vec3 gc = mix(g_night, g_day, day_f);
            vec3 wp = p.c.p.xyz + ray * zf;
            const vec2 WD = vec2(0.8, 0.6);
            float along = dot(wp.xz, WD) - p.t.x * 2.5, across = dot(wp.xz, vec2(-WD.y, WD.x));
            float w1 = vnoise(vec2(along / 90.0, across / 20.0)) * 0.6 + vnoise(vec2(along / 35.0, across / 8.0) + 3.1) * 0.4;
            float wisp = mix(0.4, 1.6, smoothstep(0.30, 0.80, w1));
            h = clamp(p.b.z * bump * wisp, 0.0, 0.6);
            hc = mix(air, gc, 0.5 * smoothstep(0.2, 0.9, w1));
        }
    }
    float a = 1.0 - (1.0 - ac) * (1.0 - h);
    if (a < 1.0 / 255.0) discard;
    gl_FragDepth = depth_of(zf > 0.0 ? zf : p.c.p.w, p.c);
    o = vec4(c * ac * (1.0 - h) + hc * h, a);
}
