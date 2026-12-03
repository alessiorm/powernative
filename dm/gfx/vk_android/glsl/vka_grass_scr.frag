#version 450
// DM_OOT_GRASS=3 (vka_grass.h): the blade's colour; hidden where the scene is nearer than the blade (the pass has no depth attachment: the test is done here, as alpha
// with blending SRC_ALPHA / ONE_MINUS_SRC_ALPHA, no discard: PowerVR's hidden surface removal stays on)
layout(set = 0, binding = 0) uniform sampler2D depth;
layout(set = 0, binding = 2) uniform U { vec4 cr, cu, cf, cs; } pq;
layout(push_constant) uniform P { float n, gl; } p;
layout(location = 0) in vec3 v_col;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o;

void main() {
    float w = texelFetch(depth, ivec2(gl_FragCoord.xy), 0).r;
    float fd = pq.cs.x;
    float z = w >= 1.0 ? 1e9 : (p.gl > 0.5 ? 2.0 * p.n * fd / (fd + p.n - (2.0 * w - 1.0) * (fd - p.n)) : p.n * fd / (fd - w * (fd - p.n)));
    o = vec4(v_col, v_z <= z + 0.04 + 0.01 * v_z ? 1.0 : 0.0);
}
