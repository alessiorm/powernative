"""The embedded rewrite holds its current work until Prepare clears the request."""
import ast
import os
from pathlib import Path
import tempfile
import threading
import time
import unittest


class RewriteHold(unittest.TestCase):
    def test_waits_at_checkpoint_and_resumes(self):
        path = Path(__file__).resolve().parents[1] / "patch_nso.py"
        tree = ast.parse(path.read_text(encoding="utf-8"))
        # The rewriter executes on import, so run just its checkpoint against a synthetic hold.
        tree.body = [node for node in tree.body
                     if isinstance(node, ast.FunctionDef) and node.name == "wait_if_held"]
        with tempfile.TemporaryDirectory() as work:
            hold = Path(work) / "hold"
            hold.touch()
            scope = {"os": os, "time": time, "_rewrite_hold": str(hold)}
            exec(compile(tree, str(path), "exec"), scope)
            work_done = []
            worker = threading.Thread(target=lambda: (scope["wait_if_held"](), work_done.append(True)))
            worker.start()
            ack = hold.with_suffix(".ack")
            try:
                end = time.monotonic() + 3
                while not ack.exists() and time.monotonic() < end:
                    time.sleep(0.01)
                self.assertTrue(ack.exists())
                self.assertEqual(work_done, [])
            finally:
                hold.unlink()
                worker.join(timeout=3)
            self.assertEqual(work_done, [True])
            self.assertFalse(ack.exists())
