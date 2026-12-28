#!/usr/bin/env python3
"""Build a local Android prewarm profile from shader tables without running the game."""

import argparse
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'dm/games'), str(ROOT / 'dm/tools')]
import game
import vk_prewarm as vk

KEY = re.compile('[0-9a-f]{16}')


def lines(path):
    if path.is_file():
        with path.open(encoding='utf-8') as f:
            for line in f:
                if line.strip() and not line.startswith('#'):
                    yield line.rstrip('\r\n').split('\t')


def extract(g):
    """Use only the split's declared pairs. No cartesian product of the two stages."""
    stages = {}
    table = g.table('shader_map.tsv')
    if not table.is_file():
        raise ValueError(f'{g.id}: split the shaders first (missing shader_map.tsv)')
    for row in lines(table):
        if len(row) < 4:
            continue
        _, _, stage, key = row[:4]
        if not KEY.fullmatch(key) or not int(key, 16):
            continue
        stages[key] = stage if stages.get(key, stage) == stage else None
    pairs = {}
    for name in ('shader_pairs.tsv', 'pso_pairs.tsv'):
        for row in lines(g.table(name)):
            if len(row) == 2 and stages.get(row[0]) == 'vertex' and stages.get(row[1]) == 'pixel':
                pairs[tuple(row)] = None
    return pairs, [k for k, stage in stages.items() if stage == 'compute']


def append(path, comment, rows):
    if rows:
        with path.open('a', encoding='utf-8') as f:
            f.write('\n# ' + comment + '\n')
            for row in rows:
                f.write('\t'.join(row) + '\n')


def generate(g, output, compute_limit, pair_limit=256):
    pairs, compute = extract(g)
    existing = {tuple(row[:2]) for row in lines(g.table('vk_prewarm_graphics.tsv'))}
    added = [(*pair, '1', '0', '1') for pair in pairs if pair not in existing]
    added = added[:pair_limit]
    seeded = {row[0].strip() for row in lines(g.table('vk_prewarm_compute.tsv'))}
    extra = [(key,) for key in compute if key not in seeded][:compute_limit]
    print(f'{g.id}: {len(pairs)} static pairs, {len(compute)} compute keys. '
          f'Additional candidates: {len(added)} shader pairs, {len(extra)} base compute.')
    if output is None:
        return
    target = output.resolve() / g.id
    if target.exists() or target.is_relative_to(g.dir):
        raise ValueError(f'{target}: choose a fresh output directory outside the source profile')
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        folder = Path(tmp) / g.id
        folder.mkdir()
        for path in g.dir.iterdir():
            if path.is_file() and (path.name.endswith(('.tsv', '.tsv.gz')) or path.name == game.SEED):
                shutil.copyfile(path, folder / path.name)
        for path in g.cheats():   # game.tsv names them, and the Android catalog refuses a profile without them
            copy = folder / path.relative_to(g.dir)
            copy.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, copy)
        append(folder / 'vk_prewarm_graphics.tsv', 'Static shader pairs, single-sample library parts only', added)
        append(folder / 'vk_prewarm_compute.tsv', 'Static base compute candidates', extra)
        with (folder / 'offline_inventory.tsv').open('w', encoding='utf-8') as f:
            for vs, fs in pairs:
                f.write(f'pair\t{vs}\t{fs}\n')
            for key in compute:
                f.write(f'compute\t{key}\n')
        made = game.Game(folder)   # both headers the Android build makes from it, before it takes its place
        game.header_one(made)
        game.seed_header(made)
        folder.rename(target)
    print(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('title', help='title ID or directory of a split game profile')
    parser.add_argument('--out', type=Path, help='create a separate profile under this directory (default dry run)')
    parser.add_argument('--pair-limit', type=int, default=256, help='maximum additional graphics library pairs')
    parser.add_argument('--compute-limit', type=int, default=32, help='maximum additional base compute keys')
    a = parser.parse_args()
    if min(a.compute_limit, a.pair_limit) < 0:
        parser.error('limits must be nonnegative')
    generate(game.load(a.title), a.out, a.compute_limit, a.pair_limit)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, struct.error, vk.Error) as e:
        sys.exit(f'[RED] {e}')
