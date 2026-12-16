package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Platform;
import eco.kernel.elm.Process;
import eco.kernel.elm.Scheduler;
import eco.runtime.platform.Effects;
import eco.runtime.platform.ElmProcess;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Flags;
import eco.runtime.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.Empty;
import eco.runtime.Printer;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.TypeTable;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * eco.kernel.elm.Platform / Scheduler / Process and the eco.runtime.platform scheduler: task
 * semantics (andThen/onError frame matching, unhandled Fail warning, a million-step chain with no
 * recursion), spawn and kill ordering (ProcessKillRunnableTest's two cases), timers (deadline order,
 * non-finite delays, a killed sleep releases its hold), and Platform.worker effect dispatch (a batch's
 * commands last first, Cmd.map taggers, update chaining, exit when quiescent), plus flags.
 */
public final class PlatformTest {
    private PlatformTest() {}

    private static final List<String> log = new ArrayList<>();

    private static void reset() {
        EventLoop.reset();
        Effects.reset();
        Flags.reset();
        log.clear();
    }

    /** Runs {@code task} as a process to quiescence and returns it. */
    private static ElmProcess runTask(Object task) {
        ElmProcess p = EventLoop.rawSpawn((Task) task);
        EventLoop.runEventLoop();
        return p;
    }

    private static Object logged(String s, Object task) {
        return Scheduler.andThen(fn1(v -> {
            log.add(s + ":" + show(v));
            return Scheduler.succeed(v);
        }), task);
    }

    private static Object perform(Object task, Closure.Fn1 toMsg) {
        Object mapped = Scheduler.andThen(fn1(v -> Scheduler.succeed(toMsg.apply(v))), task);
        return Platform.leaf(s("Task"), Shapes.custom(0, mapped));
    }

    private static Object none() {
        return Platform.batch(NIL);
    }

    public static void main(String[] args) {
        KT t = KT.start("PlatformTest");

        // --- Task semantics ---
        reset();
        ElmProcess p = runTask(Scheduler.andThen(fn1(v -> Scheduler.succeed_Int(l(v) + 1)), Scheduler.succeed_Int(41)));
        t.ok("succeed |> andThen finishes", !p.isLive());
        t.shows("succeed |> andThen value", "42", p.root().value());

        reset();
        Object failing = Scheduler.andThen(fn1(v -> {
            log.add("andThen ran");
            return Scheduler.succeed(v);
        }), Scheduler.fail_Int(7));
        p = runTask(Scheduler.onError(fn1(e -> Scheduler.succeed_Int(l(e) * 10)), failing));
        t.eq("a Fail skips AndThen frames", List.of(), log);
        t.shows("onError catches", "70", p.root().value());

        reset();
        p = runTask(Scheduler.onError(fn1(e -> {
            log.add("onError ran");
            return Scheduler.succeed(e);
        }), Scheduler.succeed_Float(1.5)));
        t.eq("a Succeed skips OnError frames", List.of(), log);
        t.shows("succeed through onError", "1.5f", p.root().value());

        reset();
        String out = DebugOutput.capture(() -> runTask(Scheduler.fail_Char('x')));
        t.eq("unhandled Fail warns (SCHED_002)",
                "[eco-runtime] unhandled top-level Task.fail (no surrounding Task.onError) — failure value dropped\n", out);

        // A million nested andThens, and a million-step loop: no recursion per step.
        reset();
        Object deep = Scheduler.succeed_Int(0);
        for (int i = 0; i < 1_000_000; i++) {
            deep = Scheduler.andThen(fn1(v -> Scheduler.succeed_Int(l(v) + 1)), deep);
        }
        p = runTask(deep);
        t.shows("1e6 nested andThen", "1000000", p.root().value());
        reset();
        Closure.Fn1[] loop = new Closure.Fn1[1];
        loop[0] = v -> l(v) == 0 ? Scheduler.succeed(i(0))
                : Scheduler.andThen(fn1(loop[0]), Scheduler.succeed_Int(l(v) - 1));
        p = runTask(Scheduler.andThen(fn1(loop[0]), Scheduler.succeed_Int(1_000_000)));
        t.shows("1e6-step andThen loop", "0", p.root().value());

        // --- spawn and kill (ProcessKillRunnableTest) ---
        reset();
        Object child = logged("child", Scheduler.succeed(s("c")));
        Object parent = Scheduler.andThen(fn1(id -> {
            log.add("parent after spawn");
            return Scheduler.succeed(id);
        }), Scheduler.spawn(child));
        runTask(parent);
        t.eq("a spawned child runs before the parent continues", List.of("child:\"c\"", "parent after spawn"), log);

        reset();
        Object runnable = Scheduler.andThen(fn1(v -> {
            log.add("survived runnable");
            return Scheduler.succeed(v);
        }), Scheduler.spawn(Scheduler.succeed(NIL)));
        runTask(Scheduler.andThen(fn1(Scheduler::kill), Scheduler.spawn(runnable)));
        t.eq("kill stops a queued process", List.of(), log);

        reset();
        Object sleeper = logged("woke", Scheduler.andThen(fn1(v -> Scheduler.succeed(s("late"))), Process.sleep(50)));
        runTask(Scheduler.andThen(fn1(id -> Scheduler.andThen(fn1(u -> {
            log.add("holds " + EventLoop.holds());
            return Scheduler.succeed(u);
        }), Scheduler.kill(id))), Scheduler.spawn(Scheduler.andThen(fn1(v -> sleeper), Scheduler.succeed(NIL)))));
        t.eq("kill of a sleeping process withdraws its timer; it never wakes", List.of("holds 0"), log);

        // A process killing itself is not stopped.
        reset();
        ElmProcess[] self = new ElmProcess[1];
        Object selfKill = Scheduler.andThen(fn1(u -> Scheduler.kill(self[0])), Scheduler.succeed(NIL));
        self[0] = EventLoop.rawSpawn((Task) logged("after self-kill", selfKill));
        EventLoop.runEventLoop();
        t.eq("a process killing itself continues", List.of("after self-kill:<>"), log);

        // --- timers ---
        reset();
        for (String[] d : new String[][] {{"30", "c"}, {"10", "a"}, {"20", "b"}, {"0", "zero"}, {"-5", "neg"}}) {
            EventLoop.rawSpawn((Task) logged(d[1], Scheduler.andThen(fn1(v -> Scheduler.succeed(s(d[1]))),
                    Process.sleep(Double.parseDouble(d[0])))));
        }
        EventLoop.runEventLoop();
        t.eq("timers fire by deadline", List.of("neg:\"neg\"", "zero:\"zero\"", "a:\"a\"", "b:\"b\"", "c:\"c\""), log);
        t.eq("no hold remains", 0, EventLoop.holds());
        t.eq("NaN sleeps 1 ms", 1.0, EventLoop.sanitizeDelayMs(Double.NaN));
        t.eq("infinite sleeps 1 ms", 1.0, EventLoop.sanitizeDelayMs(Double.POSITIVE_INFINITY));
        t.eq("beyond 2^31-1 sleeps 1 ms", 1.0, EventLoop.sanitizeDelayMs(1e300));
        t.eq("2^31-1 is kept", 2147483647.0, EventLoop.sanitizeDelayMs(2147483647.0));
        t.eq("0 is a yield", 0.0, EventLoop.sanitizeDelayMs(0));

        // --- Platform.worker ---
        reset();
        Object init = fn1(flags -> Shapes.tuple2(i(0), Platform.batch(list(
                perform(Scheduler.succeed_Int(1), v -> s("one")),
                perform(Scheduler.succeed_Int(2), v -> s("two")),
                Platform.map(fn1(m -> s("mapped " + show(m))), perform(Scheduler.succeed(NIL), v -> s("three"))),
                Platform.leaf(s("NoSuchManager"), NIL)))));
        Object update = fn2((msg, model) -> {
            log.add(show(msg) + " @" + show(model));
            Object cmd = "\"two\"".equals(show(msg))
                    ? perform(Process.sleep(5), v -> s("after sleep"))
                    : none();
            return Shapes.tuple2(i(l(model) + 1), cmd);
        });
        Object subscriptions = fn1(m -> none());
        Object ret = Platform.worker(Shapes.record(init, subscriptions, update));
        t.same("worker returns {}", Empty.INSTANCE, ret);
        t.eq("a batch's commands run last first; Cmd.map applies; update chains",
                List.of("\"mapped \"three\"\" @0", "\"two\" @1", "\"one\" @2", "\"after sleep\" @3"), log);
        t.shows("the model is threaded", "4", Effects.model());
        t.eq("no hold remains after the worker", 0, EventLoop.holds());
        t.ok("the run queue is empty", EventLoop.idle());

        // --- Flags ---
        reset();
        t.same("no flags type: ()", Empty.INSTANCE, Flags.make(null));
        TypeTable tt = TypeTable.parse("ecotypetable 1\n"
                + "types 5\n0 0 0\n1 0 4\n2 0 3\n3 3 0 3\n4 0 5\n"
                + "fields 3\n0 0\n1 1\n2 2\n"
                + "strings 3\ncount\nlabel\nenabled\n");
        TypeTable.install(tt);
        Platform.registerFlagsType(4);
        t.same("() flags, none given", Empty.INSTANCE, Flags.make(null));
        t.same("() flags ignore what is given", Empty.INSTANCE, Flags.make("[1,2]"));
        Platform.registerFlagsType(3);
        Object flags = Flags.make("{\"label\":\"x\",\"count\":42,\"enabled\":true,\"extra\":null}");
        t.ok("record flags", flags instanceof Record);
        Record ff = (Record) flags;
        t.eq("record flags: Int", 42L, ff.get(0));
        t.eq("record flags: String", "x", ff.get(1));
        t.same("record flags: Bool", Boolean.TRUE, ff.get(2));
        t.same("record flags: empty String is Empty", Empty.INSTANCE,
                ((Record) Flags.make("{\"label\":\"\",\"count\":4.0,\"enabled\":false}")).get(1));

        // --- Debug rendering ---
        t.eq("a Task prints <task>", "<task>", Printer.toStringUntyped(Scheduler.succeed(NIL)));
        t.done();
    }
}
