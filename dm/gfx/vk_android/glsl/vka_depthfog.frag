#version 450
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 1) uniform sampler2D noise;
layout(set = 0, binding = 2) uniform sampler2D avg_tex;
layout(set = 0, binding = 3) uniform sampler2D scene;
layout(set = 0, binding = 4) uniform U { vec4 cr, cu, cf, cs, ck, cn; } pq;   // ck.w: DM_VK_DEPTH_FOG_CAP (any game); cn.x: DM_OOT_PANO_NIGHT (the night fog over the picture at most, 0: no picture at night); DM_OOT_PANO: camera right/up/forward (cr.w: tan of the half fovy, cu.w: aspect, cf.w: 1 = on), cs.x: far to decode the depth with, cs.yzw: camera - the picture's origin, ck.rgb: sky colour at capture
layout(set = 0, binding = 5) uniform sampler2D pano;   // 2048x384 equirect (1024x192 before sprint 2) from the origin, yaw by atan(z, x), elevation +45..-20 deg; rgb Reinhard, a = land's log distance (0: none)
layout(push_constant) uniform P {
    layout(offset = 32) vec4 col;
    vec4 hcol;
    float n, f, s, e, sky, gl, style, time_s, day, wind;
} p;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;

float dist01(float w) {
    float fd = pq.cf.w > 0.5 ? pq.cs.x : p.f;   // a capture frame is drawn with the game's own far plane (cs.x; else cs.x = p.f); p.f stays the usual cut
    float z = p.gl > 0.5
        ? 2.0 * p.n * fd / (fd + p.n - (2.0 * w - 1.0) * (fd - p.n))
        : p.n * fd / (fd - w * (fd - p.n));
    return (z - p.n) / (p.f - p.n);
}

// The picture by direction v from its origin: bilinear over the land texels only (cov: their weight), a = the nearest-weighted texel's distance
vec4 pano_tex(vec3 v, out float cov) {
    cov = 0.0;
    float pv = (0.7853982 - asin(clamp(v.y, -1.0, 1.0))) / 1.1344640;
    if (pv < 0.0 || pv > 1.0) return vec4(0.0);
    vec2 f = vec2((atan(v.z, v.x) * 0.1591549 + 0.5) * 2048.0, pv * 384.0) - 0.5;
    ivec2 i0 = ivec2(floor(f));
    vec2 fr = f - vec2(i0);
    vec3 acc = vec3(0.0);
    float best = 0.0, dc = 0.0;
    for (int k = 0; k < 4; k++) {
        ivec2 o = ivec2(k & 1, k >> 1);
        vec4 t = texelFetch(pano, ivec2((i0.x + o.x) & 2047, clamp(i0.y + o.y, 0, 383)), 0);
        float wk = (o.x == 1 ? fr.x : 1.0 - fr.x) * (o.y == 1 ? fr.y : 1.0 - fr.y);
        if (t.a > 0.0) { acc += t.rgb * wk; cov += wk; if (wk > best) { best = wk; dc = t.a; } }
    }
    if (cov < 0.001) return vec4(0.0);
    return vec4(acc / cov, 16.0 * exp((dc * 255.0 - 1.0) / 254.0 * 7.6009025));
}

// The land behind the cut from here: z > 0 a known view depth (the edge band), else the ray is walked to the stored land; retinted by the sky now over the sky at
// capture, aerial toward the sky; a = coverage
vec4 pano_at(vec2 uv, float z, vec3 sky_now, vec3 air, float lo) {
    vec3 o = pq.cs.yzw;
    vec3 ray = pq.cf.xyz + pq.cr.xyz * ((uv.x * 2.0 - 1.0) * pq.cr.w * pq.cu.w) + pq.cu.xyz * ((1.0 - 2.0 * uv.y) * pq.cr.w);   // 1 along forward
    float cov;
    vec4 t;
    if (z > 0.0) t = pano_tex(normalize(o + ray * z), cov);
    else {
        vec3 r = normalize(ray);
        float tr = 1.5 * p.f, b = dot(o, r);
        for (int k = 0; k < 3; k++) {
            t = pano_tex(normalize(o + r * tr), cov);
            float q = b * b - dot(o, o) + t.a * t.a;
            if (cov <= 0.0 || q < 0.0) break;
            tr = max(sqrt(q) - b, p.f);   // where the ray meets the sphere of the stored distance
        }
    }
    if (cov <= 0.0) return vec4(0.0);
    vec3 r2 = t.rgb;
    vec3 c = r2 / max(1.0 - r2, vec3(0.04));
    c *= clamp(sky_now / max(pq.ck.rgb, vec3(0.05)), vec3(lo), vec3(2.2));   // (lo: 0.35 by day, down to 0.06 at night: the day picture darkens with the sky)
    return vec4(mix(c, air, 0.35), clamp(cov, 0.0, 1.0));
}

void main() {
    float w = textureLod(depth, uv, 0.0).r;
    if (pq.cf.w > 0.5 && pq.cs.x > p.f * 1.01 && w < 1.0 && dist01(w) > 1.0) w = 1.0;   // capture frame: what lies beyond the usual cut is drawn as the sky is
    if (w >= 1.0 && p.sky < 0.5) discard;
    float d = pq.cf.w > 0.5 ? min(dist01(w), 1.0) : dist01(w);
    float s1 = smoothstep(p.s, p.e, d);
    vec3 c = p.col.rgb;
    float t = s1;
    float u = 0.0;
    float day_f = 0.0;
    vec3 w_horz = vec3(0.0);
    if (p.style > 0.5 || p.hcol.a > 0.001 || p.day > 0.5) {
        u = clamp((d - p.s) / max(p.e - p.s, 0.001), 0.0, 1.0);
    }
    if (p.style > 0.5) {
        float s2 = s1 * s1 * (3.0 - 2.0 * s1);
        t = mix(s1, s2, 0.5);
        c = mix(p.col.rgb, p.hcol.rgb, smoothstep(0.15, 1.0, u));
    }
    if (p.day > 0.5) {
        vec4 env = texelFetch(avg_tex, ivec2(0, 0), 0);
        w_horz = max(env.rgb, vec3(0.03));
        vec3 w_near = max(w_horz * 0.84, vec3(0.025));
        c = mix(w_near, w_horz, smoothstep(0.15, 1.0, u));
        day_f = smoothstep(0.12, 0.45, env.a);
    }
    // DM_OOT_PANO: the pure sky above the horizon (texel 1: rgb, a = sky share of the upper rows); no sky in view (indoors): no panorama, edge as before
    vec3 edge_c = w_horz;
    vec4 pz = vec4(0.0);
    if (pq.cf.w > 0.5 && (day_f > 0.001 || pq.cn.x > 0.0) && (w >= 1.0 || d > 0.93)) {   // only behind the cut and in the edge band (at night only with DM_OOT_PANO_NIGHT)
        vec4 sk = texelFetch(avg_tex, ivec2(1, 0), 0);
        float sk_on = smoothstep(0.03, 0.08, sk.a);
        if (sk_on > 0.001) {
            vec3 sky_c = mix(w_horz, max(sk.rgb, vec3(0.03)), sk_on);
            float lum0 = dot(sky_c, vec3(0.2126, 0.7152, 0.0722));
            pz = pano_at(uv, w < 1.0 ? p.n + d * (p.f - p.n) : 0.0, max(sk.rgb, vec3(0.03)), mix(sky_c, vec3(lum0), 0.15), pq.cn.x > 0.0 ? mix(0.06, 0.35, day_f) : 0.35);
            pz.a *= sk_on;
            edge_c = mix(sky_c, pz.rgb, pz.a);
        }
    }
    // Night smoke only (x (1 - day_f)): A7's look in A8.1's rim window
    float amt = p.hcol.a * (1.0 - day_f);
    if (amt > 0.001 && u > 0.45 && u < 0.99) {
        float rim = smoothstep(0.45, 0.70, u) * (1.0 - smoothstep(0.90, 0.99, u));
        float ts = p.time_s;
        vec2 w1 = textureLod(noise, (uv + vec2(-0.018 * ts, -0.014 * ts)) * vec2(0.28, 0.72), 0.0).rg * 2.0 - 1.0;
        vec2 w2 = textureLod(noise, (uv + vec2(-0.032 * ts,  0.022 * ts)) * vec2(0.55, 1.35) + w1 * 0.14, 0.0).rg * 2.0 - 1.0;
        vec2 q = (uv + vec2(-0.042 * ts, 0.004 * ts)) * vec2(0.32, 0.96)
               + w1 * vec2(0.10, 0.20) + w2 * vec2(0.05, 0.10);
        float fbm = textureLod(noise, q, 0.0).r * 0.48
                  + textureLod(noise, q * 2.03 + vec2(-0.011 * ts,  0.007 * ts) + w2 * 0.06, 0.0).g * 0.27
                  + textureLod(noise, q * 4.07 + vec2(-0.021 * ts, -0.011 * ts), 0.0).r * 0.15
                  + textureLod(noise, q * 8.13 + vec2(-0.035 * ts,  0.015 * ts), 0.0).g * 0.10;
        float smoke = smoothstep(0.35, 0.75, fbm);
        // Only thin base fog before u = 0.93 so the draw-distance cut (>= 0.97) stays 100 % sealed.
        float gap_w = 1.0 - smoothstep(0.84, 0.93, u);
        float t_gap = t * (1.0 - 0.65 * amt * rim * gap_w * (1.0 - smoke));
        float t_band = smoke * amt * rim * 0.72;
        t = clamp(t_gap + t_band, 0.0, 1.0);
        // the fog colour of the mode (DAY: the live world colour), no brightening
        vec3 band_c = p.day > 0.5 ? c : (p.style > 0.5 ? p.hcol.rgb : p.col.rgb);
        c = mix(c, band_c, clamp(smoke * amt * rim, 0.0, 0.85));
    }
    // DM_VK_DEPTH_FOG_CAP (pq.ck.w, 0: off): in front of the cut at most this opaque, full only in the edge band, so a near fog is never a wall
    if (pq.ck.w > 0.0) t = min(t, mix(pq.ck.w, 1.0, smoothstep(0.93, 1.0, d)));
    float a_n = p.col.a * t;
    // Night layer (x (1 - day_f)), DM_OOT_PANO_NIGHT: the picture is a wall behind the fog and smoke, which cover it (and the edge band's land in front of it) at most
    // cn.x, so the land shows through dark; the cut stays sealed where the picture has none. cn.x = 0: exactly the fog as before
    float pn = pq.cn.x > 0.0 ? pz.a : 0.0;
    float aN = mix(a_n, min(a_n, pq.cn.x), pn);
    vec3 pmN = c * aN;
    if (w >= 1.0) { pmN += pz.rgb * pn * (1.0 - aN); aN = 1.0 - (1.0 - aN) * (1.0 - pn); }
    if (day_f < 0.001) { o = pn > 0.0 ? vec4(pmN / max(aN, 0.0001), aN) : vec4(c, a_n); return; }
    // Day layer, premultiplied (pd = colour * coverage over the scene, ad = coverage): wind veil, then aerial perspective, then the far haze band
    vec3 pd = vec3(0.0);
    float ad = 0.0;
    if (w < 1.0) {
        float ts = p.time_s;
        float m = p.wind > 0.5 ? 0.65 * smoothstep(0.30, 0.55, u) * (1.0 - smoothstep(0.93, 1.0, d)) : 0.0;
        if (m > 0.001) {
            vec2 px = 1.0 / vec2(textureSize(depth, 0));
            vec2 nq = uv * vec2(1.6, 5.0) + vec2(-0.55 * ts, 0.02 * ts);
            vec2 n1 = textureLod(noise, nq, 0.0).rg * 2.0 - 1.0;
            vec2 n2 = textureLod(noise, nq * 2.1 + vec2(-0.9 * ts, 0.0), 0.0).rg * 2.0 - 1.0;
            vec2 uv2 = clamp(uv + (n1 * 0.7 + n2 * 0.3) * vec2(6.0, 4.0) * px, px, 1.0 - px);
            // never pull near geometry (Link) into the veil
            float u2 = clamp((dist01(textureLod(depth, uv2, 0.0).r) - p.s) / max(p.e - p.s, 0.001), 0.0, 1.0);
            if (u2 < 0.30) uv2 = uv;
            vec2 bx = vec2(1.5 * px.x, 0.0);
            vec3 refr = 0.5 * (textureLod(scene, uv2 - bx, 0.0).rgb + textureLod(scene, uv2 + bx, 0.0).rgb);
            float st = smoothstep(0.72, 0.95, textureLod(noise, uv * vec2(0.9, 14.0) + vec2(-1.1 * ts, 0.0), 0.0).r);
            refr *= 1.0 + 0.10 * st;
            pd = refr * m;
            ad = m;
        }
        float lum = dot(w_horz, vec3(0.2126, 0.7152, 0.0722));
        vec3 air_c = mix(w_horz, vec3(lum), 0.25);
        float k = 0.22 * smoothstep(0.25, 0.90, u);
        pd = pd * (1.0 - k) + air_c * k;
        ad = 1.0 - (1.0 - ad) * (1.0 - k);
        // edge haze by d (near..cut), not u: u saturates at the fog's end (~40 m), so u 0.88.. covered everything up to the cut as one flat wall
        float tb = smoothstep(0.93, 1.0, d);
        pd = pd * (1.0 - tb) + edge_c * tb;
        ad = 1.0 - (1.0 - ad) * (1.0 - tb);
    } else if (pz.a > 0.0) {
        pd = pz.rgb * pz.a;
        ad = pz.a;
    }
    float a = mix(aN, ad, day_f);
    vec3 pm = mix(pmN, pd, day_f);
    o = vec4(pm / max(a, 0.0001), a);
}
