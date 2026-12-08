// DM_VK_GRASS_C (vka_grass_c.h): shared by vka_grass_c.comp and vka_grass_c.vert. One tuft = one cell of a world-fixed 96 x 96 grid in front of the camera: the fine one
// (0.4 m, to 20 m: near and far list) or the outer one (1.2 m, 16 to 55 m: outer list), one dispatch each.
struct Tuft { vec4 pos_h; vec4 col_seed; vec4 flw; };   // ground point + tuft height; stylised blade colour (the game's light in it) + hash (bits); flower colour, w 1 = a clump (bush)
#ifndef TUFT_RO
#define TUFT_RO
#endif
layout(set = 0, binding = 3, std430) TUFT_RO buffer Tufts { Tuft t[]; } tufts;
// the cells' memory across frames (fine grid [0, 9216), outer [9216, 18432), slot = world cell mod 96): the last tuft a cell had, its cell and when (bits of prm.w).
// m[18432]: t.pos_h.xyz the smoothed white balance, t.col_seed the sun's world direction and confidence (0: none) from the depth fog's average (texel 2)
struct Mem { Tuft t; ivec4 key; };   // key: world cell xy, z time (float bits), w 1 = written
layout(set = 0, binding = 5, std430) TUFT_RO buffer Mems { Mem m[]; } mem;   // near list at [0, 2048), far list at [2048, 11264), outer list at [11264, 20480)
layout(push_constant) uniform P {
    vec4 cr;    // camera right, w tan(fovy / 2)
    vec4 cu;    // camera up, w aspect
    vec4 cf;    // camera forward, w near plane
    vec4 np;    // camera position, w far plane
    vec4 prm;   // x cell (m), y radius (m), z near/far switch (m), w time (s)
    vec4 ctr;   // xz grid centre, z base instance of this draw (0 near, 2048 far), w blades a tuft
    vec4 gx;    // x the score g'/r' - 1 (white-balanced) a cell needs (DM_VK_GRASS_C_GREEN / 100), y where far cells start to thin out (m), z the foot's brightness
                // (DM_VK_GRASS_C_FOOT / 100), w how far blades lean out of their tuft (DM_VK_GRASS_C_LEAN / 100)
    vec4 ex;    // x grid (0 fine, 1 outer), y the outer grid's inner radius (m, nearer cells are the fine grid's); z, w: in the compute the bush share
                // (DM_VK_GRASS_C_BUSH / 100) and the stylised colour's share (DM_VK_GRASS_C_SAT / 100), in the draws a tuft's spread (m) and the blade width scale
} p;
vec3 to_view(vec3 q) { vec3 v = q - p.np.xyz; return vec3(dot(v, p.cr.xyz), dot(v, p.cu.xyz), dot(v, p.cf.xyz)); }
uint hash(uvec2 c) { uint h = c.x * 0x8da6b343u ^ c.y * 0xd8163841u; h ^= h >> 13; h *= 0x5bd1e995u; return h ^ (h >> 15); }
float h01(uint h, uint k) { return float((h * (k * 2u + 1u) * 0x9e3779b9u) >> 8) / 16777216.0; }
