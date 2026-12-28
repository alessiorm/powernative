#!/usr/bin/env python3
"""Merge Banana Native pipeline exports into build-specific Vulkan prewarm tables.

Pass one or more files or directories. Review with --out DIR or update the
checkout with --apply. Without either option this prints a dry run. A damaged
file, or a list from a build no profile has (a mod adds modules), is named and
skipped. The rest is still merged. A damaged file makes the exit code 1.
"""
import argparse
import collections
import math
import os
from pathlib import Path
import re
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'dm/games'), str(ROOT / 'dm/tools')]
import game
import vk_prewarm as vk


def observations(path):
    """Only numeric metadata is accepted. A file can contain several registered builds."""
    group = None
    if path.stat().st_size > 16 << 20:
        raise ValueError(f'{path}: export exceeds 16 MiB')
    with path.open(encoding='ascii') as f:
        for i, line in enumerate(f, 1):
            if line.startswith('#') or not line.strip():
                continue
            fields = line.rstrip('\r\n').split('\t')
            if fields[0] == f'BNP{vk.RECIPE_VERSION}' and len(fields) >= 4:
                _, title, layout, *ids = fields
                if not re.fullmatch('[0-9A-F]{16}', title) or layout != f'{vk.RECIPE_LAYOUT:08x}':
                    raise ValueError(f'{path}:{i}: unsupported title or layout')
                if not all(re.fullmatch(r'(?:main|sdk|subsdk[0-9]{1,2}|rtld)=[a-f0-9]{32}', m) for m in ids):
                    raise ValueError(f'{path}:{i}: invalid module')
                modules = dict(m.split('=') for m in ids)
                if len(modules) != len(ids) or 'main' not in modules:
                    raise ValueError(f'{path}:{i}: duplicate module or missing main')
                modules.pop('rtld', None)
                group = title, tuple(sorted(modules.items()))
                continue
            if group is None or fields[0] != 'draw' or len(fields) != 7:
                raise ValueError(f'{path}:{i}: expected a build header or draw')
            _, vs, fs, state, first, build, wait = fields
            if not (all(re.fullmatch('[0-9a-f]{16}', k) and int(k, 16) for k in (vs, fs))
                    and re.fullmatch('(?:[0-9a-f]{2}){42,212}', state)
                    and all(re.fullmatch('[0-9]{1,10}', x) and int(x) < 2**32 for x in (first, build, wait))):
                raise ValueError(f'{path}:{i}: invalid draw')
            body = bytes.fromhex(state).ljust(212, b'\0')
            yield group, (vs, fs, body), (int(wait), int(build), -int(first))


def portable(body):
    """Refuse invalid enums and state the current recipe format cannot reproduce."""
    if body[40] > 8 or body[49] > 4 or body[41] not in (1, 2, 4, 8) or body[42] > 9 or body[44] > 1 or body[48] > 1:
        return False
    if any(n > 184 for n in struct.unpack_from('<10I', body)):
        return False
    for start in range(144, 208, 8):
        if any(v > limit for v, limit in zip(body[start:start+8], (1, 18, 18, 4, 18, 18, 4, 15))):
            return False
    return not any(body[208:])


def merge(profile, version, rows, minimum, limit):
    """Round-trip new states using the same codec as game.py seed. Preserve old rows and order."""
    existing = profile.table('vk_prewarm.tsv')
    old, text, states = b'', '', {}
    if existing.exists():
        modules, data = vk.recipe_list(profile, existing)
        if modules != {k: v for k, v in profile.builds()[version].items() if k != 'display'}:
            raise ValueError(f'{profile.id}: existing recipes belong to another build')
        old = data[vk.HDR2.size:]
        text = existing.read_text(encoding='utf-8')
        for line in text.splitlines():
            if line.startswith('state\t'):
                _, number, *fields = line.split('\t')
                states[vk.recipe_state(fields)] = number
    known = set()
    if old:
        known = {rec for rec, _ in vk.parse(data)[2]}
    stages = vk.recipe_keys(profile.table('shader_map.tsv'))
    accepted = []
    for (vs, fs, body), (wait, build, first) in sorted(rows.items(), key=lambda item: (item[1], item[0]), reverse=True):
        if min(wait, build) < minimum or not portable(body):
            continue
        if stages.get(vs) != 'vertex' or stages.get(fs) != 'pixel':
            continue
        fields = []
        for field, (offset, fmt) in vk.STATE_FIELDS.items():
            value, = struct.unpack_from('<' + fmt, body, offset)
            if value:
                fields.append(f'{field}={value}')
        if vk.recipe_state(fields) != body:
            continue
        rec = vk.REC.pack(0, 0, 0, 0, 212, int(vs, 16), int(fs, 16), 0, 0, 0) + body + bytes(4)
        if rec in known:
            continue
        accepted.append((vs, fs, body, fields, rec))
        if len(accepted) == limit:
            break
    if not accepted:
        return None
    if not text:
        ids = [f'{k}={v}' for k, v in profile.builds()[version].items() if k != 'display']
        text = vk.RECIPE_HEADER + '\n' + '\t'.join(['build', version, *ids]) + '\n'
    lines = [text.rstrip(), '# Measured Android pipeline requests, in descending order of observed wait.']
    numbers = set(states.values())
    for vs, fs, body, fields, _ in accepted:
        if body not in states:
            number = str(len(numbers) + 1)
            while number in numbers:
                number = str(int(number) + 1)
            numbers.add(number)
            states[body] = number
            lines.append('\t'.join(['state', number, *fields]))
        lines.append('\t'.join(['draw', states[body], vs, fs, f'wait_us={rows[vs, fs, body][0]}']))
    return '\n'.join(lines) + '\n', old + b''.join(r[-1] for r in accepted), len(accepted)


def write(profile, result, destination):
    text, expected, _ = result
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as f:
        tmp = Path(f.name)
    try:
        tmp.write_text(text, encoding='utf-8')
        if vk.recipe_list(profile, tmp)[1][vk.HDR2.size:] != expected:
            raise ValueError('compiled pipeline records changed')
        tmp.chmod(0o644)
        os.replace(tmp, destination)
    finally:
        tmp.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paths', type=Path, nargs='+')
    parser.add_argument('--min-ms', type=float, default=16)
    parser.add_argument('--limit', type=int, default=256, help='maximum new draws per profile')
    parser.add_argument('--game', help='restrict to one title ID')
    parser.add_argument('--build', help='restrict to one build row, e.g. v983040')
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--out', type=Path)
    modes.add_argument('--apply', action='store_true')
    a = parser.parse_args(argv)
    if not math.isfinite(a.min_ms) or a.min_ms < 0 or a.limit < 1:
        parser.error('expected a finite nonnegative threshold and positive limit')
    minimum = a.min_ms * 1000
    groups, sources, damaged = collections.defaultdict(dict), collections.defaultdict(set), 0
    for path in a.paths:
        for file in sorted(path.rglob('*-pipelines*.txt')) if path.is_dir() else [path]:
            try:
                found = list(observations(file))   # the whole file first: none of a damaged one is used
            except (OSError, ValueError) as e:
                print(f'[RED] skipped a damaged file: {e if str(file) in str(e) else f"{file}: {e}"}', file=sys.stderr)
                damaged += 1
                continue
            for group, key, observation in found:
                if a.game and a.game.upper() != group[0]:
                    continue
                rows = groups[group]
                # Compare complete observations. A longer wait on a quick build
                # must not suppress a qualifying sample from another run.
                previous = rows.get(key)
                if previous is None or (min(observation[:2]) >= minimum and
                                        (min(previous[:2]) < minimum or observation > previous)):
                    rows[key] = observation
                sources[group].add(str(file))
    if not groups:
        raise ValueError('no matching pipeline observations')
    profiles = {p.id: p for p in game.all_games()}
    plans = {}
    for (title, modules), rows in sorted(groups.items()):
        files = ', '.join(sorted(sources[title, modules]))
        g = profiles.get(title)
        if not g or not g.table('shader_map.tsv').is_file():
            print(f'{title}: skipped, no profile or shader map: {files}', file=sys.stderr)
            continue
        versions = [v for v, m in g.builds().items() if {k: x for k, x in m.items() if k != 'display'} == dict(modules)]
        if a.build:
            if a.build not in versions:
                continue
            versions = [a.build]
        if len(versions) != 1:
            print(f'{title}: skipped, unknown or ambiguous module IDs (an unregistered build, or a mod): {files}', file=sys.stderr)
            continue
        if title in plans:
            raise ValueError(f'{title}: specify one version with --build')
        result = merge(g, versions[0], rows, minimum, a.limit)
        plans[title] = g, result
        print(f'{title} {versions[0]}: {len(rows)} distinct observations, {result[2] if result else 0} new eligible draws')
    if not plans:
        raise ValueError('no matching build')
    for title, (profile, result) in plans.items():
        if result and (a.apply or a.out):
            dest = profile.table('vk_prewarm.tsv') if a.apply else a.out / title / 'vk_prewarm.tsv'
            write(profile, result, dest)
            print(dest)
    return 1 if damaged else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, vk.Error) as e:
        sys.exit(f'[RED] {e}')
