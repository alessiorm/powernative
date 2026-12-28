#!/usr/bin/env python3
"""Puts a newly prepared pack in the place of the old one, for the game window (launcher.py) and AppRun's zenity Prepare, so that nothing but the old pack is ever deleted.

The new pack is made in a stage: <packs>/.<title ID>-prepare-<random>/ with
  lock   held by the Prepare that made the stage, for as long as it runs: another Prepare leaves the stage alone
  pack   the new pack, until it is in place
  old    the old pack, from the moment it makes room until everything in it that is not the packer's is in the new one
  done   the old pack after that: only now may it be deleted
Every step is a rename on one disk, so a Prepare that is killed leaves one of these states and the next one goes on from it (clear). A stage that still has `old` is never deleted.
A pack folder that is a link: the link makes room, not the folder it leads to. That one is not changed and not deleted (it can hold anything).

  pack_swap.py make <pack folder> [layer folder]          → the new stage's path (leftovers of killed Prepares are cleared first)
  pack_swap.py lock <file descriptor>                     holds the stage's lock, open in the calling shell, for as long as the shell keeps it open
  pack_swap.py swap <pack folder> <stage> [layer folder]  <stage>/pack goes to the pack folder
  pack_swap.py drop <stage>                               deletes the stage, unless the old pack is still in it"""
import fcntl
import glob
import os
import re
import shutil
import sys
import tempfile

# The files scripts/pack_android.py and the rewriter (dm/tools/patch_nso.py) write into a pack, a program pack (p<n>) or a game variant's folder
OURS = re.compile(r'((pack|game|nro|ue_ui_aspect|scene_res|online_http)\.tsv|online_hosts\.txt|build_src\.sha256|rewrite_.+\.log|program-\d+\.log'
                  r'|[\w-]+\.(android\.key|patched\.bin|(fixups|gates|changed|cuts|obs|sites|match)\.tsv))(\.partial|\.tmp)?')
WORK_DIRS = re.compile(r'\.nup-src|\.rewrite-.+')
LIBRARY = re.compile(r'v-.+')   # (a folder in shaders/)


def our_dirs(pack):
    """The folders the packer wrote into this pack, from the rows of the pack's own game.tsv that make it write them → ({folder: what of its content is the packer's: None for all, 'pack'
    for the files of a pack, a set of paths, or a pattern}). A folder without its row is the user's"""
    rows = {}
    try:
        with open(os.path.join(pack, 'game.tsv'), encoding='utf-8', errors='replace') as f:
            for k, *v in (l.rstrip('\r\n').split('\t') for l in f): rows.setdefault(k, []).append(v)
    except OSError: pass
    words = lambda k: ' '.join(' '.join(v) for v in rows.get(k, [])).split()
    out = {'shaders': LIBRARY, **{d: None for k, d in (('ue_ui_layout', 'ue_ui'), ('scene_scale_palette', 'scene_res')) if k in rows}}
    if 'cheats' in rows: out['cheats'] = {os.path.basename(x) for x in words('cheats')}
    if 'bcat_seed' in rows: out['bcat'] = {x.partition('=')[2] for x in words('bcat_seed')}
    out.update({f"p{x.split('=')[0]}": 'pack' for x in words('programs')}); out.update({v[0]: 'pack' for v in rows.get('variant', []) if v and v[0]})
    return out


def theirs(pack, rel, sub='', what='pack'):
    """What in an old pack is not the packer's, as paths: the layer folder rel (DM_VK_LAYER_DIR), a game file, anything of the user's. A folder is named whole unless the packer writes
    into it too. A link is one thing: never followed. what: whose the content of the folder sub is (our_dirs)"""
    d = os.path.join(pack, sub); dirs = our_dirs(d) if what == 'pack' else {}
    for n in sorted(os.listdir(d)):
        p = os.path.join(sub, n); link = os.path.islink(os.path.join(pack, p)); folder = link or os.path.isdir(os.path.join(pack, p)); inner = None
        if what is None: mine = True
        elif isinstance(what, set):
            if folder: inner = {x.split('/', 1)[1] for x in what if x.startswith(n + '/')}; mine = inner
            else: mine = n in what or n.removesuffix('.partial') in what
        elif what != 'pack': mine = what.fullmatch(n)
        elif folder: inner = dirs.get(n); mine = n in dirs or WORK_DIRS.fullmatch(n)
        else: mine = OURS.fullmatch(n)
        on = rel == p or rel.startswith(p + '/')
        if not mine or (on and (link or (rel == p and not inner))): yield p
        elif folder and not link and (inner or on): yield from theirs(pack, rel, p, inner)


def within(out, lay):
    """The layer folder's path in the pack out ('' when it is elsewhere or the pack itself), also when the way to the pack is written with links"""
    place = lambda p: os.path.join(os.path.realpath(os.path.dirname(p)), os.path.basename(p))
    at = lay = os.path.normpath(os.path.abspath(lay)) if lay else '/'; out = place(os.path.abspath(out))
    while at != '/':
        if place(at) == out: return '' if at == lay else os.path.relpath(lay, at)
        at = os.path.dirname(at)
    return ''


def stages(out): return os.path.join(os.path.dirname(os.path.abspath(out)), f'.{os.path.basename(out)}-prepare-')


def hold(fd, flags=0): fcntl.flock(fd, fcntl.LOCK_EX | flags)


def make(out, lay=''):
    """A stage for the pack folder out, held by this process → (its path, the open lock file)"""
    if os.path.ismount(out) and not os.path.islink(out): raise OSError(16, 'the pack folder is a disk of its own, which cannot be replaced')
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True); clear(out, lay)
    d = tempfile.mkdtemp(prefix=os.path.basename(stages(out)), dir=os.path.dirname(stages(out)))
    f = open(os.path.join(d, 'lock'), 'w'); hold(f); return d, f


def clear(out, lay=''):
    """Stages of Prepares that were killed: the old pack goes back where no new one came, a swap that was cut short is finished, and what is left is deleted. Not a stage whose
    Prepare still runs, nor a folder that holds anything else"""
    for d in glob.glob(glob.escape(stages(out)) + '*'):
        try:
            if os.path.islink(d) or not {'lock'} <= set(os.listdir(d)) <= {'lock', 'pack', 'old', 'done'}: continue
            with open(os.path.join(d, 'lock')) as f:
                hold(f, fcntl.LOCK_NB); old, new = os.path.join(d, 'old'), os.path.join(d, 'pack')
                if os.path.lexists(old):
                    if not os.path.lexists(out): os.rename(old, out)
                    elif not os.path.lexists(new): carry(old, out, within(out, lay)); os.rename(old, os.path.join(d, 'done'))
                drop(d)
        except OSError: continue


def drop(stage):
    """Deletes a stage → False when it stays: the old pack is still in it, a disk is mounted in it or something could not be deleted"""
    if os.path.lexists(os.path.join(stage, 'old')): return False
    try:
        with open('/proc/self/mountinfo', encoding='utf-8', errors='surrogateescape') as f:
            at = [re.sub(r'\\([0-7]{3})', lambda m: chr(int(m[1], 8)), l.split()[4]) for l in f]
    except OSError: at = []
    if any(p.startswith(os.path.realpath(stage) + '/') for p in at): return False
    for n in ('pack', 'done'):
        p = os.path.join(stage, n)
        if os.path.islink(p): os.remove(p)
        else: shutil.rmtree(p, ignore_errors=True)
    if not set(os.listdir(stage)) <= {'lock'}: return False   # (the lock file stays with what could not be deleted: clear tries again)
    shutil.rmtree(stage, ignore_errors=True); return True


def carry(old, new, rel):
    """Moves what is not the packer's from the old pack into the new one. Where the new one has the name already, folders are merged and a file gets .1 (.2, …) behind its name. When a
    move fails all of them are undone. A link as the old pack: nothing is moved (what it leads to is not ours)"""
    done = []
    def move(a, b):
        if os.path.lexists(b):
            if all(os.path.isdir(x) and not os.path.islink(x) for x in (a, b)):
                for n in sorted(os.listdir(a)): move(os.path.join(a, n), os.path.join(b, n))
                return
            b = next(x for x in (f'{b}.{k}' for k in range(1, 1 << 30)) if not os.path.lexists(x))
        os.makedirs(os.path.dirname(b), exist_ok=True); os.rename(a, b); done.append((a, b))
    if os.path.islink(old): return done
    try:
        for p in list(theirs(old, rel)): move(os.path.join(old, p), os.path.join(new, p))
    except OSError: undo(done); raise
    return done


def undo(done):
    for a, b in reversed(done): os.rename(b, a)


def swap(out, stage, lay=''):
    """<stage>/pack goes to out, the old pack to <stage>/done. When a step fails everything goes back and the error is raised; when even that fails the old pack stays in <stage>/old,
    which the error says and no one deletes"""
    out = os.path.abspath(out); old, new, rel, done = os.path.join(stage, 'old'), os.path.join(stage, 'pack'), within(out, lay), []
    if os.path.islink(out) and rel and os.path.isdir(os.path.join(out, rel)) and not os.path.lexists(os.path.join(new, rel)):   # (a layer folder behind the link is used where it is)
        os.makedirs(os.path.dirname(os.path.join(new, rel)), exist_ok=True); os.symlink(os.path.realpath(os.path.join(out, rel)), os.path.join(new, rel))
    try:
        for a, b in ((out, old), (new, out)):
            if a == new or os.path.lexists(a): os.rename(a, b); done.append((a, b))
        if os.path.lexists(old): done += carry(old, out, rel); os.rename(old, os.path.join(stage, 'done'))
    except OSError as e:
        try: undo(done)
        except OSError: pass
        raise OSError(e.errno, (e.strerror or str(e)) + (f'. The old pack is in {old}' if os.path.lexists(old) else '')) from None


def main(a):
    try:
        if a[:1] == ['make'] and len(a) in (2, 3): print(make(*a[1:])[0])
        elif a[:1] == ['lock'] and len(a) == 2: hold(int(a[1]))
        elif a[:1] == ['swap'] and len(a) in (3, 4): swap(*a[1:])
        elif a[:1] == ['drop'] and len(a) == 2: return 0 if drop(a[1]) else 1
        else: print(__doc__); return 2
    except OSError as e: print(e.strerror or e, file=sys.stderr); return 1
    return 0


if __name__ == '__main__': sys.exit(main(sys.argv[1:]))
