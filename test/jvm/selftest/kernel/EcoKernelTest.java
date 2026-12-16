package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.FNV;
import eco.kernel.eco.GC;
import eco.kernel.eco.Hash;
import eco.kernel.eco.MVar;
import eco.kernel.eco.NativeDriver;
import eco.kernel.elm.Scheduler;
import eco.kernel.elm.bytes.ElmBytes;
import eco.runtime.platform.Effects;
import eco.runtime.platform.ElmProcess;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * The eco/kernel kernels (plans/jvm-phase2-05-eco-kernels.md WP H): Hash and the FNV value hash against the
 * numbers native pins (test/eco-kernel/src/HashNegativeSeedTest.elm, test/eco-system/src/HashIdentityTest.elm,
 * HashedIdentityTest.elm), MVar parking and wake order, GC report shape, NativeDriver's JVM failures, and
 * Crash's text and exit status in a child JVM.
 */
public final class EcoKernelTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private EcoKernelTest() {}

    private static final List<String> log = new ArrayList<>();

    private static Object logged(String tag, Object task) {
        return Scheduler.onError(fn1(e -> {
            log.add(tag + " err " + show(e));
            return Scheduler.succeed(NIL);
        }), Scheduler.andThen(fn1(v -> {
            log.add(tag + " " + show(v));
            return Scheduler.succeed(v);
        }), task));
    }

    private static Object then(Object task, Closure1 next) {
        return Scheduler.andThen(fn1(next::apply), task);
    }

    @FunctionalInterface
    private interface Closure1 {
        Object apply(Object v);
    }

    private static void spawn(Object task) {
        EventLoop.rawSpawn((Task) task);
    }

    private static long h(Object v) {
        return FNV.hash(v);
    }

    private static Object cons(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("EcoKernelTest");

        // --- Hash (HashNegativeSeedTest.elm pins) ---
        t.eq("negEmpty", 66108864L, Hash.stringWithSeed(-1000000, NIL));
        t.eq("negA", 34108968L, Hash.stringWithSeed(-1000000, es("a")));
        t.eq("negAb", 51854225L, Hash.stringWithSeed(-1000000, es("ab")));
        t.eq("negHello", 7079474L, Hash.stringWithSeed(-5, es("hello")));
        t.eq("pos", 943378L, Hash.stringWithSeed(23, es("abc")));
        t.eq("string64 of empty is the offset basis ^ seed", 0xcbf29ce484222325L ^ 7, Hash.string64(7, NIL));
        long fnv = 0xcbf29ce484222325L;
        for (char c : "hé😀".toCharArray()) {
            fnv ^= c;
            fnv *= 1099511628211L;
        }
        t.eq("string64 is FNV-1a over UTF-16 units", fnv, Hash.string64(0, es("hé😀")));

        // --- FNV value hash (HashIdentityTest.elm / HashedIdentityTest.elm native numbers) ---
        long max = Long.MAX_VALUE;
        t.eq("ints", List.of(1766246582L, 3422327743L, 2079506285L, 683080085L, 948621581L, 2379943564L),
                List.of(h(0L), h(1L), h(-1L), h(max), h(-max), h(123456789L)));
        t.eq("floats", List.of(1251439042L, 1251439042L, 593676089L, 2902364805L, 2409162822L),
                List.of(h(0.0), h(-0.0), h(1.5), h(Double.POSITIVE_INFINITY), h(-2.25e300)));
        t.eq("chars", List.of(2277228005L, 583401031L, 2642981514L),
                List.of(h(ElmChar.of('a')), h(ElmChar.of(0)), h(ElmChar.of(0x10FFFF))));
        t.eq("bools", List.of(311195553L, 601926293L), List.of(h(Boolean.TRUE), h(Boolean.FALSE)));
        t.eq("strings", List.of(92598572L, 1263390026L, 770305177L, 816104831L),
                List.of(h(NIL), h(es("a")), h(es("hello world")), h(es("xy".repeat(5000)))));
        t.eq("collide", List.of(2998167067L, 2998167067L, 2998167067L),
                List.of(h(es("collisio")), h(es("klsygdlo")), h(es("fskwtmhm"))));
        t.eq("values (representation-independent ones)", List.of(2963535345L, 866040821L, 2240964614L),
                List.of(h(Shapes.tuple2(1L, es("a"))), h(Shapes.record(2L, 1L)),
                        h(cons(cons(1L, 2L), cons(3L)))));
        t.eq("a nullable Just is its value: the tuple's native number", 2612630852L,
                h(Shapes.tuple2(1.5, ElmChar.of('c'))));
        t.eq("alone", List.of(4050385010L, 3742212023L, 3448930348L, 2963535345L),
                List.of(h(FNV.hashed_Int(42)), h(FNV.hashed(es("abc"))), h(FNV.hashed(cons(1L, 2L, 3L))),
                        h(FNV.hashed(Shapes.tuple2(1L, es("a"))))));
        t.eq("fields", List.of(611092403L, 2044774761L, 3596694188L, 1482168284L, 4122524957L, 4164087311L),
                List.of(h(Shapes.tuple2(FNV.hashed_Int(1), 2L)), h(Shapes.tuple2(2L, FNV.hashed_Int(1))),
                        h(Shapes.record(ElmChar.of('c'), FNV.hashed(es("x")))),
                        h(Shapes.tuple2(1L, Shapes.tuple2(FNV.hashed(cons(ElmChar.of('a'))), FNV.hashed(NIL)))),
                        h(Shapes.tuple2(FNV.hashed(Shapes.tuple2(FNV.hashed_Int(1), 2L)), 3L)),
                        h(Shapes.tuple3(FNV.hashed_Int(1), FNV.hashed_Int(1), FNV.hashed_Int(2)))));
        t.eq("value of hashed", 42L, FNV.value(FNV.hashed_Int(42)));
        t.eq("hashed_Float and a boxed Float hash alike", h(FNV.hashed(2.5)), h(FNV.hashed_Float(2.5)));
        t.eq("hashed_Char and a boxed Char hash alike", h(FNV.hashed(ElmChar.of('z'))), h(FNV.hashed_Char('z')));
        t.eq("Bytes hash by content", h(ElmBytes.wrap(new byte[] {1, 2, 3})),
                h(ElmBytes.copyOf(new byte[] {9, 1, 2, 3}, 1, 3)));
        Object deep = 0L;
        for (int i = 0; i < 100000; i++) {
            deep = Shapes.custom(1, deep);
        }
        t.ok("a deep value hashes within the depth bound", h(deep) > 0);
        Object longList = Empty.INSTANCE;
        for (int i = 0; i < 1000000; i++) {
            longList = Shapes.cons((long) i, longList);
        }
        t.ok("a long list hashes within the item bound", h(longList) > 0);
        t.eq("JSON: an integral Float hashes as its Int",
                h(Shapes.custom(0xFFF0, 3L)), h(Shapes.custom(0xFFF1, 3.0)));
        Object objAB = Shapes.custom(0xFFF4, new Object[] {es("a"), es("b")}, new Object[] {1L, 2L});
        Object objBA = Shapes.custom(0xFFF4, new Object[] {es("b"), es("a")}, new Object[] {2L, 1L});
        t.eq("JSON: object member order does not matter", h(objAB), h(objBA));

        // --- MVar ---
        EventLoop.reset();
        Effects.reset();
        log.clear();
        Object[] id = new Object[1];
        spawn(then(MVar.new_(), mv -> {
            id[0] = mv;
            return Scheduler.succeed(mv);
        }));
        EventLoop.runEventLoop();
        long mv = l(id[0]);
        t.ok("new gives an id from 1", mv >= 1);
        spawn(logged("reader1", MVar.read(mv)));
        spawn(logged("taker1", MVar.take(mv)));
        spawn(logged("reader2", MVar.read(mv)));
        spawn(logged("taker2", MVar.take(mv)));
        EventLoop.drain();
        t.eq("four waiters park, each under a hold", 4, EventLoop.holds());
        spawn(logged("put1", MVar.put_Int(mv, 7)));
        spawn(logged("put2", MVar.put(mv, "x")));
        spawn(logged("put3", MVar.put_Char(mv, 'q')));
        EventLoop.runEventLoop();
        t.eq("readers all wake, then the first taker; putters queue",
                List.of("reader1 7", "reader2 7", "taker1 7", "put1 <>", "taker2 \"x\"", "put2 <>", "put3 <>"),
                log);
        log.clear();
        spawn(logged("read", MVar.read(mv)));
        spawn(logged("take", MVar.take(mv)));
        spawn(logged("take empty", MVar.take(mv)));
        EventLoop.drain();
        t.eq("read does not empty; take does", List.of("read 'q'", "take 'q'"), log);
        t.eq("the empty take is parked", 1, EventLoop.holds());
        log.clear();
        spawn(logged("drop", MVar.drop(mv)));
        EventLoop.runEventLoop();
        t.eq("drop succeeds and abandons the parked taker", List.of("drop <>"), log);
        t.eq("drop released the waiter's hold", 0, EventLoop.holds());
        log.clear();
        spawn(logged("read dropped", MVar.read(mv)));
        spawn(logged("put dropped", MVar.put_Float(mv, 1.5)));
        spawn(logged("drop again", MVar.drop(mv)));
        EventLoop.runEventLoop();
        t.eq("a dropped id fails with the IO error tuple; drop of it succeeds",
                List.of("read dropped err (0,<>,\"MVar not found: " + mv + "\")",
                        "put dropped err (0,<>,\"MVar not found: " + mv + "\")", "drop again <>"),
                log);
        Object shared = MVar.new_();
        long[] ids = new long[2];
        spawn(then(shared, a -> then(shared, b -> {
            ids[0] = l(a);
            ids[1] = l(b);
            return Scheduler.succeed(NIL);
        })));
        EventLoop.runEventLoop();
        t.ok("one new Task value run twice makes two MVars", ids[1] == ids[0] + 1);

        // --- GC ---
        EventLoop.reset();
        String[] report = new String[2];
        spawn(then(GC.minorGC(), a -> then(GC.majorGC(), b -> {
            report[0] = Rt.str(a);
            report[1] = Rt.str(b);
            return Scheduler.succeed(NIL);
        })));
        EventLoop.runEventLoop();
        t.ok("minor report", report[0].startsWith("{\"kind\":\"minor\",\"collected\":1,\"totalNs\":"));
        t.ok("major report", report[1].startsWith("{\"kind\":\"major\",\"collected\":1,\"totalNs\":"));
        t.ok("major ran a major", report[1].contains(",\"majorsRun\":1,\"trimResult\":0}"));
        String[] names = {"kind", "collected", "totalNs", "gcNs", "sweepNs", "shrinkNs", "discardNs", "trimNs",
            "rssBefore", "rssAfterDiscard", "rssAfter", "oldInUseBefore", "oldInUseAfter", "oldPendingBefore",
            "oldPendingAfter", "oldHighWater", "liveAfterMark", "releasedBytes", "shrinkReleasedBytes",
            "discardedBytes", "nurseryCommitted", "minorCount", "majorCount", "majorsRun", "trimResult"};
        int at = 0;
        boolean ordered = true;
        for (String n : names) {
            int k = report[1].indexOf("\"" + n + "\":", at);
            ordered &= k >= at;
            at = Math.max(at, k);
        }
        t.ok("the 25 fields in native order", ordered);

        // --- NativeDriver ---
        EventLoop.reset();
        log.clear();
        spawn(logged("empty", NativeDriver.lowerAndLinkBytes(NIL, es("/tmp/x"))));
        spawn(logged("bytes", NativeDriver.lowerAndLinkBytes(ElmBytes.wrap("module {}".getBytes(StandardCharsets.UTF_8)), es("/tmp/x"))));
        spawn(logged("file", NativeDriver.lowerAndLink(-1, -1, -1, es("/tmp/a.mlir"), es("/tmp/a"), es("Main"))));
        spawn(logged("jar", NativeDriver.lowerToJar(es("/nonexistent/eco-kernel-test.mlir"), es("/tmp/eco-kernel-test.jar"), es("Main"))));
        EventLoop.runEventLoop();
        t.ok("empty bytes: native's text", log.contains("empty err \"Eco.NativeDriver.lowerAndLinkBytes: the MLIR is empty\""));
        t.ok("bytes: not available", log.contains("bytes err \"Eco.NativeDriver.lowerAndLinkBytes: lowering/linking failed (rc=-1): native output is not available on the JVM host\""));
        t.ok("file: not available", log.contains("file err \"Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=-1): native output is not available on the JVM host\""));
        t.ok("lowerToJar of a missing file fails with the lowerToJar prefix",
                log.stream().anyMatch(s -> s.startsWith("jar err \"Eco.NativeDriver.lowerToJar: ")));
        t.eq("no hold remains", 0, EventLoop.holds());

        // --- Crash (child JVMs) ---
        String java = System.getProperty("java.home") + File.separator + "bin" + File.separator + "java";
        String cp = System.getProperty("java.class.path");
        for (String variant : new String[] {"", "Int", "Float", "Char"}) {
            Process p = new ProcessBuilder(java, "-cp", cp, "kernel.support.CrashProgram", "boom 7|hidden", variant)
                    .start();
            String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            String err = new String(p.getErrorStream().readAllBytes(), StandardCharsets.UTF_8);
            int rc = p.waitFor();
            t.eq("crash" + variant + " exits 1", 1, rc);
            t.eq("crash" + variant + " stdout flushed, nothing after", "before crash\n", out);
            t.eq("crash" + variant + " stderr", "Eco crash: boom 7\nBacktrace (0 frames):\n", err);
        }

        t.done();
    }
}
