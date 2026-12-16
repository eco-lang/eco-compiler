package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.Bitmap;
import eco.kernel.system.Managers;
import eco.kernel.system.Terminal;
import eco.kernel.elm.Platform;
import eco.kernel.elm.Scheduler;
import eco.kernel.system.io.Errno;
import eco.kernel.system.io.Signals;
import eco.runtime.platform.Effects;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Rt;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystemException;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * The eco/system core kernels (plans/jvm-phase2-05-eco-kernels.md WP I): System's environment, variables,
 * exit codes and effect manager (Execute, onEmptyEventLoop arming), the Managers extension point, Terminal's
 * non-terminal answers, Bitmap, the shared Errno mapping and the Signals service.
 */
public final class SystemCoreTest {
    private SystemCoreTest() {}

    private static final List<String> log = new ArrayList<>();

    private static Object run(Object task) {
        Object[] out = new Object[1];
        EventLoop.rawSpawn((Task) Scheduler.andThen(fn1(v -> {
            out[0] = v;
            return Scheduler.succeed(v);
        }), task));
        EventLoop.runEventLoop();
        return out[0];
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("SystemCoreTest");
        EventLoop.reset();
        Effects.reset();

        // --- environment ---
        Object env = eco.kernel.system.System.environmentNow(NIL);
        Tuple3 e = (Tuple3) env;
        Tuple3 names = (Tuple3) e.get(0);
        t.eq("platform", "linux", names.get(0));
        t.ok("arch is a Node name", List.of("x64", "arm64").contains(Rt.str(names.get(1))));
        String app = Rt.str(names.get(2));
        t.ok("applicationPath is absolute", Path.of(app).isAbsolute());
        Tuple2 argsTime = (Tuple2) e.get(1);
        t.eq("argv starts with the application path", app, ((Cons) argsTime.get(0)).head());
        long now = java.lang.System.currentTimeMillis();
        t.ok("startMillis is now", Math.abs(now - argsTime.getLong(1)) < 60_000);
        Tuple3 stdio = (Tuple3) e.get(2);
        t.ok("stdio ids are Ints", stdio.get(0) instanceof Long && stdio.get(1) instanceof Long && stdio.get(2) instanceof Long);
        Object envTask = run(eco.kernel.system.System.environment());
        t.eq("environment's Task gives the same application path", app, ((Tuple3) ((Tuple3) envTask).get(0)).get(2));

        Object vars = run(eco.kernel.system.System.getEnvironmentVariables());
        String path = null;
        int count = 0;
        for (Object p = vars; p instanceof Cons c; p = c.tail()) {
            Tuple2 kv = (Tuple2) c.head();
            count++;
            if ("PATH".equals(Rt.str(kv.get(0)))) {
                path = Rt.str(kv.get(1));
            }
        }
        t.eq("PATH is read", java.lang.System.getenv("PATH"), path);
        t.eq("every variable is listed", java.lang.System.getenv().size(), count);

        run(eco.kernel.system.System.setExitCode(5));
        t.eq("setExitCode records", 5, EcoMain.exitCode());
        EcoMain.setExitCode(0);

        // --- Bitmap ---
        t.eq("index", 2L, Bitmap.index(0b1011, 3));
        t.eq("index takes i mod 32", 2L, Bitmap.index(0b1011, 35));
        t.eq("popCount32 of -1 counts 32 bits", 32L, Bitmap.popCount32(-1));

        // --- Terminal ---
        t.eq("fd 9 is no terminal", Boolean.FALSE, run(Terminal.isTerminal(9)));
        Object conf = run(Terminal.getConfiguration());
        t.ok("getConfiguration is Nothing or Just a triple",
                conf == Empty.INSTANCE || (conf instanceof Custom c && c.get(0) instanceof Tuple3));
        run(Terminal.setStdInRawMode(Boolean.FALSE));
        run(Terminal.setTitle(s("t")));

        // --- the System manager: Execute (last first) and onEmptyEventLoop, armed once ---
        EventLoop.reset();
        Effects.reset();
        log.clear();
        Managers.registerManager_System();
        Object exec1 = Platform.leaf(s("System"), Shapes.custom(0, Scheduler.andThen(fn1(v -> { log.add("exec one"); return Scheduler.succeed(NIL); }), Scheduler.succeed(NIL))));
        Object exec2 = Platform.leaf(s("System"), Shapes.custom(0, Scheduler.andThen(fn1(v -> { log.add("exec two"); return Scheduler.succeed(NIL); }), Scheduler.succeed(NIL))));
        Object init = fn1(flags -> Shapes.tuple2(i(0), Platform.batch(list(exec1, exec2))));
        Object update = fn2((msg, model) -> {
            log.add("msg " + show(msg) + " @" + show(model));
            Object cmd = l(model) == 0
                    ? Platform.leaf(s("System"), Shapes.custom(0, eco.kernel.system.System.rearmEmptyEventLoop()))
                    : Platform.batch(NIL);
            return Shapes.tuple2(i(l(model) + 1), cmd);
        });
        Object subscriptions = fn1(m -> l(m) < 3
                ? Platform.leaf(s("System"), Shapes.custom(0, s("empty")))
                : Platform.batch(NIL));
        Platform.worker(Shapes.record(init, subscriptions, update));
        t.eq("commands run last first; the empty loop is delivered once per arming",
                List.of("exec two", "exec one", "msg \"empty\" @0", "msg \"empty\" @1"), log);

        // --- exitWithCode ends at once (the missing-manager exit is eco.kernel.system.ManagersTest) ---
        String javaBin = java.lang.System.getProperty("java.home") + File.separator + "bin" + File.separator + "java";
        String cp = java.lang.System.getProperty("java.class.path");
        Process p = new ProcessBuilder(javaBin, "-cp", cp, "kernel.support.SystemExitProgram").start();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        t.eq("exitWithCode 7 exits 7 with a hold outstanding", 7, p.waitFor());
        t.eq("stdout flushed, nothing after", "before exit\n", out);

        // --- Errno ---
        t.eq("name", "ENOENT", Errno.name(2));
        t.eq("ENOTSUP's name", "ENOTSUP", Errno.name(95));
        t.eq("unknown name", "UNKNOWN", Errno.name(4242));
        t.eq("strerror", "No such file or directory", Errno.strerror(2));
        t.eq("unknown strerror", "Unknown error 4242", Errno.strerror(4242));
        t.eq("NoSuchFileException", Errno.ENOENT, Errno.errnoOf(new NoSuchFileException("/x")));
        t.eq("FileSystemException by reason", Errno.EISDIR,
                Errno.errnoOf(new FileSystemException("/x", null, "Is a directory")));
        t.eq("Broken pipe with detail", Errno.EPIPE, Errno.errnoOf(new java.io.IOException("Broken pipe (Write failed)")));
        t.eq("Connection reset", Errno.ECONNRESET, Errno.errnoOf(new java.net.SocketException("Connection reset")));
        t.eq("unknown falls back", Errno.EIO, Errno.errnoOf(new java.io.IOException("weird")));
        t.eq("nodeMessage", "ENOENT: no such file or directory, open '/x'", Errno.nodeMessage(2, "open", "/x"));
        t.eq("nodeMessage without syscall", "EACCES: permission denied", Errno.nodeMessage(13, null, "/x"));
        t.eq("errnoFailureReason", "\u0001file\u001fENOENT\u001fENOENT: No such file or directory",
                Errno.errnoFailureReason("file", 2));
        t.eq("socket closed", "\u0001socket\u001fECANCELED\u001fsocket closed", Errno.socketFailureReason(0, "socket closed"));
        t.eq("tls origin", "\u0001tls\u001fERR_SSL_X\u001fread ERR_SSL_X", Errno.socketFailureReason(0, "read ERR_SSL_X"));
        t.eq("io tags", List.of(1L, 2L, 2L, 7L, 0L),
                List.of(Errno.ioErrorTag(2), Errno.ioErrorTag(13), Errno.ioErrorTag(1), Errno.ioErrorTag(23), Errno.ioErrorTag(5)));
        t.shows("FErr task", "<task>", Errno.failErrno(2));

        // --- Signals: a HUP to ourselves reaches the listener on the eco thread ---
        EventLoop.reset();
        log.clear();
        EventLoop.Hold hold = EventLoop.acquireHold("signal test");
        long id = Signals.addListener("HUP", name -> {
            log.add("got " + name + (EventLoop.isEcoThread() ? " on eco" : " elsewhere"));
            hold.release();
        });
        t.ok("HUP can be listened for", id != 0);
        new ProcessBuilder("kill", "-HUP", Long.toString(ProcessHandle.current().pid())).start().waitFor();
        EventLoop.runEventLoop();
        t.eq("the signal was delivered", List.of("got HUP on eco"), log);
        Signals.removeListener(id);
        t.eq("no listener left", 0, Signals.listenerCount("HUP"));

        t.done();
    }
}
