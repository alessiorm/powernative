# Visual Concepts shader ZIP members in main and in the archives indexed by 0A.
# Resolve offsets from each dump. Two builds can store the same key at different locations.
import bisect
import collections
import struct
import zlib

TAG = '#VC2K@'
SH_MAGIC = 0xc69e1ce8


def record(ss, comp, method, usz, label, out):
    """A .shader ZIP member, stored (method 0), deflated (8) or Oodle (27, 32): u32 magic c69e1ce8, u32, u32 control length, u32 code length, then from +0x18
    the control section and the code area, one stage. A member that decodes to anything else is left"""
    if usz > MAX_MEMBER: ss.red(f'{label}: oversized VC2K shader')
    if method == 0: dec = comp
    elif method == 8:
        inflater = zlib.decompressobj(-15)
        dec = inflater.decompress(comp, usz + 1)
        if not inflater.eof: ss.red(f'{label}: invalid VC2K deflate length')
    elif method in (27, 32): dec = ss.oodle(comp, usz)
    else: return
    if len(dec) != usz: ss.red(f'{label}: VC2K shader size mismatch')
    if len(dec) < 0x18 or struct.unpack_from('<I', dec, 0)[0] != SH_MAGIC: return
    ctl_sz, code_sz = struct.unpack_from('<II', dec, 8)
    if 0x18 + ctl_sz + code_sz > len(dec): ss.red(f'{label}: VC2K shader truncated ({ctl_sz:#x}+{code_sz:#x} in {len(dec):#x})')
    ctl = dec[0x18:0x18 + ctl_sz]; code = dec[0x18 + ctl_sz:0x18 + ctl_sz + code_sz]
    if len(ctl) < 0x24 or ctl[:4] != ss.CTL_MAGIC: ss.red(f'{label}: VC2K control magic {ctl[:4].hex()} != 34127698')
    st = ss.glslc_stage(ctl, code)
    why = ss.check(label, st, ctl, code) if st else 'no stage in the code area header'
    if why: ss.red(f'{label}: {why}')
    out.append((label, st, ctl, code))


def scan_main(ss, img, label):
    """The ZIP archives in main's data (found on NBA 2K26: 181 deflated ZIPs of UI, post-process and blit .shader members). A ZIP is found by its end record
    (PK 05 06) with its central directory right before it and a local header where the directory says it starts; only members named *.shader are decoded.
    Nothing is read from a main that holds no '.shader' at all"""
    if b'.shader' not in img: return []
    out = []; seen = set(); pos = 0
    while (ep := img.find(b'PK\x05\x06', pos)) >= 0 and ep + 22 <= len(img):
        pos = ep + 4
        cd_sz, cd_off = struct.unpack_from('<II', img, ep + 12)
        if not cd_sz or cd_sz > ep: continue
        cd_start = ep - cd_sz; zip_start = cd_start - cd_off
        if img[cd_start:cd_start + 4] != b'PK\x01\x02' or zip_start < 0 or img[zip_start:zip_start + 4] != b'PK\x03\x04': continue
        cd = img[cd_start:ep]; p = 0
        while p + 46 <= len(cd) and cd[p:p + 4] == b'PK\x01\x02':
            method = struct.unpack_from('<H', cd, p + 10)[0]
            csz, usz, nlen, elen, clen = struct.unpack_from('<IIHHH', cd, p + 20)
            lh = zip_start + struct.unpack_from('<I', cd, p + 42)[0]
            name = cd[p + 46:p + 46 + nlen]
            p += 46 + nlen + elen + clen
            if not name.endswith(b'.shader') or lh + 30 > len(img) or img[lh:lh + 4] != b'PK\x03\x04': continue
            ln, le = struct.unpack_from('<HH', img, lh + 26)
            doff = lh + 30 + ln + le
            if doff + csz > len(img) or (doff, csz, usz, method) in seen: continue
            seen.add((doff, csz, usz, method))
            if csz > MAX_MEMBER: ss.red(f'{label}: oversized embedded shader')
            record(ss, bytes(img[doff:doff + csz]), method, usz, f'{label}{TAG}{doff:x}+{csz:x}+{usz:x}+{method}', out)
    return out


MAX_MEMBER = 64 << 20   # per shader, compressed or decoded
IDX_MAGIC = b'\xbf\xb3\x00\xaa\x00\x00\x00\x00'


def jobs(ss, files):
    by_rel = {r: p for p, r in files}
    out, taken = [], set()
    for p0, r0 in sorted((p, r) for p, r in files if r == '0A' or r.endswith('/0A')):
        with ss.open(p0, 'rb') as f:
            hdr = f.read(0x30)
            if len(hdr) < 0x30 or hdr[:8] != IDX_MAGIC: continue
            _, ver, n_arch, _, n_ent, _ = struct.unpack('<6Q', hdr)
            if ver != 4 or not (0 < n_arch <= 512): continue
            archs, cum = [], 0
            for _ in range(n_arch):
                rec = f.read(48)
                if len(rec) < 48: break
                sz4, _, name_b = struct.unpack('<QQ32s', rec)
                nm = name_b.split(b'\0', 1)[0].decode('ascii', 'ignore')
                archs.append((nm, cum, sz4 * 4)); cum += sz4 * 4
            pfx = r0[:-2]
            root_rels = {pfx + nm for nm, _, _ in archs if (pfx + nm) in by_rel}
            taken |= {by_rel[r] for r in root_rels}
            if len(archs) != n_arch: ss.red(f'{r0}: incomplete VC2K archive table')
            start = f.tell()
            f.seek(0, 2)
            if n_ent > (f.tell() - start) // 16: ss.red(f'{r0}: truncated VC2K index')
            f.seek(start)
            bases = [b for _, b, _ in archs]
            by_arch = collections.defaultdict(list)
            for _ in range(n_ent):
                _, v = struct.unpack('<QQ', f.read(16))
                sz, voff = v & 0x1fffffff, (v >> 29) * 4
                idx = bisect.bisect_right(bases, voff) - 1
                if idx >= 0:
                    nm, base, size = archs[idx]
                    if voff - base + sz <= size and (pfx + nm) in by_rel:
                        by_arch[nm].append((voff - base, sz))
        for nm, _, _ in archs:
            r = pfx + nm
            ents = by_arch.get(nm)
            if r not in by_rel or not ents: continue
            p = by_rel[r]
            if nm != '0A':
                with ss.open(p, 'rb') as af:
                    if af.read(4) != b'PK\x03\x04': continue
            ents.sort()
            for i in range(0, len(ents), 2000): out.append((p, r, ('VC2K', tuple(ents[i:i + 2000]))))
    return out, taken


def _one(ss, f, rel, data_off, csz, usz, method, out):
    label = f'/{rel}#VC2K@{data_off:x}+{csz:x}+{usz:x}+{method}'
    if csz > MAX_MEMBER: ss.red(f'{label}: oversized VC2K member')
    f.seek(data_off); comp = f.read(csz)
    if len(comp) != csz: ss.red(f'{label}: short read ({len(comp)} of {csz})')
    record(ss, comp, method, usz, label, out)


def members(ss, path, rel, ents, out):
    """A slice of the ZIP .iff entries: their .shader members, each member name once in the slice, read before any is decoded"""
    seen, todo = set(), []
    with ss.open(path, 'rb') as f:
        for loff, sz in ents:
            if sz < 22: continue
            er = min(sz, 128); f.seek(loff + sz - er); ebuf = f.read(er)
            epos = ebuf.rfind(b'PK\x05\x06')
            if epos == -1 and sz > 128:
                er = min(sz, 65558); f.seek(loff + sz - er); ebuf = f.read(er)
                epos = ebuf.rfind(b'PK\x05\x06')
            if epos == -1 or epos + 22 > len(ebuf): continue
            cd_sz, cd_off = struct.unpack_from('<II', ebuf, epos + 12)
            if not cd_sz or cd_off + cd_sz > sz - er + epos: continue
            if cd_sz > MAX_MEMBER: ss.red(f'{rel}: oversized VC2K directory')
            if sz - er <= cd_off: cd = ebuf[cd_off - (sz - er):cd_off - (sz - er) + cd_sz]
            else: f.seek(loff + cd_off); cd = f.read(cd_sz)
            if b'.shader' not in cd: continue
            pos = 0
            while pos + 46 <= len(cd) and cd[pos:pos + 4] == b'PK\x01\x02':
                method = struct.unpack_from('<H', cd, pos + 10)[0]
                csz, usz, nlen, elen, clen = struct.unpack_from('<IIHHH', cd, pos + 20)
                lhoff = struct.unpack_from('<I', cd, pos + 42)[0]
                name = cd[pos + 46:pos + 46 + nlen]
                pos += 46 + nlen + elen + clen
                if name.endswith(b'.shader') and name not in seen:
                    seen.add(name); todo.append((loff, cd_off, lhoff, csz, usz, method))
        for loff, cd_off, lhoff, csz, usz, method in todo:
            if lhoff + 30 > cd_off: ss.red(f'{rel}: invalid ZIP header offset')
            f.seek(loff + lhoff); lh = f.read(30)
            if len(lh) < 30 or lh[:4] != b'PK\x03\x04': continue
            nlen, elen = struct.unpack_from('<HH', lh, 26)
            if lhoff + 30 + nlen + elen + csz > cd_off: ss.red(f'{rel}: invalid ZIP member size')
            _one(ss, f, rel, loff + lhoff + 30 + nlen + elen, csz, usz, method, out)
