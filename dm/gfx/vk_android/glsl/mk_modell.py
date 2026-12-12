# Makes the vertex shaders of DM_VK_MODELL_VS (vka_modell.h) from the spirv-cross GLSL of Ocarina of Time Switch 2's Model.Product.110 mesh shaders, and
# ../vka_modell_spv.h with their SPIR-V and a key table:
#   python -I mk_modell.py <ndk dir> <dir of <key>.mesh (spirv-cross --version 460 --vulkan-semantics of the translated mesh SPIR-V)> <key> [<key> ...]
# Every Model mesh shader has one layout (bcdec/MODELL-MESH-VS-2026-12-10.md): 32 lanes, a meshlet a workgroup, at most 64 vertices and 126 triangles; lane l writes
# vertices min(l, n-1) and min(l + 32, n-1) through mesh_plane_store and the 3 index bytes of triangles min(l + 32 k, p-1), k = 0..3, into a shared list at
# 4 + 3 t + j (its word 3: the triangle count p, written by lane 0); its only subgroup use is gl_SubgroupInvocationID (no ballot, no shuffle); the meshlet comes
# from the task payload (word 4 + workgroup), which the Model task a5288d0a fills with the visible meshlets of the draw's level of detail.
# Here, without the task (its depth-grid loop hung the GPU, 03.12.): instance = meshlet slot g of the draw (task workgroup * 32 + lane, gl_InstanceIndex), its level of
# detail chosen as a5288d0a does (c4[5].w >> (c3[66].x * 4 (+16 if c3[66].z & 1) & 28) & 15, c3 the task stage's at binding 63: 0 = meshlets [0, h[5]), else [h[4+lod], h[5+lod]) of the header h
# at c0[<hdr>], the mesh shader's own meshlet header); no culling. Vertex = corner c of triangle c / 3: the body runs as lane t & 31 to learn the triangle's vertex
# v, then as lane v & 31 to get that vertex's words. Corners of absent triangles or meshlets fall outside the clip volume.
import glob, os, re, struct, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__))
tools = os.path.dirname(glob.glob(os.path.join(sys.argv[1], 'shader-tools', '*', 'glslc*'))[0])
src_dir, keys = sys.argv[2], sys.argv[3:]
NL = '\n'


def make(key):
    t = open(os.path.join(src_dir, key + '.mesh'), encoding='utf-8').read()
    head, sep, mainsrc = t.partition('\nvoid main()\n')
    assert sep, key
    t = head

    def sub1(a, b):
        nonlocal t
        assert t.count(a) == 1, (key, a[:80], t.count(a)); t = t.replace(a, b)

    t = t.replace('#extension GL_KHR_shader_subgroup_basic : require\n', '')
    sub1('#version 460\n', '#version 450\n')
    t = re.sub(r'\) buffer (cp_s\d|uintPointer|uvec4Pointer)\b', r') readonly buffer \1', t)
    outs = re.findall(r'layout\(location = (\d+)\) out vec4 mesh_out\d+\[64\];\n', t)
    t = re.sub(r'layout\(location = (\d+)\) out vec4 mesh_out(\d+)\[64\];\n', r'layout(location = \1) out vec4 o_l\2;\n', t)
    assert 'perprimitive' not in t and 'out vec4 mesh_out' not in t, key
    sh = re.findall(r'shared uint (_\d+)\[(\d+)\];\n', t)
    one = [n for n, s in sh if s == '1']; lst = [n for n, s in sh if s == '512']
    assert len(one) == 1 and len(lst) == 1 and len(sh) == 2, (key, sh)
    L = lst[0]
    t = re.sub(r'shared uint (_\d+)\[(\d+)\];\n', r'uint \1[\2];\n', t)
    m = re.search(r'shared uint mesh_vertex_copy\[(\d+)\];\n', t); assert m, key
    t = t.replace(m.group(0), '')
    # mesh_plane_store: total words, the plane's row (32 x words a vertex), words a vertex, vertices
    m = re.search(r'void mesh_plane_store\(uint (_\d+), uint (_\d+)\)\n\{\n    if \(\1 < (\d+)u\)\n    \{\n        uint (_\d+) = \1 % (\d+)u;\n'
                  r'        uint (_\d+) = \(\(\1 / \5u\) \* 32u\) \+ \(\4 & 31u\);\n        if \(\6 < 64u\)\n        \{\n'
                  r'            mesh_vertex_copy\[\(\6 \* (\d+)u\) \+ \(\4 >> 5u\)\] = \2;\n        \}\n    \}\n\}\n', t)
    assert m, key
    W = int(m.group(7)); assert int(m.group(5)) == 32 * W and int(m.group(3)) == 64 * W, key
    t = t.replace(m.group(0), 'void mesh_plane_store(uint a, uint v)\n{\n    if (a < %du)\n    {\n        uint r = a %% %du;\n'
                  '        if ((a / %du) * 32u + (r & 31u) == g_wantv) g_o[r >> 5u] = v;\n    }\n}\n' % (64 * W, 32 * W, 32 * W))
    # the triangle count (lane 0's store): from every lane
    m = re.search(r'\n    if \(!(_\d+)\)\n    \{\n        int (_\d+) = (_\d+) & 255;\n        %s\[3\] = uint\(\2\);\n    \}\n' % L, t)
    assert m, key
    t = t.replace(m.group(0), '\n    g_np = uint(%s & 255);\n' % m.group(3))
    # the index bytes: only the wanted one
    n0 = len(re.findall(r'\b%s\[' % L, t)) - 1   # (less its declaration)
    t, k = re.subn(r'\n( *)%s\[(_\d+)\] = uint\((_\d+)\);' % L, r'\n\1if (uint(\2) == g_wanti) g_idx = uint(\3);', t)
    assert k == 12 and n0 == 12, (key, k, n0)
    # the meshlet: the payload word of this workgroup (spirv-cross leaves the payload undeclared)
    k = len(re.findall(r'\b_\d+\[int\(_\d+\)\]', t))
    pay = re.findall(r'uintBitsToFloat\((_\d+)\[int\((_\d+)\)\]\)', t)
    pay = [p for p in pay if not re.search(r'\b%s\[' % p[0], head.split('\nvoid ')[0])]   # not a declared array
    assert len(pay) == 1, (key, pay)
    t = t.replace('uintBitsToFloat(%s[int(%s)])' % pay[0], 'uintBitsToFloat(g_meshlet)')
    assert t.count('gl_WorkGroupID.x') == 2, key
    t = t.replace('gl_WorkGroupID.x', '0u')   # (word 4 of the payload: never the fallback to the workgroup index)
    t = t.replace('gl_SubgroupInvocationID', 'g_lane')
    hdr = re.findall(r'floatBitsToInt\(cp_c0_1\._m0\[(\d+)\]\.x\) \+ 16;', t)
    assert hdr, key
    hdr = hdr[0]
    for c in ('cp_c3_1', 'cp_c4_1', 'cp_s0_1'):
        assert c in t, (key, c)
    t = t.replace('uint %s[512];\n' % L, '')   # (its stores are gone)
    bad = re.search(r'\b%s\[|mesh_vertex_copy|subgroup|gl_Subgroup|gl_WorkGroupID|gl_LocalInvocation|barrier|atomic[A-Z]|cp_s\d_1\._m0\[[^]]*\] = ' % L, t)
    assert not bad, (key, bad.group(0))
    body = re.findall(r'\nvoid (_\d+)\(\)\n\{', t); assert len(body) == 1, (key, body)
    globs = 'uint g_lane, g_meshlet, g_wantv, g_wanti, g_idx, g_np;\nuint g_o[%d];\n' % W
    t = re.sub(r'\n(uint _\d+\[1\];\n)', '\n' + globs + r'\1', t, count=1)
    assert globs in t, key
    # the first vertex's words as main sets them before the body (0, w = 1.0 at some), and its outputs
    init = re.findall(r'\n    mesh_vertex_copy\[(_\d+)( \+ (\d+)u)?\] = (\d+)u;', mainsrc)
    base = init[0][0]
    ini = {int(o or 0): v for b, _, o, v in init if b == base}
    assert len(ini) == W, (key, len(ini), W)
    outl = re.findall(r'\n    mesh_out(\d+)\[gl_LocalInvocationIndex\] = (vec4\([^;]*\));', mainsrc)
    assert sorted(int(o) for o, _ in outl) == sorted(int(o) for o in outs), key
    oo = ''
    for o, e in outl:
        e = re.sub(r'mesh_vertex_copy\[_\d+ \+ (\d+)u\]', r'g_o[\1]', e)
        assert 'mesh_vertex_copy' not in e, key
        oo += '    o_l%s = %s;\n' % (o, e)
    note = ('// DM_VK_MODELL_VS (vka_modell.h): Ocarina of Time Switch 2\'s Model mesh shader %s as a vertex shader. Generated by glsl/mk_modell.py from its\n'
            '// spirv-cross GLSL: edit the generator, not this file.\n' % key)
    t = t.replace('#version 450\n', '#version 450\n' + note, 1)
    main = CULL + '''
void main()
{
    uint g = uint(gl_InstanceIndex) & 0x3fffffffu, c = uint(gl_VertexIndex), tri = c / 3u;
    bool cull = (uint(gl_InstanceIndex) & 0x40000000u) != 0u;   // DM_VK_MODELL_CULL: firstInstance bit 30
    int h = floatBitsToInt(cp_c0_1._m0[%(hdr)s].x), hb = h & (-64);
    // the task's own c3 (binding 63): the mesh stage's c3 need not be the task's (12.12.: holes on the horizon only with MODELL_VS=1)
    int sh = (floatBitsToInt(cp_t3_1._m0[66].x) << 2) + (((floatBitsToInt(cp_t3_1._m0[66].z) & 1) != 0) ? 16 : 0);
    uint lod = (floatBitsToUint(cp_c4_1._m0[5].w) >> uint(sh & 28)) & 15u;
    uint first = lod != 0u ? cp_s0_1._m0[(h + 16 + int(lod) * 4 - hb) >> 2] : 0u;
    uint end = cp_s0_1._m0[(h + 20 + int(lod) * 4 - hb) >> 2];
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    if (tri >= 126u || g >= end - first || end < first) return;
    g_meshlet = g + first;
    if (cull && !cull_visible(h, hb, g_meshlet)) return;   // before the body: a culled meshlet costs only the test
    // pass 0: the triangle's lane gives its vertex; pass 1: the vertex's lane gives its words (a loop the compiler cannot unroll: the body once in the module)
    uint v = 0u;
    for (int p = 0; p < 2 + min(gl_InstanceIndex, 0); p++)
    {
        g_lane = p == 0 ? (tri & 31u) : (v & 31u);
        g_wanti = p == 0 ? tri * 3u + 4u + (c %% 3u) : 0xffffffffu;
        g_wantv = p == 0 ? 0xffffffffu : v;
        g_idx = 63u; g_np = 0u;
%(init)s        %(body)s();
        if (p == 0)
        {
            if (tri >= g_np) return;
            v = min(g_idx, 63u);
        }
    }
    float z = uintBitsToFloat(g_o[2]), w = uintBitsToFloat(g_o[3]);
    gl_Position = vec4(uintBitsToFloat(g_o[0]), uintBitsToFloat(g_o[1]), dm_gl_depth ? fma(z, 0.5, w * 0.5) : z, w);
%(outs)s}
''' % {'hdr': hdr, 'body': body[0], 'outs': oo, 'init': ''.join('        g_o[%d] = %su;\n' % (i, ini[i]) for i in range(W))}
    vert = os.path.join(here, 'modell', key + '.vert')
    open(vert, 'w', newline=NL).write(t + main)
    spv = vert + '.spv'
    subprocess.check_call([os.path.join(tools, 'glslc'), '--target-env=vulkan1.1', '-o', spv, vert])
    subprocess.check_call([os.path.join(tools, 'spirv-val'), '--target-env', 'vulkan1.1', spv])
    b = open(spv, 'rb').read(); os.remove(spv)
    return struct.unpack('<%dI' % (len(b) // 4), b), W, len(outs)


# DM_VK_MODELL_CULL: the meshlet tests of the task a5288d0a itself (its SPIR-V, bcdec/MODELL-MESH-VS-2026-12-10.md "Culling"), on the task stage's c3 (binding 63,
# vka_turf.h VKA_MODELL_T3: not the mesh stage's c3) and the mesh stage's c4 / storage 0 (the same as the task's in the log of 12.12.). Meshlet m's record is at
# h + 8 m (4 + bitCount(H4 & 0x1f000) + bitCount(H4 & 0xc00)): +84..+99 a 21-bit box (H0..H2 its origin, H3 its scale), +100 an octahedral normal, +108 the cone's cut.
# Kept in the task's order and with its own flags (c3[120].x): 2 normal cone, 4 bounding sphere against near / far (c3[157]) and the four side planes c3[183..186], 16
# the coarse depth grid (c3[193] cells, floats from c3 word 780) over the sphere's screen rectangle. Left out (they only cull more): the box refinements (16 / 32) and the
# box's own grid pass (128). c3[145].x & 4 is the game's "draw everything". The grid loop is what hung the GPU through compute (03.12.): here at most 16 cells, a larger
# cover counts as visible, and a grid or view matrix that does not look like one turns the test off
CULL = '''
layout(set = 0, binding = 63, std140) uniform cp_t3
{
    vec4 _m0[4096];
} cp_t3_1;

uint cull_w(int b) { return cp_s0_1._m0[b >> 2]; }
float cull_c3f(int i) { return cp_t3_1._m0[i >> 2][i & 3]; }

bool cull_visible(int h, int hb, uint m)
{
    uint fl = floatBitsToUint(cp_t3_1._m0[120].x);
    if ((floatBitsToUint(cp_t3_1._m0[145].x) & 4u) != 0u) return true;
    vec4 V0 = cp_t3_1._m0[161], V1 = cp_t3_1._m0[162], V2 = cp_t3_1._m0[163];
    if (abs(dot(V0.xyz, V0.xyz) - 1.0) > 0.02 || abs(dot(V1.xyz, V1.xyz) - 1.0) > 0.02 || abs(dot(V2.xyz, V2.xyz) - 1.0) > 0.02) return true;   // not a view matrix
    int o = h - hb;
    uint H4 = cull_w(o + 16);
    float sc = uintBitsToFloat(cull_w(o + 12));
    vec3 org = vec3(uintBitsToFloat(cull_w(o)), uintBitsToFloat(cull_w(o + 4)), uintBitsToFloat(cull_w(o + 8)));
    int b = o + int((m * (uint(bitCount(H4 & 0x1f000u) + bitCount(H4 & 0xc00u)) + 4u)) << 3u);
    uint A = cull_w(b + 84), B = cull_w(b + 88), C = cull_w(b + 92), D = cull_w(b + 96);
    vec3 mn = fma(vec3(sc), vec3(float(A & 0x1fffffu), float(((A >> 21u) | (B << 11u)) & 0x1fffffu), float((B >> 10u) & 0x1fffffu)), org);
    vec3 mx = fma(vec3(float(C & 0x1fffffu), float(((C >> 21u) | (D << 11u)) & 0x1fffffu), float((D >> 10u) & 0x1fffffu)), vec3(sc), mn);
    // model-view: the view rows c3[161..163] times the model rows c4[0..2], its translation moved by c4[4].xyz
    vec4 W0 = cp_c4_1._m0[0], W1 = cp_c4_1._m0[1], W2 = cp_c4_1._m0[2];
    vec3 t = vec3(W0.w, W1.w, W2.w) + cp_c4_1._m0[4].xyz;
    vec3 M0 = V0.x * W0.xyz + V0.y * W1.xyz + V0.z * W2.xyz, M1 = V1.x * W0.xyz + V1.y * W1.xyz + V1.z * W2.xyz, M2 = V2.x * W0.xyz + V2.y * W1.xyz + V2.z * W2.xyz;
    vec3 T = vec3(dot(V0.xyz, t) + V0.w, dot(V1.xyz, t) + V1.w, dot(V2.xyz, t) + V2.w);
    vec3 p0 = vec3(dot(M0, mn), dot(M1, mn), dot(M2, mn)) + T, p1 = vec3(dot(M0, mx), dot(M1, mx), dot(M2, mx)) + T;
    vec3 c = 0.5 * (p0 + p1);
    float r = length(p0 - c);
    if ((fl & 2u) != 0u) {   // normal cone: the whole meshlet faces away
        uint E = cull_w(b + 100);
        vec2 e = fma(vec2(float(E & 255u), float((E >> 8u) & 255u)), vec2(0.00784313772), vec2(-1.0));
        float ax = 1.0 - abs(e.x);
        vec3 n = vec3(e, ax - abs(e.y));
        if (!(ax >= abs(e.y))) n.xy = vec2(e.x >= 0.0 ? 1.0 - abs(e.y) : abs(e.y) - 1.0, e.y >= 0.0 ? ax : -ax);
        n = normalize(n);
        vec3 nv = normalize(vec3(dot(M0, n), dot(M1, n), dot(M2, n)));
        float cut = float((cull_w(b + 108) >> 10u) & 63u) * 0.0158730168;
        if (cp_t3_1._m0[170].z < -0.5 ? dot(c, nv) >= fma(length(c), cut, r) : cut <= -nv.z) return false;
    }
    float near = (fl & 1u) == 0u ? cp_t3_1._m0[157].x : -10000000.0, far = (fl & 64u) == 0u ? cp_t3_1._m0[157].y : 10000000.0;
    if ((fl & 4u) != 0u) {   // bounding sphere: before near, past far, outside a side plane
        if (near - r > -c.z || far < -c.z - r) return false;
        for (int k = 0; k < 4; k++) { vec4 P = cp_t3_1._m0[183 + k]; if (r < dot(P.xyz, c) - P.w) return false; }
    }
    if ((fl & 16u) != 0u && -c.z - r > near) {   // the coarse depth grid over the sphere's screen rectangle
        int gw = floatBitsToInt(cp_t3_1._m0[193].x), gh = floatBitsToInt(cp_t3_1._m0[193].y);
        if (gw < 1 || gh < 1 || gw > 256 || gh > 256 || 780 + gw * gh > 16384) return true;
        float tx = sqrt(c.x * c.x + c.z * c.z - r * r), ty = sqrt(c.y * c.y + c.z * c.z - r * r);
        float sx = 0.5 * cp_t3_1._m0[167].x, sy = -0.5 * cp_t3_1._m0[168].y;
        float fx0 = fma((c.x * tx + c.z * r) / (c.x * r - c.z * tx), sx, 0.5) * float(gw), fx1 = fma((c.x * tx - c.z * r) / (-c.z * tx - c.x * r), sx, 0.5) * float(gw);
        float fy0 = fma((c.y * ty - c.z * r) / (-c.z * ty - c.y * r), sy, 0.5) * float(gh), fy1 = fma((c.y * ty + c.z * r) / (c.y * r - c.z * ty), sy, 0.5) * float(gh);
        int x0 = min(max(0, int(fx0)), gw - 1), x1 = min(max(0, int(fx1)), gw - 1), y0 = min(max(0, int(fy0)), gh - 1), y1 = min(max(0, int(fy1)), gh - 1);
        if (x0 <= x1 && y0 <= y1 && (x1 - x0 + 1) * (y1 - y0 + 1) > 16) return true;   // shortcut: a cover past 16 cells is not tested; raise if the log shows many
        float d = 0.0;
        for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y++) d = max(d, abs(cull_c3f(780 + y * gw + x)));
        if (!(d >= -c.z - r)) return false;
    }
    return true;
}
'''

os.makedirs(os.path.join(here, 'modell'), exist_ok=True)
out = ['// SPIR-V of DM_VK_MODELL_VS (vka_modell.h): Ocarina of Time Switch 2\'s Model.Product.110 mesh shaders as vertex shaders, made by glsl/mk_modell.py from',
       '// glsl/modell/<key>.vert (glslc --target-env=vulkan1.1, spirv-val clean). Edit the generator, not this file.',
       '#pragma once', '#include <stdint.h>']
tab = []
for key in sorted(keys):
    w, W, no = make(key)
    out += ['static const uint32_t vka_modell_%s[%d] = {' % (key, len(w))]
    out += ['    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',' for i in range(0, len(w), 8)] + ['};']
    tab.append('    {UINT64_C(0x%s), vka_modell_%s, sizeof vka_modell_%s},   // %d words a vertex, %d outputs' % (key, key, key, W, no))
    print(key, W, no, len(w), file=sys.stderr)
out += ['static const struct { uint64_t key; const uint32_t *spv; uint32_t size; } vka_modell_tab[] = {   // sorted by key'] + tab + ['};']
open(os.path.join(here, '..', 'vka_modell_spv.h'), 'w', newline=NL).write(NL.join(out) + NL)
