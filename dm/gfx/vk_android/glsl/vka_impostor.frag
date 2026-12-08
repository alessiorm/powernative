#version 450
// DM_OOT_IMPOSTOR (vka_impostor.h): no blending. The baked coverage (thin branches < 1) x the optional near fade is dithered (4x4) and the pixels below it discarded
// (review 08.12.: alpha-to-coverage at one sample is punch-through on PowerVR as well, discard is the same and certain). The atlas colour is sRGB bytes in a UNORM image:
// made linear here (the scene is linear). Light: the depth fog's horizon average (texel 0) as the light level and its sun direction
// (texel 2, its confidence in w) on the baked normal; the haze is drawn after and lies over the card by its depth.
#extension GL_GOOGLE_include_directive : require
precision mediump float;
#include "vka_impostor.glsl"
layout(binding = 0) uniform mediump sampler2DArray atlas;
layout(binding = 1) uniform mediump sampler2D avg;
layout(location = 0) in vec2 v_uv;
layout(location = 1) flat in vec4 v_lay;
layout(location = 2) flat in vec3 v_right;
layout(location = 3) flat in vec3 v_tocam;
layout(location = 0) out vec4 o;

void main() {
    float half_l = float(textureSize(atlas, 0).z / 2);
    vec4 a = mix(texture(atlas, vec3(v_uv, v_lay.x)), texture(atlas, vec3(v_uv, v_lay.y)), v_lay.z);
    vec4 b = mix(texture(atlas, vec3(v_uv, v_lay.x + half_l)), texture(atlas, vec3(v_uv, v_lay.y + half_l)), v_lay.z);
    vec2 nc = b.xy * 2.0 - 1.0;
    vec3 nw = normalize(v_right * nc.x + vec3(0.0, 1.0, 0.0) * nc.y + v_tocam * sqrt(max(1.0 - dot(nc, nc), 0.0)));
    vec4 l0 = texelFetch(avg, ivec2(0, 0), 0), sun = texelFetch(avg, ivec2(2, 0), 0);
    float sw = clamp(sun.w, 0.0, 1.0) * p.lit.w;
    float ndl = max(dot(nw, normalize(sun.xyz + vec3(0.0, 1e-4, 0.0))), 0.0);
    vec3 light = l0.rgb * p.lit.z * mix(1.0, 0.45 + 1.1 * ndl, sw);
    ivec2 g = ivec2(gl_FragCoord.xy) & 3;
    float th = (float((g.x ^ g.y) * 4 + g.y) + 0.5) / 16.0;   // (a cheap 4x4 pattern: XOR-Bayer)
    if (a.a * v_lay.w < th) discard;
    vec3 alb = pow(a.rgb, vec3(2.2));   // sRGB -> linear (close enough at 8 bit)
    o = vec4(alb * light, 1.0);
}
