# Makes vka_rasen.vert (DM_VK_RASEN_VS, vka_turf.h) from the spirv-cross GLSL of Ocarina of Time Switch 2's lawn mesh shader edeefae4c37b0257 (Foliage.Product.110
# BNSH@0x216000 var0, colour pass): python -I mk_rasen.py <edeefae4c37b0257.mesh (spirv-cross --version 460 --vulkan-semantics)> vka_rasen.vert
# The mesh body (_73, one lane) stays as the game wrote it; only what a lone lane cannot do is replaced (bcdec/GRAS-DIAGNOSE-2026-12-09.md, "Rasen-VS"):
#   subgroupBallot(c) -> this lane's bit, gl_SubgroupLtMask -> 0, subgroupShuffle(x, i) -> x: the lane's blade starts at vertex 0, triangle 0 (its packing prefix 0)
#   gl_WorkGroupID.x -> record >> 4 (16 blades a workgroup, 2 lanes a blade: lane = (record & 15) << 1 | parity)
#   mesh_plane_store(a, v): kept only for the corner this vertex invocation draws (plane word a: vertex (a / 672) * 32 + (a % 672 & 31), word a % 672 >> 5)
#   the far-blade hand-off list (storage cp_s1, c0[122], read by 3fa631a8): no stores; its atomicAdd answers 128 (list full), so the blade is drawn here
#   shared _54 / _59 become private (the triangle list is fixed: see TRI); storage buffers readonly
# Also the lawn's other mesh shader 3fa631a86435d3e8 (BNSH@0x238000 var0; reads 60dd0e6e's other list, 32 blades a workgroup, one lane a blade, 3 vertices and
# one triangle a blade): python -I mk_rasen.py <3fa631a86435d3e8.mesh> vka_rasen_a.vert a
# Also Ocarina's undergrowth leaf mesh shader fed302d791a4ba43 (Foliage.Product.110 leaf var0, colour pass; reads B51 c0[51]/cp_s0 list @618592, cap 225280,
# 64-byte records @1519712, 32 leaves a workgroup, 1 lane a leaf, up to 4 vertices and 2 triangles (0,1,2) (0,2,3) a leaf):
# python -I mk_rasen.py <fed302d791a4ba43.glsl> vka_ug_leaf.vert leaf
# The same for leaf_near ecead5cd0569091f (B51 list @614496, count at +76, 1024 entries; same records and corners as leaf):
# python -I mk_rasen.py <ecead5cd0569091f.glsl> vka_ug_leafnear.vert leafnear
# and for stalk 604134a5262ff670 (B52: count at +12, cap at +48, 48-byte records @327744 read straight by record = workgroup x 32 + lane, no list; 23 words a
# corner, 4 vertices and 2 triangles (0,1,2) (2,1,3) a stalk): python -I mk_rasen.py <604134a5262ff670.glsl> vka_ug_stalk.vert stalk
# Each undergrowth part also gets its DM_VK_UG_CS pair (vka_ug_*_cs.comp / _cs.vert, see DM_VK_RASEN_CS below): the body once a record, its 4 corners to the arena
import os, re, sys
src, dst = sys.argv[1], sys.argv[2]
mode = sys.argv[3] if len(sys.argv) > 3 else ''
A = mode == 'a'        # one lane a blade (3fa631a8)
LEAF = mode in ('leaf', 'leafnear', 'stalk')  # undergrowth (DM_VK_UG_VS): one lane a record, 4 corners, 2 triangles
STALK = mode == 'stalk'
# per undergrowth part: count offset in the header, mesh outputs (location: words), words a corner, shared arrays, body function
UG = {'leaf': (12, 225280, 25, '_54', '_59', '_73', '_42'), 'leafnear': (76, 225280, 25, '_54', '_59', '_73', '_42'),
      'stalk': (12, 40960, 23, '_56', '_61', '_75', '_44')}.get(mode)
t = open(src, encoding='utf-8').read()

def sub1(a, b):
    global t
    assert t.count(a) == 1, (a[:80], t.count(a)); t = t.replace(a, b)

# the body: everything up to main()
head, sep, mesh_main = t.partition('\nvoid main()\n')
assert sep
t = head
exts = ('GL_KHR_shader_subgroup_basic', 'GL_KHR_shader_subgroup_ballot') if LEAF else ('GL_KHR_shader_subgroup_basic', 'GL_KHR_shader_subgroup_shuffle', 'GL_KHR_shader_subgroup_ballot')
for e in exts:
    sub1('#extension %s : require\n' % e, '')
if '#version 460\n' in t:
    sub1('#version 460\n', '#version 450\n')
else:
    assert '#version 450\n' in t
t = re.sub(r'\) buffer (cp_s\d|uintPointer|uvec4Pointer)\b', r') readonly buffer \1', t)
# outputs: one vertex
n_out = 0
v_max = 128 if LEAF else 96
for m in re.finditer(r'layout\(location = (\d+)\) out vec4 mesh_out(\d+)\[%d\];\n' % v_max, head):
    sub1(m.group(0), 'layout(location = %s) out vec4 o_l%s;\n' % (m.group(1), m.group(2))); n_out += 1
assert n_out == (9 if LEAF else 7)
sh1, sh2 = (UG[3], UG[4]) if LEAF else ('_54', '_59')
sub1('shared uint %s[1];' % sh1, 'uint %s[1];' % sh1)
sub1('shared uint %s[%d];' % (sh2, 128 if A else 256), 'uint %s[%d];' % (sh2, 128 if A else 256))
sub1('shared uint mesh_vertex_copy[%d];\n' % (128 * UG[2] if LEAF else 2016), '')
# the plane store: this corner's words only
m = re.search(r'void mesh_plane_store\(uint (_\d+), uint (_\d+)\)\n\{\n.*?\n\}\n', t, re.S)
assert m and 'mesh_vertex_copy[(' in m.group(0)
p_tot, p_str = (128 * UG[2], 32 * UG[2]) if LEAF else (2016, 672)
t = t.replace(m.group(0), 'void mesh_plane_store(uint a, uint v)\n{\n    if (a < %du)\n    {\n        uint r = a %% %du;\n'
              '        if ((a / %du) * 32u + (r & 31u) == g_want) { g_o[r >> 5u] = v; g_wrote = true; }\n    }\n}\n' % (p_tot, p_str, p_str))
# lone-lane subgroup
n = len(re.findall(r'subgroupBallot\(', t)); assert n == ((2 if STALK else 4) if LEAF else 6), n
t = t.replace('subgroupBallot(', 'rs_ballot(')
n = len(re.findall(r'subgroupShuffle\(', t)); assert n == (0 if LEAF else 1), n
if not LEAF:
    t = t.replace('subgroupShuffle(', 'rs_shuffle(')
assert t.count('gl_SubgroupLtMask') == 2
t = t.replace('gl_SubgroupLtMask', 'uvec4(0u)')
t = t.replace('gl_SubgroupInvocationID', 'g_lane')
assert t.count('gl_WorkGroupID.x') == 1
t = t.replace('gl_WorkGroupID.x', '(g_rec >> 5u)' if (A or LEAF) else '(g_rec >> 4u)')
if not LEAF:
    # hand-off list: no stores; the atomic says full
    ms = re.findall(r'\n( *)cp_s1_1\._m0\[int\(_\d+\)\] = [^;]*;', t)
    assert len(ms) >= 10, len(ms)
    t = re.sub(r'\n( *)cp_s1_1\._m0\[int\(_\d+\)\] = [^;]*;', '', t)
    t, k = re.subn(r'atomicAdd\(cp_s1_1\._m0\[int\(_\d+\)\], uint\(_\d+\)\)', '128u', t); assert k == 1
assert not re.search(r'cp_s\d_1\._m0\[[^]]*\] = |atomic[A-Z]|subgroup|gl_Subgroup|gl_WorkGroupID|gl_LocalInvocationIndex|mesh_vertex_copy|barrier', t), \
    re.search(r'cp_s\d_1\._m0\[[^]]*\] = |atomic[A-Z]|subgroup|gl_Subgroup|gl_WorkGroupID|gl_LocalInvocationIndex|mesh_vertex_copy|barrier', t).group(0)

n_words = UG[2] if LEAF else 21
shuf_fn = '' if LEAF else 'float rs_shuffle(float x, uint i) { return x; }\n'
globs = '''uint g_lane, g_rec, g_want;
uint g_o[%d];
bool g_wrote;
uvec4 rs_ballot(bool c) { return uvec4(c ? 1u << g_lane : 0u, 0u, 0u, 0u); }
%s''' % (n_words, shuf_fn)
g0 = 'uint %s = 0u;\n' % (UG[6] if LEAF else '_42')
assert g0 in t
t = t.replace(g0, globs + g0, 1)

# Before the body: the list's count (c0[121], count at +12 of storage cp_s0, as the body reads it). A record past it skips the body (an indirect draw runs up to
# DM_VK_RASEN_MAX / DM_VK_UG_MAX instances; the body itself tests late); a count past the limit is not a list (a header the GPU has not written): nothing drawn
cnt_off, cnt_limit = (UG[0], UG[1]) if LEAF else (12, 138240)
if STALK:
    cnt_limit = 1 << 20   # the counter runs past the cap at +48 (the body tests both); only a count past this is no header
front = '''
    {
        int hh = floatBitsToInt(cp_c0_1._m0[121].x);
        uint cnt = cp_s0_1._m0[(hh + %d - (hh & (-64))) >> 2];
        if (cnt > %du || uint(gl_InstanceIndex) >= cnt)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }
''' % (cnt_off, cnt_limit)
assert 'floatBitsToInt(cp_c0_1._m0[121].x) + %d;' % cnt_off in t and 'uintBitsToFloat(cp_s0_1._m0[' in t
main_leaf = '''
// gl_VertexIndex: corner 0-3 of the leaf's up to 2 triangles (0,1,2) (0,2,3); gl_InstanceIndex: the leaf record. Leaves past the header's count, limit, or culled: outside the clip volume.
void main()
{''' + front + '''    g_rec = uint(gl_InstanceIndex); g_want = min(uint(gl_VertexIndex), 3u); g_wrote = false;
    g_lane = g_rec & 31u;
    for (int i = 0; i < 25; i++) g_o[i] = 0u;
    g_o[3] = 1065353216u;
    _73();
    if (!g_wrote)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float z = uintBitsToFloat(g_o[2]), w = uintBitsToFloat(g_o[3]);
    gl_Position = vec4(uintBitsToFloat(g_o[0]), uintBitsToFloat(g_o[1]), dm_gl_depth ? fma(z, 0.5, w * 0.5) : z, w);
    o_l0 = vec4(uintBitsToFloat(g_o[4]), 0.0, 0.0, 1.0);
    o_l1 = vec4(uintBitsToFloat(g_o[5]), 0.0, 0.0, 1.0);
    o_l3 = vec4(uintBitsToFloat(g_o[6]), uintBitsToFloat(g_o[7]), uintBitsToFloat(g_o[8]), 1.0);
    o_l4 = vec4(uintBitsToFloat(g_o[9]), uintBitsToFloat(g_o[10]), uintBitsToFloat(g_o[11]), 1.0);
    o_l5 = vec4(uintBitsToFloat(g_o[12]), 0.0, 0.0, 1.0);
    o_l6 = vec4(uintBitsToFloat(g_o[13]), uintBitsToFloat(g_o[14]), uintBitsToFloat(g_o[15]), 1.0);
    o_l7 = vec4(uintBitsToFloat(g_o[16]), uintBitsToFloat(g_o[17]), uintBitsToFloat(g_o[18]), 1.0);
    o_l10 = vec4(uintBitsToFloat(g_o[19]), uintBitsToFloat(g_o[20]), uintBitsToFloat(g_o[21]), 1.0);
    o_l11 = vec4(uintBitsToFloat(g_o[22]), uintBitsToFloat(g_o[23]), uintBitsToFloat(g_o[24]), 1.0);
}
'''
main_a = '''
// gl_VertexIndex: corner 0-2 of the blade's one triangle (0, 1, 2); gl_InstanceIndex: the blade record. Blades past the header's count or the limit: outside the clip volume.
void main()
{''' + front + '''    g_rec = uint(gl_InstanceIndex); g_want = min(uint(gl_VertexIndex), 2u); g_wrote = false;
    g_lane = g_rec & 31u;
'''
main = '''
// gl_VertexIndex: one of the blade's 6 vertices (an indexed draw, vka_turf.h VKA_RASEN_IDX: the 4 triangles as the mesh shader lists them, lane 0 of a pair: (0,1,2)
// (1,4,2), lane 1: (1,3,4) (3,5,4); lane 0 writes vertices 0, 3, 4 and lane 1 vertices 1, 2, 5); gl_InstanceIndex: the blade record. Blades past the header's count or
// the limit: all corners outside the clip volume.
void main()
{''' + front + '''    uint k = min(uint(gl_VertexIndex), 5u);
    g_rec = uint(gl_InstanceIndex); g_want = k; g_wrote = false;
    g_lane = ((g_rec & 15u) << 1u) | ((k == 1u || k == 2u || k == 5u) ? 1u : 0u);
    for (int i = 0; i < 21; i++) g_o[i] = 0u;
    g_o[3] = 1065353216u;
    _73();
    if (!g_wrote)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float z = uintBitsToFloat(g_o[2]), w = uintBitsToFloat(g_o[3]);
    gl_Position = vec4(uintBitsToFloat(g_o[0]), uintBitsToFloat(g_o[1]), dm_gl_depth ? fma(z, 0.5, w * 0.5) : z, w);
    o_l0 = vec4(uintBitsToFloat(g_o[4]), 0.0, 0.0, 1.0);
    o_l1 = vec4(uintBitsToFloat(g_o[5]), 0.0, 0.0, 1.0);
    o_l3 = vec4(uintBitsToFloat(g_o[6]), uintBitsToFloat(g_o[7]), uintBitsToFloat(g_o[8]), 1.0);
    o_l4 = vec4(uintBitsToFloat(g_o[9]), uintBitsToFloat(g_o[10]), uintBitsToFloat(g_o[11]), 1.0);
    o_l7 = vec4(uintBitsToFloat(g_o[12]), uintBitsToFloat(g_o[13]), uintBitsToFloat(g_o[14]), 1.0);
    o_l10 = vec4(uintBitsToFloat(g_o[15]), uintBitsToFloat(g_o[16]), uintBitsToFloat(g_o[17]), 1.0);
    o_l11 = vec4(uintBitsToFloat(g_o[18]), uintBitsToFloat(g_o[19]), uintBitsToFloat(g_o[20]), 1.0);
}
'''
if LEAF:
    # the outputs as the mesh shader's main writes its first vertex, words taken from this corner's g_o
    outs = re.findall(r'\n    mesh_out(\d+)\[gl_LocalInvocationIndex\] = (vec4\(.*?\));', mesh_main)
    assert len(outs) == n_out, len(outs)
    outs = [(l, re.sub(r'mesh_vertex_copy\[_\d+ \+ (\d+)u\]', r'g_o[\1]', v)) for l, v in outs]
    assert all('mesh_vertex_copy' not in v for l, v in outs)
    main = main_leaf.replace('_73();', UG[5] + '();').replace('i < 25;', 'i < %d;' % UG[2])
    main = main[:main.index('    o_l0 = ')] + ''.join('    o_l%s = %s;\n' % lv for lv in outs) + '}\n'
    if STALK:
        main = main.replace("of the leaf's up to 2 triangles (0,1,2) (0,2,3); gl_InstanceIndex: the leaf record. Leaves", "of the stalk's 2 triangles (0,1,2) (2,1,3); gl_InstanceIndex: the stalk record. Stalks")
elif A:
    main = main_a + main[main.index('    for (int i = 0; i < 21; i++)'):]
note = ('// DM_VK_RASEN_VS (vka_turf.h): Ocarina of Time Switch 2\'s lawn mesh shader edeefae4c37b0257 (colour pass; reads foliage_mesh_turf 60dd0e6e\'s list: c0[121],\n'
        '// count at +12, record i at +16 + 48 i, limit 138240) as a vertex shader. Generated by glsl/mk_rasen.py from its spirv-cross GLSL: edit the generator, not this file.\n')
if STALK:
    note = ('// DM_VK_UG_VS (vka_turf.h): Ocarina of Time Switch 2\'s undergrowth stalk mesh shader 604134a5262ff670 (colour pass; reads B52 c0[52]+c1[0].x as cp_s0 at c0[121]:\n'
            '// count at +12, cap at +48, record i at +327744 + 48 i) as a vertex shader. Generated by glsl/mk_rasen.py from its spirv-cross GLSL: edit the generator, not this file.\n')
elif mode == 'leafnear':
    note = ('// DM_VK_UG_VS (vka_turf.h): Ocarina of Time Switch 2\'s undergrowth leaf_near mesh shader ecead5cd0569091f (colour pass; reads B51 c0[51]/cp_s0: list @614496,\n'
            '// count at +76, 1024 entries, record i at +1519712 + 64 i) as a vertex shader. Generated by glsl/mk_rasen.py from its spirv-cross GLSL: edit the generator, not this file.\n')
elif LEAF:
    note = ('// DM_VK_UG_VS (vka_turf.h): Ocarina of Time Switch 2\'s undergrowth leaf mesh shader fed302d791a4ba43 (colour pass; reads B51 c0[51]/cp_s0: list @618592,\n'
            '// count at +12, record i at +1519712 + 64 i, limit 225280) as a vertex shader. Generated by glsl/mk_rasen.py from its spirv-cross GLSL: edit the generator, not this file.\n')
elif A:
    note = note.replace('mesh shader edeefae4c37b0257 (colour pass;', 'mesh shader 3fa631a86435d3e8 (colour pass, one triangle a blade, 32 a workgroup;')
    assert '3fa631a8' in note
t = t.replace('#version 450\n', '#version 450\n' + note, 1)
open(dst, 'w', newline='\n').write(t + main)
print('ok', len(t.split('\n')), 'lines', file=sys.stderr)

# DM_VK_RASEN_CS (vka_draw.c lawn_batch): the same body as a compute shader run before the render pass opens (vka_exec.c's look-ahead), two lanes a blade (3fa631a8:
# one), each lane once; its vertices go to the arena (binding 382, VKA_MEMU_ARENA_BINDING): vertex (base + record) * NV + k, 22 words (21 output words, word 21 = 1
# when the body wrote it). A lane of a blade in the list first clears its own vertices (edeefae4 lane 0: 0, 3, 4, lane 1: 1, 2, 5, as the vertex shader above; 3fa631a8: 0-2).
# The dispatch is fixed (DM_VK_RASEN_MAX blades); lane 0 writes the draw's indirect arguments at arena word p2 (push constant): instances = min(count, cap), 0 for a
# header the GPU has not written, so blades past the count are never drawn (and not touched: the old fixed draw ran the cap's every instance).
# Then vka_rasen_cs.vert / vka_rasen_a_cs.vert read the finished vertices: gl_InstanceIndex = base + record (firstInstance = base), gl_VertexIndex = k
# DM_VK_UG_CS (vka_turf.h): the undergrowth the same way, one lane a record, its 4 corners: vertex (base + record) * 4 + k, UG[2] + 1 words (word UG[2] = 1 when written)
NV, LPB = (4, 1) if LEAF else (3, 1) if A else (6, 2)
NW = UG[2] if LEAF else 21   # output words a vertex; the vertex's stride NW + 1
c = t
for e in re.findall(r'layout\(location = \d+\) out vec4 o_l\d+;\n', c): c = c.replace(e, '')
outs = ''.join(re.findall(r'layout\(location = \d+\) out vec4 o_l\d+;\n', t)); assert outs.count('out vec4') == n_out
for e in ('invariant gl_Position;\n', 'layout(constant_id = 0) const bool dm_gl_depth = false;\n'):
    assert c.count(e) == 1, e; c = c.replace(e, '')
old = '        if ((a / %du) * 32u + (r & 31u) == g_want) { g_o[r >> 5u] = v; g_wrote = true; }\n' % p_str
assert c.count(old) == 1
if LEAF:   # (the lane's leaf starts at vertex 0: k is its corner)
    c = c.replace(old, '        uint k = (a / %du) * 32u + (r & 31u);\n'
                       '        if (k < 4u) { uint o = (g_vb + k) * %du; g_ar.w[o + (r >> 5u)] = v; g_ar.w[o + %du] = 1u; }\n' % (p_str, NW + 1, NW))
else:
    c = c.replace(old, '        uint k = (a / 672u) * 32u + (r & 31u);\n'
                       '        if (k < %du && ((g_own >> k) & 1u) != 0u) { uint o = (g_vb + k) * 22u; g_ar.w[o + (r >> 5u)] = v; g_ar.w[o + 21u] = 1u; }\n' % NV)
c = c.replace('uint g_lane, g_rec, g_want;\n', 'uint g_lane, g_rec, g_want, g_own, g_vb;\n'
              'layout(set = 0, binding = 382, std430) buffer lawn_arena { uint w[]; } g_ar;\n'
              'layout(push_constant) uniform lawn_pc { uint base; uint cap; uint p2; uint p3; } g_pc;\n', 1)
assert 'g_ar.w' in c and 'g_pc' in c and 'gl_InstanceIndex' not in c and 'gl_Position' not in c, 'compute: vertex stage names left'
cmain = '''
layout(local_size_x = 64) in;
void main()
{
    uint gid = gl_GlobalInvocationID.x;
    uint rec = gid / %(L)du;
    if (rec >= g_pc.cap) return;
    uint par = gid %% %(L)du;
    g_rec = rec; g_want = 0u; g_wrote = false;
    g_lane = %(LANE)s;
    g_own = %(OWN)s;
    g_vb = (g_pc.base + rec) * %(NV)du;
    {
        int hh = floatBitsToInt(cp_c0_1._m0[121].x);
        uint cnt = cp_s0_1._m0[(hh + 12 - (hh & (-64))) >> 2];
        bool nohdr = cnt > 138240u;   // a header the GPU has not written: nothing drawn
        if (gid == 0u && g_pc.p2 != 0u)   // the draw's arguments at word p2 (vka_draw.c draws indirect): only the list's blades, at most cap
        {
            uint a = g_pc.p2;
            g_ar.w[a] = %(VPB)du; g_ar.w[a + 1u] = nohdr ? 0u : min(cnt, g_pc.cap); g_ar.w[a + 2u] = 0u;
%(ARGS)s        }
        if (nohdr || rec >= cnt) return;   // (past the count: never drawn, nothing to clear)
    }
    for (uint k = 0u; k < %(NV)du; k++)   // a blade of the list: its vertices start as the vertex shader path's (0, w = 1, word 21 unwritten), the body writes over them
    {
        if (((g_own >> k) & 1u) == 0u) continue;
        uint o = (g_vb + k) * 22u;
        for (uint i = 0u; i < 22u; i++) g_ar.w[o + i] = 0u;
        g_ar.w[o + 3u] = 1065353216u;
    }
    _73();
}
''' % {'L': LPB, 'NV': NV, 'VPB': 3 if A else 12,
       'ARGS': '            g_ar.w[a + 3u] = g_pc.base;\n' if A else '            g_ar.w[a + 3u] = 0u; g_ar.w[a + 4u] = g_pc.base;\n', 'LANE': '(rec & 31u)' if A else '((rec & 15u) << 1u) | par', 'OWN': '7u' if A else '(par == 0u ? 25u : 38u)'}
if LEAF:   # a record past the header's count (or a header not written) leaves its 4 corners unwritten
    cf = front.replace('uint(gl_InstanceIndex)', 'rec').replace('''        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
''', '            return;\n')
    assert 'gl_' not in cf
    cmain = '''
layout(local_size_x = 64) in;
void main()
{
    uint rec = gl_GlobalInvocationID.x;
    if (rec >= g_pc.cap) return;
    g_rec = rec; g_want = 0u; g_wrote = false;
    g_lane = rec & 31u;
    g_vb = (g_pc.base + rec) * 4u;
    for (uint k = 0u; k < 4u; k++) g_ar.w[(g_vb + k) * %(W)du + %(NW)du] = 0u;   // its corners unwritten (the vertex shader draws a corner only with word %(NW)d set)
%(F)s    for (uint k = 0u; k < 4u; k++)   // a record of the list: its corners start as the vertex shader path's (0, w = 1), the body writes over them
    {
        uint o = (g_vb + k) * %(W)du;
        for (uint i = 0u; i < %(NW)du; i++) g_ar.w[o + i] = 0u;
        g_ar.w[o + 3u] = 1065353216u;
    }
    %(BODY)s();
}
''' % {'W': NW + 1, 'NW': NW, 'F': cf, 'BODY': UG[5]}
cdst = dst.replace('.vert', '_cs.comp')
c = c.replace('as a vertex shader. Generated', 'as a compute shader (%s: its vertices to the arena, before the pass). Generated' % ('DM_VK_UG_CS' if LEAF else 'DM_VK_RASEN_CS'), 1)
open(cdst, 'w', newline='\n').write(c + cmain)


# DM_VK_RASEN_GREG (vka_turf.h, the lawn only): the translator's global-memory helpers (int _f(int lo, int hi): the table cp_s3, 8 words an entry: start, end, delta (64-bit
# each), hint; the invocation's cached entry index in a private uint) read the cached entry's start and end (4 words) at every access and its delta (2 words) before the load.
# Here the cached entry's 6 words live in registers, refreshed where the helper changes its cached index: the same table words (it is read-only for the dispatch), no table load
# on a hit. Registers start 0 = the table's entry 0 (start 0, end 0: never a hit), as the cached index starts 0
def gm_regs(c):
    n = 0
    for m in list(re.finditer(r'\nint _\d+\(int _\d+, int _\d+\)\n\{\n.*?\n\}\n', c, re.S)):
        f = m.group(0)
        mm = re.search(r'float (_\d+) = uintBitsToFloat\((_\d+)\);\n    int (_\d+) = floatBitsToInt\(\1\) \* 8;\n', f)
        if not mm or 'cp_s3_1' not in f:
            continue
        cv, base, R = mm.group(2), mm.group(3), 'g_gm' + mm.group(2)
        g = f
        for k in range(4):   # the hit test: words 0-3 of the cached entry
            g, j = re.subn(r'(int (_\d+) = %s \+ %d;\n    float _\d+ = uintBitsToFloat\()cp_s3_1\._m0\[\2\]\)' % (base, k), r'\g<1>%s[%d])' % (R, k), g); assert j == 1, (cv, k, j)
        ms = re.findall(r'\n( +)%s = uint\((_\d+)\);\n' % cv, g); assert len(ms) == 1, ms
        ind, e = ms[0]
        g = g.replace('\n%s%s = uint(%s);\n' % (ind, cv, e), '\n%s%s = uint(%s);\n' % (ind, cv, e) + ''.join('%s%s[%d] = cp_s3_1._m0[%s * 8 + %d];\n' % (ind, R, k, e, k) for k in range(6)))
        # after the refresh (or on a hit) entry e's words are R: its end (2, 3) and delta (4, 5)
        for w in re.findall(r'int (_\d+) = %s \* 8;\n' % e, g):
            for v, k in re.findall(r'int (_\d+) = %s \+ (\d);\n' % w, g):
                g, j = re.subn(r'cp_s3_1\._m0\[%s\]' % v, '%s[%s]' % (R, k), g); assert j == 1, (v, j)
        left = re.findall(r'cp_s3_1\._m0\[(_\d+|[^]]*)\]', g)
        assert len(left) == 1 + 2 * 13 + 6, (cv, len(left))   # the miss path: hint word, 13 search steps of 2 words, the refresh
        g0 = 'uint %s = 0u;\n' % cv; assert c.count(g0) == 1
        c = c.replace(f, g).replace(g0, g0 + 'uint %s[6] = uint[](0u, 0u, 0u, 0u, 0u, 0u);\n' % R)
        n += 1
    assert n == 2, n   # _76 (a word) and _77 (16 bytes)
    return c


if not LEAF:
    c2 = gm_regs(c).replace('(DM_VK_RASEN_CS: its vertices', '(DM_VK_RASEN_CS with DM_VK_RASEN_GREG: the global-memory table entry in registers; its vertices', 1)
    open(dst.replace('.vert', '_cs2.comp'), 'w', newline='\n').write(c2 + cmain)
tail = main[main.index('    float z = uintBitsToFloat(g_o[2])'):]
vmain = '''#version 450
// %s (vka_draw.c lawn_batch): draws the %s vertices %s wrote to the arena before the pass. Generated by glsl/mk_rasen.py
invariant gl_Position;
layout(constant_id = 0) const bool dm_gl_depth = false;
layout(set = 0, binding = 382, std430) readonly buffer lawn_arena { uint w[]; } g_ar;
%s
void main()
{
    uint o = (uint(gl_InstanceIndex) * %du + min(uint(gl_VertexIndex), %du)) * %du;
    if (g_ar.w[o + %du] == 0u)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    uint g_o[%d];
    for (uint i = 0u; i < %du; i++) g_o[i] = g_ar.w[o + i];
''' % ('DM_VK_UG_CS' if LEAF else 'DM_VK_RASEN_CS', 'undergrowth' if LEAF else 'lawn', os.path.basename(cdst), outs, NV, NV - 1, NW + 1, NW, NW, NW) + tail
open(dst.replace('.vert', '_cs.vert'), 'w', newline='\n').write(vmain)
print('ok compute + vertex', file=sys.stderr)
