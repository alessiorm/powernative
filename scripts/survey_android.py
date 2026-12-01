#!/usr/bin/env python3
"""Generate a provisional profile from an existing dump without building a host."""

import argparse
import re
import sys
from pathlib import Path

import pack_dump

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / 'dm/games'))
import profile_guess
from build_ipa_from_nsp import write_profile


def survey(dump, name, work=None, expected_title=None):
    app, updates, dlc = pack_dump.scan(dump)
    title = f'{app:016X}'
    if expected_title and title != expected_title:
        raise ValueError(f'the dump now identifies itself as {title}')
    work = work or dump.parent / f'{title}-work' / 'survey'
    if work.resolve().is_relative_to(REPO):
        raise ValueError('write the survey beside the dump, outside the repository')
    version = max(updates, default=0)
    exefs, romfs = (pack_dump.version_part(dump, updates, version, p) for p in ('exefs', 'romfs'))
    if not profile_guess.aarch64(exefs / 'main.npdm'):
        raise ValueError('the dump uses a 32-bit ARM program')
    facts = profile_guess.facts_of(exefs, romfs)
    name = re.sub(r'\s+', ' ', name or dump.stem).strip() or title
    work.mkdir(parents=True, exist_ok=True)
    report = work / 'survey.md'
    hooks = REPO / 'dm/tools/provisional_host_hooks.txt'
    write_profile(work / 'profile' / title, app, {
        'F': facts, 'name': name, 'version': str(version), 'display': '?', 'survey': report.name,
    }, set(hooks.read_text(encoding='utf-8').splitlines()) if hooks.is_file() else None)
    mods = facts['mods']
    lines = [f'# {name} ({title})', '', f'- Version {version}', f'- DLC packages {len(dlc)}',
             f'- RomFS files {facts["romfs"]["n"]}', '', '| Module | Build ID | Role |', '|---|---|---|']
    lines.extend(f'| {key} | {module["bid"]} | {module["kind"]} |' for key, module in mods.items())
    lines.extend(('', 'The provisional profile uses static guesses. A profile-specific Android host must be built and tested.'))
    pending = report.with_suffix('.partial')
    pending.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    pending.replace(report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dump', type=Path)
    parser.add_argument('--name')
    parser.add_argument('--out', type=Path)
    parser.add_argument('--title', help='check that the dump still has this title ID')
    args = parser.parse_args()
    try:
        print(survey(args.dump.resolve(), args.name, args.out, args.title))
    except (OSError, ValueError, pack_dump.Error) as exc:
        parser.exit(1, f'[RED] {exc}\n')


if __name__ == '__main__':
    main()
