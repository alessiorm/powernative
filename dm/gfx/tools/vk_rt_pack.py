"""Link translator results and RTCore manifests for Android Vulkan replay.

Generate triangle jobs from the split package, then pack the matching
xlate_run results with --results. See android/SHADERS.md. All outputs stay
in the game work folder. The host checks both shader and metadata hashes.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path
import struct
import subprocess

import vk_android_spv as spv


def lower_pointers(m):
    # Addresses enter the translator as a pair of words. SPIR-V permits a
    # direct pointer bitcast from uvec2, including on devices without Int64.
    wide = {i for i, t in m.types.items() if t[0] & 65535 == 21 and t[2] == 64}
    pair = {i for i, t in m.types.items() if t[0] & 65535 == 23 and t[3] == 2 and
            m.types[t[2]][0] & 65535 == 21 and m.types[t[2]][2:] == [32, 0]}
    casts = {x[2]: x[3] for x in m.ins if x[0] & 65535 == 124 and x[1] in wide}
    pairs = {x[2] for x in m.ins if len(x) >= 3 and x[1] in pair}
    for x in m.ins:
        if len(x) >= 3 and x[1] in wide and x[0] & 65535 not in (21, 124):
            raise ValueError('unsupported 64-bit arithmetic')
    converted = set()
    for x in m.ins:
        if x[0] & 65535 == 120 and x[3] in casts:
            if casts[x[3]] not in pairs:
                raise ValueError('unexpected address type')
            converted.add(x[3])
            x[0], x[3] = 4 << 16 | 124, casts[x[3]]
    if converted != casts.keys():
        raise ValueError('unsupported 64-bit arithmetic')
    m.ins = [x for x in m.ins if not (x[0] & 65535 == 124 and x[1] in wide or
             x[0] & 65535 == 21 and x[1] in wide or x[0] & 65535 == 17 and x[1] == 11)]
    m.index()


def android_module(data, result):
    m = spv.Module(data)
    if 4472 not in m.caps or [17, 8, 4, 1] not in m.modes:
        raise ValueError('expected an 8x4x1 ray-query compute shader')
    spv.strip_unused_caps(m)
    lower_pointers(m)
    # Set 1 is the existing bindless pool. The fixed set 0 ABI is shared by
    # all programs independently of the translator's allocation order.
    slots = {'support_buffer': 0, 'rt_scene': 1, 'rt_dispatch': 2, 'rt_errors': 3,
             'rt_instance_sbt': 4, 'cp_c3': 5, 'cp_c0': 6}
    for b in result['sbufs']:
        if b['cb_slot'] != 255 or b['cb_offset'] not in (0, 1):
            raise ValueError('unsupported storage descriptor')
        slots['cp_s' + str(b['slot'])] = 7 + b['cb_offset']
    remap = {}
    surfaces = set()
    for var, dec in m.decos.items():
        if 33 not in dec:
            continue
        name = m.names[var]
        binding, = dec[33]
        if name in slots:
            remap[var] = (0, slots[name])
        elif name.endswith('_cb0_40000000'):
            pool, = [b for b in result['textures'] if b['binding'] == binding]
            if pool['array'] not in (1048576, 4096):
                raise ValueError('unexpected pool capacity')
            remap[var] = (1, int(pool['array'] == 4096))
        else:
            image, = [b for b in result['images'] if b['binding'] == binding]
            off = image['handle'] * 4 - result['rt']['descriptor_offset'] - 0x550
            if image['cbuf_slot'] != 3 or off % 8 or not 0 <= off < 64 or image['type'] != 3:
                raise ValueError('unsupported image slot')
            surfaces.add(off // 8)
            remap[var] = (0, 9 + ['R32G32B32A32Float', 'R32G32B32A32Sint', 'R32G32B32A32Uint'].index(image['format']))
    if len(surfaces) != 1 or len(set(remap.values())) != len(remap):
        raise ValueError('expected one typed output surface and unique bindings')
    for x in m.ins:
        if x[0] & 65535 == 71 and x[1] in remap and x[2] in (33, 34):
            x[3] = remap[x[1]][x[2] == 33]
    for x in m.types.values():
        if x[0] & 65535 == 25 and x[7] == 2:
            x[8] = 0  # the output view selects the storage format
    m.index()
    spv.formatless_storage_caps(m)
    return m.data(), surfaces.pop()


def variant_key(plan):
    return 'rt_' + hashlib.sha256(json.dumps(plan, sort_keys=True).encode()).hexdigest()[:32]


def package(manifest, results, dest, validator, optimizer=None):
    name = manifest.stem
    plan = json.loads(manifest.read_text())
    if variant_key(plan) != name:
        raise ValueError('RT variant manifest does not match job key')
    path, = results.rglob(name + '.spv')
    result = json.loads(path.with_suffix('.res.json').read_text())
    rt = result['rt']
    if not 1 <= len(plan['modules']) <= 64 or rt['parameter_words'] != 28:
        raise ValueError('unsupported RT membership table')
    if result['key'] != name or rt['entries'] != plan['rt']['entries'] or rt['version'] != 1:
        raise ValueError('RT program and translation disagree')
    if any(r['data'] for r in plan['resources']):
        raise ValueError('unsupported initialized RT resources')
    data, surface = android_module(path.read_bytes(), result)
    output = dest / (name + '.spv')
    output.write_bytes(data)
    if optimizer:
        # Keep calls intact. General -O aggressively inlines the entire RT
        # continuation graph and multiplies mobile driver compilation memory.
        subprocess.run([optimizer, '--target-env=vulkan1.3', '--eliminate-dead-code-aggressive',
                        '--ccp', '--simplify-instructions', '--eliminate-dead-branches', '--merge-blocks',
                        '--eliminate-local-single-block', '--eliminate-local-single-store', '--ssa-rewrite',
                        '--eliminate-dead-code-aggressive', '--simplify-instructions', '--redundancy-elimination',
                        '--eliminate-dead-code-aggressive', '--compact-ids', str(output), '-o', str(output)], check=True)
        data = output.read_bytes()
    subprocess.run([validator, '--target-env', 'vulkan1.3', str(output)], check=True)
    records = bytearray()
    for mod in plan['modules']:
        primary, = [e for e in mod['entries'] if e['region_index'] == 0]
        mask = 0
        for e in mod['entries']:
            if not 1 <= e['id'] < 64:
                raise ValueError('unsupported RT entry ID')
            mask |= 1 << e['id']
        slots = rt['as_slots_by_module'][str(mod['address'])]
        records += struct.pack('<8s32sIIIIQ', bytes.fromhex(mod['key']), bytes.fromhex(mod['metadata_sha256']),
                               mod['length'], primary['id'], primary['kind'], sum(1 << i for i in slots), mask)
    header = struct.pack('<8I', len(plan['modules']), len(data), surface, rt['core_offset'], rt['descriptor_offset'],
                         rt['local_bytes'], rt['local_bias'], rt['parameter_words'])
    return header + records + data


def specialize(root, dest):
    """Emit the NVN direct triangle profile: one raygen, closest hit and miss.

    A single program linked with every sibling raygen makes mobile drivers
    inline paths no dispatch can take. Match a variant by all three hashes
    at registration. Never infer shader identity from game names.
    """
    import csv
    import itertools
    import dmsh_rt_build as rt

    items = {}
    with (root / 'rt_modules.bin').open('rb') as binary, (root / 'rt_modules.tsv').open(encoding='utf8') as index:
        for i, row in enumerate(csv.DictReader(index, delimiter='\t')):
            header = binary.read(56)
            if len(header) != 56 or header[:8] != b'BTCDBTCD' or int(row['index']) != i:
                raise ValueError('inconsistent module package')
            ctl_size, code_size = struct.unpack_from('<II', header, 40)
            code = binary.read(code_size)
            control = binary.read(ctl_size)
            if len(control) != ctl_size or len(code) != code_size:
                raise ValueError('truncated RT module')
            key = row['dm_ctl_sha16']
            if key in items:
                raise ValueError('duplicate RT module key')
            items[key] = dict(key=key, control=control, code=code)
        if binary.read(1):
            raise ValueError('unindexed RT module data')
    dest.mkdir(parents=True, exist_ok=True)
    jobs = []
    for path in sorted(root.glob('rt_*.manifest')):
        modules = json.loads(path.read_text())['modules']
        stages = {0: [], 7: [], 8: []}
        for mod in modules:
            primary, = [e for e in mod['entries'] if e['region_index'] == 0]
            item = items[mod['key']]
            for field in ('control', 'code'):
                if hashlib.sha256(item[field]).hexdigest() != mod[field + '_sha256']:
                    raise ValueError(f'RT {field} hash mismatch')
            stages[primary['kind']].append(item)
        if not all(stages.values()):
            raise ValueError('direct launch needs raygen, closest hit and miss')
        for group in itertools.product(*stages.values()):
            if len(jobs) >= 128:
                raise ValueError('too many program combinations, select a smaller input package')
            plan = rt.make_job(group)
            name = variant_key(plan.manifest)
            job, = json.loads(path.with_suffix('.json').read_text())
            job.update(key=name, code=name+'.code', rt=plan.rt)
            (dest / job['code']).write_bytes(plan.code)
            (dest / (name+'.manifest')).write_text(json.dumps(plan.manifest))
            jobs.append(job)
    if not jobs:
        raise ValueError('no RT modules')
    (dest / 'jobs.json').write_text(json.dumps(jobs))
    return len(jobs)


def current_manifests(root):
    # A previous split may have left other variants in the same directory.
    keys = [job['key'] for job in json.loads((root / 'jobs.json').read_text())]
    if not 1 <= len(keys) <= 128 or len(set(keys)) != len(keys):
        raise ValueError('expected 1 to 128 distinct RT jobs')
    if not all(re.fullmatch(r'rt_[0-9a-f]{32}', key) for key in keys):
        raise ValueError('invalid RT job key')
    return [root / (key + '.manifest') for key in sorted(keys)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('manifests', type=Path)
    parser.add_argument('dest', type=Path)
    parser.add_argument('--results', type=Path, help='pack translated jobs instead of generating them')
    parser.add_argument('--optimizer', help='path to spirv-opt for bounded optimization')
    parser.add_argument('--validator', default='spirv-val')
    args = parser.parse_args()
    if args.results is None:
        print(f'{specialize(args.manifests, args.dest)} direct triangle variants')
        return
    args.dest.mkdir(parents=True, exist_ok=True)
    programs = [package(m, args.results, args.dest, args.validator, args.optimizer) for m in current_manifests(args.manifests)]
    (args.dest / 'rt.vk').write_bytes(struct.pack('<4sI', b'VRT1', len(programs)) + b''.join(programs))


if __name__ == '__main__':
    main()
