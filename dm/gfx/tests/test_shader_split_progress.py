"""shader_split.py's progress lines: the jobs are counted as they finish, in any order, while the results keep the job order."""
import concurrent.futures as cf
import contextlib
import io
from pathlib import Path
import sys
import threading
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import shader_split as split


class PooledProgressTests(unittest.TestCase):
    def test_a_slow_first_job_does_not_hold_the_count(self):
        release = threading.Event()
        def scan(job):   # job 0 is a large archive range: it finishes only after the others
            if job == 0 and not release.wait(10): raise TimeoutError('progress did not report the other 19 jobs')
            return job
        class Output(io.StringIO):
            def write(self, text):
                n = super().write(text)
                if text == 'progress: 19/20': release.set()
                return n
        lines = Output()
        with mock.patch.object(split, 'scan_file', scan), cf.ThreadPoolExecutor(4) as ex, contextlib.redirect_stdout(lines):
            try: results = split.pooled(ex, list(range(20)), 20)
            finally: release.set()   # unblock the worker before the executor joins it if the scan fails
        self.assertEqual(results, list(range(20)))   # the job order, as pool.map gave it
        counts = [l for l in lines.getvalue().split('\n') if l.startswith('progress: ')]
        self.assertIn('progress: 19/20', counts)
        self.assertEqual(counts[-1], 'progress: 20/20')

    def test_batches_and_an_offset_count_every_job_once(self):
        lines = io.StringIO()
        with mock.patch.object(split, 'scan_file', lambda job: job * 2), cf.ThreadPoolExecutor(3) as ex, contextlib.redirect_stdout(lines):
            results = split.pooled(ex, list(range(37)), 40, start=3, chunk=16)
        self.assertEqual(results, [j * 2 for j in range(37)])
        self.assertEqual(lines.getvalue().split('\n')[-2], 'progress: 40/40')   # the 3 jobs before, then all 37 of these

    def most_held(self, reused, size, hold):
        """The most finished batches kept back while the first is slow, of 200 jobs with results of size bytes"""
        release = threading.Event()
        class Reuse:
            entry = staticmethod(lambda job: job)
            load = staticmethod(lambda entry, rel: b'kept' if reused and entry[0] else None)
            save = staticmethod(lambda entry, result: None)
        def scan(job):
            if job[0] == 0: release.wait(2)
            return bytes(size)
        jobs = [(i, str(i)) for i in range(200)]
        with mock.patch.object(split, 'scan_file', scan), mock.patch.object(split, 'HOLD', hold), cf.ThreadPoolExecutor(4) as ex, contextlib.redirect_stdout(io.StringIO()):
            loaded = []
            real = Reuse.load; Reuse.load = staticmethod(lambda entry, rel: (loaded.append(entry[0]), real(entry, rel))[1])
            it = split.pooled_results(ex, jobs, 200, reuse=Reuse); timer = threading.Timer(0.7, release.set); timer.start()
            next(it); most = len(loaded); rest = list(it)
        self.assertEqual(len(rest), 199)
        return most

    def test_what_waits_for_a_slow_first_job_is_bounded(self):
        self.assertEqual(self.most_held(False, 10, 1 << 20), 200)   # small results: every other job is done meanwhile
        self.assertLess(self.most_held(False, 100_000, 1 << 20), 40)   # 1 MiB of them, and the two batches per worker that are out
        self.assertLess(self.most_held(True, 0, 1 << 20), 20)   # results of an earlier run are not all read at once


if __name__ == '__main__':
    unittest.main()
