// DM_VK_FERN_CACHE (vka_fern.h): shared by vka_fern.comp and vka_fern_put.frag. Cameras as the impostor's (vka_impostor.glsl): right + tan(fovy/2), up + aspect,
// forward + near plane, position + far plane; the scene's depth = f (z - n) / ((f - n) z) of the view distance z along the forward axis.
struct Cam { vec4 r; vec4 u; vec4 f; vec4 p; };
layout(std430, binding = 7) readonly buffer Prm {
    Cam o;      // the camera the old layer was made with
    Cam c;      // this frame's camera
    vec4 a;     // x: D (m, nearer is never cached), y: the oldest age kept (frames), z: 1 = the old layer is usable, w: width
    vec4 b;     // x: height, y: the band's start B0 (m; this frame's pixels from here are kept, the slices start at D), z: haze amount (0 off), w: shimmer (pixels, 0 off)
    vec4 t;     // x: seconds (slow noise), y: 1 = the light average is there (haze colours)
} p;
float view_z(float d, Cam k) { float n = k.f.w, f = k.p.w; return f * n / (f - d * (f - n)); }
float depth_of(float z, Cam k) { float n = k.f.w, f = k.p.w; return f * (z - n) / ((f - n) * z); }
vec3 world_of(vec2 px, float z, Cam k, vec2 wh) {
    vec2 ndc = (px + 0.5) / wh * 2.0 - 1.0;
    float t = k.r.w, asp = k.u.w;
    return k.p.xyz + k.r.xyz * (ndc.x * t * asp * z) + k.u.xyz * (-ndc.y * t * z) + k.f.xyz * z;
}
vec3 view_of(vec3 q, Cam k) { vec3 v = q - k.p.xyz; return vec3(dot(v, k.r.xyz), dot(v, k.u.xyz), dot(v, k.f.xyz)); }
vec2 pixel_of(vec3 v, Cam k, vec2 wh) {
    vec2 ndc = vec2(v.x / (k.r.w * k.u.w * v.z), -v.y / (k.r.w * v.z));
    return (ndc * 0.5 + 0.5) * wh - 0.5;
}
