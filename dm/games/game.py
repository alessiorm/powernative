#!/usr/bin/env python3
# Game profiles: dm/games/<base game title ID>/game.tsv (key <TAB> values..., lines starting with # are comments) + the shader tables (and patches.py, the rewriter's patches of the game's builds) in the same folder. The shader tools, the host build, iOS packaging and the NSP script take each game's constants from here.
# Usage: game.py list (list all profiles); game.py <id> <key> [<default>] (print that key's value, for shell; without a default a missing key is an error); game.py header <id> <out.h> (generate the host's game_profile.h);
#   game.py modules <id> <folder of rewritten modules> (the modules to load from it: the build row of its main's build, else the profile's modules);
#   game.py seed <id> <out.h> (the Android host's vk_prewarm_seed.h: captured Vulkan pipelines and imported compute keys for the first start);
#   game.py dir <id> (print the profile folder); game.py link <id> <link> (point a symlink at the profile folder: make cannot take paths with spaces)
#   From Python: import game; g = game.load() (takes DM_GAME; there is no default game: unset is an error that lists the profiles); game.by_title(title ID); g.get / g.words / g.int / g.builds() / g.table(file name)
# DM_GAMES_DIR (folders separated by os.pathsep: ':', ';' on Windows) adds profile folders outside the repository, searched after dm/games: the NSP script writes a provisional profile for a game without one into
#   <NSP folder>/<id>_build/profile/<id>/ and points DM_GAMES_DIR at <id>_build/profile, so the shader tools, the host build and build_ipa.sh all find it.
#   DM_GAMES_FIRST=1 searches DM_GAMES_DIR before dm/games (the NSP script's --provisional: a provisional profile for a game that has one in dm/games, to test the guesses)
import os, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


class Game:
    def __init__(self, d):
        self.dir = Path(d).resolve(); self.id = self.dir.name; self.rows = []
        for line in (self.dir / 'game.tsv').read_text(encoding='utf-8').splitlines():
            if not line.strip() or line.lstrip().startswith('#'): continue
            c = line.split('\t'); self.rows.append((c[0].strip(), [v.strip() for v in c[1:]]))

    def values(self, key):   # every row of this key (keys such as build repeat)
        return [v for k, v in self.rows if k == key]

    def get(self, key, default=None):
        r = self.values(key)
        if r: return '\t'.join(r[0])
        if default is None: raise KeyError(f'{self.dir / "game.tsv"} has no key {key}')
        return default

    def words(self, key, default=None): return self.get(key, default).split()
    def int(self, key): return int(self.get(key), 0)
    def table(self, name): return self.dir / name

    @property
    def title_id(self): return int(self.get('title_id'), 16)

    def scan_builds(self):
        """Registered versions whose Android shaders come from a full split of that build."""
        if not self.values('shader_scan'): return {}
        builds = self.builds()
        out = {}
        for row in self.values('shader_scan'):
            if (len(row) not in (1, 2) or row[0] not in builds or row[0] in out or
                    len(row) == 2 and not re.fullmatch('[1-9][0-9]*', row[1])):
                raise ValueError(f'{self.id}: shader_scan needs a registered version and optional positive key count')
            v = row[0]
            if (v in self.words('shader_versions', '') or v in self.words('shader_covers', '') or
                    self.table('shader_seen.tsv').is_file() or not builds[v].get('main') or
                    sum(b.get('main') == builds[v]['main'] for b in builds.values()) != 1):
                raise ValueError(f'{self.id}: shader_scan {v} needs a unique main outside the bundled shader builds and no selection')
            out[v] = int(row[1]) if len(row) == 2 else None
        return out

    def builds(self):
        """{version: {'display': display version, module name: build ID, ...}}"""
        out = {}
        for ver, disp, *mods in self.values('build'):
            out[ver] = dict([('display', disp)] + [tuple(m.split('=', 1)) for m in mods])
        return out

    def build_modules(self):
        """{main build ID: [modules]} for each build row with a main: the modules that build has, in the load order of modules (Mario Kart World: the base game's main subsdk0 sdk,
        1.8.0's main subsdk0 subsdk1 sdk). A row may name modules the profile does not load (Hades' subsdk0 and subsdk1): they stay unloaded"""
        order, out = self.words('modules'), {}
        for b in self.builds().values():
            if 'main' in b: out[b['main']] = [m for m in order if m in b]
        return out

    def modules_in(self, folder):   # the modules of the profile a version's ExeFS (or its rewritten modules' folder) holds, in load order: a game's versions may differ in modules
        folder = Path(folder)
        return [m for m in self.words('modules', 'main') if (folder / m).is_file() or (folder / f'{m}.patched.bin').is_file()]

    def pairs(self, key):   # "a=b c=d" → [(a, b), (c, d)]
        return [tuple(w.split('=', 1)) for w in self.words(key)]

    def cheats(self):
        """The profile's cheat files (cheats rows, a path relative to the profile folder each): [Path]. Each is an Atmosphère-format file named as dmnt and the host's
        engine (dm/host/hle_cheats.c) pick it, the first 16 hex digits of a main build ID in upper case + .txt, and that build must be one of the profile's build rows:
        the name is the file's build gate (a file of another build never loads). Raises ValueError naming the row otherwise"""
        mains = {b['main'][:16].upper() for b in self.builds().values() if len(b.get('main', '')) >= 16}
        out = []
        for row in self.values('cheats'):
            rel = row[0] if row else ''
            p = (self.dir / rel).resolve()
            if not rel or self.dir not in p.parents: raise ValueError(f'{self.id}: cheats {rel!r}: a file in the profile folder')
            if not re.fullmatch(r'[0-9A-F]{16}\.txt', p.name): raise ValueError(f'{self.id}: cheats {rel}: the name must be the main build ID\'s first 16 hex digits, upper case, + .txt')
            if p.stem not in mains: raise ValueError(f'{self.id}: cheats {rel}: build {p.stem} is none of the profile\'s main builds ({", ".join(sorted(mains)) or "none"})')
            if not p.is_file(): raise ValueError(f'{self.id}: cheats {rel}: no such file')
            out.append(p)
        return out


def extra_dirs():   # profile folders outside the repository (DM_GAMES_DIR), searched after dm/games
    return [Path(p) for p in os.environ.get('DM_GAMES_DIR', '').split(os.pathsep) if p]   # (os.pathsep: ';' on Windows, where ':' is in every drive path)


def search_dirs():   # dm/games, then DM_GAMES_DIR; DM_GAMES_FIRST=1 the other way round
    return extra_dirs() + [HERE] if os.environ.get('DM_GAMES_FIRST') else [HERE] + extra_dirs()


def find_dir(name):   # the profile folder of a title ID (the first of search_dirs that has it); a path is taken as is
    if os.sep in str(name): return Path(name)
    return next((d / name for d in search_dirs() if (d / name / 'game.tsv').exists()), HERE / name)


def load(name=None):
    name = name or os.environ.get('DM_GAME')
    if not name:   # there is no default game
        have = ', '.join(f'{g.id} ({g.get("name", "")})' for g in all_games())
        raise SystemExit(f'[RED] DM_GAME is not set: pick a game profile by base game title ID: {have}')
    d = find_dir(name)
    if not (d / 'game.tsv').exists():   # profile folders are named after the base game's title ID (the old names smbw / fe_engage are gone)
        have = ', '.join(f'{g.id} ({g.get("name", "")})' for g in all_games())
        raise SystemExit(f'[RED] no game profile {d / "game.tsv"} (DM_GAME / GAME take the base game title ID: {have})')
    return Game(d)


def all_games():
    out, seen = [], set()
    for root in search_dirs():
        if not root.is_dir(): continue
        for d in sorted(root.iterdir()):
            if (d / 'game.tsv').exists() and d.name not in seen: seen.add(d.name); out.append(Game(d))
    return out


def by_title(tid):
    return next((g for g in all_games() if g.title_id == tid), None)


def by_build(main_id):   # the profile whose build rows register this main build ID (a release of the same build under another title ID: the NSP script's same_build)
    return next((g for g in all_games() if any(b.get('main') == main_id for b in g.builds().values())), None)


# agl's upscaler network (NDSR), by where the shader map found each key: the compute shaders of agl_ndsr.pck (Donkey Kong Bananza's 24 in its release library, Splatoon Raiders' 20 in its debug one)
UPSCALER_SOURCE = re.compile(r'/agl_ndsr\.pck#')


def upscaler_keys(g):
    """the game's own upscaler shaders, from its shader map (shader_split.py's source column): sorted 16-digit keys, none without a map"""
    p = g.table('shader_map.tsv')
    if not p.exists(): return []
    keys = set()
    for line in p.read_text(encoding='utf-8').splitlines():
        c = line.split('\t')
        if len(c) >= 5 and c[2] == 'compute' and UPSCALER_SOURCE.search(c[4]) and re.fullmatch(r'[0-9a-f]{16}', c[3]): keys.add(c[3])
    return sorted(keys)


def scene_args(g):
    """The profile's scene_arg rows (the Android launcher's 3D scene choices that the game's engine takes as arguments, DM_GAME_ARGS_ADD; build.gradle sceneOf):
    <name> <scale or -> <arguments, {s} for the scale> <label> → [(name, scale or None, the arguments with {s} replaced, label)]. ValueError on a malformed row"""
    out, seen = [], {r[0] for r in g.values('scene_scale') if r} | {r[0] for r in g.values('res_preset') if r}
    for r in g.values('scene_arg'):
        usage = f'scene_arg takes <name> <scale or -> <arguments, each starting with -, {{s}} for the scale; no | ; " \\> <label>: {r}'
        if len(r) < 4 or not re.fullmatch(r'[A-Za-z0-9_-]+', r[0]) or not r[3].strip(): raise ValueError(usage)
        name, sc, args, label = r[0], r[1], r[2].split(), ' '.join(r[3:]).strip()
        if name in seen: raise ValueError(f'scene_arg {name}: the name is taken (another scene_arg, a scene_scale or a res_preset)')
        seen.add(name)
        if not args or any(not a.startswith('-') or len(a) < 2 for a in args) or any(c in r[2] + label for c in '|;"\\'): raise ValueError(usage)
        if sc == '-':
            if '{s}' in r[2]: raise ValueError(f'scene_arg {name}: {{s}} needs a scale: {r}')
            scale = None
        else:
            try: scale = float(sc)
            except ValueError: raise ValueError(usage)
            if not 0 < scale <= 4 or '{s}' not in r[2]: raise ValueError(f'scene_arg {name}: a scale (above 0, at most 4) goes into the arguments as {{s}}: {r}')
        out.append((name, scale, ' '.join(a.replace('{s}', sc) for a in args), label))
    return out


# guest_vk words: fixes of the guest Vulkan layer (dm/gfx/vk_android/vka_guest.c) a game that renders with Vulkan itself gets only when its profile names them; each emits
# DM_GAME_GVK_<WORD> 0 / 1, which a DM_VK_GUEST_* switch overrides
GUEST_VK = ('mailbox', 'resolve_again', 'align_uploads', 'pcache', 'pdedup', 'high_rate')
# nn::settings::LanguageCode of the console's 18 languages (hle_oe.c dm_lang_code; the launcher's GameLanguage.CODES)
LANGUAGE_CODES = ('ja', 'en-US', 'en-GB', 'fr', 'fr-CA', 'de', 'it', 'es', 'es-419', 'nl', 'pt', 'pt-BR', 'ru', 'ko', 'zh-Hans', 'zh-Hant', 'pl', 'th')

# The motion-vector frame generator's per-game rows (Android, dm/gfx/vk_android/vka_fgprof.c; dm/games/README.md, the fg_* keys): one value a row.
# fg_feature rows name the rules the game turns on (bits of DM_GAME_FG_FEATURES); fg_tune <name> <value> rows set a tuning value (DM_GAME_FG_TUNE_<NAME>), each with its range
FG_FEATURES = ('uiflow', 'uigate', 'static', 'staticz', 'bothfar', 'dither', 'cut', 'uipick', 'uicons', 'uismall', 'uicap', 'uisplit', 'stfix', 'bothu', 'onespill')
FG_TUNE = {'ratio': (0.0, 1.0, False), 'tol': (0.0, 255.0, False), 'edge': (1.0, 4.0, False), 'fill': (0, 6, True), 'soft': (0, 1, True), 'uisr': (1, 12, True),
           'uissupr': (1, 2, True), 'uisinteg': (0, 2, True), 'uispass': (1, 3, True),
           'uisguard': (0, 2, True), 'cut_res': (0.0, 255.0, False), 'cut_corr': (0.0, 1.0, False), 'cut_mv': (0.0, 4.0, False)}   # (low, high, integer); cut_mv: a fraction of the render width


def twb_rows(g):
    """tiled_wb_target <W>x<H> <NVN format> <texture flags> as game_profile.h lines (validated): the one texture signature whose GPU renders are written back by default
    (vka_tex.c g_twb_tgt, DM_VK_TILED_WB_TARGET); without the row, no lines (nothing matched)"""
    v = g.values('tiled_wb_target')
    if not v: return []
    use = f'{g.id}: tiled_wb_target: one row, <W>x<H> (at most 1280x720) <format> <texture flags> (hex, without LINEAR, SPARSE or LINEAR_RENDER_TARGET): {v}'
    if len(v) > 1 or len(v[0]) != 3: sys.exit(use)
    size, fmt, flags = v[0]
    m = re.fullmatch(r'([1-9]\d{0,3})x([1-9]\d{0,3})', size)
    if not m or int(m[1]) > 1280 or int(m[2]) > 720: sys.exit(use)
    if not re.fullmatch(r'0x[0-9a-f]{1,4}', fmt) or int(fmt, 16) == 0 or not re.fullmatch(r'0x[0-9a-f]{1,4}', flags) or int(flags, 16) & 0x70: sys.exit(use)
    return [f'#define DM_GAME_TWB_TARGET_W {int(m[1])}', f'#define DM_GAME_TWB_TARGET_H {int(m[2])}',
            f'#define DM_GAME_TWB_TARGET_FORMAT {int(fmt, 16):#x}', f'#define DM_GAME_TWB_TARGET_FLAGS {int(flags, 16):#x}']


def fg_rows(g):
    """the fg_* rows as game_profile.h lines (validated): none of them, no lines (the core defaults, vka_fgprof.c)"""
    rows = [(k, v) for k, v in g.rows if k.startswith('fg_')]
    known = ('fg_mv', 'fg_ui_pre', 'fg_ui_layer', 'fg_ui_src', 'fg_ui_alpha', 'fg_feature', 'fg_tune')
    for k, v in rows:
        if k not in known: sys.exit(f'{g.id}: unknown frame generation key {k} (one of {", ".join(known)})')
    if not rows: return []
    for k in ('fg_mv', 'fg_ui_pre', 'fg_ui_layer', 'fg_ui_src', 'fg_ui_alpha'):
        if len(g.values(k)) > 1: sys.exit(f'{g.id}: {k}: one row at most')
    mv = g.get('fg_mv', 'off')
    if mv not in ('on', 'off'): sys.exit(f'{g.id}: fg_mv must be on or off: {mv}')
    if mv == 'on' and g.get('dlss_standin', '0') != '1': sys.exit(f'{g.id}: fg_mv on needs dlss_standin 1 (the engine reads the DLSS op\'s depth and motion vectors)')
    keys = {}
    for k in ('fg_ui_pre', 'fg_ui_layer'):
        r = g.values(k)
        if r and (len(r[0]) != 1 or not re.fullmatch(r'[0-9a-f]{16}', r[0][0])): sys.exit(f'{g.id}: {k} takes one fragment shader key of 16 lowercase hex digits: {r[0]}')
        keys[k] = r[0][0] if r else ''
    if bool(keys['fg_ui_pre']) != bool(keys['fg_ui_layer']): sys.exit(f'{g.id}: fg_ui_pre and fg_ui_layer go together (the picture without UI and the UI layer put over it)')
    src, alpha = g.get('fg_ui_src', 'keys'), g.get('fg_ui_alpha', '0')   # fg_ui_src ndsr: the picture without UI at the NDSR stand-in (vka_fgui.c); fg_ui_alpha 1: the layer's alpha from the window's
    if src not in ('keys', 'ndsr'): sys.exit(f'{g.id}: fg_ui_src must be keys or ndsr: {src}')
    if src == 'ndsr' and keys['fg_ui_pre']: sys.exit(f'{g.id}: fg_ui_src ndsr takes the picture without UI at the NDSR stand-in: no fg_ui_pre / fg_ui_layer rows')
    if alpha not in ('0', '1'): sys.exit(f'{g.id}: fg_ui_alpha must be 0 or 1: {alpha}')
    if alpha == '1' and src != 'ndsr': sys.exit(f'{g.id}: fg_ui_alpha 1 needs fg_ui_src ndsr (the window\'s alpha written at the NDSR stand-in)')
    feat = 0
    for r in g.values('fg_feature'):
        if len(r) != 1 or r[0] not in FG_FEATURES: sys.exit(f'{g.id}: fg_feature takes one of {", ".join(FG_FEATURES)}: {r}')
        b = 1 << FG_FEATURES.index(r[0])
        if feat & b: sys.exit(f'{g.id}: fg_feature {r[0]} twice')
        feat |= b
    if feat & 3 and not keys['fg_ui_pre']: sys.exit(f'{g.id}: fg_feature uiflow / uigate need the UI layer (fg_ui_pre and fg_ui_layer)')
    if feat & 2 and not feat & 1: sys.exit(f'{g.id}: fg_feature uigate is a rule of uiflow: add fg_feature uiflow')
    for i in (3, 12):
        if feat & (1 << i) and not feat & 4: sys.exit(f'{g.id}: fg_feature {FG_FEATURES[i]} is a rule of static: add fg_feature static')
    for i in (7, 8, 9, 10, 11):
        if feat & (1 << i) and not feat & 2: sys.exit(f'{g.id}: fg_feature {FG_FEATURES[i]} is a rule of uigate: add fg_feature uigate')
    if feat & (1 << 14) and not feat & (1 << 13): sys.exit(f'{g.id}: fg_feature onespill is a rule of bothu: add fg_feature bothu')
    L = [f'#define DM_GAME_FG_MV {int(mv == "on")}', f'#define DM_GAME_FG_UI_PRE 0x{keys["fg_ui_pre"] or "0"}ull', f'#define DM_GAME_FG_UI_LAYER 0x{keys["fg_ui_layer"] or "0"}ull',
         f'#define DM_GAME_FG_FEATURES {feat:#x}']
    if src == 'ndsr': L.append('#define DM_GAME_FG_UI_SRC 1')   # (only with the row: every other profile's header is unchanged)
    if alpha == '1': L.append('#define DM_GAME_FG_UI_ALPHA 1')
    seen = set()
    for r in g.values('fg_tune'):
        if len(r) != 2 or r[0] not in FG_TUNE: sys.exit(f'{g.id}: fg_tune takes <name> <value>, the name one of {", ".join(FG_TUNE)}: {r}')
        if r[0] in seen: sys.exit(f'{g.id}: fg_tune {r[0]} twice')
        seen.add(r[0]); lo, hi, whole = FG_TUNE[r[0]]
        ok = re.fullmatch(r'[0-9]+' if whole else r'[0-9]+(\.[0-9]+)?', r[1]) is not None and lo <= float(r[1]) <= hi   # ASCII digits (\d takes any Unicode digit)
        v = (int(r[1]) if whole else float(r[1])) if ok else None
        if r[0] == 'uisinteg' and ok: ok = v in (0, 2)
        if not ok: sys.exit(f'{g.id}: fg_tune {r[0]} takes {"a whole number" if whole else "a number"} from {lo:g} to {hi:g}{" (0 or 2)" if r[0] == "uisinteg" else ""}: {r[1]!a}')
        L.append(f'#define DM_GAME_FG_TUNE_{r[0].upper()} {v!r}')   # the parsed value as a canonical C literal, never the row's text (08 is no C literal, 010 is octal 8); a double's repr reads back as the same double
    return L


# ---- The render factor of a window_table row's r tokens (dm/host/docked_sr.h dsr_factor_pick, window_table.h wtab_factor_crop; Profile.java wtFactor): the same arithmetic
# in all three, so a candidate game.py admits is one the loader and the launcher take ----
WT_NUM = [10, 8, 8, 8, 6, 7, 6, 6, 5, 4]; WT_DEN = [12, 10, 11, 12, 10, 12, 11, 12, 11, 12]   # the game's NDSR ratios by docked index (docked_sr.h dsr_num / dsr_den)
WT_LF = [1.3333333730697632, 1.2666666507720947, 1.1666666269302368, 1.0666667222976685, 1.0]   # the DRS level scales (main+0x14ed08c)
def _f32(x):
    import struct
    return struct.unpack('<f', struct.pack('<f', x))[0]
def _c4(n): return -(-n // 4) * 4
def wt_level_sizes(c, f, lv):
    import math
    x = (c * f * 0.75 * WT_LF[lv], _f32(_f32(_f32(c * f) * 0.75) * WT_LF[lv]), _f32(c * _f32(_f32(f * 0.75) * WT_LF[lv])))
    v = [_c4(g(y)) for y in x for g in (math.floor, lambda z: math.floor(z + 0.5), math.ceil)]
    return min(v), max(v)
def wt_factor_pick(cw, ch, tw, th, pct, ld):
    import math
    k0 = cw * 0.75 * WT_LF[0]; asp = ch / cw; lw, lh = (-(-tw // ld), -(-th // ld)) if ld > 0 else (0, 0)
    for m in (1.0, 0.5, 0.25):
        w0 = 4 * (tw * pct // 400)
        for W in range(w0, w0 - 20, -4):
            wlo, whi = W - 3 + m, W - m; best = None
            for H in range(min(4 * (th // 4), _c4(math.ceil(whi * asp + 3))), int(wlo * asp) - 4, -4):
                lo, hi = max(wlo, (H - 3 + m) / asp), min(whi, (H - m) / asp)
                if lo <= hi: best = (H, lo, hi); break
            if not best: continue
            H, lo, hi = best; f = _f32(((lo + hi) / 2) / k0)
            if wt_level_sizes(cw, f, 0) != (W, W) or wt_level_sizes(ch, f, 0) != (H, H): continue
            if all(wt_level_sizes(cw, f, l)[1] <= tw and wt_level_sizes(ch, f, l)[1] <= th and wt_level_sizes(cw, f, l)[0] >= lw and wt_level_sizes(ch, f, l)[0] >= lh for l in range(5)):
                return f, W, H
    return None
def wt_idx_crop(idx, tw, th, top_w, top_h, ld, n=0, d=0):   # window_table.h wtab_idx_crop, console, at the game's ratio (or n / d): the crop or None
    n, d = (n, d) if n else (WT_NUM[idx], WT_DEN[idx])
    if (tw * d) % n or (th * d) % n: return None
    w, h = tw * d // n, th * d // n
    if w > top_w or h > top_h or w % 2 or h % 2 or w // 3 <= 640 or h // 3 <= 360: return None
    if -(-w * n // d) != tw or -(-h * n // d) != th: return None
    if (idx == 7 and (2 * tw != w or 2 * th != h)) or (idx != 7 and (tw >= w or th >= h)): return None
    for l in range(5):
        rw, rh = int(w * (1.0 / 3.0) * 0.75 * WT_LF[l] + 0.5), int(h * (1.0 / 3.0) * 0.75 * WT_LF[l] + 0.5)
        if ld > 0 and (rw < -(-tw // ld) or rh < -(-th // ld) or rw > tw or rh > th): return None
    return w, h
def wt_factor_check(g, top_w, top_h, heights, frows, ld, own):   # own: {slot: (idx, num, den)} of the offered q rows
    """Every r token's candidate at every res height: where its factor would be admitted (a non-top crop with a pick), the same index at the game's 1/3 is a valid row (the refused
    factor's fallback). Only the candidate a start takes is checked: the first in order whose crop is not the top entry and that has a pick. The display-matched height is
    not known here; the loader and the launcher admit a candidate only with that fallback (wtab_factor_crop), so no height is listed"""
    for slot, m in frows:
        pct = int(m[2]) if m[2] else slot
        for th in heights:   # the candidates in order, as the launcher walks them: the first with a non-top crop and a pick is the one a start takes
            tw = th * 16 // 9
            if slot in own:   # the slot's own row first, unless its crop is the top entry
                c = wt_idx_crop(own[slot][0], tw, th, top_w, top_h, ld, own[slot][1], own[slot][2])
                if c and (c[0] < top_w and c[1] < top_h): continue
            for idx in (int(x) for x in m[1].split(',')):
                n, d = WT_NUM[idx], WT_DEN[idx]
                if (tw * d) % n or (th * d) % n: continue
                w, h = tw * d // n, th * d // n
                if w >= top_w or h >= top_h or not wt_factor_pick(w, h, tw, th, pct, ld): continue
                if not wt_idx_crop(idx, tw, th, top_w, top_h, ld):
                    sys.exit(f'{g.id}: window_table: r{slot}: docked index {idx} at {th}p takes the render factor but is no valid row at the game\'s own factor (no fallback)')
                break


def header(g):
    """game_profile.h of a profile: one profile's constants, or with the key programs (a multi-program application packed as one game: Super Mario 3D All-Stars) a table of its programs' profiles"""
    return header_multi([(0, g)] + [(int(n), load(i)) for n, i in g.pairs('programs')]) if g.get('programs', '') else header_one(g)


def header_multi(progs):
    """One host over the programs of a multi-program application: DM_GAME_* macros that read the entry of the running program (dm_game_cur, main.c: DM_PROGRAM, program 0
    without it) where the programs differ, and stay the constants they are where every program has the same value (static initializers, string concatenation and the
    preprocessor keep working for them). progs: [(program index, profile)], program 0 first. A host switches programs by starting again (hle_oe.c), so the entry never changes
    in a run. A brace-list macro other than the module and version lists must be the same in every program (each is a table of one build's offsets, which no program of such a
    game needs yet)"""
    rows, keys = [], []
    for n, g in progs:
        d = {m[1]: m[2] for m in (re.match(r'#define (DM_GAME_\w+) (.*)$', ln) for ln in header_one(g).splitlines()) if m}
        rows.append((n, g, d)); keys += [k for k in d if k not in keys]
    ARR = ('DM_GAME_MODULES', 'DM_GAME_BUILD_MODULES', 'DM_GAME_DISPLAY_VERSIONS')   # brace lists of strings (the versions' {build, display} pairs flattened), each padded with NULLs in the table
    same = [k for k in keys if all(k in d for _, _, d in rows) and len({d[k] for _, _, d in rows}) == 1]
    for k in ('DM_GAME_SHARED_FONT_TTF', 'DM_GAME_NVN_API_MAJOR', 'DM_GAME_NVN_API_MINOR'):
        if k in keys and k not in same: sys.exit(f'{k}: a key behind this macro (shared_font, device_api) is tested by the preprocessor and cannot differ per program')
    typ = lambda v: 'const char *' if v.startswith('"') else 'uint64_t ' if v.endswith('ull') else 'int '
    fld = lambda k: k[len('DM_GAME_'):].lower()
    strs = lambda v: re.findall(r'"(?:[^"\\]|\\.)*"', v)
    arr = [k for k in ARR if k in keys and k not in same]
    scalars = [k for k in keys if k not in same and k not in arr]
    for k in scalars:
        vs = [d[k] for _, _, d in rows if k in d]
        if any(v.startswith('{') for v in vs): sys.exit(f'{k}: a brace list that differs among the programs; not supported with programs')
        if len(vs) != len(rows): sys.exit(f'{k}: only some of the programs have it; not supported with programs')
        if len({typ(v) for v in vs}) > 1: sys.exit(f'{k}: different types among the programs')
    sz = {k: max(len(strs(d.get(k, ''))) for _, _, d in rows) for k in arr}   # a list's size in the table: the longest among the programs
    L = [f'// Generated by dm/games/game.py from the profiles of programs {", ".join(f"{n} ({g.id})" for n, g, _ in rows)}; do not edit', '#pragma once', '#include <stdint.h>', '#include <stddef.h>',
         '#define DM_GAME_MULTI 1',
         'typedef struct { int program; ' + ' '.join(f'{typ(rows[0][2][k])}{fld(k)};' for k in scalars) + ' ' + ' '.join(f'const char *{fld(k)}[{sz[k] or 1}];' for k in arr) + ' } dm_game_t;',
         'static const dm_game_t dm_games[] __attribute__((unused)) = {']
    for n, g, d in rows:
        L.append('    {' + ', '.join([f'.program = {n}'] + [f'.{fld(k)} = {d[k]}' for k in scalars] + [f'.{fld(k)} = {{{", ".join(strs(d.get(k, "")) or ["NULL"])}}}' for k in arr]) + '},')
    L += ['};', 'const dm_game_t *dm_game_cur(void);   // main.c: the entry of the program DM_PROGRAM names']
    L += [f'#define {k} {rows[0][2][k]}' for k in same]
    L += [f'#define {k} (dm_game_cur()->{fld(k)})' for k in scalars]
    L += [f'#define {k} {{' + ', '.join(f'dm_game_cur()->{fld(k)}[{i}]' for i in range(sz[k])) + '}' for k in arr]
    return '\n'.join(L + [''])


def header_one(g):
    """the host's game_profile.h: the profile constants the host uses, as macros"""
    q = lambda s: '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'
    mods = g.words('modules')
    vers = ', '.join('{' + q(b['main']) + ', ' + q(b['display']) + '}' for b in g.builds().values() if 'main' in b)
    pi = g.get('present_interval', 'game')   # present interval: game = as the game sets it (as on the Switch), display = one frame per display tick
    if pi not in ('game', 'display'): sys.exit(f'{g.id}: present_interval must be game or display: {pi}')
    ft = g.get('fps_target', '0')   # frame rate cap of the rewriter's frame step (FRAME_STEP in the profile's patches.py: Tears of the Kingdom 1.4.3, Breath of the Wild 1.9.0) or of the engine's own frame limit (hle_fpslock.c): 0 = the game's own step, 30 / 60
    if ft not in ('0', '30', '60'): sys.exit(f'{g.id}: fps_target must be 0, 30 or 60: {ft}')
    fm = g.get('fps_max', '60')   # the highest rate fps_target and the player's Frame rate may take: 120 only for a game checked at that speed (hle_nvn.c fps_high)
    if fm not in ('60', '120'): sys.exit(f'{g.id}: fps_max must be 60 or 120: {fm}')
    fl = g.get('fps_limit', '0')   # Android: the host's frame limiter's default (hle_fpslock.c fps_limit_wait, a wait before each present): 0 = none, else at most that many frames a second; DM_FPS_LIMIT and the launcher's choice override it
    if not fl.isdigit() or int(fl) and not 10 <= int(fl) <= 60: sys.exit(f'{g.id}: fps_limit must be 0 (none) or 10 to 60 frames a second: {fl}')
    fh = g.get('fps_hold', 'on')   # whether the frame step may hold a frame longer than the cap's vsyncs when frames come late (hle_nvn.c fstep_tick): on / off
    if fh not in ('on', 'off'): sys.exit(f'{g.id}: fps_hold must be on or off: {fh}')
    try: g.cheats()   # the cheat files' names (their build gate): the host does not compile them in, but a wrong name would never load
    except ValueError as e: sys.exit(str(e))
    uls = g.get('ue_lod_scale', '0')   # Unreal's r.StaticMeshLODDistanceScale, raised to this (hle_uecvar.c; DM_UE_LOD_SCALE overrides): 0 = the game's own
    try: uls_f = float(uls)
    except ValueError: uls_f = -1
    if not 0 <= uls_f <= 16: sys.exit(f"{g.id}: ue_lod_scale must be a scale in [0, 16] (0 = the game's own): {uls}")
    # ue_set rows: <Unreal console variable> <value> [<environment variable>]: the host holds the variable at the value (hle_uecvar.c dm_ue_set_tick), a row with an environment
    # variable only while it is 1 (the launcher's Game options toggle of an option row). The rewriter must find the name (dm/tools/ue_cvar.py NAMES, or REFS: registered by reference,
    # its fixup the global itself); a value with a decimal point is a float, else an int
    sys.path.insert(0, str(HERE.parent / 'tools')); import ue_cvar
    ues = []
    for r in g.values('ue_set'):
        if not (len(r) in (2, 3) and r[0] in ue_cvar.NAMES + ue_cvar.REFS and re.fullmatch(r'-?\d+(\.\d+)?', r[1]) and (len(r) == 2 or re.fullmatch(r'[A-Z_][A-Z0-9_]*', r[2]))):
            sys.exit(f'{g.id}: ue_set takes <a variable of dm/tools/ue_cvar.py NAMES or REFS> <an int, or a float with a decimal point> [<environment variable>]: {r}')
        ues.append((r[0], r[1], r[2] if len(r) == 3 else '', int(r[0] in ue_cvar.REFS)))
    mfb = g.get('mem_fileback', 'on')   # Android: file-backed pools' default (vka_mem.c fb_kinds; DM_MEM_FILEBACK overrides): off for a game that makes and finalizes shader-code pools all the time
    if mfb not in ('on', 'off'): sys.exit(f"{g.id}: mem_fileback must be on or off: {mfb}")
    pgb = g.get('pool_giveback', 'sync')   # Android: where a finalized pool's placed memory is given back (vka_mem.c mtl_pool_del; DM_VK_GIVEBACK_ASYNC overrides): sync on the game's thread, async on a worker
    if pgb not in ('sync', 'async'): sys.exit(f"{g.id}: pool_giveback must be sync or async: {pgb}")
    acqw = g.get('acquire_wait', 'sync')   # where nvnWindowAcquireTexture's wait for its slot runs (hle_nvn.c acq_blocking; DM_NVN_ACQ_BLOCKING overrides): sync = the acquire sync's, as on the console (on Android the image comes back after the next present's rendering); acquire = in the acquire, the sync standing for the image's own present (the host before #642)
    if acqw not in ('sync', 'acquire'): sys.exit(f"{g.id}: acquire_wait must be sync or acquire: {acqw}")
    utp = g.get('ue_texture_pool', '0')   # Unreal's r.Streaming.PoolSize in MB, raised to this on the Mac (hle_uecvar.c; DM_UE_TEXTURE_POOL overrides, and turns it on for iOS): 0 = the game's own pool
    if not utp.isdigit(): sys.exit(f"{g.id}: ue_texture_pool must be megabytes (0 = the game's own pool): {utp}")
    ufc = g.get('ue_fps_cvar', 't.MaxFPS')   # the Unreal console variable the host writes fps_target into (hle_fpslock.c; found by name by the rewriter, ue_cvar.py NAMES): a game's own frame limit its settings apply to t.MaxFPS
    if not re.fullmatch(r'[A-Za-z][A-Za-z0-9_.]{0,30}', ufc): sys.exit(f'{g.id}: ue_fps_cvar must be a console variable name: {ufc}')
    ps = g.get('present_snap', 'off')   # present snapshots by default (nvn_mtl.m mtl_snap_on; DM_PRESENT_SNAP and the iOS launcher's Frame buffering override it): on / off
    if ps not in ('on', 'off'): sys.exit(f'{g.id}: present_snap must be on or off: {ps}')
    p4 = g.get('pso_mtl4', 'off')   # render pipelines through MTL4Compiler on iOS by default, with the pipeline archive and hybrid pipelines (on by default on the Mac; DM_PSO_MTL4 overrides): on / off
    if p4 not in ('on', 'off'): sys.exit(f'{g.id}: pso_mtl4 must be on or off: {p4}')
    pg = g.words('pso_gpu', '')   # GPU architectures the app gets the pipeline archive made offline for (the NSP script's --gpu, build_ipa.sh): when pso_mtl4 is on the app gets these instead of the default g18p, the A19 / A19 Pro of the iPhone 17 family (e.g. 'applegpu_g19p' for a device of the family after it); unset → the default. Whitespace-separated tokens, with or without the applegpu_ prefix
    if pg and (len(pg) > 4 or any(w == 'none' or not re.fullmatch(r'(applegpu_)?[A-Za-z0-9]+', w) for w in pg)):
        sys.exit(f"{g.id}: pso_gpu takes 1-4 whitespace-separated GPU architectures such as 'g18p applegpu_g19p' (each an optional applegpu_ prefix then an alphanumeric token; there is no none: omit the key for g18p with pso_mtl4 on, or no archive with pso_mtl4 off): {pg}")
    et = g.get('enc_thread', 'off')   # Metal encoding on its own thread on the Mac by default (nvn_rec.h rec_on; on iOS it is on for every game; DM_NVN_ENC_THREAD overrides): on / off
    if et not in ('on', 'off'): sys.exit(f'{g.id}: enc_thread must be on or off: {et}')
    cp = g.get('core_preempt', 'off')   # same-core preemption approximation (hle_thread.c): on / off
    if cp not in ('on', 'off'): sys.exit(f'{g.id}: core_preempt must be on or off: {cp}')
    aba = g.get('alloc_big_align', 'off')   # nn::mem::StandardAllocator::Allocate aligns blocks of 64 KB or more to 64 KB (hle_os.c; Vanillaware's memory pool storage): on / off
    if aba not in ('on', 'off'): sys.exit(f'{g.id}: alloc_big_align must be on or off: {aba}')
    sf = g.get('shared_font', 'bfttf')   # what the shared-font address points at (hle_sdk16.c): bfttf = 8-byte header + TTF, ttf = the TTF alone
    if sf not in ('bfttf', 'ttf'): sys.exit(f'{g.id}: shared_font must be bfttf or ttf: {sf}')
    for rc in g.values('romfs_check'):   # a RomFS file line that tells the version's own data from another version's (the Android launcher's RomfsCheck: Prepare and the card): <path> <line | key:name> <expected | main>
        line_ok = len(rc) == 3 and (rc[1].isdigit() and int(rc[1]) >= 1 or re.fullmatch(r'key:[A-Za-z0-9_]+', rc[1]) is not None)
        if len(rc) != 3 or not rc[0] or rc[0].startswith('/') or '..' in rc[0].split('/') or not line_ok or not rc[2].strip() or any(c in ''.join(rc) for c in '|;'):
            sys.exit(f"{g.id}: romfs_check takes <path in the RomFS> <line, from 1, or key:<name> of a MessagePack map> <expected text (no | or ;), or main for the version's main build ID>: {rc}")
    try: scene_args(g)   # the launcher's 3D scene choices passed as game arguments (build.gradle sceneOf, SceneRes)
    except ValueError as e: sys.exit(f'{g.id}: {e}')
    if g.values('display_tiers'):
        if g.values('display_tiers') != [['on']] or any(g.values(k) for k in ('window_fn', 'window_table', 'window_row', 'res_levels', 'graphics_scale', 'render_cfg')):
            sys.exit(f'{g.id}: display_tiers takes one on row and no other resolution mechanism')
    aw = g.get('android_window', '')   # the Android launcher's default Game resolution for this game when the player chose none (Prefs.gameWindow): one of Prefs.WINDOWS
    if aw and aw not in ('1920x1080', 'original', '1280x720'): sys.exit(f'{g.id}: android_window must be 1920x1080, original or 1280x720: {aw}')
    pl = g.get('pad_layout', 'simple')   # the virtual gamepad's first layout (DmGamepad.m; afterwards whatever the player switched to in game is kept): simple = 2D, full = 3D (D-pad, right stick, L3 / R3),
    if pl not in ('simple', 'full', 'touch'): sys.exit(f'{g.id}: pad_layout must be simple, full or touch: {pl}')   # touch = Tap (no control: every touch goes to the game's touch screen)
    sks = g.get('shader_key_skip', '')   # control-section bytes the shader keys hash as zeros, <offset>+<length> (hle_nvn.c keys_hash, shader_split.py key_ctl; Batman: Arkham Knight: GLSLC's compile information, 0x770+0x78)
    m = re.fullmatch(r'(0x[0-9a-fA-F]+|\d+)\+(0x[0-9a-fA-F]+|\d+)', sks) if sks else None
    if sks and (not m or not 0x30 <= int(m[1], 0) or not 0 < int(m[2], 0) or int(m[1], 0) + int(m[2], 0) > 0x880 or (int(m[1], 0) < 0x760 and int(m[1], 0) + int(m[2], 0) > 0x700)):   # not over +0x700..+0x75f, the code area and compute fields the tools read
        sys.exit(f'{g.id}: shader_key_skip takes <offset>+<length> within the first 0x880 bytes of the control section, past its header (+0x30) and clear of +0x700..+0x75f: {sks}')
    sko, skl = (int(m[1], 0), int(m[2], 0)) if m else (0, 0)
    rcd = g.get('render_cond', 'off')   # NVN conditional rendering evaluated at replay, timestamp reports with counter 0 (nvn_mtl.m OP_RENDER_COND): on / off
    if rcd not in ('on', 'off'): sys.exit(f'{g.id}: render_cond must be on or off: {rcd}')
    tfu = g.get('tex_flush_upload', 'off')   # textures written by the CPU into a pool and published with nvnMemoryPoolFlushMappedRange are uploaded like packaged ones (hle_nvn.c): on / off
    if tfu not in ('on', 'off'): sys.exit(f'{g.id}: tex_flush_upload must be on or off: {tfu}')
    # A verified CPU staging upload: <main build ID>:<return address offset> of the game's nvnCommandBufferCopyBufferToTexture call whose source block the game reuses
    # as soon as the call returns; the recording keeps the source bytes (hle_nvn.c copy_keep)
    tcs = g.get('tex_copy_staging', '')
    tcm = re.fullmatch(r'([0-9a-f]{32}):(0x[0-9a-f]+)', tcs) if tcs else None
    if tcs and (not tcm or not 0 < int(tcm[2], 16) <= 0x7ffffffc or int(tcm[2], 16) % 4):
        sys.exit(f'{g.id}: tex_copy_staging takes a main build ID and an aligned return address offset: {tcs}')
    tdu = g.get('tex_dirty_upload', 'off')   # with tex_flush_upload: a registered texture the CPU writes after init without any flush is uploaded too (dirty pages, hle_nvn.c nvn_ft_written): on / off
    if tdu not in ('on', 'off') or (tdu == 'on' and tfu != 'on'): sys.exit(f'{g.id}: tex_dirty_upload must be on or off, and needs tex_flush_upload on: {tdu}')
    tds = g.get('tex_dyn_slots', 'off')   # shaders whose texture handle the translator could not trace to one slot: slot indices in c2, the bound slots in the fallback arrays (nvn_mtl.m): on / off
    if tds not in ('on', 'off'): sys.exit(f'{g.id}: tex_dyn_slots must be on or off: {tds}')
    tsf = g.get('tex_soft', 'off')   # large block-compressed packaged textures kept without their finest level (Android: vka_tex.c "Soft textures", vka_soft.h; from plumber-racer-2's nvn_mtl.m tex_soft): on / off
    if tsf not in ('on', 'off'): sys.exit(f'{g.id}: tex_soft must be on or off: {tsf}')
    rss = g.get('ram_saver_soft', 'on')   # Android: Game settings > RAM saver also turns tex_soft on for this game (DM_VK_RAM_SAVER; vka_tex.c soft_on): on / off (off for a game whose textures must stay whole)
    if rss not in ('on', 'off'): sys.exit(f'{g.id}: ram_saver_soft must be on or off: {rss}')
    evw = g.get('event_wait', 'on')   # Android: GPU event and sync waits across NVN queues honoured by the Vulkan replay (vka_worker.c qs_on; DM_VK_EVENT_WAIT overrides): on / off
    if evw not in ('on', 'off'): sys.exit(f'{g.id}: event_wait must be on or off: {evw}')
    csh = g.get('cmd_shadow', 'off')   # Android: the host's command records go into a cached mirror of the guest block (hle_nvn.c cmd_shadow_make; DM_NVN_CMD_SHADOW overrides): on / off
    if csh not in ('on', 'off'): sys.exit(f'{g.id}: cmd_shadow must be on or off: {csh}')
    pul = g.get('present_unlock', 'off')   # Android: the present lets go of the queue lock while its copy runs (vka_present.c; DM_VK_PRESENT_UNLOCK overrides): on / off
    if pul not in ('on', 'off'): sys.exit(f'{g.id}: present_unlock must be on or off: {pul}')
    pdp = g.get('precise_depth', 'off')   # Android: a pixel shader's arithmetic into FragDepth keeps its rounding (vka_shader.c prep_words, vka_spv_precise_depth; DM_VK_PRECISE_DEPTH overrides, set before the start): on / off
    if pdp not in ('on', 'off'): sys.exit(f'{g.id}: precise_depth must be on or off: {pdp}')
    twb = g.get('tiled_wb', 'off')   # Android: the GPU-drawn mips of block-linear textures packed into their guest storage by a compute pass (vka_tex.c tiled_wb_record; DM_VK_TILED_WB overrides): on / off
    if twb not in ('on', 'off'): sys.exit(f'{g.id}: tiled_wb must be on or off: {twb}')
    oqs = g.get('occlusion_split_pass', 'off')
    if oqs not in ('on', 'off'): sys.exit(f'{g.id}: occlusion_split_pass must be on or off: {oqs}')
    oqe = g.get('occlusion_split_every', '1')   # Android, with occlusion_split_pass: close the depth pass at every n-th such report (vka_exec.c oq_report; DM_VK_OQ_SPLIT_EVERY overrides)
    if not oqe.isdigit() or not 1 <= int(oqe) <= 64: sys.exit(f'{g.id}: occlusion_split_every must be a whole number from 1 to 64: {oqe}')
    oqt = g.get('occlusion_stop', 'off')   # Android: occlusion counting stops at a samples-passed report until the next reset (vka_exec.c oq_report; DM_VK_OQ_STOP overrides)
    if oqt not in ('on', 'off'): sys.exit(f'{g.id}: occlusion_stop must be on or off: {oqt}')
    av1 = g.get('av1_decoder', 'hardware')   # Android: AV1 movies on the phone's hardware decoder (MediaCodec, the default) or dav1d frame-parallel (hle_movie_av1.c mav1_send)
    if av1 not in ('hardware', 'dav1d'): sys.exit(f'{g.id}: av1_decoder must be hardware or dav1d: {av1}')
    # Android, devices of 12 GB or less (MemTotal up to 12 GiB; vka_lowram.h): defaults the Vulkan replay takes there only, for a profile that sets them. 0 = not set
    pcp = g.get('place_coalesce_pct', '')   # Android: the share of vm.max_map_count from which contiguous placed segments are joined (vka_mem.c coalesce_pressure; DM_VK_COALESCE_PCT overrides): unset = the host's 40
    if pcp and not (pcp.isdigit() and int(pcp) <= 100): sys.exit(f'{g.id}: place_coalesce_pct must be a percentage from 0 (joined always) to 100: {pcp}')
    lpp = g.get('low_ram_place_part_mb', '0')   # memory pools of at least this many MiB placed by parts (vka_mem.c part_min; the default elsewhere 1024, DM_VK_PLACE_PART_MB overrides)
    if not lpp.isdigit() or int(lpp) and not 16 <= int(lpp) <= 65536: sys.exit(f'{g.id}: low_ram_place_part_mb must be 0 (not set) or 16 to 65536 MiB: {lpp}')
    ppm = g.get('place_part_mb', '0')   # Android, any device: memory pools of at least this many MiB placed by parts (vka_mem.c part_min; before low_ram_place_part_mb, DM_VK_PLACE_PART_MB overrides)
    if not ppm.isdigit() or int(ppm) and not 16 <= int(ppm) <= 65536: sys.exit(f'{g.id}: place_part_mb must be 0 (not set) or 16 to 65536 MiB: {ppm}')
    lic = g.get('low_ram_img_cache_max_mb', '0')   # a ceiling on the texture cache's measured limit, MiB (vka_tex.c img_limit_update; DM_VK_IMG_LIMIT_MB replaces both)
    if not lic.isdigit() or int(lic) and not 512 <= int(lic) <= 65536: sys.exit(f'{g.id}: low_ram_img_cache_max_mb must be 0 (not set) or 512 to 65536 MiB: {lic}')
    lap = g.get('low_ram_app_pool_mb', '0')   # the total GetInfo reports, MiB, below the profile's app_pool, which stays the pool (hle_svc.c reported_total; DM_APP_POOL_MB overrides)
    if not lap.isdigit() or int(lap) and not 1024 <= int(lap) < g.int('app_pool') >> 20:
        sys.exit(f"{g.id}: low_ram_app_pool_mb must be 0 (not set) or 1024 MiB to below the profile's app_pool ({g.int('app_pool') >> 20} MiB): {lap}")
    lts = g.get('low_ram_tex_soft', 'off')
    if lts not in ('on', 'off'): sys.exit(f'{g.id}: low_ram_tex_soft must be on or off: {lts}')
    lan = g.get('low_ram_addr_noplace', 'off')   # a pool placed by parts not placed whole for the pool's own address, only the parts its uses touch (vka_mem.c mtl_addr_noplace; DM_VK_ADDR_NOPLACE overrides)
    if lan not in ('on', 'off'): sys.exit(f'{g.id}: low_ram_addr_noplace must be on or off: {lan}')
    xgs = g.get('xfb_gs', 'off')   # transform feedback captured from a geometry shader, with NVN2 control-section layouts (vka_tf.c; DM_VK_XFB_GS overrides): on / off
    if xgs not in ('on', 'off'): sys.exit(f'{g.id}: xfb_gs must be on or off: {xgs}')
    twb = g.get('tiled_wb', 'off')   # Android: rendered mips of tracked block-linear textures written back into their storage (vka_tex.c tiled_wb_mode; DM_VK_TILED_WB overrides): on / off
    if twb not in ('on', 'off'): sys.exit(f'{g.id}: tiled_wb must be on or off: {twb}')
    vcr = g.get('vconv_range', 'off')   # vertex attributes converted on the CPU only over the vertices each draw reads (nvn_mtl.m vc_draw_range): on / off
    if vcr not in ('on', 'off'): sys.exit(f'{g.id}: vconv_range must be on or off: {vcr}')
    mml = g.get('mem_map_limit', 'on')   # MapPhysicalMemory refused beyond the application pool, as on Horizon (hle_svc.c): on / off
    if mml not in ('on', 'off'): sys.exit(f'{g.id}: mem_map_limit must be on or off: {mml}')
    ups = upscaler_keys(g)   # the game's own upscaler shaders, which DM_UPSCALER=metalfx (the launcher's Game's upscaler) replaces with MetalFX's spatial scaler (nvn_mtl.m up_mfx_encode)
    dbr = g.get('draw_barriers', 'full')   # how draw passes are ordered (nvn_mtl.m barrier_game): full = each waits for all earlier GPU work, game = by the game's own barriers, so vertex work overlaps the previous pass's fragments
    if dbr not in ('full', 'game'): sys.exit(f'{g.id}: draw_barriers must be full or game: {dbr}')
    gts = g.get('gpu_timestamps', 'submission')   # counter timestamps (nvn_mtl.m rep_ticks): submission = one time per submission, segment = the GPU start / end of the segment holding the report
    if gts not in ('submission', 'segment'): sys.exit(f'{g.id}: gpu_timestamps must be submission or segment: {gts}')
    # Ambiguous input encodings, keyed by the network. vka_draw.c also checks the texture formats.
    ndsr = {}
    for r in g.values('ndsr_input'):
        if (len(r) != 2 or not re.fullmatch('[0-9a-f]{16}', r[0]) or r[0] in ndsr
                or r[1] not in ('rgb10_sqrt', 'rgba_linear')):
            sys.exit(f'{g.id}: ndsr_input takes a unique compute key and rgb10_sqrt or rgba_linear: {r}')
        ndsr[r[0]] = 1 if r[1] == 'rgb10_sqrt' else 2
    networks = ', '.join(f'{{0x{k}ull, {v}}}' for k, v in ndsr.items())
    # vrs_passes: the passes a coarser fragment shading rate may take (vka_draw.c vrs_pass; DM_VK_VRS_PASSES overrides): shapes as the GPU profile prints them, ',' between
    vrsp = ','.join(x.strip() for x in g.get('vrs_passes', '').split(',') if x.strip())
    if any(not re.fullmatch(r'(c[0-7]:\d+ )*(c[0-7]:\d+|d:\d+)', w) for w in vrsp.split(',') if vrsp) or len(vrsp) > 200:
        sys.exit(f'{g.id}: vrs_passes takes pass shapes as the GPU profile prints them ("c0:97 d:130"), "," between them: {vrsp}')
    tenv = ' '.join(g.get('turnip_env', '').split())   # Turnip's own variables for this game (vka_driver.c turnip_env; the environment's win): NAME=value ...
    if any(not re.fullmatch(r'(TU|FD|IR3|MESA)_[A-Z0-9_]+=[A-Za-z0-9_,.:+=-]+', w) for w in tenv.split()) or len(tenv) > 200: sys.exit(f'{g.id}: turnip_env takes NAME=value words of Mesa variables (TU_, FD_, IR3_, MESA_), 200 characters at most: {tenv}')
    rsub = ' '.join(g.get('romfs_substitute', '').split())   # damaged RomFS files (a .zs that is not a zstd stream) served as another image file (hle_fs.c img_serve; DM_ROMFS_SUBST overrides): <path>=<substitute path> ...
    if any(w.count('=') != 1 or w.startswith(('=', '/')) or w.endswith('=') or '=/' in w for w in rsub.split()): sys.exit(f'{g.id}: romfs_substitute takes <path>=<substitute path> pairs, RomFS paths without a leading /: {rsub}')
    om = g.get('op_mode', 'console')   # the operation mode reported at start (hle_oe.c dm_opmode; DM_OPMODE overrides): console = docked, handheld = touch screen in use (Super Mario Galaxy's pointer)
    if om not in ('console', 'handheld'): sys.exit(f'{g.id}: op_mode must be console or handheld: {om}')
    if pl == 'touch' and om != 'handheld': sys.exit(f'{g.id}: pad_layout touch needs op_mode handheld (the touch screen reaches the game only in handheld mode)')
    tpm = re.fullmatch(r'([1-9][0-9]{2,3})x([1-9][0-9]{2,3})', g.get('touch_panel', '1280x720'))   # the touch screen's coordinate size the game expects (hle_touch.c): Switch 1's 1280x720, or a Switch 2 game's 1920x1080
    if not tpm: sys.exit(f'{g.id}: touch_panel takes <width>x<height>, such as 1920x1080: {g.get("touch_panel")}')
    gvk = g.words('guest_vk', '')   # Android, a game that renders with Vulkan itself: the guest Vulkan layer's fixes it gets (vka_guest.c; GUEST_VK, each with a DM_VK_GUEST_* switch). None = none
    if [w for w in gvk if w not in GUEST_VK] or len(set(gvk)) != len(gvk): sys.exit(f'{g.id}: guest_vk takes words of {" ".join(GUEST_VK)}, each once: {" ".join(gvk)}')
    langs = g.words('languages', '')   # the console languages the game ships (hle_oe.c dm_lang_limit): the language it is given is one of them, as on a console, where the system gives a game only a language its control data lists. None = no limit
    bad = [c for c in langs if c not in LANGUAGE_CODES]
    if bad: sys.exit(f'{g.id}: languages: not a console language code: {" ".join(bad)} (the codes: {" ".join(LANGUAGE_CODES)})')
    # dlss_input_range <lower_div> <upper_div>: nvnDlssNetworkBuilderGetOptimalSettings answers the input range ceil(output / lower_div) to ceil(output / upper_div) instead of
    # the optimal size alone (hle_nvn.c, nvn_dlss_range.h; DM_NVN_DLSS_LOWER_DIV replaces lower_div), for a game that evaluates DLSS only inside that range
    dlr = g.words('dlss_input_range', '')
    if dlr and (len(dlr) != 2 or not all(x.isdigit() for x in dlr) or not 1 <= int(dlr[1]) <= int(dlr[0]) <= 16):
        sys.exit(f'{g.id}: dlss_input_range takes <lower divisor> <upper divisor>, whole numbers with 1 <= upper <= lower <= 16: {" ".join(dlr)}')
    dlo, dhi = (int(dlr[0]), int(dlr[1])) if dlr else (0, 0)
    pm = g.get('perf_mode', 'follow')   # the performance mode reported (hle_oe.c): follow = the operation mode's (Boost docked, Normal handheld), boost = Boost always
    if pm not in ('follow', 'boost'): sys.exit(f'{g.id}: perf_mode must be follow or boost: {pm}')
    dmo = g.get('depth_mode', 'gl')   # the NVN depth mode the game sets, for the pipeline archive made offline (dm/gfx/tools/pso_offline.py; the host follows the game at run time): gl / zero
    if dmo not in ('gl', 'zero'): sys.exit(f'{g.id}: depth_mode must be gl or zero: {dmo}')
    wfn = []   # window size getters, one row per main build: <main build ID> <width fn> <height fn> <the game's own WxH> [<handheld movz x> <handheld movk x,lsl #32> <the game's own handheld WxH>]
    # (loader.c window_apply; DM_WINDOW_SIZE=WxH sets the size, unset = the game's own; the handheld pair, when given, gets the same size)
    if g.get('window_fn', ''):
        for r in g.values('window_fn'):
            if len(r) not in (4, 7) or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in r[1:3] + r[4:6]) or not all(re.fullmatch(r'\d{1,5}x\d{1,5}', x) for x in r[3::3]):
                sys.exit(f"{g.id}: window_fn takes <main build ID (32 hex)> <width function offset> <height function offset> <the game's own WxH> [<handheld movz offset> <handheld movk offset> <handheld WxH>]: {r}")
            sz = [tuple(map(int, x.split('x'))) for x in r[3::3]]
            if not all(0 < a < 65536 and 0 < b < 65536 for a, b in sz): sys.exit(f'{g.id}: window_fn sizes must be 1..65535 each: {r}')
            hh = f', {r[4]}, {r[5]}, {sz[1][0]}, {sz[1][1]}' if len(r) == 7 else ', 0, 0, 0, 0'
            wfn.append('{' + q(r[0]) + f', {r[1]}, {r[2]}, {sz[0][0]}, {sz[0][1]}' + hh + '}')
    dts = []   # the time step the host hands the game, one row per main build: <main build ID> <offset of the frame timer's clamp fcsel> <offset of the step global> <offset of the frame timer's start stamp> (hle_fpslock.c dt_step_tick)
    for r in g.values('dt_step') if g.get('dt_step', '') else []:
        if len(r) != 4 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in r[1:]):
            sys.exit(f"{g.id}: dt_step takes <main build ID (32 hex)> <offset of the clamp's fcsel s0, s3, s0, gt> <offset of the float the game loads into s3> <offset of the frame timer's start stamp, u64 nanoseconds>: {r}")
        dts.append('{' + q(r[0]) + f', {r[1]}, {r[2]}, {r[3]}' + '}')
    jpl = []   # the game's own job pool sized by the host, one row per main build: <main build ID> <workers> <offsets of each bl hardware_concurrency the pool's size comes from, comma-separated> (loader.c job_pool_apply)
    for r in g.values('job_pool') if g.get('job_pool', '') else []:
        offs = r[2].split(',') if len(r) == 3 else []
        if len(r) != 3 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not r[1].isdigit() or not 1 <= int(r[1]) <= 15 or not 1 <= len(offs) <= 4 or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in offs):
            sys.exit(f"{g.id}: job_pool takes <main build ID (32 hex)> <workers 1..15> <offsets of the bl hardware_concurrency before sub w1, w0, #1, comma-separated (at most 4)>: {r}")
        jpl.append('{' + q(r[0]) + f', {r[1]}, {len(offs)}, {{{", ".join(offs)}}}' + '}')
    shp = []   # shape tables, one row per main build: <main build ID> <variant> <cam> <squeeze> <shift> <nshift> <fade> <top> <stretch> (word offsets; loader.c shape_apply writes them from DM_VK_PICTURE_ASPECT for the variant)
    for r in (g.values('shape_table') if g.get('shape_table', '') else []):
        if len(r) != 9 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not r[1].isalnum() or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in r[2:]):
            sys.exit(f"{g.id}: shape_table takes <main build ID (32 hex)> <variant> and seven word offsets (cam squeeze shift nshift fade top stretch): {r}")
        shp.append('{' + q(r[0]) + ', ' + q(r[1]) + ', {' + ', '.join(r[2:]) + '}}')
    # fps_decouple sead: the game's speed follows its measured frame rate through sead's frame-rate controller, which the rewriter gates in main only for a profile with this key (dm/tools/nso_code.py sead_find,
    # hle_fpslock.c sead_rate; pack_android.py build_rows keys it), and the Android launcher (build.gradle decoupleOf: a frame limit with presentation on the host's tick); a build's own place is an OBS row of its patches.py.
    # fps_decouple step: the framework stores a float in sixtieths of a second after it chooses the window interval (nso_code.py sead_step_find).
    # fps_decouple skip: a game that counts frames skips the submit and present of frames behind real time through its own draw flag, at gates its patches.py OBS rows place (the
    # rewriter takes them only with this key; Mario Tennis Fever, android/mtf_speed.c); the launcher shows Full game speed at low frame rates and keeps the game's own interval
    dec = g.values('fps_decouple') if g.get('fps_decouple', '') else []
    for r in dec:
        if r not in (['sead'], ['step'], ['skip']): sys.exit(f"{g.id}: fps_decouple takes step (floating-point update), sead (the rewriter finds the controller; a build's own place is an OBS row of the profile's patches.py) or skip (the game's own draw flag, at OBS rows of its patches.py): {r}")
    if len(dec) > 1: sys.exit(f"{g.id}: one fps_decouple row (sead, step or skip): {dec}")
    # fps_steps: the game's framework runs a whole number of fixed steps each frame and presents at that many vsyncs; the frame rate cap holds 60, 30 or 20 through it (hle_fpslock.c
    # steps_tick). One row per main build: <main build ID> <global offset> <member offsets to the framework, comma-separated, or -> <mode field> <step count field>: the framework is at
    # [main + global], then [that + each member]
    fst = []
    for r in g.values('fps_steps') if g.get('fps_steps', '') else []:
        offs = r[2].split(',') if len(r) == 5 and r[2] != '-' else []
        if len(r) != 5 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in [r[1], r[3], r[4], *offs]) or len(offs) > 3:
            sys.exit(f"{g.id}: fps_steps takes <main build ID (32 hex)> <global offset> <member offsets, comma-separated (at most 3), or -> <mode field> <step count field>: {r}")
        fst.append('{' + q(r[0]) + f', {r[1]}, {r[3]}, {r[4]}, {len(offs)}, ' + '{' + (', '.join(offs) or '0') + '}}')
    # fps_half_draw: the game's engine has a flag that makes it draw and present every second step while it steps 60 times a second; the frame rate cap of 30 sets it
    # (hle_fpslock.c half_tick). One row per build of the module that holds the flag: <module name> <build ID> <byte offset in the module> <bit mask in that byte>
    fhd = []
    for r in g.values('fps_half_draw') if g.get('fps_half_draw', '') else []:
        if len(r) != 4 or not re.fullmatch(r'[a-z0-9_]+', r[0]) or not re.fullmatch(r'[0-9a-f]{32}', r[1]) or not re.fullmatch(r'0x[0-9a-fA-F]+', r[2]) or not re.fullmatch(r'0x[0-9a-fA-F]{1,2}', r[3]) or bin(int(r[3], 16)).count('1') != 1:
            sys.exit(f"{g.id}: fps_half_draw takes <module name> <build ID (32 hex)> <byte offset> <bit mask (one bit of the byte)>: {r}")
        fhd.append('{' + q(r[0]) + ', ' + q(r[1]) + f', {r[2]}, {r[3]}' + '}')
    # fps_vmode: the game's frame interval in vsyncs and its 60 fps mode byte, which it sets itself through two setters whose stores carry observation gates (OBS_FPS_VMODE_IV / _MODE rows
    # in the profile's patches.py); the frame rate cap and the frame limit hold 30 through the game's own 30 fps form (hle_fpslock.c vmode_tick). One row per main build:
    # <main build ID> <interval global> <interval offset> <mode global> <mode byte offset>: the interval, an int32, at [main + global] + offset; the mode byte likewise
    fvm = []
    for r in g.values('fps_vmode') if g.get('fps_vmode', '') else []:
        if len(r) != 5 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in r[1:]) or int(r[3], 16) > 0xffffffff or int(r[4], 16) > 0xffff:
            sys.exit(f"{g.id}: fps_vmode takes <main build ID (32 hex)> <interval global> <interval offset> <mode global> <mode byte offset>: {r}")
        fvm.append('{' + q(r[0]) + f', {r[1]}, {r[2]}, {r[3]}, {r[4]}' + '}')
    drs = []   # the dynamic resolution controller's places, one row per main build: <main build ID> <params probe> <pick> <budget load> <preset flag> (probe.c drs_install)
    for r in g.values('drs_ctl') if g.get('drs_ctl', '') else []:
        if len(r) != 5 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in r[1:]):
            sys.exit(f"{g.id}: drs_ctl takes <main build ID (32 hex)> <parameter object probe> <pick> <budget load> <preset flag> (offsets): {r}")
        drs.append('{' + q(r[0]) + ', ' + ', '.join(r[1:]) + '}')
    # Game resolution by the Switch 2 graphics scale (the Android launcher, build.gradle resolutionOf; the host reads DM_GRAPHICS_SCALE and DM_OPMODE, nothing is generated):
    # <the launcher's choice: WxH or original> <scale 0|1|2> <console|handheld> [display label: mode or WxH]
    if g.get('graphics_scale', ''):
        seen = set()
        for r in g.values('graphics_scale'):
            if (len(r) not in (3, 4) or not re.fullmatch(r'\d{1,5}x\d{1,5}|original', r[0]) or r[1] not in ('0', '1', '2')
                    or r[2] not in ('console', 'handheld') or r[0] in seen
                    or (len(r) == 4 and not re.fullmatch(r'mode|[1-9]\d{0,4}x[1-9]\d{0,4}', r[3]))):
                sys.exit(f'{g.id}: graphics_scale takes <WxH | original> <scale 0|1|2> <console | handheld> [mode | WxH], one row per choice: {r}')
            seen.add(r[0])
        if wfn: sys.exit(f'{g.id}: graphics_scale and window_fn are two levers for one setting: keep one')
    # Dynamic resolution level lists, one row per main build: <main build ID> <size table offset> <levels> <list offset>:<length>... (loader.c levels_apply): for a game
    # with no window getter, DM_WINDOW_SIZE=WxH caps the render size by lowering the lists (Game resolution as with window_fn: build.gradle resolutionOf)
    # A frame size in main's read-only data, one row per main build: <main build ID> <offset> <the game's own WxH> [<the largest WxH>] (loader.c row_apply): DM_WINDOW_SIZE=WxH
    # writes a size no larger than the largest there (the game's own without it: the largest a mode of the game uses, whose targets it sizes; Game resolution as with window_fn:
    # build.gradle resolutionOf)
    wrow = []
    for r in g.values('window_row') if g.get('window_row', '') else []:
        m = re.fullmatch(r'(\d{1,5})x(\d{1,5})', r[2]) if len(r) in (3, 4) else None
        mx = re.fullmatch(r'(\d{1,5})x(\d{1,5})', r[3]) if m and len(r) == 4 else m
        if not m or not mx or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not re.fullmatch(r'0x[0-9a-fA-F]+', r[1]) or not int(m.group(1)) or not int(m.group(2)) \
                or int(mx.group(1)) < int(m.group(1)) or int(mx.group(2)) < int(m.group(2)):
            sys.exit(f"{g.id}: window_row takes <main build ID (32 hex)> <offset> <the game's own WxH> [<the largest WxH, no smaller than the game's own>]: {r}")
        wrow.append('{' + q(r[0]) + f', {r[1]}, {m.group(1)}, {m.group(2)}, {mx.group(1)}, {mx.group(2)}' + '}')
    # The 3D scene's size as a part of the frame (the Android launcher names Game resolution's choices by it: build.gradle resolutionOf): window_scene <n>, the scene 1/n of the frame
    if g.get('window_scene', ''):
        if not wrow or not re.fullmatch(r'[1-4]', g.get('window_scene', '').strip()):
            sys.exit(f"{g.id}: window_scene takes <n> (1 to 4: the 3D scene is 1/n of the frame on each axis), with window_row rows")
    if wrow:
        for k in ('graphics_scale', 'window_fn', 'res_levels'):
            if g.get(k, ''): sys.exit(f'{g.id}: window_row and {k} are two levers for one setting: keep one')
    rlv = []
    if g.get('res_levels', ''):
        for r in g.values('res_levels'):
            if len(r) < 4 or len(r) > 3 + 12 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not re.fullmatch(r'0x[0-9a-fA-F]+', r[1]) or not re.fullmatch(r'\d{1,3}', r[2]) \
                    or not all(re.fullmatch(r'0x[0-9a-fA-F]+:\d{1,2}', x) for x in r[3:]):
                sys.exit(f"{g.id}: res_levels takes <main build ID (32 hex)> <size table offset> <levels> <list offset>:<length> (1 to 12 lists): {r}")
            n = int(r[2])
            if not 2 <= n <= 255: sys.exit(f'{g.id}: res_levels: the size table must have 2..255 levels: {r[2]}')
            ls = [(x.split(':')[0], int(x.split(':')[1])) for x in r[3:]]
            if not all(1 <= ln <= 32 for _, ln in ls): sys.exit(f'{g.id}: res_levels: each list is 1..32 bytes: {r}')
            ls += [('0', 0)] * (12 - len(ls))
            rlv.append('{' + q(r[0]) + f', {r[1]}, {n}, {len(r) - 3}, ' + '{' + ', '.join(f'{{{o}, {ln}}}' for o, ln in ls) + '}}')
        if g.get('graphics_scale', ''): sys.exit(f'{g.id}: graphics_scale and res_levels are two levers for one setting: keep one')
    # Grezzo's scene steps, one row per main build: <main build ID> <width table offset> <steps> <starting steps movz offset> <handheld size movz offset> <console size movz offset>
    # <size name parser offset> <list offset>:<words>... (loader.c steps_apply): DM_WINDOW_SIZE=WxH caps the 3D scene by lowering the step lists, the starting steps and their sizes (Game resolution as with
    # window_fn: build.gradle resolutionOf)
    rst = []
    for r in g.values('res_steps') if g.get('res_steps', '') else []:
        if not 8 <= len(r) <= 7 + 4 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in (r[1], r[3], r[4], r[5], r[6])) or not re.fullmatch(r'\d{1,3}', r[2]) \
                or not 2 <= int(r[2]) <= 255 or not all(re.fullmatch(r'0x[0-9a-fA-F]+:\d', x) and 1 <= int(x.split(':')[1]) <= 8 for x in r[7:]):
            sys.exit(f"{g.id}: res_steps takes <main build ID (32 hex)> <width table offset> <steps 2-255> <starting steps movz offset> <handheld size movz offset> <console size movz offset>"
                     f" <size name parser offset> <list offset>:<words 1-8> (1 to 4 lists): {r}")
        ls = [x.split(':') for x in r[7:]] + [('0', '0')] * (4 - len(r[7:]))
        rst.append('{' + q(r[0]) + f', {r[1]}, {r[2]}, {r[3]}, {{{r[4]}, {r[5]}}}, {r[6]}, {len(r) - 7}, ' + '{' + ', '.join(f'{{{o}, {ln}}}' for o, ln in ls) + '}}')
    if rst and (g.get('res_levels', '') or g.get('window_fn', '') or g.get('graphics_scale', '')): sys.exit(f'{g.id}: res_steps and window_fn / res_levels / graphics_scale are two levers for one setting: keep one')
    # The Game resolution choices a res_levels game offers (build.gradle resolutionOf, Profile.windowChoices): <choice> <the largest size it gives, WxH> [<another choice that gives
    # the same>...], in the launcher's order. A cap only lowers the game's own level lists, so several of the launcher's sizes give one result; each of Prefs.WINDOWS is named once
    rch = g.values('res_choice') if g.get('res_choice', '') else []
    if rch:
        if not rlv: sys.exit(f'{g.id}: res_choice names what a res_levels cap gives: the profile has no res_levels row')
        wins = ('original', '2560x1440', '1920x1080', '1600x900', '1280x720', '960x540', '848x480')
        named = [x for r in rch for x in [r[0]] + r[2:]]
        for r in rch:
            if len(r) < 2 or r[0] not in wins or not re.fullmatch(r'\d{3,4}x\d{3,4}', r[1]) or not all(x in wins for x in r[2:]):
                sys.exit(f'{g.id}: res_choice takes <choice> <largest size WxH> [<choice that gives the same>...], each choice one of {", ".join(wins)}: {r}')
        if sorted(named) != sorted(wins): sys.exit(f'{g.id}: res_choice rows must name each of {", ".join(wins)} once: {named}')
        if g.get('android_window', '') and g.get('android_window') not in [r[0] for r in rch]: sys.exit(f'{g.id}: android_window must be one of the res_choice choices')
    # Render configurations the host rewrites (hle_render.c; README.md render_cfg): one row per main build, <main build ID> <slot table offset> <slots> <slot stride> <output field>
    # <render field> <the game's own OWxOH/RWxRH per slot, comma-separated> original=<WxH> max_render=<WxH> min=<output height>; with one render_quality row,
    # quality=<boost|normal>:<level> performance=<boost|normal>:<level> (the performance mode and the smallest largest-buffer level of each graphics quality)
    rcf, rq = [], [0, 0, 0, 0]
    if g.get('render_cfg', ''):
        sz = lambda x: re.fullmatch(r'(\d{1,5})x(\d{1,5})', x)
        for r in g.values('render_cfg'):
            kv = dict(x.split('=', 1) for x in r[7:] if '=' in x)
            ok = len(r) == 10 and re.fullmatch(r'[0-9a-f]{32}', r[0]) and all(re.fullmatch(r'0x[0-9a-fA-F]+', x) for x in (r[1], r[4], r[5])) and r[2].isdigit() and r[3].isdigit() \
                and sorted(kv) == ['max_render', 'min', 'original'] and sz(kv['original']) and sz(kv['max_render']) and kv['min'] in ('480', '540', '720', '1080', '1440')
            ents = [re.fullmatch(r'(\d{1,5})x(\d{1,5})/(\d{1,5})x(\d{1,5})', e) for e in r[6].split(',')] if ok else []
            if not ok or not 1 <= int(r[2]) <= 8 or len(ents) != int(r[2]) or not all(ents) or int(r[3]) < 8 or int(r[3]) % 8 or abs(int(r[4], 0) - int(r[5], 0)) < 8 \
                    or any(int(v) == 0 for e in ents for v in e.groups()) or any(int(v) == 0 for k in ('original', 'max_render') for v in sz(kv[k]).groups()):
                sys.exit(f"{g.id}: render_cfg takes <main build ID (32 hex)> <slot table offset> <slots 1-8> <slot stride (a multiple of 8)> <output field> <render field (8 bytes apart at least)>"
                         f" <OWxOH/RWxRH per slot, comma-separated> original=<WxH> max_render=<WxH> min=<480|540|720|1080|1440>: {r}")
            ow, oh = map(int, sz(kv['original']).groups()); mw, mh = map(int, sz(kv['max_render']).groups())
            rows_c = ', '.join('{' + ', '.join(e.groups()) + '}' for e in ents)
            rcf.append('{' + q(r[0]) + f', {r[1]}, {r[2]}, {r[3]}, {r[4]}, {r[5]}, {{{rows_c}}}, {ow}, {oh}, {mw}, {mh}, {kv["min"]}' + '}')
        for k in ('graphics_scale', 'window_fn', 'res_levels', 'res_steps', 'window_row'):
            if g.get(k, ''): sys.exit(f'{g.id}: render_cfg and {k} are two levers for one setting: keep one')
        qr = g.values('render_quality')
        words = dict(w.split('=', 1) for w in ' '.join(qr[0]).split() if '=' in w) if len(qr) == 1 else {}
        m = [re.fullmatch(r'(boost|normal):([0-3])', words.get(k, '')) for k in ('quality', 'performance')]
        if len(qr) != 1 or sorted(words) != ['performance', 'quality'] or len(' '.join(qr[0]).split()) != 2 or not all(m):
            sys.exit(f'{g.id}: render_cfg needs one render_quality row: quality=<boost|normal>:<level 0-3> performance=<boost|normal>:<level 0-3>: {qr}')
        rq = [int(m[0][1] == 'boost'), int(m[0][2]), int(m[1][1] == 'boost'), int(m[1][2])]
    elif g.get('render_quality', ''): sys.exit(f'{g.id}: render_quality needs a render_cfg row')
    # A window-size table the loader rewrites (loader.c window_table_apply, dm/host/window_table.h; README.md window_table): one row per main build, <main build ID> <table offset>
    # <the game's own WxH per entry, comma-separated (2-8)> top=<entry> quality=<entry>:<WxH> performance=<entry>:<WxH> [dlss=<function offset>:<ratio index>[,<ratio index>]:<padding offset>] default=<on|off>
    # (the largest window, never written; each family's start entry and its own DLSS output; the DLSS lever: the indices answered with the Resolution, 7 words of padding for
    # its branch; on without DM_WINDOW_TABLE). Lines only with a row
    wtl = []
    if g.get('window_table', ''):
        szre = r'(\d{1,5})x(\d{1,5})'
        rows_w = g.values('window_table')
        if len(rows_w) != 1: sys.exit(f'{g.id}: one window_table row (the main build the table is in): {rows_w}')
        r = rows_w[0]
        kv = dict(x.split('=', 1) for x in r[3:] if '=' in x)
        ents = [re.fullmatch(szre, e) for e in r[2].split(',')] if len(r) >= 3 else []
        fam = {k: re.fullmatch(r'(\d)' + ':' + szre, kv.get(k, '')) for k in ('quality', 'performance')}
        dl = re.fullmatch(r'(0x[0-9a-fA-F]+):(\d{1,2})(?:,(\d{1,2}))?:(0x[0-9a-fA-F]+)', kv['dlss']) if 'dlss' in kv else None
        qre = r'q(\d)'; qkeys = [k for k in kv if re.fullmatch(qre, k)]
        qrows = [(int(k[1]), re.fullmatch(r'(\d{1,2})/(\d{1,2})(?:@(\d{1,3}))?', kv[k])) for k in qkeys]
        rkeys = [k for k in kv if re.fullmatch(r'r\d{1,3}', k)]
        frows = [(int(k[1:]), re.fullmatch(r'(\d(?:,\d){0,3})(?:%(\d{1,3}))?', kv[k])) for k in rkeys]
        resm = re.fullmatch(r'\d{3,4}(?:,\d{3,4}){0,7}', kv.get('res', '')) if qrows else None
        keys_ok = sorted(k for k in kv if k not in ('dlss', 'disp', 'res') and k not in qkeys and k not in rkeys) == ['default', 'performance', 'quality', 'top'] and all(x.count('=') == 1 for x in r[3:]) \
            and len(kv) == sum('=' in x for x in r[3:])   # no key twice
        if len(r) < 7 or not re.fullmatch(r'[0-9a-f]{32}', r[0]) or not re.fullmatch(r'0x[0-9a-fA-F]+', r[1]) or not keys_ok or not all(ents) or not 2 <= len(ents) <= 8 \
                or not kv['top'].isdigit() or not all(fam.values()) or kv['default'] not in ('on', 'off') or ('dlss' in kv and not dl) or not all(m for _, m in qrows) \
                or kv.get('disp', 'off') not in ('on', 'off') or len(qrows) > 8 or (qrows and 'dlss' in kv) or ('disp' in kv and not qrows) or (qrows and not resm) or ('res' in kv and not qrows) \
                or not all(m for _, m in frows) or len(frows) > 4 or (frows and not qrows):
            sys.exit(f"{g.id}: window_table takes <main build ID (32 hex)> <table offset> <WxH per entry, comma-separated (2-8)> top=<entry> quality=<entry>:<WxH> performance=<entry>:<WxH>"
                     f" [dlss=<function offset>:<ratio index>[,<ratio index>]:<padding offset>] or res=<DLSS output heights, ascending, comma-separated (1-8)> with up to 8 q<docked index>=<num>/<den>[@<slot>]"
                     f" [disp=<on|off>] and up to 4 r<slot>=<docked index>[,<docked index>…(up to 4)][%<render percent>]"
                     f" default=<on|off>: {r}")
        n = len(ents); ws = [int(e[1]) for e in ents]; hs = [int(e[2]) for e in ents]
        top, kq, kp = int(kv['top']), int(fam['quality'][1]), int(fam['performance'][1])
        if int(r[1], 16) % 4: sys.exit(f'{g.id}: window_table: the table offset must be a multiple of 4: {r[1]}')
        if not (top < n and kq < n and kp < n) or len({top, kq, kp}) != 3: sys.exit(f'{g.id}: window_table: top, quality and performance must be three different entries of the {n}: {r}')
        if any(not w or not h or w * 9 != h * 16 or w % 2 or h % 2 for w, h in zip(ws, hs)): sys.exit(f'{g.id}: window_table: every entry is a 16:9 size with even sides: {r[2]}')
        if any(w > ws[top] or h > hs[top] for w, h in zip(ws, hs)): sys.exit(f'{g.id}: window_table: top must be the largest entry: {r[2]}')
        own = [(int(fam[k][2]), int(fam[k][3])) for k in ('quality', 'performance')]
        if any(w * 9 != h * 16 or w % 2 or h % 2 or w > ws[top] for w, h in own): sys.exit(f"{g.id}: window_table: each family's DLSS output is a 16:9 size with even sides, at most the top entry: {r}")
        if dl and (int(dl[2]) > 31 or int(dl[3] or dl[2]) > 31 or int(dl[4], 16) % 4): sys.exit(f'{g.id}: window_table: the ratio indices are 0..31 and the padding offset a multiple of 4: {kv["dlss"]}')
        for k in ('graphics_scale', 'window_fn', 'res_levels', 'render_cfg'):
            if g.get(k, ''): sys.exit(f'{g.id}: window_table and {k} are two levers for one setting: keep one')
        qv, tv, fv = [], [], []
        slotted = any(m[3] for _, m in qrows) or bool(frows)   # the slot form (Upscaling quality by slot): every q row names its slot
        if slotted and not all(m[3] for _, m in qrows): sys.exit(f'{g.id}: window_table: with r tokens or a slot, every q row is q<idx>=<num>/<den>@<slot>: {r}')
        for i, m in qrows:
            num, den = int(m[1]), int(m[2])
            if not 0 < num < den: sys.exit(f'{g.id}: window_table: q{i}: a ratio below 1: {kv["q%d" % i]}')
            if slotted and not 1 <= int(m[3]) <= 100: sys.exit(f'{g.id}: window_table: q{i}: the slot is a render percent 1 to 100: {kv["q%d" % i]}')
            qv.append(f'{{{i}, {num}, {den}, {int(m[3])}}}' if slotted else f'{{{i}, {num}, {den}}}')
        qslots = [int(m[3]) for _, m in qrows if m[3]]
        if len(set(qslots)) != len(qslots): sys.exit(f'{g.id}: window_table: two q rows with one slot: {qslots}')
        if len({s for s, _ in frows}) != len(frows): sys.exit(f'{g.id}: window_table: two r tokens with one slot')
        if qrows:
            tv = [int(x) for x in kv['res'].split(',')]
            if any(x % 18 for x in tv) or tv != sorted(set(tv)):
                sys.exit(f'{g.id}: window_table: res: ascending distinct DLSS output heights of 16:9 sizes with even sides (multiples of 18): {kv["res"]}')
        for slot, m in frows:   # r<slot>=<idx>[,…][%<pct>]: the render factor (docked_sr.h dsr_factor_pick); wherever a candidate is admitted, its index at the game's 1/3 is valid (wtab_factor_crop)
            idxs = [int(x) for x in m[1].split(',')]; pct = int(m[2]) if m[2] else slot
            if not 1 <= slot <= 100 or not 51 <= pct <= 100 or len(set(idxs)) != len(idxs):
                sys.exit(f'{g.id}: window_table: r{slot}: the slot is 1 to 100, the render percent 51 to 100, the docked indices 0-9 without repeats: {kv["r%d" % slot]}')
            fv.append(f'{{{slot}, {pct}, {len(idxs)}, {{{", ".join(map(str, idxs + [0] * (4 - len(idxs))))}}}}}')
        if frows: wt_factor_check(g, ws[top], hs[top], tv, frows, int(g.get('dlss_input_range', '0').split()[0]) if g.get('dlss_input_range', '') else 0,
                                  {int(m[3]): (i, int(m[1]), int(m[2])) for i, m in qrows if m[3]})
        pad = lambda v: v + [0] * (8 - n)
        wtl = ['#define DM_GAME_WINDOW_TABLE {{' + q(r[0]) + f', {r[1]}, {n}, {{{", ".join(map(str, pad(ws)))}}}, {{{", ".join(map(str, pad(hs)))}}}, {top}, {kq}, {kp}, '
               f'{own[0][0]}, {own[0][1]}, {own[1][0]}, {own[1][1]}, {dl[1] if dl else 0}, {dl[2] if dl else 0}, {(dl[3] or dl[2]) if dl else 0}, {dl[4] if dl else 0}, '
               f'{int(kv["default"] == "on")}' + (f', {len(qv)}, {{{", ".join(qv)}}}, {len(tv)}, {{{", ".join(map(str, tv))}}}, {int(kv.get("disp") == "on")}' if qv else '')
               + (f', {len(fv)}, {{{", ".join(fv)}}}' if fv else '') + '}}',
               '#define DM_GAME_NWINDOW_TABLE 1']
    # A render target pool the loader sizes (loader.c rt_pool_apply, dm/host/rt_pool.h; README.md rt_pool): <build ID> <module> <word offset> <the word there, 8 hex: movz w, lsl #16
    # of the game's own MiB << 4> <the game's own MiB> then 1-4 larger sizes, ascending, each <MiB>=<WxH> (render_cfg's max_render while at least that size is written), and
    # optionally out_h=<lines> (an output that tall or taller takes at least the first larger size). Needs a render_cfg row of the same main build (the setting that picks the
    # size, the cap it raises) and a low-RAM key (the device gate: vka_low_ram)
    rtp = []
    for r in (g.values('rt_pool') if g.get('rt_pool', '') else []):
        tiers = [re.fullmatch(r'(\d{1,4})=(\d{1,5})x(\d{1,5})', x) for x in r[5:] if not x.startswith('out_h=')]
        outh = [x[6:] for x in r[5:] if x.startswith('out_h=')]
        ok = len(r) >= 6 and re.fullmatch(r'[0-9a-f]{32}', r[0]) and r[1] in mods and re.fullmatch(r'0x[0-9a-fA-F]+', r[2]) and re.fullmatch(r'[0-9a-f]{8}', r[3]) \
            and r[4].isdigit() and 1 <= len(tiers) <= 4 and all(tiers) and len(outh) <= 1 and all(x.isdigit() and 0 < int(x) <= 4320 for x in outh) \
            and all(not x.startswith('out_h=') for x in r[5:5 + len(tiers)])
        if ok:
            w, base, off = int(r[3], 16), int(r[4]), int(r[2], 0)
            mbs = [int(t[1]) for t in tiers]; ws = [int(t[2]) for t in tiers]; hs = [int(t[3]) for t in tiers]
            ok = (w & 0xFFE00000) == 0x52A00000 and (w >> 5) & 0xFFFF == base << 4 and 16 <= base < mbs[0] and all(a < b for a, b in zip(mbs, mbs[1:])) and mbs[-1] <= 4095 \
                and off % 4 == 0 and all(ws) and all(hs) and all(a <= b and c <= d for a, b, c, d in zip(ws, ws[1:], hs, hs[1:]))
        if not ok:
            sys.exit(f"{g.id}: rt_pool takes <build ID (32 hex)> <module> <word offset (a multiple of 4)> <the word there (8 hex): movz w, #<the game's own MiB << 4>, lsl #16>"
                     f" <the game's own MiB> <MiB>=<max_render WxH> (1 to 4, the MiB ascending up to 4095, the sizes not shrinking) [out_h=<lines>]: {r}")
        rc = [x for x in g.values('render_cfg') if x and x[0] == r[0]]
        if r[1] != 'main' or len(rc) != 1:
            sys.exit(f'{g.id}: rt_pool needs a render_cfg row of the same main build (the setting that picks the size, the max_render it raises): {r}')
        cm = dict(x.split('=', 1) for x in rc[0][7:] if '=' in x).get('max_render', '0x0').split('x')
        if ws[0] < int(cm[0]) or hs[0] < int(cm[1]):
            sys.exit(f"{g.id}: rt_pool max_render must be at least render_cfg's {'x'.join(cm)}: {r}")
        if not (int(lpp) or int(lic) or int(lap)):
            sys.exit(f"{g.id}: rt_pool needs a low-RAM key (low_ram_place_part_mb, low_ram_img_cache_max_mb or low_ram_app_pool_mb), the device gate: a device of 12 GB or less gets a larger pool only when the starting setting needs it, a larger device at least the first larger size")
        if any(x.startswith('{' + q(r[0]) + ', ' + q(r[1]) + ',') for x in rtp): sys.exit(f'{g.id}: rt_pool: one row per build and module: {r}')
        arr = lambda v: '{' + ', '.join(map(str, v)) + '}'
        rtp.append('{' + q(r[0]) + f', {q(r[1])}, {r[2]}, 0x{r[3]}u, {base}, {len(mbs)}, {arr(mbs)}, {arr(ws)}, {arr(hs)}, {outh[0] if outh else 0}' + '}')
    # Depth-only mesh prepass draws of mesh modules Qualcomm's driver draws wrong (vka_draw.c mesh_cut; a workaround, cause open: rendering.md "Depth-only mesh prepass
    # drawn as spikes on Qualcomm's driver"): one row per pair, <prepass mesh shader key> <colour pass mesh shader key> [<map>], 16 hex digits each. The map says where the
    # colour mesh module writes what the prepass mesh module writes: <prepass location>:<colour location>,... (locations 0-14; "-": none of them). The prepass is then
    # drawn with the colour mesh module and its own pixel shader, those inputs moved and the others (0, 0, 0, 1). Without a map it is skipped and EQUAL drawn as LEQUAL
    mpc = []
    for r in g.values('mesh_prepass_cut'):
        if len(r) not in (2, 3) or not all(re.fullmatch(r'[0-9a-f]{16}', x) for x in r[:2]) or r[0] == r[1]:
            sys.exit(f'{g.id}: mesh_prepass_cut takes <prepass mesh shader key> <colour pass mesh shader key> [<map>], two different keys of 16 lowercase hex digits: {r}')
        m, has = (1 << 64) - 1, 0
        if len(r) == 3:
            has = 1
            for it in ([] if r[2] == '-' else r[2].split(',')):
                a = re.fullmatch(r'(\d+):(\d+)', it)
                if not a or not all(0 <= int(x) <= 14 for x in a.groups()) or (m >> 4 * int(a[1]) & 15) != 15 or any((m >> 4 * k & 15) == int(a[2]) for k in range(15)):
                    sys.exit(f'{g.id}: mesh_prepass_cut: a map is <prepass location>:<colour location>,... (0-14, each location once on either side) or -: {r}')
                m = m & ~(15 << 4 * int(a[1])) | int(a[2]) << 4 * int(a[1])
        mpc.append(f'{{0x{r[0]}ull, 0x{r[1]}ull, 0x{m:016x}ull, {has}}}')
    if len(mpc) > 64: sys.exit(f'{g.id}: mesh_prepass_cut: at most 64 pairs')
    vegetation = []
    for row in g.values('mesh_vegetation_cut'):
        if len(row) != 2 or not all(re.fullmatch(r'[0-9a-f]{16}', key) for key in row) or row[0] == row[1]:
            sys.exit(f'{g.id}: mesh_vegetation_cut takes two different mesh shader keys: {row}')
        vegetation.extend(row)
    if len(vegetation) > 128 or len(vegetation) != len(set(vegetation)):
        sys.exit(f'{g.id}: mesh_vegetation_cut: at most 64 pairs, with unique keys')
    for r in g.values('option'):
        if len(r) < 3 or not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', r[0]) or not r[1].strip() or not r[2].strip():
            sys.exit(f'{g.id}: option takes <ENV name> <label> <one-line description> [restart|live|settings] [implies=<ENV>] [needs=<marker>]: {r}')
        for col in r[3:]:
            for tok in col.split():
                if tok in ('restart', 'live', 'settings'):
                    pass
                elif tok.startswith('implies='):
                    imp = tok.split('=', 1)[1]
                    if not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', imp):
                        sys.exit(f'{g.id}: option implies takes an environment variable name: {tok}')
                elif tok.startswith('needs='):
                    mk = tok.split('=', 1)[1]
                    if not re.fullmatch(r'[A-Za-z0-9_]+', mk):
                        sys.exit(f'{g.id}: option needs takes a fixup marker: {tok}')
                else:
                    sys.exit(f'{g.id}: option unknown attribute (expected restart|live|settings, implies=<ENV>, needs=<marker>): {tok}')
    depth_copy = g.values('vk_depth_copy')
    if depth_copy and (len(depth_copy) != 1 or len(depth_copy[0]) not in (2, 3) or depth_copy[0][2:] not in ([], ['down']) or
                       not all(re.fullmatch(r'[0-9a-f]{16}', key) for key in depth_copy[0][:2])):
        sys.exit(f'{g.id}: vk_depth_copy takes one vertex and one fragment shader key, and optionally down')
    depth_vs, depth_fs = depth_copy[0][:2] if depth_copy else ('0', '0')
    depth_down = int(bool(depth_copy) and len(depth_copy[0]) == 3)
    # Shaders whose subgroup operations run as subgroups of one invocation on Qualcomm's own driver even where the device has them (vka_shader.c single_lane, one_lane_forced;
    # a workaround, Android): one key per row
    sol = []
    for r in g.values('subgroup_one_lane'):
        if len(r) != 1 or not re.fullmatch(r'[0-9a-f]{16}', r[0]): sys.exit(f'{g.id}: subgroup_one_lane takes one shader key of 16 lowercase hex digits: {r}')
        sol.append(f'0x{r[0]}ull')
    if len(sol) > 16: sys.exit(f'{g.id}: subgroup_one_lane: at most 16 keys')
    fgl = fg_rows(g)   # the motion-vector frame generator's rows (vka_fgprof.c), Android
    api = g.get('device_api', '55.15')   # the NVN API major.minor version nvnDeviceGetInteger reports (hle_nvn.c)
    if not re.fullmatch(r'\d+\.\d+', api): sys.exit(f'{g.id}: device_api must be major.minor: {api}')
    g.scan_builds()  # validate version-specific Android splits before making the catalog
    scov = g.words('shader_covers', '')   # additional registered builds verified to be covered by shader_versions' committed tables (Hades II v655360, FIFA 23 v196608)
    if scov:
        builds, sv = g.builds(), set(g.words('shader_versions', ''))
        if bad := [v for v in scov if v not in builds]: sys.exit(f'{g.id}: shader_covers names unregistered build(s): {" ".join(bad)}')
        if dup := [v for v in scov if v in sv]: sys.exit(f'{g.id}: shader_covers repeats shader_versions: {" ".join(dup)}')
    src = f'dm/games/{g.id}' if g.dir.parent == HERE else str(g.dir)
    bcat = []
    for row in g.values('local_bcat'):
        if len(row) not in (4, 5):
            sys.exit(f'{g.id}: local_bcat takes a main build ID, directory, file, record size or alignment and optional login host: {row}')
        build, directory, file, size, *hosts = row
        if (not re.fullmatch(r'[a-f0-9]{32}', build)
                or not re.fullmatch(r'[A-Za-z0-9_-]{1,31}', directory)
                or (file != '*' and not re.fullmatch(r'[A-Za-z0-9_-][A-Za-z0-9_.-]{0,30}', file))
                or not re.fullmatch(r'[1-9][0-9]{0,4}', size)
                or hosts and not re.fullmatch(r'[a-z0-9.-]{1,253}', hosts[0])):
            sys.exit(f'{g.id}: invalid local_bcat row: {row}')
        host = q(hosts[0]) if hosts else 'NULL'
        bcat.append(f'{{{q(build)}, {q(directory)}, {q(file)}, {size}, {host}}}')
    L = [f'// Generated by dm/games/game.py from {src}/game.tsv; do not edit',
         '#pragma once',
         f'#define DM_GAME_ID {q(g.id)}',
         f'#define DM_GAME_NAME {q(g.get("name"))}',
         f'#define DM_GAME_PROGRAM_ID 0x{int(g.get("program_id"), 16):016X}ull',
         f'#define DM_GAME_MODULES {{{", ".join(map(q, mods))}}}',
         f'#define DM_GAME_NMOD {len(mods)}',
         # each build's own modules (main.c picks the row of main's build ID, else DM_GAME_MODULES): a version may lack a module another has
         '#define DM_GAME_BUILD_MODULES {' + (", ".join("{" + q(bid) + ", " + q(" ".join(ms)) + "}" for bid, ms in g.build_modules().items()) or '{"", ""}') + '}',
         f'#define DM_GAME_ROMFS_PROGRAM_FILE {q(g.get("romfs_program_file", ""))}',
         f'#define DM_GAME_ROMFS_MARKER {q(g.get("romfs_marker"))}',
         *(['#define DM_GAME_LOCAL_BCAT {' + ', '.join(bcat) + '}'] if bcat else []),
         f'#define DM_GAME_MEM_RESERVE {g.int("mem_reserve"):#x}ull',
         f'#define DM_GAME_MEM_ALIAS {g.int("mem_alias"):#x}ull',
         f'#define DM_GAME_MEM_STACK {g.int("mem_stack"):#x}ull',
         f'#define DM_GAME_APP_POOL {g.int("app_pool"):#x}ull',
         f'#define DM_GAME_MEM_USED {int(g.get("mem_used", "0x4000000"), 0):#x}ull',   # used memory reported beside the heap (hle_svc.c GetInfo UsedMemorySize)
         f'#define DM_GAME_SYS_RESOURCE {int(g.get("sys_resource", "0x2000000"), 0):#x}ull',   # the NPDM's system resource size (hle_svc.c GetInfo TotalSystemResourceSize; 0 = no virtual address memory)
         f'#define DM_GAME_CORE_MASK {int(g.get("core_mask", "0x7"), 0):#x}ull',   # the cores the NPDM's thread capability allows (hle_svc.c GetInfo CoreMask; cores 0-2 without the key)
         f'#define DM_GAME_ARGS {q(g.get("game_args", ""))}',   # game arguments when the command line gives none (main.c; Octopath Traveler 0: Unreal's -SwitchVirtualAddressSpaceSize=)
         f'#define DM_GAME_ENV {q(g.get("game_env", ""))}',   # KEY=VALUE pairs getenv answers (hle_os.c; Absolum: .NET's DOTNET_GCRegionRange)
         f'#define DM_GAME_LAUNCH_PARAM {q(g.get("launch_param", ""))}',   # what oe::TryPopLaunchParameter hands over once (hle_oe.c; a program another program of the application launches: Super Mario 3D All-Stars)
         f'#define DM_GAME_FASTBOOT_ENV {q(g.get("fastboot_env", ""))}',   # KEY=VALUE host switches DM_FASTBOOT=1 sets for a test run (main.c fastboot_apply; the environment and env.txt win)
         f'#define DM_GAME_MOBILE_ENV {q(g.get("mobile_env", ""))}',   # KEY=VALUE host switches of the game's mobile build (PowerVR port), on by default on Android, DM_MOBIL=0 turns them off (main.c mobile_apply; the environment and env.txt win)
         f'#define DM_GAME_FXPAKET_ENV {q(g.get("fxpaket_env", ""))}',   # KEY=VALUE switches DM_FX_PAKET=1 sets: the game's effects lowered by its own parameters (main.c fxpaket_apply; the environment and env.txt win)
         f'#define DM_GAME_DEVTOOLS {q(g.get("devtools", ""))}',   # the dev tools' build and code offsets for this game (probe.c devrow: DM_TELEPORT, DM_POSE_SET / _GET)
         f'#define DM_GAME_MEM_MAP_LIMIT {int(mml == "on")}',
         f'#define DM_GAME_STDALLOC_CAP {int(g.get("stdalloc_cap", "0"), 0):#x}ull',   # StandardAllocator's address space with virtual address memory (hle_svc.c); 0 = what the alias region has room for
         f'#define DM_GAME_SCREEN_ASPECT {("off", "on").index(g.get("screen_aspect", "off"))}',   # stubs that follow a screen taller than 16:9 (DM_SCREEN_ASPECT): off / on
         f'#define DM_GAME_DISPLAY_VERSIONS {vers}',
         f'#define DM_GAME_PRESENT_DISPLAY {int(pi == "display")}',
         f'#define DM_GAME_CORE_PREEMPT {int(cp == "on")}',
         f'#define DM_GAME_ALLOC_BIG_ALIGN {int(aba == "on")}',
         f'#define DM_GAME_FPS_TARGET {int(ft)}',
         f'#define DM_GAME_FPS_MAX {int(fm)}',
         f'#define DM_GAME_FPS_HOLD {int(fh == "on")}',
         f'#define DM_GAME_FPS_LIMIT {int(fl)}',
         f'#define DM_GAME_UE_TEXTURE_POOL {int(utp)}',
         f'#define DM_GAME_UE_LOD_SCALE {uls_f!r}f',
         f'#define DM_GAME_MEM_FILEBACK {int(mfb == "on")}',
         f'#define DM_GAME_POOL_GIVEBACK_ASYNC {int(pgb == "async")}',
         f'#define DM_GAME_ACQ_BLOCKING {int(acqw == "acquire")}',
         f'#define DM_GAME_UE_FPS_CVAR {q(ufc)}',
         *([f'#define DM_GAME_UE_SET {{' + ', '.join(f'{{{q(n)}, {q(v)}, {q(e)}, {ref}}}' for n, v, e, ref in ues) + '}'] if ues else []),
         f'#define DM_GAME_PRESENT_SNAP {int(ps == "on")}',
         f'#define DM_GAME_PSO_MTL4 {int(p4 == "on")}',
         f'#define DM_GAME_ENC_THREAD {int(et == "on")}',
         *([f'#define DM_GAME_SHARED_FONT_TTF {int(sf == "ttf")}'] if g.get('shared_font', '') else []),   # without the key the host decides by the SDK version (hle_sdk16.c)
         f'#define DM_GAME_PAD_LAYOUT {("simple", "full", "touch").index(pl)}',
         f'#define DM_GAME_OPMODE {int(om == "console")}',
         f'#define DM_GAME_TOUCH_PANEL_W {int(tpm[1])}', f'#define DM_GAME_TOUCH_PANEL_H {int(tpm[2])}',
         *[f'#define DM_GAME_GVK_{w.upper()} {int(w in gvk)}' for w in GUEST_VK],
         f'#define DM_GAME_PERF_BOOST {int(pm == "boost")}',
         f'#define DM_GAME_LANGUAGES {q(" ".join(langs))}',
         *([f'#define DM_GAME_DLSS_INPUT_LOWER_DIV {dlo}', f'#define DM_GAME_DLSS_INPUT_UPPER_DIV {dhi}'] if dlr else []),   # without the key no lines (hle_nvn.c: 0 0, the optimal size alone)
         *twb_rows(g),   # the block-linear write-back target (vka_tex.c), Android; without the row no lines (nothing matched)
         f'#define DM_GAME_TEX_FLUSH_UPLOAD {int(tfu == "on")}',
         f'#define DM_GAME_TEX_COPY_STAGING_BUILD {q(tcm[1] if tcm else "")}',
         f'#define DM_GAME_TEX_COPY_STAGING_PC {tcm[2] if tcm else 0}',
         f'#define DM_GAME_SHADER_KEY_SKIP_OFF {sko:#x}', f'#define DM_GAME_SHADER_KEY_SKIP_LEN {skl:#x}',
         f'#define DM_GAME_RENDER_COND {int(rcd == "on")}',
         f'#define DM_GAME_TEX_DIRTY_UPLOAD {int(tdu == "on")}',
         f'#define DM_GAME_TEX_DYN_SLOTS {int(tds == "on")}',
         f'#define DM_GAME_TEX_SOFT {int(tsf == "on")}',
         f'#define DM_GAME_RAM_SAVER_SOFT {int(rss == "on")}',
         f'#define DM_GAME_OCCLUSION_SPLIT_PASS {int(oqs == "on")}',
         f'#define DM_GAME_OCCLUSION_SPLIT_EVERY {int(oqe)}',
         f'#define DM_GAME_OCCLUSION_STOP {int(oqt == "on")}',
         f'#define DM_GAME_EVENT_WAIT {int(evw == "on")}',
         f'#define DM_GAME_PRECISE_DEPTH {int(pdp == "on")}',
         f'#define DM_GAME_PRESENT_UNLOCK {int(pul == "on")}',
         f'#define DM_GAME_CMD_SHADOW {int(csh == "on")}',
         f'#define DM_GAME_GPU_TS_SEGMENT {int(gts == "segment")}',
         f'#define DM_GAME_DRAW_BARRIERS_GAME {int(dbr == "game")}',
         f'#define DM_GAME_UPSCALER_KEYS {q(",".join(ups))}', f'#define DM_GAME_UPSCALER_N {len(ups)}',
         f'#define DM_GAME_VCONV_RANGE {int(vcr == "on")}',
         *([f'#define DM_GAME_XFB_GS {int(xgs == "on")}'] if g.get('xfb_gs', '') else []),   # without the key no line (vka_tf.c: off)
         *([f'#define DM_GAME_TILED_WB {int(twb == "on")}'] if g.get('tiled_wb', '') else []),   # without the key no line (vka_tex.c: off)
         f'#define DM_GAME_AV1_DAV1D {int(av1 == "dav1d")}',
         f'#define DM_GAME_PLACE_COALESCE_PCT {int(pcp) if pcp else -1}',
         *([f'#define DM_GAME_PLACE_PART_MB {int(ppm)}'] if g.get('place_part_mb', '') else []),   # without the key no line (vka_mem.c: 0, not set)
         *([f'#define DM_GAME_LOW_RAM_TEX_SOFT {int(lts == "on")}'] if g.get('low_ram_tex_soft', '') else []),
         *([f'#define DM_GAME_LOW_RAM_ADDR_NOPLACE {int(lan == "on")}'] if g.get('low_ram_addr_noplace', '') else []),   # without the key no line (vka_mem.c, vka_tex.c: off)
         f'#define DM_GAME_LOW_RAM_PLACE_PART_MB {int(lpp)}', f'#define DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB {int(lic)}', f'#define DM_GAME_LOW_RAM_APP_POOL_MB {int(lap)}',
         f'#define DM_GAME_ROMFS_SUBST {q(rsub)}',
         f'#define DM_GAME_TURNIP_ENV {q(tenv)}',
         f'#define DM_GAME_VRS_PASSES {q(vrsp)}',
         '#define DM_GAME_WINDOW_FN {' + (', '.join(wfn) or '{"", 0, 0, 0, 0}') + '}', f'#define DM_GAME_NWINDOW_FN {len(wfn)}',
         '#define DM_GAME_SHAPE_TABLE {' + (', '.join(shp) or '{"", "", {0}}') + '}', f'#define DM_GAME_NSHAPE_TABLE {len(shp)}',
         f'#define DM_GAME_DEPTH_COPY_VS 0x{depth_vs}ull', f'#define DM_GAME_DEPTH_COPY_FS 0x{depth_fs}ull',
         f'#define DM_GAME_DEPTH_COPY_DOWN {depth_down}',
         '#define DM_GAME_SUBGROUP_ONE_LANE {' + (', '.join(sol) or '0') + '}', f'#define DM_GAME_NSUBGROUP_ONE_LANE {len(sol)}',
         '#define DM_GAME_MESH_VEGETATION_CUT {' + (', '.join(f'0x{k}ull' for k in vegetation) or '0') + '}',
         f'#define DM_GAME_NMESH_VEGETATION_CUT {len(vegetation)}',
         '#define DM_GAME_NDSR_INPUT {' + (networks or '{0, 0}') + '}', f'#define DM_GAME_NNDSR_INPUT {len(ndsr)}',
         '#define DM_GAME_MESH_PREPASS_CUT {' + (', '.join(mpc) or '{0, 0, 0, 0}') + '}', f'#define DM_GAME_NMESH_PREPASS_CUT {len(mpc)}',
         f'#define DM_GAME_DT_STEP {{{", ".join(dts) or "{\"\", 0, 0, 0}"}}}', f'#define DM_GAME_NDT_STEP {len(dts)}',
         '#define DM_GAME_JOB_POOL {' + (', '.join(jpl) or '{"", 0, 0, {0}}') + '}', f'#define DM_GAME_NJOB_POOL {len(jpl)}',

         '#define DM_GAME_FPS_STEPS {' + (', '.join(fst) or '{"", 0, 0, 0, 0, {0}}') + '}', f'#define DM_GAME_NFPS_STEPS {len(fst)}',
         '#define DM_GAME_FPS_HALF_DRAW {' + (', '.join(fhd) or '{"", "", 0, 0}') + '}', f'#define DM_GAME_NFPS_HALF_DRAW {len(fhd)}',
         '#define DM_GAME_FPS_VMODE {' + (', '.join(fvm) or '{"", 0, 0, 0, 0}') + '}', f'#define DM_GAME_NFPS_VMODE {len(fvm)}',
         f'#define DM_GAME_DRS_CTL {{{", ".join(drs) or "{\"\", 0, 0, 0, 0}"}}}', f'#define DM_GAME_NDRS_CTL {len(drs)}',
         '#define DM_GAME_RENDER_CFG {' + (', '.join(rcf) or '{"", 0, 0, 0, 0, 0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}') + '}', f'#define DM_GAME_NRENDER_CFG {len(rcf)}',
         '#define DM_GAME_RENDER_QUALITY {' + ', '.join(map(str, rq)) + '}', f'#define DM_GAME_RENDER_DEFAULT_OUT {q(aw or "1920x1080")}',
         '#define DM_GAME_RT_POOL {' + (', '.join(rtp) or '{"", "", 0, 0, 0, 0, {0}, {0}, {0}, 0}') + '}', f'#define DM_GAME_NRT_POOL {len(rtp)}',
         '#define DM_GAME_RES_LEVELS {' + (', '.join(rlv) or '{"", 0, 0, 0, {{0, 0}}}') + '}', f'#define DM_GAME_NRES_LEVELS {len(rlv)}',
         '#define DM_GAME_RES_STEPS {' + (', '.join(rst) or '{"", 0, 0, 0, {0, 0}, 0, 0, {{0, 0}}}') + '}', f'#define DM_GAME_NRES_STEPS {len(rst)}',
         *fgl,
         '#define DM_GAME_WINDOW_ROW {' + (', '.join(wrow) or '{"", 0, 0, 0, 0, 0}') + '}', f'#define DM_GAME_NWINDOW_ROW {len(wrow)}',
         *wtl,
         *([f'#define DM_GAME_NVN_API_MAJOR {api.split(".")[0]}', f'#define DM_GAME_NVN_API_MINOR {api.split(".")[1]}'] if g.get('device_api', '') else []),   # without the key: by the SDK version (hle_nvn.c nvn_api)
         '']
    return '\n'.join(L)


SEED = 'vk_prewarm.bin'   # the profile's prewarm seed list (dm/gfx/vk_android/vka_pwlist.h; made by dm/tools/vk_prewarm.py)
COMPUTE_SEED = 'vk_prewarm_compute.tsv'


RECIPE_MODULE = 'typedef struct { const char *name, *id; } dm_recipe_module_t;'


def static_graphics(g):
    """Bounded first-launch library candidates for a game without a graphics capture."""
    # The pair tables cannot specify a complete draw. Try single-sample shader
    # parts only. The host checks both stages against the active shader library.
    seen = set()
    for name in ('pso_pairs.tsv', 'shader_pairs.tsv'):
        table = g.table(name)
        if not table.is_file(): continue
        with table.open(encoding='utf-8') as f:
            for line in f:
                if line.startswith('#'): continue
                pair = tuple(line.split()[:2])
                if len(pair) != 2 or pair in seen or not all(re.fullmatch('[0-9a-f]{16}', k) and int(k, 16) for k in pair): continue
                seen.add(pair)
                yield (*pair, '1', '0')
                if len(seen) == 32: return


def graphics_costs(g):
    costs = {}
    measured = g.table('vk_graphics_costs.tsv')
    if measured.is_file():
        for line in measured.read_text(encoding='utf-8').splitlines():
            if line and not line.startswith('#'):
                vs, fs, ms = line.split()
                costs[vs, fs] = float(ms)
    return costs


def graphics_seed(g):
    costs = graphics_costs(g)
    p = g.table('vk_prewarm_graphics.tsv')
    rows = []
    if p.is_file():
        for i, line in enumerate(p.read_text(encoding='utf-8').splitlines(), 1):
            if not line or line.startswith('#'):
                continue
            if not re.fullmatch(r'[0-9a-f]{16}\t[0-9a-f]{16}\t[1248]\t[01]\t[1-9][0-9]*', line):
                raise ValueError(f'{p}:{i}: invalid graphics library candidate')
            vs, fs, samples, coverage, _ = line.split()
            rows.append((vs, fs, samples, coverage))
    if not rows:
        rows.extend(static_graphics(g))
    encoded = []
    for vs, fs, samples, coverage in rows:
        data = bytes.fromhex(vs)[::-1] + bytes.fromhex(fs)[::-1] + bytes([int(samples) | int(coverage) << 4])
        encoded.append((costs.get((vs, fs), 0), '"' + ''.join('\\x%02x' % b for b in data) + '"'))
    ordered = [row for _, row in sorted(encoded, key=lambda pair: -pair[0])] if costs else [row for _, row in encoded]
    return ['static const unsigned char dm_vk_graphics[] =', *(ordered or ['""']), ';',
            f'static const size_t dm_vk_graphics_count = {len(rows)};']


def seed_header(g, *, catalog=False):   # vk_prewarm_seed.h: the seed's bytes and compute keys for vka_pso.c
    p = g.dir / SEED
    b = p.read_bytes() if p.is_file() else b''
    p = g.dir / COMPUTE_SEED
    keys, first, builds = {}, {}, []
    if p.is_file():
        for i, line in enumerate(p.read_text(encoding='utf-8').splitlines(), 1):
            if line.startswith('# main '):
                builds.extend(line.split()[2:])
            key = line.partition('#')[0].strip().lower()
            if not key:
                continue
            if not re.fullmatch(r'[0-9a-f]{16}', key) or key == '0' * 16:
                raise ValueError(f'{p}:{i}: expected a nonzero 16-digit shader key')
            keys[key] = None
        registered = {row.get('main') for row in g.builds().values()}
        if any(not re.fullmatch('[0-9a-f]{32}', m) or m not in registered for m in builds):
            raise ValueError(f'{p}: unregistered main build')
        starter = g.table('shader_first.tsv')
        if starter.is_file():
            for row in starter.read_text(encoding='utf-8').splitlines():
                cols = row.split()
                if len(cols) == 2 and cols[1] == 'cs' and cols[0] in keys:
                    first[cols[0]] = None
        keys = first | keys   # first-launch order, then the remaining manifest order
    L = [f'// Generated by dm/games/game.py seed from {g.id}/{SEED} and {COMPUTE_SEED}. Do not edit', '#include <stddef.h>', '#include <stdint.h>',
         f'static const unsigned char dm_vk_prewarm_seed[{max(len(b), 1)}] __attribute__((aligned(8))) = {{']
    for i in range(0, len(b), 32): L.append(''.join(f'{x},' for x in b[i:i + 32]))
    if not b: L.append('0')
    L += ['};', f'static const size_t dm_vk_prewarm_seed_len = {len(b)};',
          f'static const size_t dm_vk_compute_first = {len(first)};',
          'static const char *const dm_vk_compute_builds[] = {',
          *(f'    "{m}",' for m in builds), '    NULL', '};',
          'static const uint64_t dm_vk_prewarm_compute[] = {',
          *(f'    UINT64_C(0x{key}),' for key in keys), *(['    0,'] if not keys else []),
          '};', f'static const size_t dm_vk_prewarm_compute_count = {len(keys)};', '']
    L += graphics_seed(g)
    recipes = g.table('vk_prewarm.tsv')
    if recipes.is_file():
        sys.path.insert(0, str(HERE.parent / 'tools'))
        import vk_prewarm
        modules, data = vk_prewarm.recipe_list(g, recipes, pair_costs=graphics_costs(g))
        if not catalog:
            L += [vk_prewarm.recipe_checks(), RECIPE_MODULE, '#define DM_VK_BUILD_RECIPES 1',
                  '#define dm_vk_recipe_module_count (sizeof dm_vk_recipe_modules / sizeof dm_vk_recipe_modules[0])',
                  '#define dm_vk_recipes_len (sizeof dm_vk_recipes)']
        L += ['// Build-specific Vulkan recipes. See the profile table and android/NOTICE.md for provenance.',
              'static const dm_recipe_module_t dm_vk_recipe_modules[] = {',
              *(f'    {{"{name}", "{build}"}},' for name, build in modules.items()),
              '};', 'static const unsigned char dm_vk_recipes[] __attribute__((aligned(8))) = {']
        for i in range(0, len(data), 32):
            L.append(''.join(f'{x},' for x in data[i:i + 32]))
        L += ['};', '']
    return '\n'.join(L)


def write_if_changed(out, text):   # written only when it changes: make runs this every time (the profile folder can change under the same GAME), and an unchanged header must not rebuild the host
    out = Path(out); out.parent.mkdir(parents=True, exist_ok=True)
    data = text.encode('utf-8')
    if not (out.exists() and out.read_bytes() == data):
        # Host and graphics tests can generate the same header concurrently.
        # Each writer owns its staging file until the atomic rename.
        import tempfile
        with tempfile.TemporaryDirectory(dir=out.parent) as stage:
            tmp = Path(stage) / out.name
            tmp.write_bytes(data)
            tmp.replace(out)


if __name__ == '__main__':
    a = sys.argv[1:]
    if a == ['list']:
        for g in all_games(): print(f'{g.id}\t{g.title_id:016X}\t{g.get("name", "")}')
    elif len(a) == 3 and a[0] == 'header':
        write_if_changed(a[2], header(load(a[1])))
    elif len(a) == 3 and a[0] == 'seed':
        write_if_changed(a[2], seed_header(load(a[1])))
    elif len(a) == 3 and a[0] == 'modules':   # the modules to load from a folder of rewritten modules: its main build's row, else all the profile's (main.c profile_modules)
        g, bid = load(a[1]), re.search(r'^# BUILD_ID\s+(\w+)', (Path(a[2]) / 'main.fixups.tsv').read_text(errors='replace'), re.M)
        print(' '.join(g.build_modules().get(bid.group(1) if bid else '', g.words('modules'))))
    elif len(a) == 2 and a[0] == 'dir':
        print(load(a[1]).dir)
    elif len(a) == 3 and a[0] == 'link':   # link → the profile folder (replaced when it points elsewhere)
        d, ln = load(a[1]).dir, Path(a[2]); ln.parent.mkdir(parents=True, exist_ok=True)
        if not (ln.is_symlink() and Path(os.readlink(ln)) == d):
            if ln.is_symlink() or ln.exists(): ln.unlink()
            ln.symlink_to(d)
    elif len(a) in (2, 3):
        print(load(a[0]).get(*a[1:]))
    else:
        sys.exit(__doc__ or 'usage: game.py list | game.py <id> <key> [<default>] | game.py header <id> <out.h> | game.py seed <id> <out.h> | game.py modules <id> <rewritten modules> | game.py dir <id> | game.py link <id> <link>')
