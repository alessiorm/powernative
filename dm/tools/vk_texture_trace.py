#!/usr/bin/env python3
"""Compare DM_VK_BIND_FRAMES observations without assuming a stable texture ID."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import sys

FRAME = re.compile(r'texture trace frame (\d+)(.*)')
BIND = re.compile(r' stage (\d+) shader ([0-9a-f]+) binding (\d+\[\d+\]) '
                  r'(sampled|storage) tid (-?\d+) serial (\d+) (\d+x\d+x\d+)')


def transitions(lines):
    last = None
    prior = {}
    observed = False
    for line in lines:
        match = FRAME.search(line.rstrip())
        if not match:
            continue
        frame, detail = int(match[1]), match[2]
        if not detail:
            if last is not None:
                yield from changes(previous, prior, last, current)
                previous, prior = last, current
            else:
                previous = None
            last, current = frame, defaultdict(set)
            observed = True
        elif frame != last:
            raise ValueError(f'missing texture trace header at frame {frame}')
        elif detail == ' truncated':
            current = None
            yield dict(frame=frame, truncated=True)
        elif item := BIND.fullmatch(detail):
            if current is not None:
                stage, key, slot, kind, tid, serial, shape = item.groups()
                current[(stage, key, slot, kind)].add((int(tid), int(serial), shape))
        else:
            raise ValueError(f'incomplete texture binding at frame {frame}')
    if not observed:
        raise ValueError('no texture trace frames found')
    yield from changes(previous, prior, last, current)


def changes(previous, prior, frame, current):
    if current is None:
        return
    if previous is None or prior is None or frame != previous + 1:
        yield dict(frame=frame, baseline=True, bindings=len(current))
        prior = {}
    for slot in sorted(set(prior) | set(current)):
        before, after = sorted(prior.get(slot, ())), sorted(current.get(slot, ()))
        if before != after:
            stage, shader, binding, kind = slot
            yield dict(frame=frame, stage=int(stage), shader=shader, binding=binding,
                       kind=kind, before=before, after=after)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path, help='Android log, or - for stdin')
    args = parser.parse_args()
    try:
        stream = sys.stdin if str(args.log) == '-' else args.log.open(errors='replace')
        with stream:
            for event in transitions(stream):
                print(json.dumps(event, sort_keys=True))
    except (OSError, ValueError) as error:
        parser.error(str(error))
