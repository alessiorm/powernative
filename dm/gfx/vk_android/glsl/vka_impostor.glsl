// DM_OOT_IMPOSTOR (vka_impostor.h): shared by vka_impostor.vert / .frag
struct Inst { vec4 pos_yaw; vec4 sc_cy_ext_t; };   // foot (world), yaw of the model's +Z; coverage 0..1 (the CPU's dithered band), box centre above the foot, half card width (m), type index
layout(push_constant) uniform P {
    vec4 cr;    // camera right, w tan(fovy / 2)
    vec4 cu;    // camera up, w aspect
    vec4 cf;    // camera forward, w near plane
    vec4 np;    // camera position, w far plane
    vec4 prm;   // near edge of the band (m), fade width (m), far end (m), views a type
    vec4 lit;   // azimuths, elevation of the second row (degrees), light scale, sun weight
} p;
vec3 to_view(vec3 q) { vec3 v = q - p.np.xyz; return vec3(dot(v, p.cr.xyz), dot(v, p.cu.xyz), dot(v, p.cf.xyz)); }
