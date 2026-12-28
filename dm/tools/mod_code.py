"""Prepare build-matched Switch patches in a private launch directory."""
import argparse
from bisect import bisect_left
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
from typing import TYPE_CHECKING

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / 'dm/tools'), str(ROOT / 'scripts'), str(ROOT / 'dm/games')]
import game
import ips
import nso
if TYPE_CHECKING:
    from scripts import pack_android, pack_dump
else:
    # Use the same module names as the on-device packer and its sibling imports.
    import pack_android
    import pack_dump


def read_patch(path):
    if path.stat().st_size > 8 << 20:
        raise ValueError(f'{path.name} exceeds 8 MiB')
    data = path.read_bytes()
    if path.suffix.lower() == '.pchtxt':
        text = data.decode('utf-8-sig')
        return ips.pchtxt_build_id(text).lower(), ips.parse_pchtxt(text)
    return path.stem.lower(), ips.parse(data)


def select(builds, target):
    if not re.fullmatch('[a-f0-9]{16}|[a-f0-9]{32,64}', target) or len(target) % 2:
        raise ValueError('invalid module build ID')
    hits = [name for name, bid in builds.items() if bid.startswith(target[:32])]
    if len(hits) != 1:
        raise ValueError(f'patch needs a different or more specific build ID ({target})')
    return hits[0]


def patched(raw, patches):
    """Preserve the NSO layout and refresh segment checksums before Android rewriting."""
    if raw[:4] != b'NSO0':
        raise ValueError('expected an NSO')
    module = nso.load(raw)
    image = module.image
    changed = []
    for path in patches:
        target, records = read_patch(path)
        if not target or not module.build_id.hex().startswith(target) or not records:
            raise ValueError(f'{path.name} has no enabled edits for this build')
        if len(changed) + len(records) > 200000:
            raise ValueError('too many edits to one module')
        for record in records:
            start = record.offset - ips.NSO_HEADER
            end = start + len(record.data)
            if not record.data or not any(off <= start < end <= off + size for off, size in module.segments):
                raise ValueError(f'{path.name} writes outside a segment')
            changed.append((start, end))
            image[start:end] = record.data
    changed.sort()
    if any(b > c for (_, b), (c, _) in zip(changed, changed[1:])):
        raise ValueError('overlapping patches')
    header = bytearray(raw[:0x100])
    struct.pack_into('<I', header, 12, 0x38)  # uncompressed, verify all three segments
    for i, (off, size) in enumerate(module.segments):
        struct.pack_into('<I', header, 0x10 + i * 16, len(header) + off)
        struct.pack_into('<I', header, 0x60 + i * 4, size)
        header[0xa0 + i * 32:0xc0 + i * 32] = hashlib.sha256(memoryview(image)[off:off+size]).digest()
    return header + image


def check_rewrites(out, name, paths):
    """Do not report a successful edit if a host cut or gate replaced its instructions."""
    spans = []
    with (out / (name + '.changed.tsv')).open() as changes:
        for line in changes:
            if line.startswith('#') or not line.strip():
                continue
            start, length = (int(field, 0) for field in line.split())
            spans.append((start, start + length))
    for path in paths:
        for record in read_patch(path)[1]:
            start = record.offset - ips.NSO_HEADER
            end = start + len(record.data)
            i = bisect_left(spans, (end,))
            if i and spans[i - 1][1] > start:
                raise ValueError(f'{path.name} conflicts with the Android rewrite of {name}')


def prepare(dump, pack, cache, mods):
    pack = pack.absolute()
    g = game.load(os.environ['DM_GAME'])
    rows = [s.split('\t', 1) for s in (pack / 'pack.tsv').read_text().splitlines() if '\t' in s]
    info = dict(rows)
    if info['title_id'] != g.id:
        raise ValueError('pack belongs to another game')
    builds = dict(s.split('=', 1) for k, s in rows if k == 'build')
    modules = info['modules'].split()
    if not modules or any(m not in g.words('modules') or m not in builds for m in modules):
        raise ValueError('module list differs from the profile')
    patches = {}
    for mod in mods:
        files = sorted(p for p in (mod / 'patches').rglob('*') if p.is_file())
        matched = False
        for path in files:
            target, _ = read_patch(path)
            if any(builds[m].startswith(target[:32]) for m in modules):
                name = select({m: builds[m] for m in modules}, target)
                patches.setdefault(name, []).append(path)
                matched = True
        if not matched:
            raise ValueError(f'{mod.parent.parent.name} has no patch for this build')
    if not patches:
        raise ValueError('no supported executable mod')
    # The host gets the private module directory. All other game resources stay in the stock pack.
    out = cache / 'modules'
    out.mkdir(exist_ok=True, parents=True)
    for f in out.iterdir():
        if f.is_symlink():
            f.unlink()
    srcs = {}
    exe = None
    for name, paths in patches.items():
        # Reuse the checked input only for the same stock rewrite and ordered patch bytes.
        # The rewriter still checks its own key, including any updated rewriter sources.
        key = hashlib.sha256((pack / (name + '.android.key')).read_bytes())
        key.update(builds[name].encode())
        for path in paths:
            # IPS stores the target in its filename. The pack identifies only the
            # first 16 bytes, while patched() validates the entire requested ID.
            if path.suffix.lower() != '.pchtxt':
                key.update(path.stem.lower().encode())
            key.update(path.suffix.lower().encode())
            key.update(hashlib.sha256(path.read_bytes()).digest())
        dst = cache / name
        stamp = cache / (name + '.input')
        if not (dst.is_file() and stamp.is_file() and stamp.read_text() == key.hexdigest()):
            if exe is None:
                app, vers, _ = pack_dump.scan(dump)
                pid, exe, _ = pack_dump.selected_program(dump, app, vers, int(info['version']))
                if f'{pid:016X}' != g.id:
                    raise ValueError('dump belongs to another title')
            raw = (exe / name).read_bytes()
            if raw[0x40:0x50].hex() != builds[name]:
                raise ValueError(f'{name} does not match the prepared pack')
            stamp.unlink(missing_ok=True)
            dst.write_bytes(patched(raw, paths))
            stamp.write_text(key.hexdigest())
        srcs[name] = dst
    pack_android.rewrite(sys.executable, srcs, out, 1, g, True)
    for name, paths in patches.items():
        check_rewrites(out, name, paths)
    # Link stock resources only after all writes by the rewriter have finished.
    for f in pack.iterdir():
        if f.name == '.bn-code-mods':
            continue  # private launch marker, never a link into the stock pack
        if f.name == 'shaders' and f.is_dir():
            # The Vulkan host also resolves the shader library relative to argv[1].
            (out / 'shaders').symlink_to(f, target_is_directory=True)
        elif f.is_file() and f.suffix != '.log' and f.name.split('.')[0] not in srcs:
            link = out / f.name
            if link.exists():
                link.unlink()
            link.symlink_to(f)
    # Patches retain the stock build IDs. Keep this launch out of the
    # exportable Vulkan journal while allowing device-local learning.
    (out / '.bn-code-mods').touch()
    print(f'Code mods prepared for {g.id}: {len(patches)} patched modules')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('dump', 'pack', 'cache'):
        parser.add_argument(key, type=Path)
    parser.add_argument('mods', type=Path, nargs='+')
    a = parser.parse_args()
    prepare(a.dump, a.pack, a.cache, a.mods)


if __name__ == '__main__':
    main()
