#!/usr/bin/env python3
"""Collect the NRO modules a game registers (nn::ro): every SHA-256 its NRR files list (RomFS .nrr/*.nrr), found as loose files or inside the RomFS's archives.
Usage: nro_collect.py <RomFS> <out dir> [<nrr name>] [--exefs <ExeFS>] [--missing-ok]
Writes <out dir>/<name>.nro for each registered NRO found and <out dir>/nro.tsv (name, SHA-256, size, NRR, where it was found); exits 1 when a registered hash is not found.
With --missing-ok such a hash goes to <out dir>/missing.tsv (SHA-256, NRR) instead: a game may decode its NRO at run time, so that no file holds it (Mario Tennis Fever), and the NSP script then captures it from a boot.
An online SDK (ONLINE_SDKS: Epic Online Services, by its export EOS_Platform_Create) is listed with the name 'refused' and not written: the host refuses to load it.
<nrr name> picks one NRR (default: every NRR; Super Smash Bros. Ultimate 13.0.5 ships 14, one per release, cross2_130004.nrr the newest, with the 98 current hashes).
The game passes nn::ro::LoadModule the NRO's bytes; the host finds the rewritten copy by that SHA-256 (hle_ro.c), so the names here are only labels: nro<index> in hash order.
Where: a loose file whose bytes at +0x10 are NRO0 (Hades and Hades II ship their EOS SDK so); the .nro files among the current files of an archive with an index (Super Smash Bros. Ultimate's data.arc,
read by dm/gfx/tools/smash_arc.py: 98 NROs, while the NRRs of every older release also register 666 superseded copies the archive still holds, which are left out); else a scan of the
other RomFS files for stored NROs and zstd frames that inflate to one (on data.arc: all 764 registered hashes in 7 minutes). Also the NROs a boot stub in the ExeFS beside the
RomFS packs into its own data segment (dm/tools/boot_nro.py: Mario Tennis Fever's main), kept like any other only when an NRR registers its SHA-256. And NERD's Hagi .nrolz
files, an NRO compressed with LZ4 (the uncompressed size as a big-endian u32, then one LZ4 block), which Hagi unpacks and loads (Super Mario 3D All-Stars' Super Mario Sunshine: its
statically recompiled game). --exefs names that
ExeFS when it is not the one beside the RomFS (an update without its own RomFS: pack_android.py). DM_NRO_COLLECT_J=1 scans in this process, without a pool (the phone's
packer must not fork)."""
import contextlib, hashlib, struct, sys
from multiprocessing import Pool
from romfs import os, open, archive_reader
from sarc import zs_dict_id, zs_dicts

ZMAGIC = b'\x28\xb5\x2f\xfd'


def zstd_mod():   # compression.zstd from Python 3.14, its backport before (pip install backports.zstd), the same API
    try: from compression import zstd
    except ImportError:
        try: from backports import zstd
        except ImportError: sys.exit(f'[RED] Python {sys.version_info[0]}.{sys.version_info[1]} has no compression.zstd (3.14+): pip install backports.zstd')
    return zstd


def nrr_hashes(romfs, only=None):
    out = {}
    for dp, _, fs in os.walk(romfs):
        for f in sorted(fs):
            if not f.endswith('.nrr') or (only and f != only): continue
            d = open(os.path.join(dp, f), 'rb').read()
            if d[:4] != b'NRR0': continue
            # version 1 (byte +5; Mario Tennis Fever, SDK 20.5) has a header 0x180 longer: the hash table's offset and count at +0x4c0 (hle_ro.c reads it the same way)
            off, cnt = struct.unpack_from('<II', d, 0x4c0 if d[5] == 1 else 0x340)
            for i in range(cnt): out.setdefault(d[off + 32 * i:off + 32 * i + 32], f)
    return out


def nro_size(h):   # an NRO header's total size, or 0 when the bytes are not one
    if len(h) < 0x40 or h[0x10:0x14] != b'NRO0': return 0
    n = struct.unpack_from('<I', h, 0x18)[0]
    return n if 0x40 < n < 1 << 30 else 0


def compressed_nros(romfs, want):
    """Loose dictionary-compressed modules, identified by their registered NRR hash."""
    dictionaries = zs_dicts(romfs, zstd_mod)
    if not dictionaries:
        return {}
    zstd = zstd_mod()
    digested = {}
    found = {}
    for dp, _, files in os.walk(romfs):
        for name in sorted(files):
            if not name.lower().endswith(('.nro.zs', '.nro.zst')):
                continue
            path = os.path.join(dp, name)
            with open(path, 'rb') as f:
                data = f.read()
            did = zs_dict_id(data)
            if did not in dictionaries:
                continue
            if did not in digested:
                digested[did] = zstd.ZstdDict(dictionaries[did])
            decoder = zstd.ZstdDecompressor(zstd_dict=digested[did])
            try:
                head = decoder.decompress(data, max_length=0x40)
                size = nro_size(head)
                if not size:
                    continue
                body = head + decoder.decompress(b'', max_length=size - len(head) + 1)
            except zstd.ZstdError:
                continue
            if len(body) != size or not decoder.eof:
                continue
            h = hashlib.sha256(body).digest()
            if h in want:
                found[h] = (os.path.relpath(path, romfs), 'zstd', body)
                if found.keys() == want.keys():
                    return found
    return found


def frame(at, p, size, zstd):
    dec = zstd.ZstdDecompressor(); parts, q = [], p
    while not dec.eof and q < size and q - p < (1 << 30):
        parts.append(dec.decompress(at(q, 8 << 20))); q += 8 << 20
    return b''.join(parts)


def scan(job):
    """NROs in [a, b) of one file: stored ones (NRO0 at +0x10) and zstd frames whose first block inflates to an NRO header. Returns [(sha256, path, offset, how, bytes)] of wanted ones.
    The job reads its own range (and a frame head's reach past it), not a mapping of the whole file: a file of an NCA snapshot (.nx, nx.py) has no file to map, and its fileno() copies
    all of it to a temporary file, which every job of the file did again (Mario Golf: Super Rush, 3.8 GB in 48 jobs, 10 at once: tens of GB of temporary files, then ENOSPC)"""
    path, a, b, want = job
    zstd = zstd_mod(); out = []
    with open(path, 'rb') as f:
        size = f.seek(0, 2)
        f.seek(a); buf = f.read(max(0, min(size, b + 0x48000) - a))
        def at(off, n):   # n bytes of the file at off: from the job's range when they are in it
            if a <= off and off + n <= a + len(buf): return buf[off - a:off - a + n]
            f.seek(off); return f.read(n)
        end = b - a
        p = buf.find(b'NRO0', 0, end)
        while p != -1:
            s = a + p - 0x10; n = nro_size(at(s, 0x40)) if s >= 0 else 0
            if n and s + n <= size:
                body = at(s, n); h = hashlib.sha256(body).digest()
                if h in want: out.append((h, path, s, 'stored', body))
            p = buf.find(b'NRO0', p + 4, end)
        p = buf.find(ZMAGIC, 0, end)
        while p != -1:
            try:
                head = zstd.ZstdDecompressor().decompress(at(a + p, 0x48000), max_length=0x40)
                if nro_size(head):
                    body = frame(at, a + p, size, zstd); h = hashlib.sha256(body).digest()
                    if h in want: out.append((h, path, a + p, 'zstd', body))
            except Exception:
                pass
            p = buf.find(ZMAGIC, p + 4, end)
    return out


# Online SDKs the host never loads, by what the module exports, whatever the game: Epic Online Services (Hades and Hades II load rom:/nro/EOSSDK-Switch-Shipping.nro; Hades' main
# imports only EOS Auth, Connect and PlayerDataStorage, Epic-account cross-save the host cannot serve). Running it would at best fail its login, at worst wait on time-outs or contact
# Epic's servers with a console identity the host makes up; refused, the game plays offline with local saves, as before the host loaded NROs
ONLINE_SDKS = {'EOS_Platform_Create': 'Epic Online Services SDK'}


def exefs_beside(romfs):   # the ExeFS folder next to a RomFS folder (a dump's exefs/romfs, an extraction's ExeFS/RomFS), or None
    up = os.path.dirname(os.path.abspath(romfs.rstrip('/')))
    try: names = os.listdir(up)
    except OSError: return None
    return next((os.path.join(up, n) for n in sorted(names) if n.lower() == 'exefs' and os.path.isdir(os.path.join(up, n))), None)


def boot_stub_nros(romfs, exe=None):   # [(where, NRO bytes)] the ExeFS's modules pack (boot_nro.py), for the builds it knows
    exe = exe or exefs_beside(romfs)
    if not exe: return []
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import boot_nro
    out = []
    for n in sorted(os.listdir(exe)):
        p = os.path.join(exe, n)
        if not os.path.isfile(p): continue
        with open(p, 'rb') as f: head = f.read(0x60)
        if head[:4] != b'NSO0' or bytes(head[0x40:0x50]).hex() not in boot_nro.BUILDS: continue   # only a known build's module is read whole
        with open(p, 'rb') as f: out += boot_nro.nros(f.read(), n)
    return out


def online_sdk(body):   # the online SDK an NRO is (by its exports), or None
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import nso_syms
    try: names = {n for n, defined, _ in nso_syms.dynsyms(body) if defined}
    except Exception: return None
    return next((what for sym, what in ONLINE_SDKS.items() if sym in names), None)


def main():
    args, exe = list(sys.argv[1:]), None
    if '--exefs' in args:
        i = args.index('--exefs'); exe = args[i + 1]; del args[i:i + 2]
    missing_ok = '--missing-ok' in args
    if missing_ok: args = [a for a in args if a != '--missing-ok']
    romfs, out = args[0], args[1]
    want = nrr_hashes(romfs, args[2] if len(args) > 2 else None)
    if not want: sys.exit(f'no NRR file with hashes in {romfs}')
    os.makedirs(out, exist_ok=True)
    found, big, indexed = {}, [], 0
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gfx', 'tools'))
    import smash_arc
    found.update(compressed_nros(romfs, want))
    for dp, _, fs in os.walk(romfs) if found.keys() != want.keys() else ():
        for f in sorted(fs):
            p = os.path.join(dp, f); sz = os.path.getsize(p)
            if f.endswith('.nrr') or sz < 0x40: continue
            with open(p, 'rb') as fh: head = fh.read(0x40)
            if f.lower().endswith('.nrolz'):   # NERD's Hagi: an NRO as one LZ4 block behind its big-endian uncompressed size
                import lz4.block
                with open(p, 'rb') as fh: raw = fh.read()
                try: body = lz4.block.decompress(raw[4:], uncompressed_size=struct.unpack('>I', raw[:4])[0])
                except Exception: body = b''
                if body and nro_size(body[:0x40]) == len(body):
                    h = hashlib.sha256(body).digest()
                    if h in want: found[h] = (os.path.relpath(p, romfs), 'lz4', body)
                continue
            if nro_size(head) == sz:
                body = open(p, 'rb').read(); h = hashlib.sha256(body).digest()
                if h in want: found[h] = (os.path.relpath(p, romfs), 'loose', body)
            elif head[:8] == smash_arc.MAGIC:
                # an archive with an index (Super Smash Bros. Ultimate's data.arc): the .nro files among its current files. Its superseded copies, which every older release's NRR still
                # registers (764 hashes in 14 NRRs, 98 current), are never loaded and are left out
                indexed += 1; nro = smash_arc.hash40('nro')
                with archive_reader(p) as m:
                    for e in smash_arc.files(p):
                        if e[4] != nro: continue
                        body = smash_arc.read(m, e); h = hashlib.sha256(body).digest()
                        if h in want: found[h] = (f'{os.path.relpath(p, romfs)}#{e[0]:010x}', 'index', body)
                        else: print(f'[RED] {os.path.relpath(p, romfs)}#{e[0]:010x}: an NRO that no NRR registers')
            elif head[:4] != b'CRA.': big.append((p, sz))   # Camelot's archive is scrambled, so no scan can find anything in it (dm/gfx/tools/cra.py)
    for label, body in boot_stub_nros(romfs, exe):
        h = hashlib.sha256(body).digest()
        if h in want: found.setdefault(h, (label, 'boot-stub', body))
        else: print(f'[RED] {label}: decoded an NRO that no NRR registers (SHA-256 {h.hex()}): the decoder or its constants are wrong for this build')
    if indexed:   # the NROs a game loads are the current files of its archives: the hashes not among them belong to superseded copies
        print(f'{len(found)} NROs among the current files of {indexed} indexed archive(s); {len(want) - len(found)} registered hashes are superseded copies, left out')
        want = {h: n for h, n in want.items() if h in found}
    left = {h for h in want if h not in found}
    if left and big:
        jobs = []
        for p, sz in big:
            step = max(64 << 20, (sz + 47) // 48)
            jobs += [(p, a, min(sz, a + step + 0x40), left) for a in range(0, sz, step)]
        print(f'{len(want)} registered NROs, {len(found)} loose; scanning {len(big)} files ({sum(s for _, s in big) / 2**30:.1f} GB) for the other {len(left)}', flush=True)
        serial = os.environ.get('DM_NRO_COLLECT_J') == '1'
        with contextlib.ExitStack() as stack:
            results = map(scan, jobs) if serial else stack.enter_context(Pool(min(10, os.cpu_count() or 4))).imap_unordered(scan, jobs)
            for r in results:
                for h, path, off, how, body in r:
                    found.setdefault(h, (f'{os.path.relpath(path, romfs)}+{off:#x}', how, body))
    rows, i, refused = [], 0, 0
    for h in sorted(found):
        where, how, body = found[h]
        what = online_sdk(body)
        if what:   # listed, not written: the host refuses to load it (hle_ro.c)
            rows.append(f'refused\t{h.hex()}\t{len(body)}\t{want[h]}\t{how} {where} ({what})'); refused += 1; continue
        name = f'nro{i}'; i += 1
        open(os.path.join(out, name + '.nro'), 'wb').write(body)
        rows.append(f'{name}\t{h.hex()}\t{len(body)}\t{want[h]}\t{how} {where}')
    if refused: print(f'{refused} NRO(s) of an online SDK refused, not rewritten (listed as refused in nro.tsv)')
    open(os.path.join(out, 'nro.tsv'), 'w').write('# name\tsha256\tsize\tnrr\twhere\n' + '\n'.join(rows) + '\n')
    miss = [h.hex() for h in want if h not in found]
    print(f'{len(found)} of {len(want)} registered NROs found ({sum(len(found[h][2]) for h in found) / 2**20:.1f} MB) to {out}')
    if miss and missing_ok:
        open(os.path.join(out, 'missing.tsv'), 'w').write(''.join(f'{h.hex()}\t{want[h]}\n' for h in want if h not in found))
        print(f'{len(miss)} registered NROs in no file, first {miss[0]}: the game may decode them at run time')
    elif miss: print(f'[RED] {len(miss)} registered NROs not found, first {miss[0]}'); sys.exit(1)


if __name__ == '__main__': main()
