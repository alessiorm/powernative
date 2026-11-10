#version 450
// FSR 1 RCAS: sharpens the EASU output (tex, the intermediate image, the picture unturned) into the swapchain image. The swapchain pixel q is turned back to the picture's
// pixel by q.x * m.xy + q.y * m.zw + t: the letterbox corner, and for a pre-rotated swapchain the quarter or half turn (vka_present.c fsr_copy)
//
// AMD's FsrRcasF (ffx_fsr1.h, 32-bit path, no denoise), written out as ndsr_rcas.comp does, with its two limiters' reciprocals kept finite: AMD's exact reciprocals of
// 4 * max(ring) and 4 * min(ring) - 4 are infinite where the ring is black (0) or white (1), 0 * inf is NaN, and SPIR-V's FMin / FMax leave a NaN operand undefined.
// Qualcomm's driver returns the NaN (ndsr_rcas.comp); here the present's own RCAS kept AMD's form. With reciprocals of a value at least 2^-20 away from zero the
// limiter there is large and finite (no sharpening at the extremes)
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(push_constant) uniform P { uvec4 con0; ivec4 m; ivec2 t; } pc;
layout(location = 0) out vec4 o;
const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;   // FSR_RCAS_LIMIT
const float TINY = 1.0 / 1048576.0;
// Clamped: RCAS reads a 3x3 neighbourhood, and the replay leaves robustness off, so the edge pixels must not read outside the image
vec3 ld(ivec2 p) { return texelFetch(tex, clamp(p, ivec2(0), textureSize(tex, 0) - 1), 0).rgb; }
float rmax3(float a, float b, float c) { return max(a, max(b, c)); }
void main() {
    ivec2 q = ivec2(gl_FragCoord.xy);
    ivec2 p = q.x * pc.m.xy + q.y * pc.m.zw + pc.t;
    vec3 b = ld(p + ivec2(0, -1)), d = ld(p + ivec2(-1, 0)), e = ld(p), f = ld(p + ivec2(1, 0)), h = ld(p + ivec2(0, 1));
    vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));
    vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(TINY));                       // AMD: min(mn4, e) * rcp(4 * mx4)
    vec3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, vec3(-TINY));        // AMD: (1 - max(mx4, e)) * rcp(4 * mn4 - 4)
    vec3 lobe3 = max(-hitMin, hitMax);
    float lobe = max(-RCAS_LIMIT, min(rmax3(lobe3.r, lobe3.g, lobe3.b), 0.0)) * uintBitsToFloat(pc.con0.x);   // con0.x: the sharpness (FsrRcasCon)
    o = vec4((lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0), 1.0);           // (4 * lobe + 1 >= 0.25)
}
