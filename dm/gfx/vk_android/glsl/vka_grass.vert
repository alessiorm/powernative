#version 450

layout(set = 0, binding = 0, std430) readonly buffer GrassBuf {
    uvec4 data[];
} gbuf;

layout(set = 0, binding = 1) uniform GrassParams {
    vec4 m0;
    vec4 m1;
    vec4 m2;
    vec4 cam_time;   // xyz: camera world pos, w: time_sec
    vec4 sky_fade;   // rgb: time-of-day tint, w: max_dist (35.0 m)
} gp;

layout(push_constant) uniform Push {
    mat4 vp;
} pc;

layout(location = 0) out float v_tip;
layout(location = 1) out vec3 v_tint;

void main() {
    uint idx = uint(gl_InstanceIndex);
    uvec4 w0 = gbuf.data[idx * 2u];
    vec3 lp = uintBitsToFloat(w0.xyz);

    if (any(isnan(lp)) || any(isinf(lp)) || dot(lp, lp) < 1e-6) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_tip = 0.0;
        v_tint = vec3(1.0);
        return;
    }

    vec4 lp4 = vec4(lp, 1.0);
    vec3 wp = vec3(dot(gp.m0, lp4), dot(gp.m1, lp4), dot(gp.m2, lp4));

    float maxd = gp.sky_fade.w;
    float dist = length(wp.xz - gp.cam_time.xz);
    float h_fade = smoothstep(maxd, 22.0, dist);
    float h_rand = fract(sin(float(idx) * 12.9898) * 43758.5453);
    if (dist > maxd || h_rand > h_fade) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_tip = 0.0;
        v_tint = vec3(1.0);
        return;
    }

    float raw_h = uintBitsToFloat(w0.w);
    float h = (!isnan(raw_h) && !isinf(raw_h) && raw_h > 0.05 && raw_h < 3.0)
            ? clamp(raw_h, 0.25, 1.5)
            : 0.55;
    h *= h_fade;

    float ang = fract(sin(float(idx) * 78.233) * 43758.5453) * 6.2831853;
    vec3 side = vec3(cos(ang), 0.0, sin(ang));
    vec3 lean = vec3(-sin(ang), 0.0, cos(ang));

    int vid = gl_VertexIndex;
    float t = vid < 2 ? 0.0 : (vid == 2 ? 0.52 : 1.0);
    float w_off = vid == 0 ? -0.045 : (vid == 1 ? 0.045 : (vid == 2 ? -0.022 : 0.0));

    float wind = sin(wp.x * 0.4 + wp.z * 0.3 + gp.cam_time.w * 1.8) * t * t * 0.14;
    vec3 pos = wp + side * w_off + vec3(0.0, t * h, 0.0) + lean * (t * t * 0.10 * h + wind);

    gl_Position = pc.vp * vec4(pos, 1.0);
    v_tip = t;
    v_tint = gp.sky_fade.rgb;
}
