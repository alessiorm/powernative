"""Build the shaders contributed by active Android RomFS mods."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile

import shader_layer
from shader_layer import G, dmsh_chain

TABLES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv', 'pso_pairs.tsv')
LIB = 'dmsh_vk.lib'


def mod_files(overlays):
    """Match the first-file-wins order used by DM_ROMFS_OVERLAY."""
    selected = {}
    for overlay in overlays:
        for folder, dirs, names in os.walk(overlay, onerror=raise_walk_error):
            dirs[:] = [n for n in dirs if not Path(folder, n).is_symlink()]
            for name in names:
                path = Path(folder, name)
                if not path.is_symlink() and path.is_file():
                    selected.setdefault(path.relative_to(overlay).as_posix(), path)
    return [(path, rel) for rel, path in sorted(selected.items())]


def raise_walk_error(error):
    raise error


def stamp(game, base, files):
    def identity(path):
        s = path.stat()
        return (str(path), s.st_size, s.st_mtime_ns, s.st_ctime_ns, s.st_ino)

    h = hashlib.sha256()
    h.update(Path(__file__).read_bytes())
    h.update((shader_layer.HERE / 'shader_split.py').read_bytes())
    h.update(repr((shader_layer.chain_version(), dmsh_chain.inputs(game), identity(base))).encode())
    for path, rel in files:
        h.update(repr((rel, identity(path))).encode())
    return h.hexdigest()


def scan(game, files, dest, overlays):
    import shader_split as split

    reuse = os.environ.pop("DM_SPLIT_REUSE", None)
    before = split.GAME, split.KEEP
    split.GAME, split.KEEP = game, None
    try:
        big, jobs = split.scan_jobs([(str(path), rel) for path, rel in files])
        dictionaries = {}
        for overlay in reversed(overlays):
            dictionaries.update(split.zs_dicts(str(overlay)))
        tables = split.split_tables([], big, jobs, [], 1, None, dictionaries, None)
        if tables['bad']:
            raise OSError(f"{len(tables['bad'])} mod shader inputs could not be read")
        split.write_outputs(tables, str(dest / 'pkg'), *(str(dest / name) for name in TABLES))
    finally:
        split.GAME, split.KEEP = before
        if reuse is not None:
            os.environ["DM_SPLIT_REUSE"] = reuse


def scan_keys(path):
    keys = set()
    for line in path.read_text(encoding='utf-8').splitlines():
        fields = line.split('\t')
        if len(fields) >= 5 and fields[0].endswith('.bin'):
            keys.add(fields[3])
    return keys


def check_interfaces(base, mod, work, new):
    # A vertex already in the game library may have been padded for a different pixel shader.
    import vk_android_delta as delta
    import vk_android_spv as spv
    try:
        from compression import zstd
    except ImportError:
        try:
            from backports import zstd  # pyright: ignore[reportMissingImports]
        except ImportError:
            zstd = None
    pairs = set()
    for name in ('shader_pairs.tsv', 'pso_pairs.tsv'):
        table = work / name
        if not table.is_file():
            continue
        for line in table.read_text(encoding='utf-8').splitlines():
            line = line.removeprefix('# cover: ')
            if line and not line.startswith('#'):
                parts = line.split()
                if len(parts) == 2 and parts[0] not in new and parts[1] in new:
                    pairs.add(tuple(parts))
    if not pairs:
        return

    def locations(path, keys, storage):
        lib = delta.Library(str(path))
        try:
            result = {}
            for key in keys & set(lib.index):
                modules = lib.entry(lib.index[key])[4]
                entry = next((m for m in modules if m[0] == 0), None)
                if entry:
                    result[key] = set(spv.Module(delta.spirv(entry[2], entry[3], zstd)).io(storage))
            return result
        finally:
            lib.close()

    outputs = locations(base, {v for v, _ in pairs}, spv.SC_OUTPUT)
    inputs = locations(mod, {p for _, p in pairs}, spv.SC_INPUT)
    warnings = [(v, p, sorted(inputs[p] - outputs[v])) for v, p in sorted(pairs)
                if v in outputs and p in inputs and inputs[p] - outputs[v]]
    for v, p, missing in warnings[:20]:
        print(f'[RED] Mod shader {p} reads locations {missing} that game shader {v} does not write')


def prepare(game, base, overlays, out):
    files = mod_files(overlays)
    fingerprint = stamp(game, base, files)
    out.mkdir(parents=True, exist_ok=True)
    state = out / 'result.json'
    lib = out / LIB
    try:
        previous = json.loads(state.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        previous = None
    if isinstance(previous, dict) and previous.get('inputs') == fingerprint and previous.get('library') == lib.is_file():
        return 0
    with tempfile.TemporaryDirectory(prefix='build-', dir=out) as tmp:
        work = Path(tmp)
        selected = set()
        if files:
            scan(game, files, work, overlays)
            selected = scan_keys(work / TABLES[0]) - shader_layer.kept_keys(base)
        result = work / LIB
        if selected:
            profile = work / 'profiles' / game.id
            profile.mkdir(parents=True)
            excluded = {*TABLES, 'shader_seen.tsv', 'vk_delta.tsv'}
            for p in game.dir.iterdir():
                if p.is_file() and p.name not in excluded:
                    shutil.copyfile(p, profile / p.name)
            for name in TABLES:
                if (work / name).is_file():
                    shutil.copyfile(work / name, profile / name)
            built = work / 'lib'
            rc = shader_layer.run_build(str(work / 'pkg'), str(built), {
                'DM_GAME': game.id, 'DM_GAMES_DIR': str(profile.parent), 'DM_GAMES_FIRST': '1',
                'DMSH_VK_RESULTS': str(work / 'results'), 'DMSH_VK_KEEP': '1',
                'DMSH_VK_DELTA_FROM': '', 'DMSH_VK_ABSENT_FILE': '', 'DMSH_VK_REQUIRE_ALL': '1',
            }, sorted(selected))
            if rc:
                return rc
            result = built / f'v-{shader_layer.chain_version()}' / LIB
            if not result.is_file():
                raise OSError('the mod shader build produced no library')
            check_interfaces(base, result, work, selected)
        if stamp(game, base, mod_files(overlays)) != fingerprint:
            raise OSError('the shader library or the active mods changed during preparation')
        # A stopped build must never leave the old record referring to a new library.
        state.unlink(missing_ok=True)
        if selected:
            os.replace(result, lib)
        else:
            lib.unlink(missing_ok=True)
        record = work / 'result.json'
        record.write_text(json.dumps({'inputs': fingerprint, 'library': bool(selected)}), encoding='utf-8')
        os.replace(record, state)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', required=True)
    parser.add_argument('--base', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('overlays', nargs='+', type=Path)
    args = parser.parse_args()
    try:
        return prepare(G.load(args.game), args.base, args.overlays, args.out)
    except (OSError, ValueError) as error:
        print(f'[RED] Mod shader preparation failed: {error}', flush=True)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
