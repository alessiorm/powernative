# Makes the vertex shaders of DM_VK_MODELL_VS (vka_modell.h) from the spirv-cross GLSL of Ocarina of Time Switch 2's Model.Product.110 mesh shaders, and
# ../vka_modell_spv.h with their SPIR-V and a key table:
#   python -I mk_modell.py <ndk dir> <dir of <key>.mesh (spirv-cross --version 460 --vulkan-semantics of the translated mesh SPIR-V)> <key> [<key> ...]
# Every Model mesh shader has one layout (bcdec/MODELL-MESH-VS-2026-12-10.md): 32 lanes, a meshlet a workgroup, at most 64 vertices and 126 triangles; lane l writes
# vertices min(l, n-1) and min(l + 32, n-1) through mesh_plane_store and the 3 index bytes of triangles min(l + 32 k, p-1), k = 0..3, into a shared list at
# 4 + 3 t + j (its word 3: the triangle count p, written by lane 0); its only subgroup use is gl_SubgroupInvocationID (no ballot, no shuffle); the meshlet comes
# from the task payload (word 4 + workgroup), which the Model task a5288d0a fills with the visible meshlets of the draw's level of detail.
# Here, without the task (its depth-grid loop hung the GPU, 03.12.): instance = meshlet slot g of the draw (task workgroup * 32 + lane, gl_InstanceIndex), its level of
# detail chosen as a5288d0a does (c4[5].w >> (c3[66].x * 4 (+16 if c3[66].z & 1) & 28) & 15: 0 = meshlets [0, h[5]), else [h[4+lod], h[5+lod]) of the header h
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
    main = '''
void main()
{
    uint g = uint(gl_InstanceIndex), c = uint(gl_VertexIndex), tri = c / 3u;
    int h = floatBitsToInt(cp_c0_1._m0[%(hdr)s].x), hb = h & (-64);
    int sh = (floatBitsToInt(cp_c3_1._m0[66].x) << 2) + (((floatBitsToInt(cp_c3_1._m0[66].z) & 1) != 0) ? 16 : 0);
    uint lod = (floatBitsToUint(cp_c4_1._m0[5].w) >> uint(sh & 28)) & 15u;
    uint first = lod != 0u ? cp_s0_1._m0[(h + 16 + int(lod) * 4 - hb) >> 2] : 0u;
    uint end = cp_s0_1._m0[(h + 20 + int(lod) * 4 - hb) >> 2];
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    if (tri >= 126u || g >= end - first || end < first) return;
    g_meshlet = g + first;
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
