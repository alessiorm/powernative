#!/usr/bin/env python3
"""A reader of NUP files (github.com/a55uka/nup SPEC.md at commit 92089de3, format 1.0-draft): one file that holds a game's base, its updates and its
add-ons, each an ExeFS and a RomFS tree (android/NUP.md). The file is only ever read.

A package is named as android/NUP.md says: `<file>.nup:<selector>[/<path in the package>]`, the selector being `base`, `update/<decimal version>` or
`addon/<16 hex digits>`, and a package standing where a package folder of a folder dump would (`game.nup:update/458752/romfs`,
`game.nup:update/458752/exefs/main`). `<file>.nup:` alone is the container's root, whose folders are `base`, `update` and `addon`.

Open() checks the file per SPEC §6.1 before anything is read from it: the superblock, the TOC's SHA-256 (before any TOC value is used), the bounds of every
record, extent and name, the regions not overlapping, the tree (sorted, unique, acyclic), and it refuses an unknown codec, package kind (>= 5) or flags bit.
A file's content is read through its record: codec 0 is a slice of the file (pread), codec 1 one zstd frame of the whole file, and codec 2 independent LZ4B blocks. zstd is compression.zstd
(Python 3.14, as on the Mac's environment and the phone's embedded CPython 3.14), else backports.zstd (the same API); it is imported on the first zstd file,
so a raw-only file needs no zstd module. A small zstd file is decompressed into memory when it is first read, a large one is streamed (a seek back starts the
frame again) and goes to an unlinked temporary file only when a caller asks for its descriptor (mmap: romfs.py).
romfs.py's Path / open / os / mmap take these paths as they take paths inside a RomFS image, so tools that read a RomFS folder through romfs.py read a package.
An NX archive (`.nx`, magic NXAR, android/NX.md) is taken wherever a .nup is, by the same names (`<file>.nx:update/<version>/romfs`): open_nup gives an nx.Nx, a
Nup whose files are block lists (dm/tools/nx.py).

A .nup may also be read through a descriptor in place of its path (android/NUP.md "A .nup used where it is"): DM_NUP_FD=<fd>:<path> names a path that is read
through descriptor fd (duplicated for each reader, read with pread only), whether or not anything is at that path. The phone's packer sets it for a .nup the user
picked with the system file picker, which the app may not open by any path; the tools name the file by its stand-in path as usual. It may hold several such lines,
one per file: a game of a games folder read through the provider and the files beside it (its updates and DLC), which beside() lists with the folder's own.

Usage: nup.py <file>.nup [packages | ls [<name>] | cat <name> | verify [<name>]]   (exit 1 on a bad file; <name> is a selector with a path)
"""
import errno, fnmatch, functools, glob, hashlib, io, os, re, stat as _stat, struct, sys, tempfile, time

MAGIC, TOC_MAGIC = b'NUP\x01', b'TOC\x01'
SB = struct.Struct('<4sHHQQ32sQQII16s32s')     # superblock, 0x80 bytes (SPEC §2)
TOC = struct.Struct('<4sIQQQQQ')               # TOC header, 0x30 bytes (§3)
PKG = struct.Struct('<QIIIIBBHIQI20s')        # package record, 0x40 (§3.1)
DIR = struct.Struct('<IIIIQ')                  # directory record, 0x18 (§3.2)
FILE = struct.Struct('<IIQQQ32sBBH12s')       # file record, 0x50 (§3.4)
NONE = 0xFFFFFFFF
BASE, UPDATE, ADDON = 0, 1, 2
KINDS = {BASE: 'base', UPDATE: 'update', ADDON: 'addon', 3: 'addon_update', 4: 'system'}   # 3 and 4 are reserved: accepted in a file, never selected
RAW, ZSTD, LZ4B = 0, 1, 2
LZ4B_HEADER = struct.Struct("<4sIII")
LZ4B_OFFSETS = struct.Struct("<QQ")
ZSTD_MAGIC = b'\x28\xb5\x2f\xfd'   # a zstd frame's first four bytes (RFC 8878 §3.1.1)
SMALL = 64 << 20   # a zstd file up to this size is decompressed into memory at its first read; a larger one is streamed
PEEK = 1 << 20     # a read that ends within this many bytes of a file's start, and before its end, decompresses only up to the read's end (_Zstd._prefix)
SELECTOR = re.compile(r'(base|update/[0-9]+|addon/[0-9a-fA-F]{16})(?:/(.*))?', re.S)


class Error(ValueError): pass


# Windows has no os.pread, and os.open there opens in text mode (CR LF read as LF) unless O_BINARY is given: every descriptor of a .nup (and romfs.py's of an
# image) is opened with O_RDONLY | O_BINARY (0 elsewhere) and read with pread, os.pread where there is one, else a seek and reads under a lock (each stream has a
# descriptor of its own; the lock keeps two threads reading one stream from moving its position under each other). As pread, the fallback leaves the position where
# it was: a duplicate of DM_NUP_FD's descriptor shares its position with that descriptor, which its owner may read from
O_RDONLY = os.O_RDONLY | getattr(os, 'O_BINARY', 0)
if hasattr(os, 'pread'): pread = os.pread
else:
    import threading
    _seek_lock = threading.Lock()
    def pread(fd, n, offset):
        out = []
        with _seek_lock:
            was = os.lseek(fd, 0, os.SEEK_CUR)
            try:
                os.lseek(fd, offset, os.SEEK_SET)
                while n > 0:
                    b = os.read(fd, min(n, 1 << 30))
                    if not b: break
                    out.append(b); n -= len(b)
            finally: os.lseek(fd, was, os.SEEK_SET)
        return b''.join(out)


def fd_paths():
    """DM_NUP_FD's (descriptor, path) pairs: one `<fd>:<path>` per line (a game file and the files beside it of a games folder read through the provider). Read at
    each call: the phone's packer runs the tools in one Python, with the environment of each run"""
    out = []
    for line in os.environ.get('DM_NUP_FD', '').split('\n'):
        fd, sep, named = line.partition(':')
        if sep and fd.isdigit() and named: out.append((int(fd), named))
    return out


def fd_of(path):
    """The descriptor DM_NUP_FD gives for path (`<fd>:<path>`, the paths compared after realpath), else None"""
    pairs = fd_paths()
    if not pairs: return None
    try: real = os.path.realpath(os.fsdecode(path))
    except (TypeError, ValueError): return None
    for fd, named in pairs:
        if real == os.path.realpath(named): return fd
    return None


def beside(folder, patterns=('*.nsp', '*.nup', '*.nx')):
    """The game files in a folder (glob patterns), with the paths DM_NUP_FD names in it, which may be stand-ins with nothing at them (a games folder's files read
    through the provider): sorted, each once"""
    folder = os.fspath(folder)
    found = {os.path.join(folder, os.path.basename(g)) for p in patterns for g in glob.glob(os.path.join(glob.escape(folder), p))}
    real = os.path.realpath(folder)
    for _, named in fd_paths():
        if os.path.realpath(os.path.dirname(named)) == real and any(fnmatch.fnmatchcase(os.path.basename(named), p) for p in patterns):
            found.add(os.path.join(folder, os.path.basename(named)))
    return sorted(found)


def open_fd(path):
    """A read descriptor of a .nup: a duplicate of DM_NUP_FD's for its path, else the file opened (O_RDONLY | O_BINARY). The caller closes it. Read it with pread
    only: a duplicate shares its file position with the descriptor it came from"""
    fd = fd_of(path)
    return os.dup(fd) if fd is not None else os.open(path, O_RDONLY)


STAT_S = float(os.environ.get('DM_NUP_STAT_S', '2'))   # seconds an archive's os.stat is reused (0: every call asks the file system)
_stats = {}   # path → (monotonic time, os.stat result)

def stat(path):
    """os.stat of a .nup, or fstat of DM_NUP_FD's descriptor for its path. Every path operation inside an archive (romfs.py's stat, scandir, open of
    `<file>.nx:<rest>`) resolves the archive again, which stats it twice (resolve, open_nup): about 9 ms each on a network share, so a walk of a game's
    20,000 files spent all its time in this function (shader_split.py on Kirby and the Forgotten Land's .nx on an SMB share: 6.7 hours, 99.6% of the
    samples here). A stat taken within STAT_S seconds is reused; a file replaced after that is seen at the next call, as before"""
    fd = fd_of(path)
    if fd is not None: return os.fstat(fd)
    if STAT_S <= 0: return os.stat(path)
    now = time.monotonic(); hit = _stats.get(path)
    if hit and now - hit[0] < STAT_S: return hit[1]
    st = os.stat(path)
    if len(_stats) > 64: _stats.clear()
    _stats[path] = (now, st)
    return st


def forget(path):
    """Drops path's reused stat: a tool that has just written the file (scripts/nup_meta.py) reads it back as it now is"""
    _stats.pop(path, None); _stats.pop(os.path.abspath(os.fsdecode(path)), None)


def zstd():
    """The zstd module: compression.zstd (Python 3.14), else backports.zstd (the same API)"""
    try: from compression import zstd as z
    except ImportError:
        try: from backports import zstd as z
        except ImportError: raise Error(f'Python {sys.version_info[0]}.{sys.version_info[1]} has no compression.zstd (3.14+): a .nup with zstd files needs it, '
                                        'or pip install backports.zstd') from None
    return z


class Package:
    def __init__(self, i, title_id, root, exefs, romfs, version, kind, flags):
        self.index, self.title_id, self.root, self.exefs, self.romfs, self.version, self.kind, self.flags = i, title_id, root, exefs, romfs, version, kind, flags

    @property
    def selector(self):
        return 'base' if self.kind == BASE else f'update/{self.version}' if self.kind == UPDATE else f'addon/{self.title_id:016x}' if self.kind == ADDON else None

    def __repr__(self): return f'<{KINDS.get(self.kind, self.kind)} {self.title_id:016X} v{self.version}>'


# Nodes: a directory or file record's node id (SPEC §3.3: < dir_count a directory, else a file), or a str for the container's virtual folders:
# '' the root, 'update' and 'addon' (their children are the packages), and ('pkg', i) a package's root (its exefs and romfs from the package record)
class Nup:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        fd = open_fd(self.path)
        try:
            st = os.fstat(fd); self.stat = st
            if not _stat.S_ISREG(st.st_mode): raise Error(f'{path}: not a file')
            head = pread(fd, SB.size, 0)
            self.synthetic = head[:4] == b'PFS0'   # a plaintext NSP (dm/tools/nsp.py): its files are the extents of a TOC made from it, read where they are
            if self.synthetic:
                import nsp
                try:
                    with nsp.open_fd(fd, st.st_size, self.path) as n: toc, recs = nsp.nup_toc(n.packages)
                except nsp.Error as e: raise Error(str(e)) from None
                toc_off, toc_size, blob, fsize, npk, self.uuid, toc_sha = SB.size, len(toc), 0, st.st_size, len(recs), bytes(16), None
            else:
                if len(head) < SB.size: raise Error(f'{path}: not a NUP file (shorter than its superblock)')
                magic, hsize, hver, toc_off, toc_size, toc_sha, blob, fsize, npk, flags, self.uuid, _ = SB.unpack(head)
                if magic[:3] != MAGIC[:3]: raise Error(f'{path}: not a NUP file')
                if magic != MAGIC: raise Error(f'{path}: NUP format {magic[3]}, this reader knows format 1')
                if hsize < SB.size: raise Error(f'{path}: header size {hsize:#x} is below 0x80')
                if flags: raise Error(f'{path}: unknown superblock flags {flags:#x}')
                if fsize != st.st_size: raise Error(f'{path}: {st.st_size} bytes, the superblock says {fsize} (a copy cut off, or not a whole NUP file)')
                if toc_off != hsize or blob % 16 or blob < toc_off + toc_size or blob > fsize or toc_size < TOC.size: raise Error(f'{path}: bad region bounds in the superblock')
                if not npk: raise Error(f'{path}: no packages')
                toc = pread(fd, toc_size, toc_off)
        finally: os.close(fd)
        if len(toc) != toc_size: raise Error(f'{path}: TOC cut off')
        if toc_sha is not None and hashlib.sha256(toc).digest() != toc_sha: raise Error(f'{path}: the TOC does not match its SHA-256 (damaged)')
        self.toc, self.blob, self.size = toc, blob, fsize
        tm, tpk, nd, nf, pool, pool_size, _ = TOC.unpack_from(toc, 0)
        if tm != TOC_MAGIC: raise Error(f'{path}: bad TOC magic')
        if tpk != npk: raise Error(f'{path}: {npk} packages in the superblock, {tpk} in the TOC')
        self.nd, self.nf = nd, nf
        self.o_pkg = TOC.size; self.o_dir = self.o_pkg + PKG.size * npk; self.o_file = self.o_dir + DIR.size * nd; self.o_kids = self.o_file + FILE.size * nf
        if nd >= NONE or self.o_kids > toc_size or pool < self.o_kids or pool + pool_size > toc_size: raise Error(f'{path}: TOC records out of bounds')
        self.pool = pool; self.pool_end = pool + pool_size
        nkids = sum(DIR.unpack_from(toc, self.o_dir + DIR.size * d)[3] for d in range(nd))
        if self.o_kids + 4 * nkids > pool: raise Error(f'{path}: the children array runs into the string pool')
        self.kids = struct.unpack_from(f'<{nkids}I', toc, self.o_kids)
        self.packages = []
        for i in range(npk):
            tid, root, exe, rom, ver, kind, pflags, r1, r2, moff, msize, r3 = PKG.unpack_from(toc, self.o_pkg + PKG.size * i)
            if kind >= 5: raise Error(f'{path}: package {i} has unknown kind {kind}')
            if pflags & ~1: raise Error(f'{path}: package {i} has unknown flags {pflags:#x}')
            if root >= nd or any(d != NONE and d >= nd for d in (exe, rom)): raise Error(f'{path}: package {i} names a directory out of range')
            if moff and (moff < toc_off + toc_size or moff + msize > fsize): raise Error(f'{path}: package {i} meta block out of bounds')
            self.packages.append(Package(i, tid, root, exe, rom, ver, kind, pflags))
        if sum(p.kind == BASE for p in self.packages) > 1: raise Error(f'{path}: more than one base package')
        self._check_dirs(); self._check_files(); self._check_tree()
        for p in self.packages:
            if p.kind in (BASE, UPDATE) and p.romfs == NONE and p.exefs != NONE:
                p.romfs = self._program_romfs(p)

    def _program_romfs(self, package):
        programs = self.lookup(package.root, 'program')
        if programs is None or programs >= self.nd:
            return NONE
        matches = [d for d in self._dir_kids(programs)
                   if d < self.nd and self.lookup(d, 'exefs') == package.exefs]
        if len(matches) == 1:
            romfs = self.lookup(matches[0], 'romfs')
            if romfs is not None and romfs < self.nd:
                return romfs
        return NONE

    # ---- checks (SPEC §6.1) ----
    def _name_ok(self, off, ln):
        return off + ln <= self.pool_end - self.pool

    def _check_dirs(self):
        nk, total = len(self.kids), self.nd + self.nf
        for d in range(self.nd):
            no, nl, first, count, _ = DIR.unpack_from(self.toc, self.o_dir + DIR.size * d)
            if not self._name_ok(no, nl) or first + count > nk: raise Error(f'{self.path}: directory {d} out of bounds')
            prev = None
            for s in range(first, first + count):
                k = self.kids[s]
                if k >= total: raise Error(f'{self.path}: directory {d} has a child out of range')
                n = self.name(k)
                if not n or b'/' in n or n in (b'.', b'..') or b'\0' in n: raise Error(f'{self.path}: bad name {n!r} in directory {d}')
                if prev is not None and prev >= n: raise Error(f'{self.path}: directory {d}: children unsorted or not unique ({prev!r}, {n!r})')
                prev = n

    def _check_files(self):
        ext = set()
        for i in range(self.nf):
            no, nl, size, off, stored, _, codec, cflags, r1, _ = FILE.unpack_from(self.toc, self.o_file + FILE.size * i)
            if not self._name_ok(no, nl): raise Error(f'{self.path}: file {i} name out of bounds')
            if codec not in (RAW, ZSTD, LZ4B): raise Error(f'{self.path}: file {self.name(self.nd + i)!r} has unknown codec {codec}')
            if cflags: raise Error(f'{self.path}: file {self.name(self.nd + i)!r} has unknown codec flags {cflags:#x}')
            if not size:
                if stored or codec: raise Error(f'{self.path}: empty file {i} with an extent')
                continue
            if codec == RAW and stored != size: raise Error(f'{self.path}: raw file {i}: extent {stored} bytes, size {size}')
            if not stored or (off % 16 and not self.synthetic) or off < self.blob or off + stored > self.size: raise Error(f'{self.path}: file {i} extent out of the blob region')
            ext.add((off, stored))
        end = 0   # extents may be shared (dedup) but never overlap otherwise
        for off, stored in sorted(ext):
            if off < end: raise Error(f'{self.path}: overlapping extents at {off:#x}')
            end = off + stored

    def _check_tree(self):   # each package's directories form a tree (a walk ends and yields each path once); packages may share a directory
        for p in self.packages:
            seen = bytearray(self.nd)
            for r in (p.root, p.exefs, p.romfs):   # exefs and romfs are the root's own children: walked from the root, skipped here
                if r == NONE or seen[r]: continue
                seen[r] = 1; stack = [r]
                while stack:
                    for k in self._dir_kids(stack.pop()):
                        if k < self.nd:
                            if seen[k]: raise Error(f'{self.path}: directory {k} is reached twice in package {p.index} (a cycle or a shared directory)')
                            seen[k] = 1; stack.append(k)

    # ---- records ----
    def _dir_kids(self, d):
        _, _, first, count, _ = DIR.unpack_from(self.toc, self.o_dir + DIR.size * d)
        return self.kids[first:first + count]

    def name(self, k):
        o = self.o_dir + DIR.size * k if k < self.nd else self.o_file + FILE.size * (k - self.nd)
        no, nl = struct.unpack_from('<II', self.toc, o)
        return self.toc[self.pool + no:self.pool + no + nl]

    def record(self, k):
        """(size, extent offset, extent size, sha256, codec) of a file node"""
        no, nl, size, off, stored, sha, codec, _, _, _ = FILE.unpack_from(self.toc, self.o_file + FILE.size * (k - self.nd))
        return size, off, stored, sha, codec

    def is_dir(self, k): return not isinstance(k, int) or k < self.nd

    def file_size(self, k): return 0 if self.is_dir(k) else self.record(k)[0]

    # ---- packages ----
    def default(self):
        """The package a bare `<file>.nup` names: the highest-version update, else the base"""
        ups = [p for p in self.packages if p.kind == UPDATE]
        if ups: return max(ups, key=lambda p: p.version)
        base = [p for p in self.packages if p.kind == BASE]
        if not base: raise Error(f'{self.path}: no update and no base package')
        return base[0]

    def select(self, selector):
        """The package of a selector (`base`, `update/<version>`, `addon/<title id>`; None or '' = default())"""
        if not selector: return self.default()
        m = re.fullmatch(r'base|update/([0-9]+)|addon/([0-9a-fA-F]{16})', selector)
        if not m: raise Error(f'{selector!r} is not a package selector (base, update/<version>, addon/<16 hex digits>)')
        if selector == 'base': hits = [p for p in self.packages if p.kind == BASE]
        elif m.group(1) is not None: hits = [p for p in self.packages if p.kind == UPDATE and p.version == int(m.group(1))]
        else: hits = self._newest_addons([p for p in self.packages if p.kind == ADDON and p.title_id == int(m.group(2), 16)])
        if not hits:
            raise Error(f'{self.path}: no package {selector} (has: {", ".join(p.selector for p in self.packages if p.selector) or "none"})')
        if len(hits) > 1: raise Error(f'{self.path}: {len(hits)} packages {selector}')
        return hits[0]

    @staticmethod
    def _newest_addons(ps):
        """An add-on's newest version only: a container can hold an add-on and a later version of it (an .nx of a console's install: Super Mario Bros. Wonder's
        add-on 010015100B515001 at v0 and v131072); Horizon installs one version of an add-on, the newest, which replaces the older, so addon/<title id> names
        that one. Two packages of the same title ID and version stay two (an error for select)"""
        top = {}
        for p in ps: top[p.title_id] = max(top.get(p.title_id, p.version), p.version)
        return [p for p in ps if p.kind != ADDON or p.version == top[p.title_id]]

    # ---- the tree ----
    def children(self, k):
        """[(name str, node)] of a directory node, sorted by name bytes"""
        if k == '':
            base = [p for p in self.packages if p.kind == BASE]
            return ([('addon', 'addon')] if any(p.kind == ADDON for p in self.packages) else []) + ([('base', ('pkg', base[0].index))] if base else []) + \
                   ([('update', 'update')] if any(p.kind == UPDATE for p in self.packages) else [])
        if k in ('update', 'addon'):
            ps = self._newest_addons([p for p in self.packages if p.kind == (UPDATE if k == 'update' else ADDON)])   # (addon/: each add-on's newest version)
            return sorted(((p.selector.split('/')[1], ('pkg', p.index)) for p in ps), key=lambda c: c[0].encode())
        if isinstance(k, tuple):
            p = self.packages[k[1]]
            own = {'exefs': p.exefs, 'romfs': p.romfs}   # resolved through the record fields (SPEC §3.1.3), the root's other folders as they are
            kids = {os.fsdecode(self.name(c)): c for c in self._dir_kids(p.root)}
            for n, d in own.items():
                if d == NONE: kids.pop(n, None)
                else: kids[n] = d
            return sorted(kids.items(), key=lambda c: os.fsencode(c[0]))   # the name's own bytes: a name that is not UTF-8 sorts too
        if k >= self.nd: raise NotADirectoryError(errno.ENOTDIR, 'not a directory', self.path)
        return [(os.fsdecode(self.name(c)), c) for c in self._dir_kids(k)]

    def lookup(self, k, name):
        """The child of directory node k named name, or None"""
        if not isinstance(k, int): return dict(self.children(k)).get(name)
        if k >= self.nd: raise NotADirectoryError(errno.ENOTDIR, 'not a directory', self.path)
        want = os.fsencode(name); kids = self._dir_kids(k)
        lo, hi = 0, len(kids)
        while lo < hi:
            mid = (lo + hi) // 2
            if self.name(kids[mid]) < want: lo = mid + 1
            else: hi = mid
        return kids[lo] if lo < len(kids) and self.name(kids[lo]) == want else None

    def find(self, inner, start=''):
        """The node of a path inside the container ('' its root; 'update/458752/romfs/a/b', 'base/exefs/main'); FileNotFoundError when there is none"""
        k = start
        for part in inner.split('/'):
            if not part or part == '.': continue
            c = self.lookup(k, part)
            if c is None: raise FileNotFoundError(errno.ENOENT, 'no such file in the NUP', f'{self.path}:{inner}')
            k = c
        return k

    def node(self, rest):
        """The node `<file>.nup:<rest>` names: rest is '' (the root), a selector, or a selector and a path"""
        if not rest: return ''
        m = SELECTOR.fullmatch(rest)
        if not m:
            k = self.find(rest)   # a virtual folder ('update', 'addon') or a mistyped selector
            if isinstance(k, str): return k
            raise FileNotFoundError(errno.ENOENT, 'not a package selector', f'{self.path}:{rest}')
        try: p = self.select(m.group(1))
        except Error as e: raise FileNotFoundError(errno.ENOENT, str(e), f'{self.path}:{rest}') from None   # a path naming no package is missing, as a missing folder is
        return self.find(m.group(2) or '', ('pkg', p.index))

    def walk(self, k=''):
        """(relative path, dirs, files) of every directory under node k, top down"""
        stack = [('', k)]
        while stack:
            rel, d = stack.pop()
            kids = self.children(d)
            dirs = [n for n, c in kids if self.is_dir(c)]
            yield rel, dirs, [n for n, c in kids if not self.is_dir(c)]
            stack.extend((f'{rel}/{n}' if rel else n, c) for n, c in reversed(kids) if self.is_dir(c))

    # ---- content ----
    def open(self, k, regions=None):
        """A read-only, seekable raw stream of file node k. regions: a dict that gets {fd: (start, length)} for the stream's descriptor while it is open (romfs.py's mmap)"""
        if self.is_dir(k): raise IsADirectoryError(errno.EISDIR, 'is a directory', self.path)
        size, off, stored, _, codec = self.record(k)
        if codec == RAW or not size: return _Raw(self.path, off, size, regions)
        name = os.fsdecode(self.name(k))
        if codec == LZ4B: return _Lz4b(self.path, off, stored, size, regions, name)
        return _Zstd(self.path, off, stored, size, regions, name)

    def read(self, k):
        with self.open(k) as f: return f.read()

    def verify(self, k):
        """True when file node k's content matches its SHA-256 (an NSP's files have none: its NCAs' own hashes, nsp.Nsp(verify=True), cover them)"""
        if self.synthetic: return True
        h = hashlib.sha256()
        with self.open(k) as f:
            while b := f.read(8 << 20): h.update(b)
        return h.digest() == self.record(k)[3]


class _Raw(io.RawIOBase):
    """A file's bytes as a slice of the .nup (codec 0); fileno() is the .nup's descriptor and the slice is in regions"""
    def __init__(self, path, start, length, regions=None):
        self.fd = open_fd(path)
        self.start, self.length, self.pos, self.regions = start, length, 0, regions
        if regions is not None: regions[self.fd] = (start, length)
    def readable(self): return True
    def seekable(self): return True
    def fileno(self): return self.fd
    def tell(self): return self.pos
    def seek(self, offset, whence=0):
        pos = offset + (self.pos if whence == 1 else self.length if whence == 2 else 0)
        if whence not in (0, 1, 2) or pos < 0: raise ValueError('invalid seek')
        self.pos = pos; return pos
    def readinto(self, buffer):
        size = min(len(buffer), max(0, self.length - self.pos))
        data = pread(self.fd, size, self.start + self.pos) if size else b''
        buffer[:len(data)] = data; self.pos += len(data)
        return len(data)
    def readall(self):
        data = pread(self.fd, max(0, self.length - self.pos), self.start + self.pos) if self.pos < self.length else b''
        self.pos += len(data); return data
    def close(self):
        if not self.closed:
            if self.regions is not None: self.regions.pop(self.fd, None)
            os.close(self.fd)
        super().close()


class _Lz4b(_Raw):
    """Seekable access to an LZ4B extent, with one decoded block cached."""
    def __init__(self, path, start, stored, size, regions, name):
        super().__init__(path, start, size)
        self.tmp, self.map_regions = None, regions
        self.name, self.stored = name, stored
        self.block_index, self.block = -1, b''
        try:
            if stored < LZ4B_HEADER.size:
                raise self._bad('truncated header')
            magic, shift, count, flags = LZ4B_HEADER.unpack(self._extent(0, LZ4B_HEADER.size))
            if magic != b'LZ4B' or not 12 <= shift <= 16 or flags:
                raise self._bad('invalid header')
            self.block_size = 1 << shift
            if count != (size + self.block_size - 1) // self.block_size:
                raise self._bad('invalid block count')
            self.table_end = LZ4B_HEADER.size + 8 * (count + 1)
            if self.table_end > stored or self._offset(0) != self.table_end or self._offset(count) != stored:
                raise self._bad('invalid offset table')
        except BaseException:
            self.close()
            raise

    def _bad(self, detail):
        return Error(f'{self.name}: LZ4B extent at {self.start:#x}: {detail}')

    def _extent(self, offset, size):
        data = pread(self.fd, size, self.start + offset)
        if len(data) != size:
            raise self._bad('truncated extent')
        return data

    def _offset(self, index):
        return struct.unpack('<Q', self._extent(LZ4B_HEADER.size + 8 * index, 8))[0]

    def _decode_block(self, index):
        first, end = LZ4B_OFFSETS.unpack(self._extent(LZ4B_HEADER.size + 8 * index, 16))
        size = min(self.block_size, self.length - index * self.block_size)
        if not (self.table_end <= first < end <= self.stored and end - first <= size):
            raise self._bad(f'invalid block {index} bounds')
        data = self._extent(first, end - first)
        if len(data) < size:
            try: import lz4.block
            except ImportError as e: raise self._bad('compressed blocks need the lz4 module') from e
            try: data = lz4.block.decompress(data, uncompressed_size=size)
            except lz4.block.LZ4BlockError as e: raise self._bad(f'cannot decode block {index}: {e}') from e
            if len(data) != size:
                raise self._bad(f'block {index} has the wrong decoded size')
        self.block_index, self.block = index, data

    def readinto(self, buffer):
        want = min(len(buffer), max(0, self.length - self.pos))
        if self.tmp is not None and want:
            data = pread(self.tmp.fileno(), want, self.pos)
            buffer[:len(data)] = data
            self.pos += len(data)
            return len(data)
        got = 0
        while got < want:
            index, offset = divmod(self.pos, self.block_size)
            if index != self.block_index:
                self._decode_block(index)
            take = min(want - got, len(self.block) - offset)
            buffer[got:got + take] = self.block[offset:offset + take]
            self.pos += take
            got += take
        return got

    def readall(self):
        return io.RawIOBase.readall(self)

    def fileno(self):
        if self.tmp is None:
            tmp = tempfile.TemporaryFile(dir=os.environ.get('DM_TEMP') or None)
            old_pos = self.pos
            try:
                self.seek(0)
                while data := self.read(1 << 20): tmp.write(data)
                tmp.flush()
            except BaseException:
                tmp.close()
                raise
            finally:
                self.seek(old_pos)
            self.tmp = tmp
            if self.map_regions is not None: self.map_regions[tmp.fileno()] = (0, self.length)
        return self.tmp.fileno()

    def close(self):
        if not self.closed and self.tmp is not None:
            if self.map_regions is not None: self.map_regions.pop(self.tmp.fileno(), None)
            self.tmp.close()
        super().close()


class _Zstd(io.RawIOBase):
    """A zstd file (codec 1: one frame of the whole file). Up to SMALL: decompressed into memory at the first read. Larger: streamed through the module's ZstdFile
    over the extent (a seek back starts the frame again). fileno() decompresses it into an unlinked temporary file ($DM_TEMP, else the system's) and reads from
    there from then on. A read that ends within PEEK of the start and before the end (a tool reading a file's magic: shader_split.py zip_jobs opens every RomFS
    file for 4 bytes) decompresses only up to its end, not the whole file (docs/reference/packing.md, A magic read of a .nup file decompressed all of it).
    An extent zstd refuses is an Error that says what the extent holds (_refused)"""
    def __init__(self, path, start, stored, size, regions=None, name=None):
        self.path, self.start, self.stored, self.length, self.regions, self.name = path, start, stored, size, regions, name
        self.pos, self.data, self.stream, self.tmp, self.head = 0, None, None, None, None
        zstd()   # fails here, at open, when there is no zstd module
    def readable(self): return True
    def seekable(self): return True
    def tell(self): return self.pos
    def seek(self, offset, whence=0):
        pos = offset + (self.pos if whence == 1 else self.length if whence == 2 else 0)
        if whence not in (0, 1, 2) or pos < 0: raise ValueError('invalid seek')
        self.pos = pos; return pos
    def _bad(self, got): return Error(f'{self.path}: zstd extent at {self.start:#x} gives {got} bytes, its record says {self.length}')
    def _refused(self, e):
        """The Error for an extent zstd refuses, saying what the extent holds, as the file's TOC (checked by its SHA-256) records it as one zstd frame: zeros
        (a copy that did not finish writing the file, its size still right), other bytes (not a frame: written raw while recorded as zstd, or overwritten), or a frame
        damaged after its start (docs/reference/packing.md, A .nup whose zstd extent is not a zstd frame)"""
        try:
            with _Raw(self.path, self.start, min(self.stored, 16)) as r: head = r.readall()
        except OSError: head = b''
        if head[:4] == ZSTD_MAGIC: held = 'a zstd frame damaged after its start'
        elif head and not head.strip(b'\0'): held = 'zeros, not a zstd frame'
        else: held = f'bytes that are not a zstd frame ({head.hex(" ")})'
        what = f'{self.name!r}, ' if self.name else ''
        return Error(f'{self.path}: {what}zstd extent at {self.start:#x} ({self.stored} bytes): {e}: the extent holds {held}. The .nup is damaged: '
                     'copy it again from the computer that made it (check it there with `nup verify`), or make it again')
    def _load(self):
        with _Raw(self.path, self.start, self.stored) as r: comp = r.readall()
        out = bytearray()   # every frame of the extent, as zstd's decompress and the host's reader (nup_image.h) take them, to one byte past the record's size in all:
        try:                # a frame that inflates further is refused unread
            while True:
                d = zstd().ZstdDecompressor(); out += d.decompress(comp, max_length=self.length + 1 - len(out))
                if len(out) > self.length or not d.eof: break
                comp = d.unused_data
                if not comp: break
        except Exception as e: raise self._refused(e) from None
        if len(out) != self.length or not d.eof: raise self._bad(len(out))
        self.data = bytes(out)
        self.head = None
    def _prefix(self, n):
        """The file's first n bytes (n below its length), decompressed from as much of the extent as they need"""
        z = zstd(); d, out, got = z.ZstdDecompressor(), [], 0
        try:
            with _Raw(self.path, self.start, self.stored) as r:
                while got < n and not d.eof:
                    if d.needs_input:
                        c = r.read(64 << 10)
                        if not c: break
                    else: c = b''
                    b = d.decompress(c, n - got); out.append(b); got += len(b)
        except z.ZstdError as e: raise self._refused(e) from None
        if got < n: raise self._bad(got)
        return b''.join(out)
    def readinto(self, buffer):
        want = min(len(buffer), max(0, self.length - self.pos))
        if not want: return 0
        if self.tmp is not None: data = pread(self.tmp.fileno(), want, self.pos)
        elif self.length <= SMALL and self.data is None and self.pos + want <= PEEK and self.pos + want < self.length:
            if self.head is None or len(self.head) < self.pos + want: self.head = self._prefix(self.pos + want)
            data = self.head[self.pos:self.pos + want]
        elif self.length <= SMALL:
            if self.data is None: self._load()
            data = self.data[self.pos:self.pos + want]
        else:
            if self.stream is None or self.stream.tell() > self.pos:
                if self.stream is not None: self.stream.close()
                self.stream = zstd().ZstdFile(_Raw(self.path, self.start, self.stored), 'rb')
            try:
                if self.stream.tell() < self.pos: self.stream.seek(self.pos)
                data = self.stream.read(want)
            except zstd().ZstdError as e: raise self._refused(e) from None
            if len(data) < want: raise self._bad(self.pos + len(data))
        buffer[:len(data)] = data; self.pos += len(data)
        return len(data)
    def readall(self):
        if self.tmp is None and self.length <= SMALL:
            if self.data is None: self._load()
            data = self.data[self.pos:]; self.pos = max(self.pos, self.length); return bytes(data)
        return super().readall()
    def fileno(self):
        if self.tmp is None:
            tmp = tempfile.TemporaryFile(dir=os.environ.get('DM_TEMP') or None)
            src = _Zstd(self.path, self.start, self.stored, self.length, name=self.name)
            n = 0
            while b := src.read(8 << 20): tmp.write(b); n += len(b)
            src.close(); tmp.flush()
            if n != self.length: tmp.close(); raise self._bad(n)
            self.tmp, self.data = tmp, None
            if self.stream is not None: self.stream.close(); self.stream = None
            if self.regions is not None: self.regions[tmp.fileno()] = (0, self.length)
        return self.tmp.fileno()
    def close(self):
        if not self.closed:
            if self.stream is not None: self.stream.close()
            if self.tmp is not None:
                if self.regions is not None: self.regions.pop(self.tmp.fileno(), None)
                self.tmp.close()
            self.data = self.head = None
        super().close()


NX_MAGIC = b'NXAR'   # an NX archive (android/NX.md): read by nx.py, whose Nx is a Nup of the same tree and names


def _is_nx(path):
    fd = open_fd(path)
    try: return pread(fd, 4, 0) == NX_MAGIC
    finally: os.close(fd)


@functools.lru_cache(maxsize=8)
def _open(path, identity):
    if _is_nx(path):
        import nx
        return nx.Nx(path)
    return Nup(path)


def open_nup(path):
    """The Nup of a .nup file (or of a plaintext NSP, or an nx.Nx of an NX archive: the file's magic decides), kept while the file is unchanged"""
    path = os.path.abspath(os.fsdecode(path))
    st = stat(path)
    return _open(path, (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns))


def titles(path):
    """The title IDs the archive at path can hold packages of, when that is known without opening it whole (an NX archive's Catalog: nx.titles), else None"""
    path = os.path.abspath(os.fsdecode(path))
    if not _is_nx(path): return None
    import nx
    return nx.titles(path)


def split(path):
    """(the .nup (or .nsp) file's path, the rest) of `<file>.nup:<rest>`, split at the last '.nup:' or '.nsp:', or None for any other path. The rest is always written with '/':
    on Windows a path joined to a package (pathlib, os.path.join) has '\\' after the colon (`C:\\games\\game.nup:update\\458752\\romfs`), read the same as '/'
    (a drive letter's colon is not '.nup:')"""
    p = os.fsdecode(path)
    i = max(p.rfind('.nup:'), p.rfind('.nsp:'))   # a plaintext NSP is read as a NUP file (nsp.py): `<file>.nsp:update/<version>/romfs`
    j = p.rfind('.nx:')   # an NX archive (nx.py, android/NX.md): `<file>.nx:update/<version>/romfs`
    if i < 0 and j < 0: return None
    n = 4 if i > j else 3   # the extension's length
    i = max(i, j)
    rest = p[i + n + 1:]
    if os.sep != '/': rest = rest.replace(os.sep, '/')
    return p[:i + n], rest.strip('/')


def is_nup(path):
    """Whether path is a NUP file itself (no selector), or a plaintext NSP or an NX archive, which are read as one: its magic, whatever its name"""
    try:
        fd = open_fd(path)
        try: return _stat.S_ISREG(os.fstat(fd).st_mode) and pread(fd, 4, 0) in (MAGIC, b'PFS0', NX_MAGIC)
        finally: os.close(fd)
    except (OSError, TypeError, ValueError): return False


def resolve(path):
    """(Nup, node) of `<file>.nup:<rest>`, or None when path names no NUP (FileNotFoundError when it names one but no node in it)"""
    s = split(path)
    if not s: return None
    f, rest = s
    try: st = stat(f)
    except OSError: return None
    if not _stat.S_ISREG(st.st_mode): return None
    nup = open_nup(f)   # Error when the file is not a NUP file
    return nup, nup.node(rest)


def default_romfs(path):
    """A RomFS argument as android/NUP.md names a package's RomFS: a bare `<file>.nup` or `<file>.nup:<selector>` → `<file>.nup:<selector>/romfs`
    (the default package for a bare one); anything else as it is"""
    p = os.fsdecode(path)
    s = split(p)
    if s is None:
        if p.endswith(('.nup', '.nsp', '.nx')) and is_nup(p): return f'{p}:{open_nup(p).default().selector}/romfs'
        return p
    f, rest = s
    prog = re.fullmatch(r'(program[0-9]+/)(.*)', rest, re.S) if f.endswith('.nx') else None   # an NX archive's program n (android/NX.md): `<file>.nx:program1/update/<v>`
    if prog: rest = prog.group(2)
    m = SELECTOR.fullmatch(rest)
    if m and not m.group(2) and is_nup(f): return f'{f}:{prog.group(1) if prog else ""}{m.group(1)}/romfs'
    if not rest and is_nup(f): return f'{f}:{open_nup(f).default().selector}/romfs'
    return p


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help'): print(__doc__); return
    try:
        nup = open_nup(args[0]); cmd = args[1] if len(args) > 1 else 'packages'
        if cmd == 'packages':
            for p in nup.packages:
                print(f'{p.selector or KINDS[p.kind]}\t{p.title_id:016X}\tv{p.version}\texefs={"yes" if p.exefs != NONE else "no"}\tromfs={"yes" if p.romfs != NONE else "no"}'
                      + ('\tstandalone' if p.flags & 1 else ''))
        elif cmd == 'ls':
            k = nup.node(args[2] if len(args) > 2 else '')
            for n, c in nup.children(k): print(f'{n}/' if nup.is_dir(c) else f'{n}\t{nup.file_size(c)}')
        elif cmd == 'cat': sys.stdout.buffer.write(nup.read(nup.node(args[2])))
        elif cmd == 'verify':
            top = nup.node(args[2] if len(args) > 2 else ''); bad = n = 0
            nodes = [top] if not nup.is_dir(top) else []
            if nup.is_dir(top):
                stack = [top]
                while stack:
                    for _, c in nup.children(stack.pop()): (stack if nup.is_dir(c) else nodes).append(c)
            for k in nodes:
                n += 1
                try: ok = nup.verify(k)
                except Error as e: ok = False; print(f'[RED] {nup.name(k).decode(errors="replace")}: {e}')   # a zeroed or cut extent does not decode: count it, go on to the rest
                if not ok: bad += 1; print(f'[RED] {nup.name(k).decode(errors="replace")}: content does not match its SHA-256')
            print(f'{n} files, {bad} bad')
            if bad: sys.exit(1)
        else: sys.exit(f'unknown command {cmd}')
    except (Error, OSError) as e: sys.exit(f'[RED] {e}')


if __name__ == '__main__':
    main()
