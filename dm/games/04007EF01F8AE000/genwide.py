#!/usr/bin/env python3
"""Builds the 21:9 variant's caves (patches.py _WIDE_CAVES and _WIDE_ENTRY) from the symbolic listing wide.prog, and checks them against patches.py.

  genwide.py <main> [--prog wide.prog] [--check | --write]

<main> is the game's own main (ExeFS NSO; its ZBIC segments need libzbicdec or the zbic package, as dm/tools/nso.py says) of build
db93b0125f4850601d61c3edde012f8e, or its memory image (text + ro + data) with --image.
Without --check or --write it prints the two Python values; --check compares them with patches.py (exit 1 on any difference: the
instruction bytes, their offsets or an entry point), --write puts them into patches.py.

How: the caves go into the zero padding after a ret in main+0x500000..0x600000 (runs of 5 words or more, none used by the 4:3 cuts),
filled in the listing's order and chained with b where a run ends. The fixed instructions are assembled with clang (--clang, or $CLANG,
or clang on PATH: any LLVM clang with the AArch64 target, e.g. the NDK's) and llvm-objcopy (--objcopy, $OBJCOPY); the pc-relative
ones (b, b.cond, cbz / cbnz, ldr s<n>, =<literal or shape word>) are encoded here. The literals F64, BAND and FULL take the first run;
SHIFT, STRETCH and SQUEEZE are the shape words (patches.py _SHAPE_WORDS) the host writes at load. Every word is then disassembled with
Capstone and must give the listing's mnemonic, and every offset must be zero in main and outside the 4:3 cuts.

The listing: one instruction per line, `label:` lines, `;` comments; a branch target is a label or a hex offset of main."""
import argparse, os, pathlib, re, struct, subprocess, sys, tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
BUILD = 'db93b0125f4850601d61c3edde012f8e'
RET = {0xd65f03c0, 0xd65f0fff}
LIT = {'F64': 64.0, 'BAND': 240.0, 'FULL': 1896.0}
COND = {'eq': 0, 'ne': 1, 'ge': 0xa, 'lt': 0xb, 'gt': 0xc, 'le': 0xd}


def load_patches():
    p = HERE / 'patches.py'
    ns = {'__file__': str(p)}
    exec(compile(p.read_text(encoding='utf-8'), str(p), 'exec'), ns)
    return p, ns


def load_main(path, image):
    d = pathlib.Path(path).read_bytes()
    if image: return d
    sys.path.insert(0, str(REPO / 'dm/tools'))
    import nso
    m = nso.load(d, str(path))
    if not m.build_id.hex().startswith(BUILD): sys.exit(f'{path}: build {m.build_id.hex()[:32]}, not {BUILD} (the build patches.py is for)')
    return m.image


def generate(d, prog, ns, clang, objcopy):
    used = {o for o, *_ in ns['_CUTS43']}
    slots = []
    for a in range(0x500000, 0x600000, 4):
        if struct.unpack_from('<I', d, a)[0] in RET:
            n, b = 0, a + 4
            while struct.unpack_from('<I', d, b)[0] == 0 and b not in used: n += 1; b += 4
            if n >= 5: slots.append((a + 4, n))
    shape = {'SHIFT': ns['_SHAPE_WORDS']['shift'], 'STRETCH': ns['_SHAPE_WORDS']['stretch'], 'SQUEEZE': ns['_SHAPE_WORDS']['squeeze']}
    items = []
    for l in prog.split('\n'):
        l = l.split(';')[0].strip()
        if not l: continue
        items.append(('label', l[:-1]) if l.endswith(':') else ('ins', l))
    # layout: the literals take the first run; each run keeps its last word for the chaining b unless the next instruction ends the chain
    it = iter(slots)
    lit_slot = next(it)
    assert len(LIT) <= lit_slot[1]
    litaddr = {k: lit_slot[0] + 4 * i for i, k in enumerate(LIT)}
    labels, place = {}, []
    cur, room, i = None, 0, 0
    while i < len(items):
        k, v = items[i]
        if cur is None: cur, room = next(it)
        if k == 'label':
            labels[v] = cur; i += 1; continue
        if room == 1 and not (v.startswith('b ') or v.startswith('ret')) and i + 1 < len(items):
            at = cur; cur, room = next(it); place.append((at, f'b @{cur:#x}')); continue
        place.append((cur, v)); cur += 4; room -= 1
        if v.startswith('b '): cur, room = None, 0
        i += 1

    def tgt(t):
        t = t.strip().lstrip('@')
        return labels[t] if t in labels else int(t, 16)
    fixed = sorted({v for _, v in place if not re.match(r'^(b(\.\w+)? |cbn?z |ldr s\d+, =)', v)})
    with tempfile.TemporaryDirectory() as td:
        s, o, b = (os.path.join(td, n) for n in ('fx.s', 'fx.o', 'fx.bin'))
        pathlib.Path(s).write_text('\n'.join(fixed) + '\n')
        subprocess.check_call([clang, '--target=aarch64-linux-android', '-c', s, '-o', o])
        subprocess.check_call([objcopy, '-O', 'binary', '--only-section=.text', o, b])
        raw = pathlib.Path(b).read_bytes()
    assert len(raw) == 4 * len(fixed), 'the assembler gave more or fewer words than instructions'
    enc = {v: raw[4 * j:4 * j + 4].hex() for j, v in enumerate(fixed)}
    out = []
    for a, v in place:
        m = re.match(r'^b(?:\.(\w+))? (\S+)$', v)
        if m:
            to, c = tgt(m.group(2)), m.group(1)
            if c is not None: assert abs(to - a) < (1 << 20), ('b.cond out of range', hex(a), v)
            w = (0x14000000 | (((to - a) // 4) & 0x3ffffff)) if c is None else (0x54000000 | ((((to - a) // 4) & 0x7ffff) << 5) | COND[c])
            out.append((a, w.to_bytes(4, 'little').hex(), v.replace('@', ''))); continue
        m = re.match(r'^(cbz|cbnz) x(\d+), (\S+)$', v)
        if m:
            to = tgt(m.group(3)); assert abs(to - a) < (1 << 20), ('cbz out of range', hex(a), v)
            base = 0xb4000000 if m.group(1) == 'cbz' else 0xb5000000
            out.append((a, (base | ((((to - a) // 4) & 0x7ffff) << 5) | int(m.group(2))).to_bytes(4, 'little').hex(), v.replace('@', ''))); continue
        m = re.match(r'^ldr s(\d+), =(\w+)$', v)
        if m:
            lit = litaddr.get(m.group(2)) or shape[m.group(2)]
            assert abs(lit - a) < (1 << 20)
            out.append((a, (0x1c000000 | ((((lit - a) // 4) & 0x7ffff) << 5) | int(m.group(1))).to_bytes(4, 'little').hex(), v)); continue
        out.append((a, enc[v], v))
    for k, a in litaddr.items(): out.append((a, struct.pack('<f', LIT[k]).hex(), f'.float {LIT[k]:g} ({k})'))
    for a, *_ in out: assert d[a:a + 4] == b'\0' * 4 and a not in used, f'{a:#x}: not free padding'
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    for a, w, v in out:
        if v.startswith('.float'): continue
        ins = list(md.disasm(bytes.fromhex(w), a))
        dis = f'{ins[0].mnemonic} {ins[0].op_str}' if ins else '.word'
        assert dis.split()[0].split('.')[0] == v.split()[0].split('.')[0], (hex(a), v, dis)
    return sorted(out), labels


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('main'); ap.add_argument('--image', action='store_true', help='<main> is a memory image, not the NSO')
    ap.add_argument('--prog', default=str(HERE / 'wide.prog'))
    ap.add_argument('--clang', default=os.environ.get('CLANG', 'clang')); ap.add_argument('--objcopy', default=os.environ.get('OBJCOPY', 'llvm-objcopy'))
    g = ap.add_mutually_exclusive_group(); g.add_argument('--check', action='store_true'); g.add_argument('--write', action='store_true')
    a = ap.parse_args()
    p, ns = load_patches()
    caves, labels = generate(load_main(a.main, a.image), pathlib.Path(a.prog).read_text(encoding='utf-8'), ns, a.clang, a.objcopy)
    entry = {k: labels[k] for k in ns['_WIDE_ENTRY'] if k in labels}   # the entry points patches.py branches to, in its order
    if a.check:
        have = [tuple(c) for c in ns['_WIDE_CAVES']]
        bad = [f'{x[0]:#x}: patches.py {x[1:]} / generated {y[1:]}' for x, y in zip(have, caves) if tuple(x) != tuple(y)]
        if len(have) != len(caves): bad.append(f'patches.py has {len(have)} words, the listing gives {len(caves)}')
        bad += [f'_WIDE_ENTRY {k}: patches.py {ns["_WIDE_ENTRY"][k]:#x} / generated {labels.get(k, -1):#x}' for k in ns['_WIDE_ENTRY'] if labels.get(k) != ns['_WIDE_ENTRY'][k]]
        print('\n'.join(bad) if bad else f'ok: {len(caves)} words and {len(entry)} entry points as in patches.py')
        sys.exit(1 if bad else 0)
    text = '_WIDE_CAVES = [\n' + ''.join(f'    ({o:#x}, {w!r}, {v!r}),\n' for o, w, v in caves) + ']\n'
    ent = '_WIDE_ENTRY = {' + ', '.join(f"'{k}': {v:#x}" for k, v in entry.items()) + '}'
    if not a.write: print(text + ent); return
    s = p.read_text(encoding='utf-8')
    i = s.index('_WIDE_CAVES = ['); j = s.index('\n]\n', i) + 3
    s = s[:i] + text + s[j:]
    s = re.sub(r'_WIDE_ENTRY = \{[^}]*\}', lambda _: ent, s, count=1)
    p.write_text(s, encoding='utf-8', newline='\n')
    print(f'{p}: {len(caves)} words, {len(entry)} entry points')


if __name__ == '__main__':
    main()
