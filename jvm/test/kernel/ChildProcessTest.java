package kernel;

import static kernel.support.KT.*;

import eco.kernel.eco.ChildProcess;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.io.Posix;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Task;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.nio.charset.StandardCharsets;
import kernel.support.KT;

/**
 * The ChildProcess {@code run} kernel (eco.kernel.eco.ChildProcess, eco.kernel.io.proc; WP K): output
 * collection, exit codes, start failures (RunErr kind 0 with the errno name), the output limit, the
 * runDuration limit, a run killed with {@code Process.kill}, environment and working directory. With
 * {@link Posix} available (the JVM run with {@code --enable-native-access=ALL-UNNAMED}) a death by signal
 * is exit code -1 as natively; without it (ProcessBuilder) it is 128+n, which is checked instead.
 */
public final class ChildProcessTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private ChildProcessTest() {}

    private static Object[] run(Object task) {
        Object[] out = new Object[2];
        Task t = Task.onError(fn1(e -> {
            out[0] = "err";
            out[1] = e;
            return Task.succeed(Empty.INSTANCE);
        }), Task.andThen(fn1(v -> {
            out[0] = "ok";
            out[1] = v;
            return Task.succeed(Empty.INSTANCE);
        }), task));
        EventLoop.rawSpawn(t);
        EventLoop.runEventLoop();
        return out;
    }

    private static String text(Object bytes) {
        return new String(ElmBytes.toByteArray(bytes), StandardCharsets.UTF_8);
    }

    /** {@code run} with the default shell, inherited cwd and env. */
    private static Object sh(String line, long maxBytes, long runMs) {
        return ChildProcess.run(es(line), Empty.INSTANCE, Shapes.tuple2(1L, Empty.INSTANCE),
                Shapes.tuple2(Boolean.TRUE, Empty.INSTANCE), Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(maxBytes, runMs));
    }

    /** "ok out|err" or "err kind code exit out|err". */
    private static String describe(Object[] r) {
        if ("ok".equals(r[0])) {
            Tuple2 o = (Tuple2) r[1];
            return "ok " + text(o.get(0)) + "|" + text(o.get(1));
        }
        Tuple3 e = (Tuple3) r[1];
        Tuple3 inner = (Tuple3) e.get(2);
        return "err " + e.get(0) + " " + Rt.str(e.get(1)) + " " + inner.get(0) + " " + text(inner.get(1)) + "|" + text(inner.get(2));
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("ChildProcessTest");
        EventLoop.reset();
        t.eq("echo", "ok hi\n|", describe(run(sh("echo hi", 0, 0))));
        t.eq("both", "ok out\n|err\n", describe(run(sh("echo out; echo err >&2", 0, 0))));
        t.eq("exit 3", "err 1  3 x\n|", describe(run(sh("echo x; exit 3", 0, 0))));
        t.eq("not found in shell", "err 1  127 |",
                describe(run(sh("eco-no-such-program-selftest 2>/dev/null", 0, 0))));
        Object noShell = ChildProcess.run(es("eco-no-such-program-selftest"), Empty.INSTANCE,
                Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(Boolean.TRUE, Empty.INSTANCE),
                Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(0L, 0L));
        t.eq("missing program", "err 0 ENOENT 0 |", describe(run(noShell)));
        Object notExec = ChildProcess.run(es("/dev/null"), Empty.INSTANCE, Shapes.tuple2(0L, Empty.INSTANCE),
                Shapes.tuple2(Boolean.TRUE, Empty.INSTANCE), Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(0L, 0L));
        t.eq("not executable", "err 0 EACCES 0 |", describe(run(notExec)));
        Object noArgs = ChildProcess.run(es("printf"), Rt.cons(es("[%s]"), Rt.cons(Empty.INSTANCE, Empty.INSTANCE)),
                Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(Boolean.FALSE, es("/")),
                Shapes.tuple2(2L, Rt.cons(Shapes.tuple2(es("PATH"), es("/usr/bin:/bin")), Empty.INSTANCE)), Shapes.tuple2(0L, 0L));
        t.eq("empty arg, replaced env, cwd", "ok []|", describe(run(noArgs)));
        Object envRun = ChildProcess.run(es("env"), Empty.INSTANCE, Shapes.tuple2(0L, Empty.INSTANCE),
                Shapes.tuple2(Boolean.FALSE, es("/")),
                Shapes.tuple2(2L, Rt.cons(Shapes.tuple2(es("B"), es("2")), Rt.cons(Shapes.tuple2(es("A"), es("1")), Rt.cons(
                        Shapes.tuple2(es("B"), es("3")), Empty.INSTANCE)))), Shapes.tuple2(0L, 0L));
        String envOut = describe(run(envRun));
        if (Posix.available()) {
            t.eq("replace env order", "ok B=3\nA=1\n|", envOut);
        } else {
            t.ok("replace env (fallback order)", envOut.contains("B=3\n") && envOut.contains("A=1\n"));
        }
        t.eq("cwd", "ok /usr\n|", describe(run(ChildProcess.run(es("pwd"), Empty.INSTANCE,
                Shapes.tuple2(1L, Empty.INSTANCE), Shapes.tuple2(Boolean.FALSE, es("/usr")), Shapes.tuple2(0L, Empty.INSTANCE),
                Shapes.tuple2(0L, 0L)))));
        t.eq("bad cwd", "err 0 ENOENT 0 |", describe(run(ChildProcess.run(es("pwd"), Empty.INSTANCE,
                Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(Boolean.FALSE, es("/no/such/dir")),
                Shapes.tuple2(0L, Empty.INSTANCE), Shapes.tuple2(0L, 0L)))));

        // the output limit cuts both streams and kills the job
        t.eq("maxBytes", "err 1  -1 aaaaa|", describe(run(sh("yes a | tr -d '\\n'", 5, 0))));
        t.eq("exact", "ok 12345|", describe(run(sh("printf 12345", 5, 0))));

        // runDuration kills with SIGTERM: exit -1
        long t0 = System.nanoTime();
        t.eq("runDuration", "err 1  -1 before\n|", describe(run(sh("echo before; exec sleep 10", 0, 300))));
        t.ok("runDuration is fast", (System.nanoTime() - t0) / 1_000_000 < 5000);

        // a death by signal
        String sig = describe(run(sh("kill -KILL $$", 0, 0)));
        t.eq("signalled", Posix.available() ? "err 1  -1 |" : "err 1  137 |", sig);

        // large output is collected whole
        Object[] big = run(sh("head -c 300000 /dev/zero", 0, 0));
        t.eq("large output", 300000, ElmBytes.width(((Tuple2) big[1]).get(0)));

        // Process.kill of a running run: SIGTERM, the task never completes, the loop still ends
        Object[] out = new Object[1];
        Task runTask = Task.andThen(fn1(v -> {
            out[0] = "completed";
            return Task.succeed(Empty.INSTANCE);
        }), (Task) sh("exec sleep 30", 0, 0));
        var p = EventLoop.rawSpawn(runTask);
        EventLoop.scheduleCallback(200, () -> EventLoop.kill(p));
        t0 = System.nanoTime();
        EventLoop.runEventLoop();
        t.eq("killed run never completes", null, out[0]);
        t.ok("kill is fast", (System.nanoTime() - t0) / 1_000_000 < 5000);
        t.done();
    }
}
