#!/usr/bin/env python3
"""Compare cumulative prewarm snapshots from two Android test runs at a common frame.

Pass repeated --pair BEFORE AFTER for a matrix. Each argument is a local log
or, with --device, a test-app log basename. Optional .ram siblings hold
MemAvailable, VmRSS and KGSL kernel bytes sampled over the whole run.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import time


def samples(log):
    """The host prints graphics and scheduling counters before the NVN frame marker."""
    profile = re.search(r'build: .*?profile ([0-9A-Fa-f]{16})', log)
    driver = re.search(r'driver ID (\d+), conformance [^,]+, driver version (0x[\da-fA-F]+)', log)
    if not profile or not driver:
        raise ValueError('missing profile or Vulkan driver')
    base = dict(profile=profile[1].upper(), driver=driver[1], version=driver[2])
    current = dict(hold_s=None, audio_callbacks=0, underruns=None, fps=None, gpu_p90_ms=None)
    snapshots = {}
    graphics = scheduling = None
    allocations = set()
    stalls = {}
    audio_checks = audio_with_stalls = 0
    for line in log.splitlines():
        if m := re.search(r'pipeline stall frame (\d+): (graphics|compute) ([\d.]+) ms, ([^,]+),', line):
            key = f'{m[2]} {m[4]}'
            n, ms = stalls.get(key, (0, 0))
            stalls[key] = (n + 1, ms + round(float(m[3]) * 10))
        elif m := re.search(r'audio underruns at replay frame (\d+): (\d+) since previous check, (\d+) slow lookups', line):
            audio_checks += int(m[2])
            if int(m[3]):
                audio_with_stalls += int(m[2])
            current.update(logged_underruns=audio_checks, underruns_with_slow_lookups=audio_with_stalls)
        elif m := re.search(r'prepare: the game goes on .*after ([\d.]+) s', line):
            current['hold_s'] = float(m[1])
        elif m := re.search(r'audio #\d+ PCM: (\d+)/(\d+) boundary jumps, (\d+)/(\d+) internal jumps, '
                            r'(\d+) repeated, (\d+) silent, (\d+) excluded', line):
            fields = ('boundary_jumps', 'boundary_samples', 'internal_jumps', 'internal_samples',
                      'repeated_blocks', 'silent_blocks', 'excluded_blocks')
            for key, value in zip(fields, m.groups()):
                current[key] = current.get(key, 0) + int(value)
        elif m := re.search(r'audio #\d+: (\d+) AAudio xruns since previous report', line):
            current['device_xruns'] = current.get('device_xruns', 0) + int(m[1])
        elif m := re.search(r'in these (\d+), (\d+) underruns', line):
            if not current['audio_callbacks']:
                current['first_audio_underruns'] = int(m[2])
            current['audio_callbacks'] += int(m[1])
            current['underruns'] = (current['underruns'] or 0) + int(m[2])
        elif m := re.search(r'pace up to frame (\d+) .*?; ([\d.]+) fps; GPU busy p50/p90 [\d.]+/([\d.]+)', line):
            current.update(pace_frame=int(m[1]), fps=float(m[2]), gpu_p90_ms=float(m[3]))
        elif m := re.search(r'pipeline allocation: .*? VS (\w+) FS (\w+) state (\w+)', line):
            current['large_samples'] = current.get('large_samples', 0) + 1
            allocations.add(m.groups())
            current['large_repeats'] = current['large_samples'] - len(allocations)
        elif m := re.search(r'graphics retirement: (\d+) retired, (\d+) demanded again, (\d+) large, (\d+) within 8 frames, (\d+) retired below reserve', line):
            current.update(retired=int(m[1]), rebuilds=int(m[2]), large_rebuilds=int(m[3]),
                           quick_rebuilds=int(m[4]), critical_rebuilds=int(m[5]))
            if timing := re.search(r'([\d.]+) ms rebuilding', line):
                current['rebuild_ms'] = float(timing[1])
        elif m := re.search(r'prewarm scene: (\d+) registered pairs tried in ([\d.]+) ms', line):
            current.update(scene_pairs=int(m[1]), scene_ms=float(m[2]))
        elif m := re.search(r'prewarm graphics: \d+ prepared, (\d+) ready at first use, \d+ in progress, (\d+) distinct requests, ([\d.]+) ms in lookups >=1 ms, (\d+) lookups', line):
            graphics = dict(ready=int(m[1]), requests=int(m[2]), lookup_ms=float(m[3]), slow_graphics=int(m[4]))
        elif m := re.search(r'prewarm scheduling: (\d+) predicted picks, .*?, (\d+) compute lookups', line):
            scheduling = dict(predicted=int(m[1]), slow_compute=int(m[2]))
        elif m := re.search(r'pipelines up to frame (\d+): (\d+) graphics .*?\((\d+) failed', line):
            if parts := re.search(r'prepared shader parts used (\d+)/(\d+)', line):
                current.update(parts_used=int(parts[1]), parts_built=int(parts[2]))
            if graphics and scheduling:
                if stalls:
                    current['logged_stalls'] = {k: dict(count=n, ms=ms / 10) for k, (n, ms) in stalls.items()}
                snapshots[int(m[1])] = dict(current, **graphics, **scheduling, builds=int(m[2]), failed=int(m[3]))
            graphics = scheduling = None
    return base, snapshots


def memory(text):
    result = {}
    for line in text.splitlines():
        if m := re.fullmatch(r'MemAvailable: (\d+) kB VmRSS: (\d+) kB(?: (\d+))?\s*', line):
            for name, value, scale, op in [('min_available', m[1], 1024, min), ('peak_rss', m[2], 1024, max),
                                             ('peak_kgsl', m[3], 1048576, max)]:
                if value:
                    mib = int(value) // scale
                    result[name] = op(result.get(name, mib), mib)
    return result


def compare(before, after, frame=None):
    a, left = samples(before)
    b, right = samples(after)
    if a != b:
        raise ValueError('profile or driver mismatch')
    common = left.keys() & right.keys()
    if not common or frame is not None and frame not in common:
        raise ValueError('no matching frame snapshot')
    frame = max(common) if frame is None else frame
    return dict(a, frame=frame, before=left[frame], after=right[frame])


def read(path, device):
    if not device:
        return path.read_text(errors='replace')
    if not re.fullmatch(r'[A-Za-z0-9_.-]+[.]log', str(path)):
        raise ValueError('expected a test-app log basename')
    package = 'dev.nxnative.android'
    name = f'/sdcard/Android/data/{package}/files/logs/{path}'
    return subprocess.check_output(['adb', 'exec-out', 'run-as', package, 'cat', name]).decode(errors='replace')


def record(output, timeout):
    """Observe the next test game process until it exits. No changes on the phone."""
    if output.suffix != '.ram' or timeout <= 0:
        raise ValueError('use a new .ram output and a positive timeout')
    deadline = time.monotonic() + timeout
    seen = None
    command = (
        'set -- $(pidof dev.nxnative.android:game); '
        'if [ "$#" = 1 ]; then echo "$1" $(grep MemAvailable /proc/meminfo) '
        '$(grep VmRSS /proc/$1/status 2>/dev/null) '
        '$(cat /sys/class/kgsl/kgsl/proc/$1/kernel 2>/dev/null); fi'
    )
    with output.open('x') as out:
        while time.monotonic() < deadline:
            row = subprocess.check_output(['adb', 'shell', command], text=True).strip()
            pid, _, data = row.partition(' ')
            if seen and pid != seen:
                break
            if pid:
                seen = pid
                print(data, file=out, flush=True)
            time.sleep(0.25)
    result = memory(output.read_text())
    if not result:
        raise ValueError('no game process memory samples')
    print(json.dumps(result, sort_keys=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--record-memory', type=Path, metavar='RUN.ram', help='sample one test-app game process over adb')
    parser.add_argument('--timeout', type=int, default=300, help='maximum monitor duration in seconds')
    mode.add_argument('--pair', nargs=2, type=Path, action='append', metavar=('BEFORE', 'AFTER'))
    parser.add_argument('--frame', type=int)
    parser.add_argument('--device', action='store_true')
    parser.add_argument('--max-extra-stalls', type=int, help='fail if additional slow graphics and compute lookups exceed this number')
    args = parser.parse_args()
    if args.record_memory:
        record(args.record_memory, args.timeout)
        return 0
    failed = False
    for pair in args.pair:
        result = compare(*(read(path, args.device) for path in pair), frame=args.frame)
        for side, path in zip(('before', 'after'), pair):
            ram = path.with_suffix('.ram')
            if not args.device and ram.is_file():
                result[side]['whole_run_mib'] = memory(ram.read_text())
        delta = sum(result['after'][k] - result['before'][k] for k in ('slow_graphics', 'slow_compute'))
        failed |= result['after']['failed'] > 0 or (args.max_extra_stalls is not None and delta > args.max_extra_stalls)
        print(json.dumps(dict(result, extra_stalls=delta), sort_keys=True))
    return int(failed)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
