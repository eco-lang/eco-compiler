package runtime;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;
import runtime.support.T;

/**
 * EcoMain.run, exit codes and Rt.crash, each in a child JVM running runtime.support.Programs:
 * a normal end exits 0, a recorded code is the exit status, a crash prints eco_crash's line and exits
 * 1 after flushing earlier output, deep recursion fits the default stack, a stack overflow and an
 * internal error give a clear message and their own statuses.
 */
public final class EcoMainTest {
    private EcoMainTest() {}

    record Result(int status, String out, String err) {}

    static Result run(String... argv) throws Exception {
        String java = Path.of(System.getProperty("java.home"), "bin", "java").toString();
        List<String> cmd = new ArrayList<>();
        cmd.add(java);
        cmd.add("-cp");
        cmd.add(System.getProperty("java.class.path"));
        int k = 0;
        while (k < argv.length && argv[k].startsWith("-D")) {
            cmd.add(argv[k++]);
        }
        cmd.add("runtime.support.Programs");
        for (; k < argv.length; k++) {
            cmd.add(argv[k]);
        }
        Process p = new ProcessBuilder(cmd).start();
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ByteArrayOutputStream err = new ByteArrayOutputStream();
        Thread to = pump(p.getInputStream(), out);
        Thread te = pump(p.getErrorStream(), err);
        if (!p.waitFor(120, TimeUnit.SECONDS)) {
            p.destroyForcibly();
            throw new AssertionError("child timed out: " + cmd);
        }
        to.join();
        te.join();
        return new Result(p.exitValue(), out.toString(StandardCharsets.UTF_8), err.toString(StandardCharsets.UTF_8));
    }

    private static Thread pump(InputStream in, ByteArrayOutputStream to) {
        Thread t = new Thread(() -> {
            try {
                in.transferTo(to);
            } catch (java.io.IOException e) {
                throw new java.io.UncheckedIOException(e);
            }
        });
        t.start();
        return t;
    }

    public static void main(String[] args) throws Exception {
        T t = T.start("EcoMainTest");

        Result ok = run("ok");
        t.eq("ok: status", 0, ok.status());
        t.eq("ok: Debug.log on stderr", "x: 1\n", ok.err());
        t.eq("ok: nothing on stdout", "", ok.out());

        Result code = run("exitcode");
        t.eq("recorded exit code", 7, code.status());

        Result crash = run("crash");
        t.eq("crash: status 1", 1, crash.status());
        t.eq("crash: earlier stdout flushed", "out-before", crash.out());
        t.eq("crash: stderr (non-ASCII as ?)", "before: 1\nElm runtime error: boom ?!\n", crash.err());

        Result deep = run("deep");
        t.eq("deep recursion on the default stack: status", 0, deep.status());
        t.eq("deep recursion result", "deep: 1000000\n", deep.err());

        Result overflow = run("-Deco.stack.mb=1", "overflow");
        t.eq("stack overflow: status", 2, overflow.status());
        t.ok("stack overflow: message", overflow.err().startsWith("Elm runtime error: stack overflow")
                && overflow.err().contains("-Deco.stack.mb"));

        Result internal = run("internal");
        t.eq("internal error: status", 3, internal.status());
        t.ok("internal error: message", internal.err().startsWith("Elm runtime error: internal error")
                && internal.err().contains("broken runtime"));

        Result hooks = run("hooks", "a", "b");
        t.eq("hooks: status", 0, hooks.status());
        t.eq("hooks: order and arguments", "hook: 1\nmain: 2\nhandled the value: 2\n", hooks.err());
        t.done();
    }
}
