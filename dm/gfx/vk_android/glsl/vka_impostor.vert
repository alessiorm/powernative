#version 450
// DM_OOT_IMPOSTOR (vka_impostor.h): one instance a card, a triangle strip of 4 vertices. The card stands upright through the model's box centre and turns about the
// vertical toward the camera; the atlas view is the one whose bake direction is nearest the direction to the camera in the model's own frame (two blended).
#extension GL_GOOGLE_include_directive : require
#include "vka_impostor.glsl"
layout(std430, binding = 2) readonly buffer I { Inst i[]; } inst;
layout(location = 0) out vec2 v_uv;
layout(location = 1) flat out vec4 v_lay;      // layer view a, layer view b (albedo; normal = + half), weight of b, fade
layout(location = 2) flat out vec3 v_right;
layout(location = 3) flat out vec3 v_tocam;

void main() {
    Inst q = inst.i[gl_InstanceIndex];
    vec3 c = q.pos_yaw.xyz + vec3(0.0, q.sc_cy_ext_t.y, 0.0);
    vec3 d = c - p.np.xyz;
    float dxz = length(d.xz);
    vec2 tc = dxz > 1e-3 ? -d.xz / dxz : vec2(0.0, 1.0);          // toward the camera, horizontal
    vec3 right = vec3(tc.y, 0.0, -tc.x);
    float ext = q.sc_cy_ext_t.z;
    vec2 k = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    vec3 pos = c + right * ((k.x * 2.0 - 1.0) * ext) + vec3(0.0, (1.0 - k.y * 2.0) * ext, 0.0);
    vec3 v = to_view(pos);
    float n = p.cf.w, f = p.np.w;
    gl_Position = vec4(v.x / (p.cr.w * p.cu.w), -v.y / p.cr.w, f * (v.z - n) / (f - n), v.z);   // the scene's depth convention (as grass c)
    v_uv = k;
    // view: azimuth of the camera in the model's frame (bake: direction (sin a, ., cos a) toward the camera), row by the camera's height over the centre
    float naz = p.lit.x;
    float a = atan(tc.x, tc.y) - q.pos_yaw.w;
    float s = fract(a / 6.2831853) * naz;
    float k0 = floor(s), w = s - k0;
    float el = degrees(atan(-d.y, max(dxz, 1e-3)));
    float row = el > p.lit.y * 0.5 ? 1.0 : 0.0;
    float t = q.sc_cy_ext_t.w, base = t * p.prm.w + row * naz;
    v_lay = vec4(base + k0, base + mod(k0 + 1.0, naz), w, 0.0);
    // fade: in over the band's near edge (the real model still stands there), out before the far end
    float fade = smoothstep(p.prm.x - 0.5 * p.prm.y, p.prm.x + 0.5 * p.prm.y, dxz) * (1.0 - smoothstep(p.prm.z - 50.0, p.prm.z, dxz));
    v_lay.w = fade;
    v_right = right; v_tocam = vec3(tc.x, 0.0, tc.y);
}
