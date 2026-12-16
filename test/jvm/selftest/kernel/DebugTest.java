package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Debug;
import eco.runtime.Rt;
import eco.runtime.DebugOutput;
import eco.runtime.TypeTable;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.concurrent.TimeUnit;
import kernel.support.KT;

/**
 * eco.kernel.elm.Debug: log (untyped, returns its value, goes to the Debug output), toString untyped
 * and typed (with and without a raw slot), and todo in a child JVM: the exact stderr line and exit
 * status 1 pinned by test/eco-divergence/src/DebugTodoFunctionTest.elm and
 * DebugTodoPendingTimerTest.elm ("Debug.todo: fn", nothing after, EXIT: 1).
 */
public final class DebugTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private DebugTest() {}

    record Result(int status, String out, String err) {}

    static Result run(String scenario) throws Exception {
        String java = Path.of(System.getProperty("java.home"), "bin", "java").toString();
        Process p = new ProcessBuilder(java, "-cp", System.getProperty("java.class.path"),
                "kernel.support.KernelPrograms", scenario).start();
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ByteArrayOutputStream err = new ByteArrayOutputStream();
        Thread to = pump(p.getInputStream(), out);
        Thread te = pump(p.getErrorStream(), err);
        if (!p.waitFor(120, TimeUnit.SECONDS)) {
            p.destroyForcibly();
            throw new AssertionError("child timed out: " + scenario);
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
        KT t = KT.start("DebugTest");
        // 0 String, 1 Int, 2 List Int, 3 Float, 4 Char, 5 List String
        TypeTable.register(new String[] {"ecotypetable 1\ntypes 6\n0 0 4\n1 0 0\n2 1 1\n3 0 1\n4 0 2\n5 1 0\n"});

        // log: returns its value; label raw, value untyped
        Object v = ints(1, 2);
        Object[] ret = new Object[1];
        String logged = DebugOutput.capture(() -> ret[0] = Debug.log(es("xs"), v));
        t.same("log returns the value", v, ret[0]);
        t.eq("log text", "xs: [1,2]\n", logged);
        t.eq("log empty label", ": \"a\"\n", DebugOutput.capture(() -> Debug.log(NIL, es("a"))));

        // toString untyped (the closure-value form)
        t.eq("toString list", "[1,2]", Debug.toString(v));
        t.eq("toString string", "\"hi\"", Debug.toString(es("hi")));
        t.eq("toString Float", "1.5", Debug.toString(f(1.5)));
        t.eq("toString tuple", "(1,'c')", Debug.toString(eco.runtime.Rt.tuple2(i(1), c('c'))));

        // toString typed: the type table tells Empty apart
        t.eq("typed \"\"", "\"\"", Debug.toString_typed(NIL, 0));
        t.eq("typed []", "[]", Debug.toString_typed(NIL, 2));
        t.eq("typed List Int", "[3,4]", Debug.toString_typed(ints(3, 4), 2));
        t.eq("typed List String", "[\"a\",\"\"]", Debug.toString_typed(list(es("a"), NIL), 5));
        t.eq("typed_Int", "-7", Debug.toString_typed_Int(-7, 1));
        t.eq("typed_Float", "0.1", Debug.toString_typed_Float(0.1, 3));
        t.eq("typed_Float integral", "2", Debug.toString_typed_Float(2.0, 3));
        t.eq("typed_Float NaN", "NaN", Debug.toString_typed_Float(Double.NaN, 3));
        t.eq("typed_Char", "'x'", Debug.toString_typed_Char('x', 4));
        t.eq("typed unknown id falls back to untyped", "[5]", Debug.toString_typed(ints(5), 999));
        t.ok("toString of \"\" is never a zero-length String", Rt.isStr(Debug.toString_typed(NIL, 0)));

        // todo (child JVMs)
        Result r = run("todo");
        t.eq("todo exit status", 1, r.status());
        t.eq("todo stderr", "before todo: \"x\"\nDebug.todo: fn\n", r.err());
        t.eq("todo flushes stdout", "out-before", r.out());
        Result ri = run("todoInt");
        t.eq("todo_Int exit status", 1, ri.status());
        t.eq("todo_Int stderr (UTF-8)", "Debug.todo: boom é😀\n", ri.err());
        Result rn = run("todoNul");
        t.eq("todo_Float stops at NUL (fprintf %s)", "Debug.todo: cut\n", rn.err());
        t.eq("todo_Float exit status", 1, rn.status());
        Result re = run("todoEmpty");
        t.eq("todo_Char empty message", "Debug.todo: \n", re.err());
        t.eq("todo_Char exit status", 1, re.status());

        t.done();
    }
}
