#version 450
// DM_VK_NEBEL (vka_draw.c): haze over Ocarina of Time's scene, drawn where the depth fog is (after the scene, before its effects and the HUD; rule R3).
// Premultiplied output (blend ONE, ONE_MINUS_SRC_ALPHA): rgb is added light + covering colour, a how much of the scene stays hidden.
//   - Ground fog (sprint 2, Alessio's target pictures ziel-alessio-tag/-nacht): an exponential layer (Unreal's analytic integral along the view ray) on the world's
//     ground (avg texel 3: the hollows' level of the land in view, smoothed over seconds), falloff nh.x per metre: it fills hollows, crests, trees and houses stand
//     out, the near ground (nh.y of D) stays free; streaky wisps lying in the layer, drifting with the wind. Over it a thin air haze toward the edge (cap nk.y).
//   - The edge D_eff = D * (1 + amp * noise(world xz / 40 m)): stuck to the world, never a line.
//   - Beyond D_eff the land is replaced by the world's picture (DM_OOT_PANO) or the sky's colour at that height, under the same fog as the sky: no wall.
//   - Sun haze: inscatter toward the sun (stronger and wider when it is low); light shafts: depth-masked radial march toward the sun on the half-size scene copy.
//   - Night: the same pass, opacity at most nk.z (0.45), moon blue; the picture stays behind.
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1) uniform sampler2D noise;     // 64x64 RG value noise, 8-texel cells, repeat
layout(set = 0, binding = 2) uniform sampler2D avg_tex;   // texel 0 horizon average (a = lum), 1 pure sky (a = share), 2 sun/moon world direction (a = confidence, < 0 unknown),
                                                          // 3 the ground's world height (x; a > 0 known)
layout(set = 0, binding = 3) uniform sampler2D scene;     // half-size copy of the scene before this draw (the noise when there is none: wind < 0.5)
layout(set = 0, binding = 4) uniform U {
    vec4 cr;   // camera right, w tan(fovy / 2)
    vec4 cu;   // camera up, w aspect
    vec4 cf;   // camera forward, w 1 = camera known
    vec4 cs;   // x far plane to decode the depth with, yzw camera - picture origin
    vec4 ck;   // rgb sky colour when the picture was taken, w cap (unused here)
    vec4 cn;   // x picture under night fog (unused here), y 1 = picture usable, z 1 = black frame (DM_OOT_PANO=3 turn)
    vec4 np;   // camera world position, w D: the edge distance in metres
    vec4 nw;   // xy wind offset (m), z fog base height (world y), w density scale
    vec4 nk;   // x shaft strength, y day opacity cap, z night opacity cap, w edge noise amount (0..0.25)
    vec4 nh;   // x height falloff (1/m), y fog start (fraction of D), z sun haze amount, w sun intensity
} pq;
layout(set = 0, binding = 5) uniform sampler2D pano;      // 2048x384 equirect (sprint 2; 1024x192 before), rgb Reinhard, a = log distance (0: none)
layout(push_constant) uniform P {
    layout(offset = 32) vec4 col;
    vec4 hcol;
    float n, f, s, e, sky, gl, style, time_s, day, wind;
} p;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;

const vec3 LUM = vec3(0.2126, 0.7152, 0.0722);

float view_z(float w) {   // view depth (along forward) of a depth value
    float fd = pq.cs.x;
    return p.gl > 0.5 ? 2.0 * p.n * fd / (fd + p.n - (2.0 * w - 1.0) * (fd - p.n))
                      : p.n * fd / (fd - w * (fd - p.n));
}

float vnoise(vec2 q) { return textureLod(noise, q, 0.0).r; }
float fbm3(vec2 q) {   // q in noise-texture units (1 = 8 cells)
    return vnoise(q) * 0.50 + vnoise(q * 2.03 + vec2(0.37, 0.71)) * 0.30 + textureLod(noise, q * 4.11 + vec2(0.13, 0.29), 0.0).g * 0.20;
}

vec3 cam_ray(vec2 t) {   // 1 along forward
    return pq.cf.xyz + pq.cr.xyz * ((t.x * 2.0 - 1.0) * pq.cr.w * pq.cu.w) + pq.cu.xyz * ((1.0 - 2.0 * t.y) * pq.cr.w);
}

// ---- the world's picture (as vka_depthfog_frag, A9 + pano-fix; sprint 2: 2048x384, the colour blurred over 4 bilinear taps) ----
vec4 pano_bil(vec2 fq, out float cov) {   // fq: texel units - 0.5; bilinear over the texels with land only; a = log distance code of the heaviest
    cov = 0.0;
    ivec2 ps = textureSize(pano, 0);
    ivec2 i0 = ivec2(floor(fq));
    vec2 fr = fq - vec2(i0);
    vec3 acc = vec3(0.0);
    float best = 0.0, dc = 0.0;
    for (int k = 0; k < 4; k++) {
        ivec2 of = ivec2(k & 1, k >> 1);
        vec4 t = texelFetch(pano, ivec2((i0.x + of.x) & (ps.x - 1), clamp(i0.y + of.y, 0, ps.y - 1)), 0);
        float wk = (of.x == 1 ? fr.x : 1.0 - fr.x) * (of.y == 1 ? fr.y : 1.0 - fr.y);
        if (t.a > 0.0) { acc += t.rgb * wk; cov += wk; if (wk > best) { best = wk; dc = t.a; } }
    }
    return vec4(cov > 0.001 ? acc / cov : vec3(0.0), dc);
}
vec4 pano_near(vec3 v, out float cov) {   // one texel, for the walk to the stored land (only its distance counts there)
    float pv = (0.7853982 - asin(clamp(v.y, -1.0, 1.0))) / 1.1344640;
    cov = 0.0;
    if (pv < 0.0 || pv > 1.0) return vec4(0.0);
    ivec2 ps = textureSize(pano, 0);
    vec4 t = texelFetch(pano, ivec2(int((atan(v.z, v.x) * 0.1591549 + 0.5) * float(ps.x)) & (ps.x - 1), clamp(int(pv * float(ps.y)), 0, ps.y - 1)), 0);
    if (t.a <= 0.0) return vec4(0.0);
    cov = 1.0;
    return vec4(t.rgb, 16.0 * exp((t.a * 255.0 - 1.0) / 254.0 * 7.6009025));
}
vec4 pano_tex(vec3 v, out float cov, bool soft) {
    cov = 0.0;
    float pv = (0.7853982 - asin(clamp(v.y, -1.0, 1.0))) / 1.1344640;
    if (pv < 0.0 || pv > 1.0) return vec4(0.0);
    vec2 fq = vec2((atan(v.z, v.x) * 0.1591549 + 0.5), pv) * vec2(textureSize(pano, 0)) - 0.5;
    vec4 t;
    if (!soft) t = pano_bil(fq, cov);
    else {   // two bilinear taps 0.9 texel off the point, diagonally: no blocks at ~3.5 screen pixels a texel (sprint 3: 2 instead of 4, 8 fetches)
        vec3 acc = vec3(0.0);
        float best = 0.0;
        t = vec4(0.0);
        for (int k = 0; k < 2; k++) {
            float c;
            vec4 q = pano_bil(fq + (k == 0 ? vec2(-0.9, -0.9) : vec2(0.9, 0.9)), c);
            acc += q.rgb * c; cov += c;
            if (c > best) { best = c; t.a = q.a; }
        }
        cov *= 0.5;
        t.rgb = acc / max(cov * 2.0, 1e-3);
    }
    if (cov < 0.001) return vec4(0.0);
    return vec4(t.rgb, 16.0 * exp((t.a * 255.0 - 1.0) / 254.0 * 7.6009025));
}
vec4 pano_at(vec3 ray, float z, vec3 sky_now, float dark) {   // z > 0: known view depth, else walk the ray to the stored land; a = coverage; dark: night darkening
    vec3 org = pq.cs.yzw;
    float cov;
    vec4 t;
    vec3 x = org + ray * z;
    if (z <= 0.0) {
        vec3 r = normalize(ray);
        float tr = 1.5 * p.f, b = dot(org, r);
        x = org + r * tr;
        for (int k = 0; k < 2; k++) {
            t = pano_near(normalize(x), cov);
            float q = b * b - dot(org, org) + t.a * t.a;
            if (cov <= 0.0 || q < 0.0) break;
            tr = max(sqrt(q) - b, p.f);
            x = org + r * tr;
        }
    }
    t = pano_tex(normalize(x), cov, true);
    if (cov <= 0.0) return vec4(0.0);
    vec3 c = t.rgb / max(1.0 - t.rgb, vec3(0.04));
    // sprint 3: brightness by the sky's luminance now / at the picture (dusk already darker), the colour only a little toward the sky's tint (per channel it turned
    // evening rocks pink), and by night nearly black under the moon haze (nacht-pano60.png: the day picture stayed bright)
    float ln = dot(sky_now, LUM), lp = max(dot(pq.ck.rgb, LUM), 0.05);
    vec3 tint = clamp((sky_now / max(ln, 1e-3)) / (max(pq.ck.rgb, vec3(0.02)) / lp), vec3(0.8), vec3(1.25));
    c *= clamp(ln / lp, 0.02, 1.8) * mix(vec3(1.0), tint, 0.5) * dark;
    return vec4(c, clamp(cov, 0.0, 1.0));
}

void main() {
    if (pq.cn.z > 0.5) { o = vec4(0.0, 0.0, 0.0, 1.0); return; }   // the panorama turn under black
    float w = textureLod(depth, uv, 0.0).r;
    float z = w >= 1.0 ? 0.0 : view_z(w);
    bool skyp = w >= 1.0 || (pq.cs.x > p.f * 1.01 && z > p.f);       // a picture frame draws what lies beyond the usual cut as sky
    vec3 ray = cam_ray(uv);
    float rl = length(ray);
    vec3 rd = ray / rl;
    vec3 cam = pq.np.xyz;
    float D = max(pq.np.w, 10.0);
    float L = skyp ? 1e7 : z * rl;                                   // metres along the ray
    // sprint 3 (cost): before the fog's start, less the edge noise, nothing is drawn without shafts: no air haze, no ground fog, no edge there
    if (!skyp && pq.nk.x <= 0.0 && L < pq.nh.y * D * (1.0 - pq.nk.w)) { o = vec4(0.0); return; }

    // light of the moment: horizon, pure sky, day share
    vec4 env = texelFetch(avg_tex, ivec2(0, 0), 0);
    vec4 skt = texelFetch(avg_tex, ivec2(1, 0), 0);
    vec4 sun = texelFetch(avg_tex, ivec2(2, 0), 0);
    vec3 hor = max(env.rgb, vec3(0.02));
    vec4 dk = texelFetch(avg_tex, ivec2(4, 0), 0);                  // sprint 3b: the day share from the pure sky, held while looking down
    float day_f = dk.a > 0.0 ? dk.x : smoothstep(0.12, 0.45, env.a);
    float dusk = dk.a > 0.0 ? smoothstep(1.1, 2.0, dk.z) * day_f : 0.0;   // a red sky: dusk, the picture darker and warmer
    vec3 skyc = mix(hor, max(skt.rgb, vec3(0.02)), smoothstep(0.03, 0.08, skt.a));
    float hl = dot(hor, LUM);
    vec3 moon_c = vec3(0.42, 0.50, 0.68) * max(hl * 1.4, 0.015);

    // sun (by night the moon): world direction found in the sky by the average's compute
    vec3 sd = normalize(sun.xyz + vec3(0.0, 1e-4, 0.0));
    float s_on = clamp(sun.a, 0.0, 1.0);
    float low = 1.0 - smoothstep(0.04, 0.55, sd.y);                 // low sun: warmer, wider, stronger shafts
    vec3 warm = mix(vec3(1.0, 0.56, 0.26), vec3(1.0, 0.84, 0.62), smoothstep(0.05, 0.55, sd.y));
    vec3 sunc = mix(vec3(0.62, 0.72, 0.95) * 0.9, warm * 1.8, day_f) * max(dot(skyc, LUM), 0.02) * pq.nh.w;
    float mu = max(dot(rd, sd), 0.0);

    // world point for the noise; the sky (and land beyond the edge) uses the point at D on its ray
    vec3 wp = cam + rd * min(L, D);
    vec2 xz = wp.xz;
    float edge_n = fbm3(xz * (1.0 / 320.0));                         // 40 m cells
    float De = D * (1.0 + pq.nk.w * (edge_n - 0.5) * 2.0);

    // the ground the fog lies on (world height; before the average knows it: below Link, from the C side)
    vec4 g3 = texelFetch(avg_tex, ivec2(3, 0), 0);
    float hb = g3.a > 0.0 ? g3.x : pq.nw.z;
    float s0 = pq.nh.y * De;                                         // the near ground stays free
    float Lend = min(L, De);
    float Lg = max(Lend - s0, 0.0);

    // wisps: streaks lying in the layer (2 m over the ground level where the ray goes down through it), long along the wind, slow
    float ts = p.time_s;
    float tl = rd.y < -0.01 ? clamp((hb + 2.0 - cam.y) / rd.y, s0, max(Lend, s0)) : Lend;
    vec2 xw = cam.xz + rd.xz * tl;
    const vec2 WD = vec2(0.8, 0.6);
    float along = dot(xw - pq.nw.xy, WD), across = dot(xw, vec2(-WD.y, WD.x));
    float hy = max(cam.y + rd.y * tl - hb - 2.0, 0.0);              // over the layer only: shallow rays meet the haze in layers, not columns; in hollows no contour rings
    vec2 q1 = vec2(along * (1.0 / 260.0), across * (1.0 / 160.0) + hy * (1.0 / 90.0));   // billowy valley clouds with natural grassy gaps
    float w1 = fbm3(q1);
    float w2 = fbm3(q1 * vec2(1.9, 2.2) + vec2(0.37 - ts * 0.003, 0.11) + vec2(w1 * 0.22, w1 * 0.14));
    float cloud = smoothstep(0.32, 0.78, w1 * 0.55 + w2 * 0.45);
    float wisp = mix(0.08, 2.35, cloud);

    // ground layer: integral of G exp(-k (h - hb)) along the ray from s0 to the end (below the ground level at most e^3 thicker)
    float k = max(pq.nh.x, 1e-4);
    float h_start = cam.y + rd.y * s0;
    float kd = k * rd.y * Lg;
    float shape = abs(kd) > 1e-3 ? (1.0 - exp(-kd)) / kd : 1.0 - 0.5 * kd;
    float near_fade = smoothstep(0.0, 0.22 * De, Lg);
    float far_boost = mix(1.0, 1.35, smoothstep(0.55 * De, 0.95 * De, Lend));
    float tau_g = 4.8 * pq.nw.w / D * exp(min(-k * (h_start - hb), 3.0)) * Lg * shape * wisp * near_fade * far_boost;
    float fog_g = min(1.0 - exp(-tau_g), mix(pq.nk.z, 0.70, day_f));   // (0.88 in sprint 2: a gold-white wall, blitz-1.png)
    // air haze: thin, from the fog's start (sprint 3; 0.15 De before) toward the edge, gives the far land its colour (cap nk.y by day, half the night cap by night)
    float tau_a = 0.35 * max(Lend - s0, 0.0) / D * mix(0.85, 1.15, w1);
    float fog_a = min(1.0 - exp(-tau_a), mix(pq.nk.z * 0.5, pq.nk.y, day_f));

    // colours. Air: horizon below, sky above, toward the sun its haze (wider when it is low); moon blue by night
    vec3 fogc = mix(hor * 0.97, mix(hor, skyc, 0.45), smoothstep(-0.05, 0.35, rd.y));
    fogc = mix(moon_c, fogc, day_f);
    float lobe = pow(mu, mix(9.0, 2.6, low)) * s_on * pq.nh.z * mix(0.45, 1.0, day_f);
    fogc = mix(fogc, sunc, clamp(lobe * (0.5 + 0.5 * low), 0.0, 0.92));
    // ground fog by day: lit cream under a high sun, gold under a low one, glowing toward it (back light); by night cool silver-blue, brighter than the land
    float gold = mix(0.40, 1.0, low * s_on);
    vec3 g_day = mix(vec3(1.0, 0.96, 0.86), vec3(1.0, 0.85, 0.54), gold) * max(hl * 1.15, 0.12) * mix(1.0, 1.25, mu);
    g_day += sunc * pow(mu, mix(5.0, 2.0, low)) * 0.65 * s_on * pq.nh.z;
    vec3 g_night = vec3(0.64, 0.82, 1.12) * max(hl * 5.2, 0.12) + sunc * pow(mu, 6.0) * 0.48 * s_on;
    vec3 gc = mix(g_night, g_day, day_f);

    // beyond the edge: the world's picture, else the sky's colour at that height; the same fog over it as over the sky
    // sprint 2: without the picture the land fades out earlier (its tiles end in steps before the cut: a stair line against the sky), and land pixels next to the sky
    // (2.5 px around) fade too: a soft, irregular outline instead of the stairs (nebel-ohne-pano.png)
    float np_ = pq.cn.y > 0.5 ? 0.0 : 1.0;
    float edge = skyp ? 0.0 : smoothstep(mix(0.86, 0.58, np_) * De, mix(1.0, 0.84, np_) * De, L);
    if (!skyp && np_ > 0.5 && L > 0.45 * De) {   // with the picture its land covers the stairs
        vec2 px = 2.5 / vec2(textureSize(depth, 0));
        float ns = 0.0;
        for (int i = 0; i < 4; i++) {
            vec2 off = vec2(i == 0 ? px.x : i == 1 ? -px.x : 0.0, i == 2 ? px.y : i == 3 ? -px.y : 0.0);
            ns += textureLod(depth, uv + off, 0.0).r >= 1.0 ? 0.25 : 0.0;
        }
        edge = max(edge, ns * smoothstep(0.45 * De, 0.8 * De, L) * (0.75 + 0.5 * edge_n));
    }
    vec3 back = mix(hor, skyc, smoothstep(0.0, 0.3, rd.y));
    back = mix(back, sunc, clamp(pow(mu, 6.0) * s_on * 0.5, 0.0, 0.6));
    if (pq.cn.y > 0.5 && (skyp || L > 0.8 * De)) {
        vec4 pz = pano_at(ray, skyp ? 0.0 : z, max(skt.rgb, vec3(0.02)), mix(0.08, 1.0, day_f) * mix(1.0, 0.45, dusk));   // (nacht.png: day-bright at dusk)
        if (!skyp) edge *= mix(0.4, 1.0, pz.a);   // sprint 3: no stored land behind (a tree newer than the picture): it stays, under the haze, not sky-coloured (dunst-25.png)
        if (pz.a > 0.0) {
            vec3 land = mix(pz.rgb, back, 0.15);   // (0.25 before sprint 2: far silhouettes stay readable, the air haze over them does the rest)
            if (skyp) { edge = pz.a * smoothstep(0.03, 0.08, skt.a); back = land; }
            else back = mix(back, land, pz.a);
        }
    }

    // light shafts: march toward the sun on depth (sky and land past the edge let light through) and the scene's brightness there
    vec3 shaft = vec3(0.0);
    vec3 sv = vec3(dot(sd, pq.cr.xyz), dot(sd, pq.cu.xyz), dot(sd, pq.cf.xyz));
    float sh_k = pq.nk.x * s_on * mix(0.35, 1.0, day_f) * (0.45 + 0.75 * low);
    if (sh_k > 0.005 && sv.z > 0.02) {
        vec2 suv = vec2(sv.x / (sv.z * pq.cr.w * pq.cu.w) * 0.5 + 0.5, 0.5 - sv.y / (sv.z * pq.cr.w) * 0.5);
        vec2 dl = suv - uv;
        float jit = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        float acc = 0.0, wt = 1.0, wsum = 0.0, sl = max(dot(skyc, LUM), 0.03);
        for (int i = 0; i < 12; i++) {
            vec2 q = uv + dl * ((float(i) + jit) / 12.0) * 0.95;
            if (q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0) { acc += wt * 0.6; wsum += wt; wt *= 0.93; continue; }   // off screen: open sky
            float wq = textureLod(depth, q, 0.0).r;
            float lit = wq >= 1.0 ? 1.0 : smoothstep(0.80 * D, D, view_z(wq) * length(cam_ray(q)));
            if (p.wind > 0.5) lit *= clamp(dot(textureLod(scene, q, 0.0).rgb, LUM) / sl, 0.25, 2.5);
            acc += lit * wt; wsum += wt; wt *= 0.93;
        }
        float a = acc / max(wsum, 1e-3);
        float dist = length((uv - suv) * vec2(pq.cu.w, 1.0));
        a *= 0.35 + 0.65 * exp(-dist * 1.6);
        a *= 0.45 + 0.55 * clamp(L / D, 0.0, 1.0);                     // light in the air: less in front of near things
        shaft = sunc * a * sh_k;
    }

    // premultiplied: (scene or what lies behind the edge) under the ground fog under the air haze, plus the shafts
    float tr = (1.0 - fog_g) * (1.0 - fog_a);
    float a_out = 1.0 - (1.0 - edge) * tr;
    vec3 rgb = back * edge * tr + gc * fog_g * (1.0 - fog_a) + fogc * fog_a + shaft;
    o = vec4(rgb, a_out);
}
