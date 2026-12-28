package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Platform;
import eco.kernel.elm.Scheduler;
import eco.kernel.system.io.HandleTable;
import eco.kernel.system.io.Ref;
import eco.runtime.platform.Effects;
import eco.runtime.platform.ElmProcess;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Flags;
import eco.runtime.platform.KeyedSubs;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Managers;
import eco.runtime.platform.PortHost;
import eco.runtime.platform.Ports;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import kernel.support.KT;

/**
 * The platform services of plans/jvm-phase2-02-platform.md (design_docs/jvm-backend/kernels-and-platform.md §2):
 * holds and the loop's exit rule, cross-thread {@code post} under load, service work and its errors,
 * {@code Tasks.blocking}/{@code Tasks.binding} with kill, callback timers, effect-manager dispatch in
 * the native (libstdc++ unordered_map) order, {@code KeyedSubs} diffing, ports round trips through an
 * in-test echo host, the handle facility, and (in a child JVM) {@code EcoMain.exit} with holds
 * outstanding: exit code, exit hooks and flush order.
 */
public final class PlatformServicesTest {
    private PlatformServicesTest() {}

    private static final List<String> log = Collections.synchronizedList(new ArrayList<>());

    private static void reset() {
        EventLoop.reset();
        Effects.reset();
        Ports.reset();
        Flags.reset();
        log.clear();
    }

    /** Runs the loop on this thread with a watchdog; returns the elapsed milliseconds. */
    private static long runLoop() {
        long t0 = System.nanoTime();
        EventLoop.runEventLoop();
        return (System.nanoTime() - t0) / 1_000_000;
    }

    private static Object worker(Closure.Fn1 init, Closure.Fn2 update, Closure.Fn1 subs) {
        return Platform.worker(Shapes.record(fn1(init), fn1(subs), fn2(update)));
    }

    public static void main(String[] args) throws Exception {
        KT t = KT.start("PlatformServicesTest");

        // --- Holds keep the loop alive; a release from another thread wakes it -------------------------
        reset();
        EventLoop.Hold h = EventLoop.acquireHold("test");
        t.eq("one hold", 1, EventLoop.holds());
        Thread.ofVirtual().start(() -> {
            sleep(100);
            h.release();
        });
        long ms = runLoop();
        t.ok("loop waited for the hold (" + ms + " ms)", ms >= 80);
        t.eq("no hold left", 0, EventLoop.holds());
        h.release();
        t.eq("release is idempotent", 0, EventLoop.holds());
        t.ok("hold reports released", h.isReleased());

        // A hold voided by reset does nothing when released.
        reset();
        EventLoop.Hold stale = EventLoop.acquireHold("stale");
        EventLoop.reset();
        stale.release();
        t.eq("a voided hold does not go negative", 0, EventLoop.holds());

        // --- post from many threads under load ----------------------------------------------------------
        reset();
        final int threads = 8;
        final int perThread = 20_000;
        AtomicInteger delivered = new AtomicInteger();
        int[] onEco = {0};
        Thread eco = Thread.currentThread();
        AtomicBoolean offThread = new AtomicBoolean();
        for (int i = 0; i < threads; i++) {
            EventLoop.Hold hold = EventLoop.acquireHold("poster");
            Thread.ofPlatform().start(() -> {
                for (int k = 0; k < perThread; k++) {
                    EventLoop.post(() -> {
                        if (Thread.currentThread() != eco) {
                            offThread.set(true);
                        }
                        onEco[0]++;
                        delivered.incrementAndGet();
                    });
                }
                hold.release();
            });
        }
        runLoop();
        t.eq("every posted runnable ran", threads * perThread, onEco[0]);
        t.ok("all on the eco thread", !offThread.get());

        // --- runOnService: result, error, error without handler, cancel ---------------------------------
        reset();
        Object[] got = new Object[3];
        EventLoop.runOnService(() -> "done", r -> got[0] = r, e -> got[0] = e);
        EventLoop.runOnService(() -> {
            throw new java.io.IOException("boom");
        }, r -> got[1] = r, e -> got[1] = e.getMessage());
        EventLoop.ServiceCall cancelled = EventLoop.runOnService(() -> {
            Thread.sleep(60_000);
            return "late";
        }, r -> got[2] = r, e -> got[2] = e);
        cancelled.cancel();
        ms = runLoop();
        t.eq("service result", "done", got[0]);
        t.eq("service error to onError", "boom", got[1]);
        t.eq("cancelled service delivers nothing", null, got[2]);
        t.ok("cancel released its hold at once (" + ms + " ms)", ms < 10_000);
        reset();
        EventLoop.runOnService(() -> {
            throw new IllegalStateException("unhandled");
        }, r -> {}, null);
        t.throwsA("service error without onError rethrows on the eco thread", IllegalStateException.class,
                EventLoop::runEventLoop);

        // --- Tasks.blocking ------------------------------------------------------------------------------
        reset();
        ElmProcess p = EventLoop.rawSpawn(Tasks.blocking(() -> 6 * 7, v -> Tasks.succeed((long) v)));
        runLoop();
        t.shows("blocking succeeds", "42", p.root().value());
        reset();
        p = EventLoop.rawSpawn((Task) Scheduler.onError(fn1(e -> Scheduler.succeed(e)),
                Tasks.blocking(() -> {
                    throw new java.io.FileNotFoundException("nope");
                }, v -> Tasks.succeed(v), e -> Tasks.fail(s(e.getMessage())))));
        runLoop();
        t.shows("blocking error maps to fail", "\"nope\"", p.root().value());

        // --- kill of a blocked task: Process.kill interrupts the service thread, releases holds ---------
        reset();
        AtomicBoolean interrupted = new AtomicBoolean();
        CountDownLatch started = new CountDownLatch(1);
        Task blocked = Tasks.blocking(() -> {
            started.countDown();
            try {
                Thread.sleep(60_000);
            } catch (InterruptedException e) {
                interrupted.set(true);
                throw e;
            }
            return "never";
        }, v -> {
            log.add("delivered");
            return Tasks.succeed(v);
        });
        ElmProcess victim = EventLoop.rawSpawn(blocked);
        EventLoop.drain();
        t.ok("blocked task holds the loop", EventLoop.holds() >= 1);
        EventLoop.scheduleCallback(50, () -> EventLoop.kill(victim));
        ms = runLoop();
        started.await(5, TimeUnit.SECONDS);
        sleep(50);
        t.ok("killed blocking task let the loop exit (" + ms + " ms)", ms < 10_000);
        t.ok("service thread interrupted", interrupted.get());
        t.eq("killed task delivered nothing", List.of(), log);
        t.ok("victim no longer live", !victim.isLive());

        // --- Tasks.binding: completion from another thread; completion after kill ignored --------------
        reset();
        p = EventLoop.rawSpawn(Tasks.binding(done -> {
            Thread.ofVirtual().start(() -> {
                sleep(20);
                done.succeed(7L);
            });
            return null;
        }));
        runLoop();
        t.shows("binding completed off-thread", "7", p.root().value());
        reset();
        Tasks.Completion[] keep = new Tasks.Completion[1];
        AtomicBoolean killRan = new AtomicBoolean();
        ElmProcess q = EventLoop.rawSpawn(Tasks.binding(done -> {
            keep[0] = done;
            return () -> killRan.set(true);
        }));
        EventLoop.drain();
        t.eq("parked binding holds", 1, EventLoop.holds());
        EventLoop.kill(q);
        t.ok("kill action ran", killRan.get());
        t.eq("kill released the hold", 0, EventLoop.holds());
        keep[0].succeed(1L);
        runLoop();
        t.ok("completion after kill ignored", !q.isLive() && q.root().ctor == Task.BINDING);

        // --- Callback timers: deadline order, withdraw -------------------------------------------------
        reset();
        EventLoop.scheduleCallback(30, () -> log.add("30"));
        EventLoop.scheduleCallback(10, () -> log.add("10a"));
        EventLoop.scheduleCallback(10, () -> log.add("10b"));
        EventLoop.Timer w = EventLoop.scheduleCallback(20, () -> log.add("20"));
        EventLoop.withdraw(w);
        t.eq("timer holds", 3, EventLoop.holds());
        runLoop();
        t.eq("timers by deadline, then scheduling order; withdrawn skipped", List.of("10a", "10b", "30"),
                new ArrayList<>(log));

        // --- Quiescence listener ---------------------------------------------------------------------
        reset();
        int[] rounds = {0};
        EventLoop.addQuiescenceListener(() -> {
            rounds[0]++;
            if (rounds[0] < 3) {
                EventLoop.scheduleCallback(1, () -> log.add("tick"));
                return true;
            }
            return false;
        });
        runLoop();
        t.eq("quiescence listener rounds", 3, rounds[0]);
        t.eq("listener-started work ran", 2, log.size());

        // --- requestStop with a hold outstanding --------------------------------------------------------
        reset();
        EventLoop.acquireHold("forever");
        AtomicBoolean hook = new AtomicBoolean();
        EventLoop.addStopHook(() -> hook.set(true));
        EventLoop.scheduleCallback(10, EventLoop::requestStop);
        ms = runLoop();
        t.ok("stop returns with a hold live", EventLoop.holds() == 1 && ms < 10_000);
        t.ok("stop hook ran", hook.get());

        // --- Manager dispatch and setup order: the native unordered_map orders --------------------------
        reset();
        List<String> setup = new ArrayList<>();
        List<String> dispatch = new ArrayList<>();
        String letters = "abcdefghijklmnopqrstuvwxyz";
        Router[] routerA = new Router[1];
        for (char c : letters.toCharArray()) {
            String home = String.valueOf(c);
            Managers.register(home, new Manager() {
                @Override
                public Task init() {
                    setup.add(home);
                    return Task.succeed(Empty.INSTANCE);
                }

                @Override
                public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
                    dispatch.add(home);
                    if (home.equals("a")) {
                        routerA[0] = router;
                        if (state == Empty.INSTANCE) {
                            router.sendToApp(i(1)); // a second dispatch, queued behind this one
                        }
                        return Task.succeed(s("again"));
                    }
                    return Task.succeed(state);
                }
            });
        }
        t.ok("isRegistered", Managers.isRegistered("q") && !Managers.isRegistered("zz"));
        worker(f -> Shapes.tuple2(i(0), Platform.batch(NIL)), (msg, model) -> Shapes.tuple2(msg, Platform.batch(NIL)),
                m -> Platform.batch(NIL));
        // Expected: the libstdc++ orders for keys Time Http Task Random a..z (NativeHashOrderTest), letters only.
        t.eq("setupEffects order (managers_)", letters("z i j c p u b Http Random y Task d k h n e a f Time g l m q r s o v t w x"),
                setup);
        List<String> first = dispatch.subList(0, Math.min(26, dispatch.size()));
        List<String> second = dispatch.size() > 26 ? dispatch.subList(26, dispatch.size()) : List.of();
        t.eq("first dispatch order (effectsScratch_)",
                letters("x d k Random y Http b Task p u n h c j i z w e a f Time g l m q r s v o t"), first);
        t.eq("second dispatch order (scratch after clear)",
                letters("x w t v o s r q m l g Time f a e n h k d Task y Random Http b u p c j i z"), second);

        // --- Cmd and Sub through a Java manager; subscriptions re-evaluated after each update -----------
        reset();
        List<String> seen = new ArrayList<>();
        Managers.register("Clock", new Manager() {
            @Override
            public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
                seen.add("cmds=" + cmds.size() + " subs=" + subs.size());
                for (int k = cmds.size() - 1; k >= 0; k--) {
                    router.sendToApp(((Custom) cmds.get(k)).get(0));
                }
                return Task.succeed(state);
            }

            @Override
            public boolean hasCmdMap() {
                return true;
            }

            @Override
            public Object cmdMap(Object f, Object cmd) {
                return Shapes.custom(0, Closure.apply1(f, ((Custom) cmd).get(0)));
            }
        });
        Object ping1 = Platform.leaf(s("Clock"), Shapes.custom(0, i(1)));
        Object ping2 = Platform.leaf(s("Clock"), Shapes.custom(0, i(2)));
        Object tick = Platform.leaf(s("Clock"), Shapes.custom(0, i(0)));
        List<Long> updates = new ArrayList<>();
        int[] subsCalls = {0};
        worker(f -> Shapes.tuple2(i(0), Platform.map(fn1(v -> i(l(v) * 10)), Platform.batch(list(ping1, ping2)))),
                (msg, model) -> {
                    updates.add(l(msg));
                    return Shapes.tuple2(i(l(model) + 1), Platform.batch(NIL));
                },
                m -> {
                    subsCalls[0]++;
                    return l(m) < 2 ? Platform.batch(list(tick)) : Platform.batch(NIL);
                });
        t.eq("commands last first, mapped through cmdMap", List.of(20L, 10L), updates);
        t.eq("subscriptions after init and after each update", 3, subsCalls[0]);
        t.eq("onEffects per dispatch with gathered lists", List.of("cmds=2 subs=1", "cmds=0 subs=1", "cmds=0 subs=0"),
                seen);

        // --- KeyedSubs ---------------------------------------------------------------------------------
        List<String> ks = new ArrayList<>();
        KeyedSubs<String, String> subs = new KeyedSubs<>(o -> (String) o, new KeyedSubs.Handler<>() {
            @Override
            public String start(String key, List<Object> list) {
                ks.add("start " + key + list.size());
                return "run-" + key;
            }

            @Override
            public void update(String key, String state, List<Object> list) {
                ks.add("update " + key + list.size());
            }

            @Override
            public void stop(String key, String state) {
                ks.add("stop " + state);
            }
        });
        subs.sync(List.of("a", "b", "a"));
        subs.sync(List.of("b", "c"));
        subs.stopAll();
        t.eq("KeyedSubs diff", List.of("start a2", "start b1", "stop run-a", "update b1", "start c1", "stop run-b",
                "stop run-c"), ks);

        // --- Ports: echo host round trip, buffering before the first subscriber ------------------------
        reset();
        Platform.registerOutgoingPort(s("echoOut"), 3);
        Platform.registerIncomingPort(s("echoIn"), 3);
        t.eq("port names", List.of("echoOut", "echoIn"), Ports.names());
        t.ok("port kinds", Ports.isIncoming("echoIn") && !Ports.isIncoming("echoOut"));
        t.eq("send to an outgoing port refused", Ports.SEND_NOT_A_PORT, Ports.send("echoOut", i(1)));
        t.eq("typed send of another type rejected", Ports.SEND_REJECTED, Ports.send("echoIn", i(1), 4));
        t.ok("rejection text", Ports.lastError().startsWith("Trying to send an unexpected type of value through port `echoIn`:"));
        Ports.setHost(new PortHost() {
            @Override
            public void attach() {
                Ports.subscribe("echoOut", (v, type) -> {
                    log.add("host got " + show(v));
                    Ports.send("echoIn", v);
                });
            }
        });
        Object echoOut1 = Platform.leaf(s("echoOut"), i(1));
        Object echoOut2 = Platform.leaf(s("echoOut"), i(2));
        List<Long> back = new ArrayList<>();
        worker(f -> Shapes.tuple2(i(0), Platform.batch(list(echoOut1, echoOut2))),
                (msg, model) -> {
                    back.add(l(msg));
                    return Shapes.tuple2(i(l(model) + 1), l(msg) == 2 ? Platform.leaf(s("echoOut"), i(3))
                            : Platform.batch(NIL));
                },
                m -> l(m) < 3 ? Platform.leaf(s("echoIn"), fn1(v -> i(l(v) * 1))) : Platform.batch(NIL));
        t.eq("host saw the batch last first, then the reply", List.of("host got 2", "host got 1", "host got 3"),
                new ArrayList<>(log));
        t.eq("program got every echo", List.of(2L, 1L, 3L), back);
        t.eq("no hold left after ports", 0, EventLoop.holds());

        // Payloads sent before the first subscriber are buffered and handed to it.
        reset();
        Platform.registerOutgoingPort(s("out"), 3);
        worker(f -> Shapes.tuple2(i(0), Platform.leaf(s("out"), i(9))), (msg, model) -> Shapes.tuple2(model, Platform.batch(NIL)),
                m -> Platform.batch(NIL));
        List<String> late = new ArrayList<>();
        Ports.subscribe("out", (v, type) -> late.add(show(v)));
        t.eq("buffered payload goes to the first subscriber", List.of("9"), late);

        // A send from another thread, held by a HOST hold.
        reset();
        Platform.registerIncomingPort(s("inp"), 3);
        EventLoop.Hold hostHold = EventLoop.acquireHold(EventLoop.HoldKind.HOST, "test host");
        t.ok("a host hold is not busy", !EventLoop.busy());
        Ports.setHost(() -> Thread.ofVirtual().start(() -> {
            sleep(30);
            Ports.send("inp", i(5));
            hostHold.release();
        }));
        List<Long> fromHost = new ArrayList<>();
        worker(f -> Shapes.tuple2(i(0), Platform.batch(NIL)), (msg, model) -> {
            fromHost.add(l(msg));
            return Shapes.tuple2(model, Platform.batch(NIL));
        }, m -> Platform.leaf(s("inp"), fn1(v -> v)));
        t.eq("cross-thread port send delivered", List.of(5L), fromHost);

        // --- Handles -------------------------------------------------------------------------------------
        HandleTable<String> table = new HandleTable<>();
        long a = table.add("x");
        long b = table.add("y");
        t.ok("handle ids count from 1", a == 1 && b == 2);
        t.eq("remove", "x", table.remove(a));
        t.eq("ids are not reused", 3L, table.add("z"));
        Ref<Integer> ref = Ref.of(1);
        ref.set(2);
        t.eq("ref", 2, ref.get());
        t.eq("ref prints as internals", "<internals>", ref.debugRender());

        // --- EcoMain.exit with holds outstanding, in a child JVM ----------------------------------------
        String java = ProcessHandle.current().info().command().orElse("java");
        Process child = new ProcessBuilder(java, "-cp", System.getProperty("java.class.path"),
                "kernel.support.ExitProgram").redirectErrorStream(false).start();
        String out = read(child.getInputStream());
        String err = read(child.getErrorStream());
        boolean finished = child.waitFor(60, TimeUnit.SECONDS);
        t.ok("exit program finished", finished);
        t.eq("exit code with holds outstanding", 7, child.exitValue());
        t.eq("stdout flushed, then exit hooks latest first", "before exit\nhook 2\nhook 1\n", out);
        t.eq("stderr flushed", "err line\n", err);

        t.done();
    }

    private static List<String> letters(String order) {
        List<String> out = new ArrayList<>();
        for (String k : order.split(" ")) {
            if (k.length() == 1) {
                out.add(k);
            }
        }
        return out;
    }

    private static String read(InputStream in) throws java.io.IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        in.transferTo(b);
        return b.toString(StandardCharsets.UTF_8);
    }

    private static void sleep(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }
}
