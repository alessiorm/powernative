#!/usr/bin/env python3
"""Package a local mod's replacement files for the Android Mods picker.

The input is one extracted distribution, ZIP or RAR. The game profile lists
the data folders to carry over. No game files or downloads are needed.
"""
import argparse
import contextlib
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

PROFILES = Path(__file__).resolve().parents[1] / 'dm/games'
PART = 4 << 30


def entries(source):
    if source.is_dir():
        for path in sorted(source.rglob('*')):
            if path.is_symlink():
                raise ValueError(f'link in mod: {path}')
            if path.is_file():
                yield path.relative_to(source).as_posix(), path.stat().st_size, lambda: path.open('rb')
    elif zipfile.is_zipfile(source):
        with zipfile.ZipFile(source) as archive:
            for info in archive.infolist():
                if not info.is_dir():
                    yield info.filename, info.file_size, lambda: archive.open(info)
    else:
        tar = shutil.which('bsdtar')
        if not tar:
            raise ValueError('RAR needs bsdtar. You can also use an extracted folder.')
        # Stream regular members through libarchive. Never unpack archive paths on the host.
        with subprocess.Popen([tar, '-cf', '-', '--format', 'pax', '@' + str(source.resolve())],
                              stdout=subprocess.PIPE) as proc:
            with proc.stdout, tarfile.open(fileobj=proc.stdout, mode='r|') as archive:
                for member in archive:
                    if member.isfile():
                        yield member.name, member.size, lambda: archive.extractfile(member)
            if proc.wait():
                raise ValueError('bsdtar could not read the archive. Try an extracted folder.')


def package(source, output, recipe, limit=PART):
    rows = [s.split('\t') for s in recipe.read_text(encoding='utf-8').splitlines() if s and not s.startswith('#')]
    marker, = [r[1] for r in rows if r[0] == 'match']
    paths = tuple(r[1][6:] for r in rows if r[0] == 'move' and r[1] == r[2] and r[1].endswith('/'))
    if not paths or not marker.startswith('romfs/.') or '..' in marker:
        raise ValueError('expected a data-only recipe')
    if source.is_dir() and output.resolve().is_relative_to(source.resolve()):
        raise ValueError('choose an output folder outside the mod')
    if output.exists():
        raise ValueError('choose a new output folder')
    seen, roots = set(), set()
    parts = size = count = 0
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        with contextlib.ExitStack() as stack, contextlib.closing(entries(source)) as files:
            dest = None
            for name, length, read in files:
                path = PurePosixPath(name.replace('\\', '/'))
                if path.is_absolute() or '..' in path.parts or ':' in str(path):
                    raise ValueError(f'invalid mod path: {name}')
                i = next((i for i, p in enumerate(path.parts) if p.lower() == 'romfs'), -1)
                rel = '/'.join(path.parts[i + 1:])
                if not rel.startswith(paths):
                    continue
                if any(re.fullmatch(r'0[14][0-9A-Fa-f]{14}', part) and part.upper() != recipe.parents[1].name
                       for part in path.parts[:max(i, 0)]):
                    continue
                roots.add(path.parts[:i + 1])
                if len(roots) != 1 or rel in seen:
                    raise ValueError('multiple mod variants, choose one extracted romfs folder')
                if length > limit or length < 0:
                    raise ValueError(f'invalid file size: {name}')
                seen.add(rel)
                if dest is None or size + length > limit or count == 199999:
                    if dest:
                        dest.close()
                    parts += 1
                    size = count = 0
                    dest = stack.enter_context(zipfile.ZipFile(Path(tmp) / f'{recipe.stem}-{parts:02}.zip', 'x'))
                    dest.writestr(marker, b'')
                info = zipfile.ZipInfo('romfs/' + rel)
                info.file_size = length
                with read() as src, dest.open(info, 'w') as dst:
                    shutil.copyfileobj(src, dst, 1 << 20)
                if info.file_size != length:
                    raise ValueError(f'incomplete mod file: {name}')
                size += length
                count += 1
        if not seen:
            raise ValueError('no matching replacement files found')
        Path(tmp).rename(output)
    print(f'{len(seen)} replacement files in {parts} ZIP(s). Import every part in {output}.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path, help='new folder for the ZIP parts')
    parser.add_argument('--game', required=True, help='base title ID')
    parser.add_argument('--recipe', required=True, help='data-only recipe name, such as omega')
    args = parser.parse_args()
    if len(args.game) != 16 or any(c not in '0123456789ABCDEF' for c in args.game.upper()) or not args.recipe.isidentifier():
        parser.error('invalid title ID or recipe name')
    try:
        package(args.source, args.output, PROFILES / args.game.upper() / 'mod_ports' / (args.recipe + '.tsv'))
    except (OSError, ValueError, tarfile.TarError, zipfile.BadZipFile, RuntimeError) as error:
        sys.exit(f'[RED] {error}')


if __name__ == '__main__':
    main()
