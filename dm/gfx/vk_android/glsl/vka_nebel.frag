#version 450
// DM_VK_NEBEL (vka_draw.c): haze over Ocarina of Time's scene, drawn where the depth fog is (after the scene, before its effects and the HUD; rule R3).
// Premultiplied output (blend ONE, ONE_MINUS_SRC_ALPHA): rgb is added light + covering colour, a how much of the scene stays hidden.
//   - Exponential height fog (Unreal's analytic integral along the view ray), base height following Link's, density 1/D: the haze follows the draw distance.
//   - Wisps: world-space noise drifting with the wind; the edge D_eff = D * (1 + amp * noise(world xz / 40 m)): stuck to the world, never a line.
//   - Beyond D_eff the land is replaced by the world's picture (DM_OOT_PANO) or the sky's colour at that height, under the same fog as the sky: no wall.
//   - Sun haze: inscatter toward the sun (stronger and wider when it is low); light shafts: depth-masked radial march toward the sun on the half-size scene copy.
//   - Night: the same pass, opacity at most nk.z (0.45), moon blue; the picture stays behind.
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1) uniform sampler2D noise;     // 64x64 RG value noise, 8-texel cells, repeat
layout(set = 0, binding = 2) uniform sampler2D avg_tex;   // texel 0 horizon average (a = lum), 1 pure sky (a = share), 2 sun/moon world direction (a = confidence, < 0 unknown)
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
layout(set = 0, binding = 5) uniform sampler2D pano;      // 1024x192 equirect, rgb Reinhard, a = log distance (0: none)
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

// ---- the world's picture (as vka_depthfog_frag, A9 + pano-fix) ----
vec4 pano_tex(vec3 v, out float cov) {
    cov = 0.0;
    float pv = (0.7853982 - asin(clamp(v.y, -1.0, 1.0))) / 1.1344640;
    if (pv < 0.0 || pv > 1.0) return vec4(0.0);
    vec2 fq = vec2((atan(v.z, v.x) * 0.1591549 + 0.5) * 1024.0, pv * 192.0) - 0.5;
    ivec2 i0 = ivec2(floor(fq));
    vec2 fr = fq - vec2(i0);
    vec3 acc = vec3(0.0);
    float best = 0.0, dc = 0.0;
    for (int k = 0; k < 4; k++) {
        ivec2 of = ivec2(k & 1, k >> 1);
        vec4 t = texelFetch(pano, ivec2((i0.x + of.x) & 1023, clamp(i0.y + of.y, 0, 191)), 0);
        float wk = (of.x == 1 ? fr.x : 1.0 - fr.x) * (of.y == 1 ? fr.y : 1.0 - fr.y);
        if (t.a > 0.0) { acc += t.rgb * wk; cov += wk; if (wk > best) { best = wk; dc = t.a; } }
    }
    if (cov < 0.001) return vec4(0.0);
    return vec4(acc / cov, 16.0 * exp((dc * 255.0 - 1.0) / 254.0 * 7.6009025));
}
vec4 pano_at(vec3 ray, float z, vec3 sky_now, float lo) {   // z > 0: known view depth, else walk the ray to the stored land; a = coverage
    vec3 org = pq.cs.yzw;
    float cov;
    vec4 t;
    if (z > 0.0) t = pano_tex(normalize(org + ray * z), cov);
    else {
        vec3 r = normalize(ray);
        float tr = 1.5 * p.f, b = dot(org, r);
        for (int k = 0; k < 3; k++) {
            t = pano_tex(normalize(org + r * tr), cov);
            float q = b * b - dot(org, org) + t.a * t.a;
            if (cov <= 0.0 || q < 0.0) break;
            tr = max(sqrt(q) - b, p.f);
        }
    }
    if (cov <= 0.0) return vec4(0.0);
    vec3 c = t.rgb / max(1.0 - t.rgb, vec3(0.04));
    c *= clamp(sky_now / max(pq.ck.rgb, vec3(0.05)), vec3(lo), vec3(2.2));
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

    // light of the moment: horizon, pure sky, day share
    vec4 env = texelFetch(avg_tex, ivec2(0, 0), 0);
    vec4 skt = texelFetch(avg_tex, ivec2(1, 0), 0);
    vec4 sun = texelFetch(avg_tex, ivec2(2, 0), 0);
    vec3 hor = max(env.rgb, vec3(0.02));
    float day_f = smoothstep(0.12, 0.45, env.a);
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

    // wisps: two layers, sheared by the wind, slow; thick in hollows, thin over ridges
    float ts = p.time_s;
    vec2 wq = (xz - pq.nw.xy) * (1.0 / 220.0);
    float w1 = fbm3(wq * vec2(1.0, 0.55) + vec2(0.0, wp.y * 0.002));
    float w2 = fbm3(wq * 2.3 + vec2(0.31 - ts * 0.004, 0.77) + w1 * 0.35);
    float wisp = mix(0.30, 1.75, smoothstep(0.28, 0.78, w1 * 0.65 + w2 * 0.35));

    // exponential height fog: integral of dens * exp(-k (h - h0)) along the ray from its start s0 to min(L, De)
    float k = max(pq.nh.x, 1e-4);
    float s0 = pq.nh.y * De;
    float Lf = max(min(L, De) - s0, 0.0);
    float h_start = cam.y + rd.y * s0;
    float dh = rd.y * Lf;
    float kd = k * dh;
    float shape = abs(kd) > 1e-3 ? (1.0 - exp(-kd)) / kd : 1.0 - 0.5 * kd;
    float dens = pq.nw.w / D * exp(-k * (h_start - pq.nw.z));
    float fog = 1.0 - exp(-dens * Lf * shape * wisp);
    fog = min(fog, mix(pq.nk.z, pq.nk.y, day_f));

    // fog colour: horizon below, sky above, sun haze toward the sun (wider when it is low), moon blue by night
    vec3 fogc = mix(hor * 0.97, mix(hor, skyc, 0.45), smoothstep(-0.05, 0.35, rd.y));
    fogc = mix(moon_c, fogc, day_f);
    float lobe = pow(mu, mix(9.0, 2.6, low)) * s_on * pq.nh.z * mix(0.45, 1.0, day_f);
    fogc = mix(fogc, sunc, clamp(lobe * (0.5 + 0.5 * low), 0.0, 0.92));

    // beyond the edge: the world's picture, else the sky's colour at that height; the same fog over it as over the sky
    float edge = skyp ? 0.0 : smoothstep(0.86 * De, De, L);
    vec3 back = mix(hor, skyc, smoothstep(0.0, 0.3, rd.y));
    back = mix(back, sunc, clamp(pow(mu, 6.0) * s_on * 0.5, 0.0, 0.6));
    if (pq.cn.y > 0.5 && (skyp || L > 0.8 * De)) {
        vec4 pz = pano_at(ray, skyp ? 0.0 : z, max(skt.rgb, vec3(0.02)), mix(0.06, 0.35, day_f));
        if (pz.a > 0.0) {
            vec3 land = mix(pz.rgb, back, 0.25);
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

    // premultiplied: scene * (1 - edge) * (1 - fog) + back * edge * (1 - fog) + fogc * fog + shafts
    float a_out = 1.0 - (1.0 - edge) * (1.0 - fog);
    vec3 rgb = back * edge * (1.0 - fog) + fogc * fog + shaft;
    o = vec4(rgb, a_out);
}
