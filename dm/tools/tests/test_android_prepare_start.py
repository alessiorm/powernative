"""The start of a Prepare when Android asks for the notification permission (Ondevice.startService): the start is sent before the question, which is asked later,
and sent again once the answer comes or the launcher is back if the service has not taken the job (Ondevice.startAgain); a question the launcher's pause dropped
before it was asked is asked on resume. Every job whose start was sent stays outstanding until the service shows that it has it (its job file saved after the start),
in a file that a launcher made again reads (Ondevice.StartAwaited), or until it was sent again StartAwaited.MAX_SENT times. Two starts across the answer (yes or no: the
same code), a recreated launcher, a lost last start, a launcher's copy of the job older than its file and that limit are run on the JVM with a fake job state. Reads
the sources."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
MAIN = REPO / 'android/app/src/main/java/dev/nxnative/android'
OD = REPO / 'android/app/src/ondevice/java/dev/nxnative/android'


class PrepareFlowJvm(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs a JDK')
    def test_plan_and_play(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'PrepareFlowTest.java'
            src.write_text("""
package dev.nxnative.android;

class PrepareFlowTest {
    public static void main(String[] args) {
        // A player building shaders from an older pack. Reuse matching code, leave
        // unknown code alone unless explicitly asked, and keep automatic deltas small.
        assert PrepareFlow.rewrite(false, false, false, true, false);
        assert !PrepareFlow.rewrite(false, true, false, true, false);
        assert !PrepareFlow.rewrite(false, null, false, true, false);
        assert PrepareFlow.rewrite(false, null, true, true, false);
        assert !PrepareFlow.rewrite(false, false, false, true, true);
        assert !PrepareFlow.rewrite(false, false, false, false, false);
        assert PrepareFlow.rewrite(true, null, false, false, false);

        PrepareFlow<String> flow = new PrepareFlow<>();
        flow.follow("a@1", "play");
        flow.observing("a@1");
        assert "play".equals(flow.finish("a@1", true));
        assert flow.finish("a@1", true) == null;
        flow.follow("a@1", null);
        assert flow.finish("a@1", true) == null;
        flow.follow("a@1", "play");
        assert flow.finish("a@2", true) == null;
        assert flow.finish("a@1", true) == null;
        flow.follow("a@1", "play");
        assert flow.finish("a@1", false) == null;
        assert flow.finish("a@1", true) == null;
        flow.follow("a@1", "play");
        flow.observing("b@1");
        assert flow.finish("a@1", true) == null;
        flow.follow("a@1", "play");
        flow.cancel();
        assert flow.finish("a@1", true) == null;
    }
}
""", encoding='utf-8')
            subprocess.run(['javac', '-d', tmp, str(OD / 'PrepareFlow.java'), str(src)], check=True)
            subprocess.run(['java', '-ea', '-cp', tmp, 'dev.nxnative.android.PrepareFlowTest'], check=True)


class PrepareStart(unittest.TestCase):
    def test_the_start_comes_before_the_notification_question(self):
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        start = od[od.index('void startService(Job j) {'):od.index('private final Runnable ask = ')]
        self.assertLess(start.index('a.startForegroundService(startIntent(j.file.getPath()));'), start.index('askNotify();'), 'the start is sent first')
        self.assertNotIn('requestPermissions(', start)
        self.assertIn('awaited.add(j.file.getPath(), sentKey);', start)
        self.assertLess(start.index('StartAwaited.keyNow(j.file.getPath(), Panel::fileKey, j.state(), j.updated())'), start.index('a.startForegroundService('),
                        'the key is read from the job file just before the start: not from the launcher\'s copy of the job, and not after the service may have saved it')
        self.assertIn('Job n = Job.read(new File(path)); return StartAwaited.key(n.state(), n.updated());', od[od.index('private static String fileKey(String path) {'):])
        ask = od[od.index('private void askNotify() {'):od.index('private Intent startIntent(String path)')]
        self.assertIn('h.postDelayed(ask, ', ask, 'the question is asked later, not in the same tick')
        self.assertIn('h.removeCallbacks(ask);', ask, 'never two questions')
        self.assertIn('private final Runnable ask = this::askNow;', od)
        self.assertRegex(od, r'void askNow\(\) \{ askPending = false;[^\n]*a\.requestPermissions\(')

    def test_a_question_pause_dropped_is_asked_on_resume(self):   # pause() empties the handler
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        self.assertIn('h.removeCallbacksAndMessages(null);', od[od.index('void pause() {'):])
        self.assertRegex(od, r'void resume\(\) \{[^}]*if \(askPending\) askNotify\(\);')

    def test_the_start_is_sent_again_if_the_job_did_not_start(self):
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        again = od[od.index('void startAgain(String why) {'):]
        again = again[:again.index('\n        }\n')]
        self.assertIn('awaited.again(', again, 'every outstanding job, not only the last one')
        self.assertIn('!k.equals(e.getValue())', start_awaited(od), 'a job whose file the service saved since the start is not started again')
        self.assertNotIn('"queued"', start_awaited(od), 'a state saved before the start is no sign that the service has the job')
        self.assertRegex(od, r'void resume\(\) \{[^}]*startAgain\("[^"]+"\);', 'the launcher back (also a launcher made again): sent again, kept until taken')
        self.assertIn('awaited = new StartAwaited(new File(a.getFilesDir(), ', od, 'kept on disk, not in the activity')
        self.assertIn('Ondevice.permissionResult(this, request);', (MAIN / 'MainActivity.java').read_text(encoding='utf-8'))

    def test_the_answer_sends_again_and_keeps_the_job_until_the_service_has_it(self):
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        self.assertRegex(od, r'static void permissionResult\(MainActivity a, int request\) \{[^\n]*panel\.startAgain\("[^"]+"\); \}', 'the answer, yes or no, sends again like a resume')
        again = od[od.index('void startAgain(String why) {'):]
        again = again[:again.index('\n        }\n')]
        self.assertNotIn('drop(', again, 'a start sent at the answer is not dropped before the service has it')
        self.assertNotIn('void drop(', start_awaited(od))
        ps = (OD / 'PackService.java').read_text(encoding='utf-8')
        self.assertIn('!pending.contains(requested.file.getAbsolutePath())', ps, 'the service takes a start it has queued already only once')
        self.assertRegex(ps, r'requested\.state\("queued", null, null\);\s*try \{\s*requested\.save\(\);', 'the sign: the service saves the job file when it takes a start')


def start_awaited(od):
    """Ondevice.StartAwaited's source, from its first line to its closing brace"""
    i = od.index('    static final class StartAwaited {')
    depth = 0
    for k in range(od.index('{', i), len(od)):
        depth += {'{': 1, '}': -1}.get(od[k], 0)
        if depth == 0:
            return od[i:k + 1]
    raise AssertionError('StartAwaited has no end')


LOG = '''package android.util;
public final class Log { public static int w(String t, String m) { return 0; } public static int w(String t, String m, Throwable e) { return 0; } }
'''
DRIVER = '''package dev.nxnative.android;
import java.io.File;
import java.util.*;
public final class Driver {
    static int n;
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); n++; }
    static Map<String, String> job = new HashMap<>();   // the fake job files: path -> key(state, updated); absent = gone
    static long clock = 1000;
    static File dir, store;
    static void save(String path, String state) { job.put(path, Holder.StartAwaited.key(state, ++clock)); }   // Job.save: a new save time each time
    static void sent(Holder.StartAwaited w, String path) { sent(w, path, job.get(path)); }
    static void sent(Holder.StartAwaited w, String path, String copy) {   // Panel.startService: copy = the launcher's copy of the job (its key), the job file read just before the start
        w.add(path, Holder.StartAwaited.keyNow(path, job::get, copy.substring(0, copy.indexOf('\\t')), Long.parseLong(copy.substring(copy.indexOf('\\t') + 1))));
    }
    static Map<String, String> again(Holder.StartAwaited w) { return w.again(job::get); }   // Panel.startAgain: a resume or the answer
    static String path(String name) { return new File(dir, name + "/job.json").getPath(); }
    static Holder.StartAwaited two(String a, String b) {   // Prepare A, then Prepare B before the notification question's answer; both starts lost
        Holder.StartAwaited w = new Holder.StartAwaited(store);
        save(a, "pending"); sent(w, a);
        save(b, "pending"); sent(w, b);
        return w;
    }
    public static void main(String[] args) throws Exception {
        dir = new File(args[0]);
        store = new File(dir, "prepare_start_awaited.tsv");
        String a = path("a"), b = path("b");
        switch (args[1]) {
        case "recreated": {   // the answer (yes or no: the same code), a launcher made again, the service takes B, then A
            Holder.StartAwaited w = two(a, b);
            check(again(w).keySet().equals(new LinkedHashSet<>(List.of(a, b))), "the answer: A and B both sent again, B did not replace A");
            check(again(w).size() == 2, "and again on the next resume, until the service takes them");
            w = new Holder.StartAwaited(store);
            check(w.paths().equals(new LinkedHashSet<>(List.of(a, b))), "a launcher made again still has A and B");
            check(again(w).size() == 2, "and sends both again");
            save(b, "queued");
            check(again(w).keySet().equals(Set.of(a)), "B taken: only A sent again");
            check(new Holder.StartAwaited(store).paths().equals(Set.of(a)), "B dropped on disk too");
            save(a, "running");
            check(again(w).isEmpty() && !store.exists(), "A taken: nothing outstanding, no file");
            break;
        }
        case "moved_on": {   // a job saved again in the same state (Retry of a failed job that fails again, a pause), done, gone: dropped
            Holder.StartAwaited w = new Holder.StartAwaited(store);
            String c = path("c"), d = path("d"), e = path("e"), f = path("f");
            save(c, "failed"); save(d, "paused"); save(e, "pending"); save(f, "pending");
            sent(w, c); sent(w, d); sent(w, e); sent(w, f); sent(w, e);
            check(w.paths().size() == 4, "one entry a job");
            check(again(w).size() == 4, "all four still as they were");
            save(c, "failed"); save(d, "paused"); save(e, "done"); job.remove(f);
            check(again(w).isEmpty() && new Holder.StartAwaited(store).paths().isEmpty(), "saved again (failed, paused), done, gone: dropped");
            break;
        }
        case "lost_after_answer": {   // the answer's starts are lost (the service never got them): sent again on the next resume, dropped only when the service has them
            Holder.StartAwaited w = two(a, b);
            check(again(w).keySet().equals(new LinkedHashSet<>(List.of(a, b))), "the answer: both sent again");
            check(w.paths().equals(new LinkedHashSet<>(List.of(a, b))) && store.exists(), "after the answer both are still outstanding");
            w = new Holder.StartAwaited(store);   // the launcher made again between the answer and the resume
            check(again(w).keySet().equals(new LinkedHashSet<>(List.of(a, b))), "the next resume sends both again");
            save(a, "queued");   // the service took A: its job file says queued
            check(again(w).keySet().equals(Set.of(b)), "A taken: done with, B still sent");
            save(b, "running");   // the service took B
            check(again(w).isEmpty() && !store.exists(), "B taken too: nothing outstanding, no file");
            check(new Holder.StartAwaited(store).paths().isEmpty(), "a launcher made again: nothing outstanding");
            break;
        }
        case "queued_before": {   // the job file says queued or running from an earlier start (the service may have stopped since): no sign, sent again until a new save
            Holder.StartAwaited w = new Holder.StartAwaited(store);
            save(a, "queued"); save(b, "running"); sent(w, a); sent(w, b);
            check(again(w).keySet().equals(new LinkedHashSet<>(List.of(a, b))), "an old queued or running state: both sent again");
            save(a, "queued"); save(b, "running");   // the service saved them after the start
            check(again(w).isEmpty() && !store.exists(), "saved after the start: nothing outstanding, no file");
            break;
        }
        case "stale_copy": {   // the launcher's copy of the job is older than its file (a progress save the launcher was not told of), and the start is lost
            Holder.StartAwaited w = new Holder.StartAwaited(store);
            save(a, "running");
            String copy = job.get(a);   // the copy the launcher has
            save(a, "running");   // the service saved progress again, then stopped
            sent(w, a, copy);   // Resume: the start is lost while the question is up
            check(again(w).keySet().equals(Set.of(a)), "the answer sends A again: its file has not changed since the start");
            check(new Holder.StartAwaited(store).paths().equals(Set.of(a)), "A is still outstanding on disk");
            save(a, "queued");   // the service took A
            check(again(w).isEmpty() && !store.exists(), "A taken: nothing outstanding, no file");
            String gone = path("gone");
            check(Holder.StartAwaited.keyNow(gone, job::get, "pending", 7).equals(Holder.StartAwaited.key("pending", 7)), "a job file that cannot be read: the copy's key");
            break;
        }
        case "limit": {   // a service that never takes the start: sent again at most MAX_SENT times, the count kept across a launcher made again
            Holder.StartAwaited w = two(a, b);
            int max = Holder.StartAwaited.MAX_SENT, sends = 0;
            check(max >= 2 && max <= 10, "a small limit");
            for (int i = 0; i < max + 3; i++) {
                if (again(w).containsKey(a)) sends++;
                w = new Holder.StartAwaited(store);   // also each time a launcher made again
            }
            check(sends == max, "A sent again exactly MAX_SENT times: " + sends);
            check(w.paths().isEmpty() && !store.exists(), "then dropped, B too, no file");
            save(a, "pending"); sent(w, a);
            check(w.sent(a) == 0 && again(w).containsKey(a) && w.sent(a) == 1, "a new start of the job counts from 0");
            break;
        }
        case "older_file": {   // the file of the app before the count: state, save time, path; read with no sends counted
            save(a, "pending");
            String k = job.get(a);
            java.nio.file.Files.write(store.toPath(), (k + "\\t" + a + "\\n").getBytes(java.nio.charset.StandardCharsets.UTF_8));
            Holder.StartAwaited w = new Holder.StartAwaited(store);
            check(w.paths().equals(Set.of(a)) && w.sent(a) == 0, "an older file: the job, 0 sends");
            check(again(w).containsKey(a) && new Holder.StartAwaited(store).sent(a) == 1, "sent again and counted");
            break;
        }
        default: throw new IllegalArgumentException(args[1]);
        }
        System.out.println("ok " + n);
    }
}
'''


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class StartAwaitedJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        imports = ''.join(l + '\n' for l in re.findall(r'^import java\.[\w.]+;$', od, re.M))
        cls.tmp = tempfile.TemporaryDirectory()
        d = cls.d = Path(cls.tmp.name)
        (d / 'src/android/util').mkdir(parents=True)
        (d / 'src/android/util/Log.java').write_text(LOG, encoding='utf-8')
        (d / 'src/Holder.java').write_text('package dev.nxnative.android;\n' + imports + 'final class Holder {\n' + start_awaited(od) + '\n}\n', encoding='utf-8')
        (d / 'src/Driver.java').write_text(DRIVER, encoding='utf-8')
        cls.javac = subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', str(d / 'classes'), str(d / 'src/android/util/Log.java'), str(d / 'src/Holder.java'), str(d / 'src/Driver.java')],
                                   capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_case(self, case):
        self.assertEqual(self.javac.returncode, 0, self.javac.stdout + self.javac.stderr)
        run = self.d / ('run_' + case)
        run.mkdir()
        r = subprocess.run(['java', '-cp', str(self.d / 'classes'), 'dev.nxnative.android.Driver', str(run), case], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertTrue(r.stdout.startswith('ok '), r.stdout)

    def test_two_starts_across_the_answer_and_a_launcher_made_again(self):
        self.run_case('recreated')

    def test_a_job_that_moved_on_is_dropped(self):
        self.run_case('moved_on')

    def test_a_start_lost_after_the_answer_is_sent_again_until_the_service_has_it(self):
        self.run_case('lost_after_answer')

    def test_a_state_saved_before_the_start_is_no_sign(self):
        self.run_case('queued_before')

    def test_a_launchers_copy_older_than_the_job_file_does_not_end_a_lost_start(self):
        self.run_case('stale_copy')

    def test_a_start_the_service_never_takes_is_sent_again_a_limited_number_of_times(self):
        self.run_case('limit')

    def test_the_file_of_an_older_app_is_read(self):
        self.run_case('older_file')


if __name__ == '__main__':
    unittest.main()
