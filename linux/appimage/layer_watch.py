#!/usr/bin/env python3
# Shaders while playing on Linux: the part the Android app does (LayerWatch / LayerService, android/SHADERS.md "Shaders the library lacks"). The host writes a
# request for every shader its library lacks (DM_VK_LAYER, on by default, into $DM_TEMP/shader_layer/req) and maps the layer library a build writes
# (lib/v-<DMSH_VK_CHAIN>/dmsh_vk.lib, polled once a second); this watcher runs dm/gfx/tools/shader_layer.py on those requests while the game runs.
# AppRun starts it beside the host, in a session of its own, and it ends with the host: a batch in hand is stopped (Steam counts a game as running while
# any process it started runs), and shader_layer.py carries what that batch translated to the next build.
#   layer_watch.py --game <ID> --root <layer folder> --host-pid <pid> --src <source tree> --env <packer env> --log <file> --chain <hex> [--seed-romfs <spec> [--seed-main <spec>]]
#   layer_watch.py --prepare --game <ID> --root … --src … --env … --log <file or -> --chain <hex> --seed-romfs <spec> [--seed-main <spec>]
# --prepare: a Quick Prepare's starter shaders (the game window, launcher.py run_pack): the starter list is written as requests and built now, before the
# first start, with the same guards and the same lock, faster (4 translators, 2 worker processes) and with no game to follow; it stops when nothing is left,
# when a guard stops it (what is left is built while playing) or when a build fails or makes no progress. Exit 0: all built; 75: a guard put the rest off;
# 1: the tools failed (the window says so; the pack is kept either way).
#   layer_watch.py --resolve --game <ID> --pack <folder> --temp <DM_TEMP> --env <packer env> --source <the AppImage's source file>: resolve() below, for AppRun
# --seed-romfs: the pack has no shader library, so the game's starter list (dm/games/<ID>/shader_first.tsv) is written as requests first, once a version
# (shader_seed.py), from that RomFS spec (`<game.nup>:update/<v>/romfs`).
# Measured on the AYN Odin 2 Pro (12 GB, no swap; linux/odin-test/layertest.sh, 2026-11-17): Mario Kart World with no library, 1,767 requests built in
# 6 minutes beside the running game, the builder at most ~300 MB, MemAvailable never under 693 MiB.
# Guards (environment, MiB), the same for the starter list's extraction and for every batch: it starts only with MemAvailable >= NX_LAYER_MIN_MB (500) and
# is stopped below NX_LAYER_STOP_MB (250) (shader_layer.py carries the results of a stopped run to the next one); nothing starts with the layer folder at
# NX_LAYER_MAX_MB (2048, --max-bytes) or with no more than 1 GiB free on the volume, whatever the folder holds; one build at a time per layer folder (a lock
# file). The builder runs at nice 19 in the idle I/O class with one worker.
import argparse, fcntl, json, os, shutil, signal, subprocess, sys, time

TICK_S = 5
RETRY_S, RETRY_MAX_S, RETRY_NEW_S = 60, 960, 30   # a build that failed: tried again after 1 minute, doubled each time up to 16, or after 30 s when the requests changed
PUT_OFF, TOOL_ERROR = 75, 1   # --prepare's exit codes (sysexits.h EX_TEMPFAIL)
WRAPPER = 'dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate-linux'   # the shader translator, in the tools' source tree
PROGRAMS = ('spirv-val', 'nice', 'ionice')   # what a build starts from PATH
DISK_KEEP = 1 << 30   # the free space the volume keeps


def mem_available_mib():
    try:
        for l in open('/proc/meminfo'):
            if l.startswith('MemAvailable:'): return int(l.split()[1]) // 1024
    except OSError: pass
    return 1 << 30


def alive(pid):
    try: os.kill(pid, 0); return True
    except ProcessLookupError: return False
    except PermissionError: return True


def folder_bytes(root, chain):
    """What --max-bytes limits, counted as shader_layer.py layer_bytes(root, version) does: the requests, this version's results and library and the folder's own
    files, not the folders of other versions (lib/v-<other>). Not imported: this runs in the system's Python, shader_layer.py in the packer's"""
    n, lib = 0, os.path.join(root, 'lib')
    for dp, ds, fn in os.walk(root):
        if dp == lib: ds[:] = [d for d in ds if not d.startswith('v-') or d == f'v-{chain}']
        for f in fn:
            try: n += os.lstat(os.path.join(dp, f)).st_size
            except OSError: pass
    return n


def read_built(root, chain):
    """{key: (ok | fail, the version that built it)}, as shader_layer.py read_built(root, version): this version's lib/v-<chain>/built.tsv or, without that file, the rows of
    this version in <root>/built.tsv (the older place every version shared)"""
    own = os.path.join(root, 'lib', f'v-{chain}', 'built.tsv'); mine = os.path.isfile(own); out = {}
    try:
        with open(own if mine else os.path.join(root, 'built.tsv'), encoding='utf-8') as f: rows = f.read().splitlines()
    except (OSError, UnicodeDecodeError): return out
    for l in rows:
        c = l.split('\t')
        if len(c) >= 2 and len(c[0]) == 16:
            v = c[2] if len(c) > 2 else ''
            if mine or v == chain: out[c[0]] = (c[1], v)
    return out


def builds_pairs(src):
    """Whether these tools build a new pairing of built shaders and publish it: an earlier commit's with the same shader version (builder_src) may not, and then take it along
    with the next new shader"""
    try:
        with open(os.path.join(src, 'dm/gfx/tools/shader_layer.py'), encoding='utf-8', errors='replace') as f: return 'built_pairs.tsv' in f.read()
    except (OSError, TypeError): return False


def pending(root, chain, with_pairs=True):
    """What shader_layer.py would build now: the requests (req/<key>.ctl) this version has not settled and the (vertex, pixel) pairs of built requests (req/pairs.tsv) not in
    the published library (lib/v-<chain>/built_pairs.tsv): a vertex shader is padded for the pixel shaders it is drawn with, so a new pairing of built shaders is work too.
    with_pairs: builds_pairs of the tools. → {key or 'vertex<TAB>pixel'}. The same rules as its read_built, settled, pick and main (the test runs both on the same folders)"""
    def lines(*p):
        try:
            with open(os.path.join(root, *p), encoding='utf-8', errors='replace') as f: return f.read().splitlines()
        except OSError: return []
    try: req = {f[:-4] for f in os.listdir(os.path.join(root, 'req')) if f.endswith('.ctl')}
    except OSError: return set()
    built = read_built(root, chain); ok = {k for k in req if built.get(k, ('',))[0] == 'ok'}
    published = set(lines('lib', f'v-{chain}', 'built_pairs.tsv'))
    pairs = {l for l in (lines('req', 'pairs.tsv') if with_pairs else ()) if len(l.split('\t')) == 2 and all(k in ok for k in l.split('\t'))}
    return {k for k in req - ok if built.get(k, ('', None))[1] != chain} | (pairs - published)


def counts(root, chain, src):
    """(shaders built, shaders and pairs waiting) of a layer folder, for the game's card"""
    return sum(r[0] == 'ok' for r in read_built(root, chain).values()), len(pending(root, chain, builds_pairs(src)))


# ---- what the game window (launcher.py) and the game's start (AppRun, --resolve) both ask. env: the settings in force, the environment's value before the game's own
# <title ID>.env before the console's switch.env or switch2.env before settings.env (AppRun has them in its environment by then; launcher.py reads the files)

def layer_root(env, pack, temp):
    """The layer's folder, as the host picks it (vka_layerreq.h vka_layer_root_of): DM_VK_LAYER_DIR (a relative one is under the pack, the host's working folder), else <temp>/shader_layer"""
    r = os.path.join(pack, env.get('DM_VK_LAYER_DIR') or os.path.join(temp, 'shader_layer'))
    return r.rstrip('/') or '/'


def tools_there(pe, src, packer=False):
    """Whether everything a build starts is in the tools' folder pe and their source tree src: the Python environment and .NET, shader_layer.py and its starter-list and build steps, the
    translator and its wrapper. packer: what Prepare needs to begin (linux-pack.sh in place of the wrapper, which it writes when that is missing)"""
    run, read = ['venv/bin/python', 'dotnet/dotnet'], ['shader_layer.py', 'shader_seed.py', 'vk_android_build.py', 'dmsh_xlate_bin/dmsh_xlate.runtimeconfig.json']
    try:   # (the translator and the libraries it names)
        with open(os.path.join(src, 'dm/gfx/tools/dmsh_xlate_bin/dmsh_xlate.deps.json'), encoding='utf-8') as f: libs = [lib.get('runtime', {}) for t in json.load(f)['targets'].values() for lib in t.values()]
    except (OSError, ValueError, LookupError, AttributeError): return False
    read += ['dmsh_xlate_bin/' + x.rsplit('/', 1)[-1] for lib in libs for x in lib]
    run = [os.path.join(pe, x) for x in run] + [os.path.join(src, 'linux/tools/linux-pack.sh' if packer else WRAPPER)]
    return all(os.path.isfile(p) and os.access(p, os.X_OK) for p in run) and all(os.path.isfile(os.path.join(src, 'dm/gfx/tools', x)) for x in read)


def builder_src(pe, commit, chain):
    """The source tree whose tools build shaders for this AppImage's shader version, or None: that of its own commit, else the newest of another commit that names the same VK
    chain (after an update). A download that never finished (src-….part) does not count, nor any without what a
    build starts (tools_there, PROGRAMS)"""
    if not commit or not chain or not os.path.isdir(pe) or not all(map(shutil.which, PROGRAMS)): return None
    own = os.path.join(pe, 'src-' + commit[:12])
    if tools_there(pe, own): return own
    found = []
    for n in os.listdir(pe):
        d = os.path.join(pe, n)
        if not n.startswith('src-') or n.endswith('.part') or not tools_there(pe, d): continue
        try:
            with open(os.path.join(d, 'dm/gfx/nvn/dmsh_chain_vk.h'), encoding='utf-8', errors='replace') as f: same = f'DMSH_VK_CHAIN "{chain}"' in f.read()
            if same: found.append((os.path.getmtime(d), d))
        except OSError: pass
    return max(found)[1] if found else None


def limit_mb(env):
    """NX_LAYER_MAX_MB, 2048 when unset or not a whole number"""
    try: return int(env.get('NX_LAYER_MAX_MB', 2048))
    except ValueError: return 2048


def not_built(game, env, root, chain):
    """Why this game's settings let nothing build the shaders a pack without a library lacks: 'switch1' (the layer builds Switch 2 titles only, 0400…, as on Android:
    ShaderLibs.layerCovers), 'off' (NX_LAYER=0, or DM_VK_LAYER=0, which stops the host's requests), 'limit' (NX_LAYER_MAX_MB=0 and none built before), else None"""
    if not game.upper().startswith('0400'): return 'switch1'
    if any(env.get(k, '1') == '0' for k in ('NX_LAYER', 'DM_VK_LAYER')): return 'off'
    if limit_mb(env) <= 0 and not os.path.isfile(os.path.join(root, 'lib', f'v-{chain}', 'dmsh_vk.lib')): return 'limit'
    return None


# (shown by AppRun when it does not start a pack without a library, after "<game> was prepared without its shaders, and ")
WHY = {'switch1': "nothing builds a Switch 1 game's while it plays. Open BananaNative and choose Build all shaders.",
       'off': 'building them while it plays is off. Open BananaNative and choose Build all shaders, or switch Shaders while playing on in Options.',
       'limit': 'their size limit is 0 (NX_LAYER_MAX_MB), so none may be built. Open BananaNative and choose Build all shaders, or raise the limit.',
       'tools': 'the tools that build them are missing. Open BananaNative and choose Prepare again (it downloads them) or Build all shaders.'}


def resolve(argv):
    """--resolve: for AppRun, before the host starts. Prints `root <folder>`, `src <tools' source tree>` when the builder can run beside the game, and `why <text>` when the
    pack has no shader library and nothing would build its shaders (tab-separated, one a line)"""
    ap = argparse.ArgumentParser()
    for k in ('--game', '--pack', '--temp', '--env', '--source'): ap.add_argument(k, required=True)
    a = ap.parse_args(argv); rows = lambda p, sep: [l.rstrip('\n').split(sep) for l in open(p, encoding='utf-8', errors='replace')]
    sc = {r[0]: r[1] for r in rows(a.source, ' ') if len(r) > 1}; chain = sc.get('chain', '')
    root = layer_root(os.environ, a.pack, a.temp); why = not_built(a.game, os.environ, root, chain); src = builder_src(a.env, sc.get('commit'), chain)
    print(f'root\t{root}')
    if src and why not in ('switch1', 'off'): print(f'src\t{src}')
    why = why or (None if src else 'tools')
    if why and not any(r[0] == 'shaders' and len(r) > 1 for r in rows(os.path.join(a.pack, 'pack.tsv'), '\t')): print(f'why\t{WHY[why]}')
    return 0


def failed_mark(root, chain): return os.path.join(root, f'.failed-{chain}')   # what the last build said when its tools failed, until one works (the game's card shows it)


def env_mb(k, d):
    """A size in MiB from the environment, its default when unset or not a whole number"""
    try: return int(os.environ.get(k, d))
    except ValueError: return d


class Watch:
    def __init__(self, a):
        self.a = a; self.log = sys.stdout if a.log == '-' else open(a.log, 'a', buffering=1)
        j, procs = ('4', '2') if a.prepare else ('1', '1')   # (Prepare: the game is not running, so the build may use more of the machine)
        self.env = dict(os.environ, DOTNET_ROOT=os.path.join(a.env, 'dotnet'), XLATE=os.path.join(a.src, WRAPPER),
                        J=j, DMSH_VK_PROCS=procs, DMSH_VK_XLATE_J=j)
        for k in ('APPDIR', 'APPIMAGE', 'ARGV0', 'OWD', 'LD_LIBRARY_PATH', 'PYTHONPATH', 'PYTHONHOME'): self.env.pop(k, None)
        self.py = os.path.join(a.env, 'venv/bin/python'); self.tools = os.path.join(a.src, 'dm/gfx/tools')
        self.min_mb = env_mb('NX_LAYER_MIN_MB', 500); self.stop_mb = env_mb('NX_LAYER_STOP_MB', 250)
        self.max_mb = limit_mb(os.environ); self.said = set(); self.builds = 0
        self.child = None; self.starting = False; self.ended = None; self.failed = self.seed_failed = False; self.pairs = builds_pairs(a.src)

    def end(self, sig, frame):
        """TERM or INT (the game window's Stop preparing): the tool in hand is in a session of its own, so it is stopped here, never left running without
        the guards and the lock"""
        if self.starting: self.ended = (sig, frame); return   # (between a tool's start and knowing its pid: run() comes back here)
        p = self.child
        if p is not None and p.poll() is None:
            try: os.killpg(p.pid, signal.SIGTERM)
            except OSError: pass
            try: p.wait(10)
            except subprocess.TimeoutExpired:
                try: os.killpg(p.pid, signal.SIGKILL)
                except OSError: pass
        self.note(f'stopped (signal {sig}); what is left is built while you play' if self.a.prepare else f'stopped (signal {sig})')
        os._exit(0)

    def note(self, s):
        self.log.write(time.strftime('%F %T ') + ('starter shaders: ' if self.a.prepare else 'shaders while playing: ') + s + '\n'); self.log.flush()

    def once(self, key, s):
        if key not in self.said: self.said.add(key); self.note(s)

    def run(self, args, label):
        """a tool at low priority, in a group of its own; stopped (TERM, results kept) when memory runs short. Returns its exit code, or None when stopped"""
        self.starting = True
        p = subprocess.Popen(['nice', '-n', '19', 'ionice', '-c3', self.py] + args, cwd=self.tools, env=self.env, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True, text=True)
        self.child = p; self.starting = False; out = []; part = ''
        if self.ended: self.end(*self.ended)
        os.set_blocking(p.stdout.fileno(), False)
        while p.poll() is None:
            time.sleep(1)
            try:
                chunk = p.stdout.read()
                if chunk:
                    out.append(chunk)
                    if self.a.prepare:   # (the game window's progress bar: shader_layer.py's `progress <done> <all>` lines, as linux-pack.sh's)
                        lines = (part + chunk).split('\n'); part = lines.pop()
                        for l in lines:
                            if l.startswith('progress '): self.log.write(l + '\n')
                        self.log.flush()
            except (OSError, TypeError): pass
            gone = not self.a.prepare and not alive(self.a.host_pid)
            if gone or mem_available_mib() < self.stop_mb:
                try: os.killpg(p.pid, signal.SIGTERM)
                except OSError: pass
                try: p.wait(10)
                except subprocess.TimeoutExpired:
                    try: os.killpg(p.pid, signal.SIGKILL)
                    except OSError: pass
                self.note(f'{label} stopped: ' + ('the game ended (Steam waits for every process of a game)' if gone else
                          f'{mem_available_mib()} MiB available (under {self.stop_mb})') + '; it goes on at the next start')
                return None
        try: out.append(p.stdout.read() or '')
        except (OSError, TypeError): pass
        self.child = None
        self.last_out = ''.join(out)
        return p.returncode

    def short_of_memory(self):
        """MemAvailable when nothing may start with it (under NX_LAYER_MIN_MB), else None"""
        m = mem_available_mib()
        return m if m < self.min_mb else None

    def quota(self):
        """The bytes the layer folder may hold now (--max-bytes), or 0 when nothing may be written: NX_LAYER_MAX_MB=0, or the disk has no more than the 1 GiB
        it keeps, whatever the folder already holds"""
        free = shutil.disk_usage(self.a.root).free
        room = free - DISK_KEEP
        cap = min(self.max_mb << 20, folder_bytes(self.a.root, self.a.chain) + room) if room > 0 else 0
        if cap <= 0: self.once('quota', f'the disk keeps 1 GiB free ({free >> 20} MiB free) or NX_LAYER_MAX_MB is 0: nothing more is built'); return 0
        return cap

    def seed(self):
        """Write the starter list as requests, under the guards a build starts with. → None, or the guard that stopped it: 'memory' or 'quota'"""
        mark = os.path.join(self.a.root, f'.seeded-{self.a.chain}')
        first = os.path.join(self.a.src, 'dm/games', self.a.game, 'shader_first.tsv')
        if os.path.exists(mark) or not os.path.isfile(first): return
        m = self.short_of_memory()
        if m is not None:
            self.once('mem', f'the starter list ' + ('is left for the first start' if self.a.prepare else 'waits') + f': {m} MiB available, it starts at {self.min_mb} (NX_LAYER_MIN_MB)')
            return 'memory'
        self.said.discard('mem')
        cap = self.quota()
        if not cap: return 'quota'
        if folder_bytes(self.a.root, self.a.chain) >= cap:   # (shader_layer.py first deletes what a stopped build left behind: without --build it builds nothing)
            if self.run(['shader_layer.py', '--game', self.a.game, '--root', self.a.root, '--max-bytes', str(cap)], 'the folder check') is None: return 'memory'
        if folder_bytes(self.a.root, self.a.chain) >= cap:
            self.once('quota', f'the shader folder is full ({self.max_mb} MiB, NX_LAYER_MAX_MB): nothing more is built'); return 'quota'
        t = time.time()
        args = ['shader_seed.py', '--game', self.a.game, '--root', self.a.root, '--first', first, '--romfs', self.a.seed_romfs, '--jobs', '4' if self.a.prepare else '2']
        if self.a.seed_main: args += ['--main', self.a.seed_main]   # (a game whose shader archives are indexed by NROs in main's boot stub: Mario Tennis Fever)
        rc = self.run(args, 'the starter list')
        if rc is None: return 'memory'   # (stopped for memory: the list is written again once there is enough, or at the first start)
        if rc: self.tool_error(f'the starter list ended with exit {rc}'); self.seed_failed = True
        else: self.clear_mark()
        out = self.last_out.strip().splitlines()
        tail = [l for l in out if l.startswith('seeded')][-1:] if rc == 0 else out[-2:]
        self.note(f'the starter list: exit {rc}, {time.time() - t:.0f} s' + (': ' + ' | '.join(tail) if tail else ''))
        if rc == 0 and any(l.startswith('seeded ') and not l.startswith('seeded 0 ') for l in out): open(mark, 'w').close()   # (a run that found none is tried again)

    def tool_error(self, what):
        """A tool failed (not a guard that put it off): its last lines in the log and in the folder, for the game's card"""
        self.failed = True; s = what + ': ' + ' | '.join(self.last_out.strip().splitlines()[-3:]); self.note(s)
        try:
            with open(failed_mark(self.a.root, self.a.chain), 'w') as f: f.write(s + '\n')
        except OSError: pass

    def clear_mark(self):
        try: os.remove(failed_mark(self.a.root, self.a.chain))
        except OSError: pass

    def inputs(self, todo):
        """What a build would read of these requests: the same again means the same failure"""
        def stat(k, ext):
            try: st = os.stat(os.path.join(self.a.root, 'req', k + ext)); return st.st_size, st.st_mtime_ns
            except OSError: return None
        return {(t, *(stat(k, x) for k in t.split('\t') for x in ('.ctl', '.code'))) for t in todo}

    def build(self):
        cap = self.quota()
        if not cap: return 3   # (shader_layer.py takes --max-bytes 0 as no limit, so it is not started)
        t = time.time()
        batch = ['--batch', '100000'] if self.a.prepare else []   # (Prepare: the whole starter list in one build, as before; while playing: shader_layer.py's own size)
        rc = self.run(['shader_layer.py', '--game', self.a.game, '--root', self.a.root, '--build', '--max-bytes', str(cap)] + batch, 'a build')
        if rc is None: return
        self.builds += 1
        timing = [l for l in self.last_out.splitlines() if l.startswith('shader_layer timing')][-1:]
        if rc == 3: self.once('quota', f'the shader folder is full ({self.max_mb} MiB, NX_LAYER_MAX_MB, or the disk keeps 1 GiB free): nothing more is built')
        elif rc != 0: self.tool_error(f'a build ended with exit {rc} after {time.time() - t:.0f} s')
        elif timing: self.note(timing[0])
        return rc

    def pending(self): return pending(self.a.root, self.a.chain, self.pairs)

    def step(self, todo):
        """One build of what is pending. → 'done' (it settled something), 'quota' or 'memory' (a guard put it off), 'failed' (the tools failed, or settled nothing)"""
        rc = self.build()
        if rc is None: return 'memory'
        if rc == 3: return 'quota'
        if rc == 0 and not todo - self.pending(): self.tool_error(f'a build settled none of {len(todo)} requests'); rc = 1
        if rc: return 'failed'
        if not self.seed_failed: self.clear_mark()   # (a starter list that failed stays on the card until it is written: the next start tries it)
        return 'done'

    def prepare(self):
        """Build every request now (the starter list), each batch under the guards of shaders while playing; stop at the first guard or a build that fails. → the exit code"""
        while True:
            todo = self.pending()
            if not todo: self.note(f'all built ({self.builds} builds)' if self.builds else 'nothing to build'); return TOOL_ERROR if self.failed else 0
            m = self.short_of_memory()
            if m is not None: self.note(f'stopped: {m} MiB available, a build starts at {self.min_mb} (NX_LAYER_MIN_MB); {len(todo)} are built while you play'); return PUT_OFF
            r = self.step(todo)
            if r == 'failed': self.note(f'stopped: {len(self.pending())} left; they are tried again while you play'); return TOOL_ERROR
            if r != 'done': return PUT_OFF   # (run() and build() said why)

    def loop(self):
        os.makedirs(self.a.root, exist_ok=True)
        lock = open(os.path.join(self.a.root, '.build.lock'), 'w')
        try: fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError: self.note('another build of this game runs: this one leaves it'); return PUT_OFF
        self.note(f'on (game {self.a.game}, folder {self.a.root})')
        held = self.seed() if self.a.seed_romfs else None
        if self.a.prepare: return PUT_OFF if held else self.prepare()   # (held: the next start writes the list and builds it while you play)
        full = held == 'quota'; fails = 0; was = None; again = new = 0.0   # (the last failed build's inputs, and when the same or changed ones may be tried)
        while alive(self.a.host_pid):
            if held == 'memory':   # (the list comes first, as at the start)
                held = self.seed(); full = held == 'quota'
            todo = set() if held or full else self.pending(); now = time.monotonic()
            if todo and (not fails or now >= again or (now >= new and self.inputs(todo) != was)):
                m = self.short_of_memory()
                if m is not None: self.once('mem', f'waiting: {m} MiB available, a build starts at {self.min_mb} (NX_LAYER_MIN_MB)')
                else:
                    self.said.discard('mem'); seen = self.inputs(todo); r = self.step(todo); full = r == 'quota'
                    if r == 'done': fails = 0
                    elif r == 'failed':
                        fails += 1; wait = min(RETRY_S << min(fails - 1, 10), RETRY_MAX_S); now = time.monotonic(); was, again, new = seen, now + wait, now + RETRY_NEW_S
                        self.note(f'tried again in {wait} s, or sooner with new requests')
            time.sleep(TICK_S)
        self.note(f'the game ended: {self.builds} builds this run, {len(self.pending())} requests left for the next one')
        return 0


def main():
    if sys.argv[1:2] == ['--resolve']: return resolve(sys.argv[2:])
    if sys.argv[1:2] == ['--tools-there']: return 0 if tools_there(*sys.argv[2:4], packer=True) else 1   # (AppRun's Prepare)
    ap = argparse.ArgumentParser()
    for k in ('--game', '--root', '--src', '--env', '--log', '--chain'): ap.add_argument(k, required=True)
    ap.add_argument('--host-pid', type=int); ap.add_argument('--seed-romfs'); ap.add_argument('--seed-main')
    ap.add_argument('--prepare', action='store_true', help='build the requests now, at Prepare (no game to follow), then exit')
    a = ap.parse_args()
    if not a.prepare and a.host_pid is None: ap.error('--host-pid is needed (or --prepare)')
    w = Watch(a)
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP): signal.signal(sig, w.end)
    try: return w.loop()
    except Exception as e:   # (never the game's problem)
        w.note(f'stopped by an error: {e!r}')
        return TOOL_ERROR


if __name__ == '__main__':
    sys.exit(main())
