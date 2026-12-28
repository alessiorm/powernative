"""Log snapshots must stay comparable even when runs differ in length."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import prewarm_bench as bench

HEADER = """[dm] build: commit abc, profile 0100152000022000
[dm] [vk] driver: test
), driver ID 8, conformance 1.3.1.0, driver version 0x1234
"""
STATS = """[dm] [vk] prewarm graphics: 8 prepared, 5 ready at first use, 1 in progress, 10 distinct requests, 55.0 ms in lookups >=1 ms, 2 lookups >=16 ms
[dm] [vk] prewarm scheduling: 4 predicted picks, 1 cadence backoffs, 3 compute lookups >=16 ms
[dm] [nvn] pipelines up to frame 300: 10 graphics + 5 compute pipelines (0 failed, 0 compute)
"""


class Benchmark(unittest.TestCase):
    def test_scene_parts(self):
        line = "prewarm scene: 3 registered pairs tried in 243.5 ms\n"
        stats = STATS.rstrip() + ", prepared shader parts used 4/6\n"
        result = bench.compare(HEADER + STATS, HEADER + line + stats)
        self.assertNotIn("scene_pairs", result["before"])
        self.assertEqual(result["after"]["scene_pairs"], 3)
        self.assertEqual(result["after"]["scene_ms"], 243.5)
        self.assertEqual(result["after"]["parts_used"], 4)
        self.assertEqual(result["after"]["parts_built"], 6)

    def test_stall_intervals(self):
        startup = "audio underruns at replay frame 1: 4 since previous check, 0 slow lookups, preparation 0\n"
        hit = "pipeline stall frame 30: graphics 48.2 ms, unseen shaders, shaders a b, new libraries 0x6\n"
        late = "audio underruns at replay frame 31: 1 since previous check, 2 slow lookups, preparation 0\n"
        cs = "pipeline stall frame 345: compute 19.1 ms, exact record, shader a\n"
        _, frames = bench.samples(HEADER + startup + hit * 2 + late + STATS + cs + STATS.replace("frame 300", "frame 600"))
        self.assertEqual(frames[300]["logged_underruns"], 5)
        self.assertEqual(frames[300]["underruns_with_slow_lookups"], 1)
        self.assertEqual(frames[300]["logged_stalls"], {"graphics unseen shaders": {"count": 2, "ms": 96.4}})
        self.assertEqual(frames[600]["logged_stalls"]["compute exact record"]["ms"], 19.1)

    def test_pcm_continuity(self):
        line = "audio #1 PCM: 1/100 boundary jumps, 3/500 internal jumps, 1 repeated, 2 silent, 4 excluded\n"
        _, frames = bench.samples(HEADER + line + STATS + line + STATS.replace("frame 300", "frame 600"))
        self.assertEqual(frames[300]["boundary_jumps"], 1)
        self.assertEqual(frames[600]["boundary_samples"], 200)
        self.assertEqual(frames[600]["internal_jumps"], 6)
        self.assertEqual(frames[600]["internal_samples"], 1000)
        self.assertEqual(frames[600]["repeated_blocks"], 2)
        self.assertEqual(frames[600]["silent_blocks"], 4)
        self.assertEqual(frames[600]["excluded_blocks"], 8)
        self.assertNotIn("boundary_samples", bench.samples(HEADER + STATS)[1][300])

    def test_device_xruns(self):
        line = "audio #0: 2 AAudio xruns since previous report\n"
        result = bench.compare(HEADER + STATS, HEADER + line * 2 + STATS)
        self.assertNotIn("device_xruns", result["before"])
        self.assertEqual(result["after"]["device_xruns"], 4)
        self.assertIsNone(result["after"]["underruns"])

    def test_retirement(self):
        line = "graphics retirement: 70 retired, 32 demanded again, 4 large, 15 within 8 frames, 11 retired below reserve, 122.5 ms rebuilding\n"
        result = bench.compare(HEADER + STATS, HEADER + line + STATS)
        self.assertNotIn("rebuilds", result["before"])
        self.assertEqual(result["after"]["rebuilds"], 32)
        self.assertEqual(result["after"]["rebuild_ms"], 122.5)
        self.assertEqual(result["after"]["critical_rebuilds"], 11)

    def test_common_frame(self):
        audio = 'audio #0 device callbacks 2000: in these 2000, 3 underruns\n'
        before = HEADER + STATS + audio + STATS.replace('frame 300', 'frame 600')
        after = HEADER + audio + STATS
        result = bench.compare(before, after)
        self.assertEqual(result['frame'], 300)
        self.assertIsNone(result['before']['underruns'])
        self.assertEqual(result['after']['underruns'], 3)
        self.assertEqual(result['after']['slow_compute'], 3)
        self.assertEqual(result['before']['lookup_ms'], 55)
        self.assertIsNone(result['before']['hold_s'])

    def test_incomplete_or_unmatched(self):
        run = HEADER + STATS
        for other in (HEADER, run.replace('0x1234', '0x5678'), run.replace('0100', '0400'),
                      run.replace('prewarm scheduling', 'other'), run.replace('frame 300', 'frame 600')):
            with self.assertRaises(ValueError):
                bench.compare(run, other)
        with self.assertRaises(ValueError):
            bench.compare(run, run, 600)

    def test_memory(self):
        ram = 'MemAvailable: 100 kB\nMemAvailable: 4096 kB VmRSS: 5120 kB 3145728\nMemAvailable: 2048 kB VmRSS: 1024 kB\n'
        self.assertEqual(bench.memory(ram), dict(min_available=2, peak_rss=5, peak_kgsl=3))


if __name__ == '__main__':
    unittest.main()
