package eco.kernel.elm.time;

import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.KSlot;
import eco.runtime.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.LongDeque;
import eco.runtime.LongMap;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayList;
import java.util.List;

/**
 * The effect manager of elm/time, home {@code "Time"}: a port of
 * elm-kernel/src/time/TimeEffectManager.cpp. It is what makes {@code Time.every} deliver messages;
 * the compiled Elm {@code onEffects} of the stock package is never run (RA-kernels.md section 3).
 *
 * <p>Subscriptions only ({@code Every interval tagger}, constructor 0, TimeCtors.hpp). Each
 * {@link #onEffects} keeps one entry per distinct interval (-0 folded to +0, NaN skipped), holding
 * the interval's taggers in subscription order, the router, and a generation. A surviving interval
 * keeps its generation and tick chain with its taggers and router replaced; a dropped one is erased
 * and its recorded tick withdrawn (releasing its hold). Each entry drives a chain of one-shot timers:
 * a tick, when its entry still has its generation, builds one {@code Posix} for the current time,
 * applies each tagger to it in order, sends each message to the program, then schedules the next tick
 * {@code max(1, sanitizeDelayMs(interval))} ms later (Node's {@code setInterval} clamp, decision D30).
 * A tick whose entry is gone or has another generation does nothing and ends its chain.
 *
 * <p>The entries live in this instance (the native {@code g_intervals}); a program gets a fresh manager
 * from the factory {@code eco.kernel.elm.Time} declares. Eco thread only.
 *
 * <p>Order of starts: natively a single {@code onEffects} starts its new intervals in the iteration
 * order of a {@code std::unordered_map<double, ...>}; here they start in first-subscription order. The
 * two differ only when two new intervals tick at the same delay (for example 0, -5 and infinity, all
 * 1 ms), which changes the order of their messages within one millisecond; no test pins that.
 */
public final class TimeManager implements Manager {
    /** The native {@code IntervalState}. */
    private static final class Interval {
        final long generation;
        List<Object> taggers;
        Router router;
        /** The most recently scheduled tick, or null; withdrawn when the interval is dropped. */
        EventLoop.Timer tick;

        Interval(long generation, List<Object> taggers, Router router) {
            this.generation = generation;
            this.taggers = taggers;
            this.router = router;
        }
    }

    /**
     * The entries by interval, keyed by {@link #key} (the interval's bits: the same equality as the
     * {@code Double} keys of a map, with -0 folded); in insertion order, as the LinkedHashMap it was.
     */
    private final LongMap<Interval> intervals = new LongMap<>();

    /** The map key of a folded interval: {@code Double.equals} as a {@code long}, no box. */
    private static long key(double interval) {
        return Double.doubleToLongBits(interval);
    }
    private long nextGeneration = 1;

    /** {@code CTOR_TIME_EVERY} (TimeCtors.hpp:14). */
    static final int CTOR_TIME_EVERY = 0;

    /** Folds -0.0 to +0.0, as the native map's keys are (TimeEffectManager.cpp:146, 257). */
    private static double fold(double interval) {
        return interval == 0.0 ? 0.0 : interval;
    }

    /** {@code tickDelayMs} (TimeEffectManager.cpp:121-128). */
    static double tickDelayMs(double intervalMs) {
        double d = EventLoop.sanitizeDelayMs(intervalMs);
        return d < 1.0 ? 1.0 : d;
    }

    /**
     * {@code scheduleTimerTick} (TimeEffectManager.cpp:130-153): schedules one tick of
     * {@code intervalMs}'s chain with {@code generation}; the timer is recorded as the entry's tick only
     * if the entry still has that generation.
     */
    private void scheduleTick(double intervalMs, long generation) {
        EventLoop.Timer t = EventLoop.scheduleCallback(tickDelayMs(intervalMs), () -> tick(intervalMs, generation));
        Interval e = intervals.get(key(intervalMs));
        if (e != null && e.generation == generation) {
            e.tick = t;
        }
    }

    /**
     * {@code timerTickEvaluator} (TimeEffectManager.cpp:155-206): if the entry still has this
     * generation, one {@code Posix} for the current time to each tagger in order, each message sent with
     * the entry's router, then the next tick. The taggers and router are read before the first send, as
     * natively (a send that changes the subscriptions does not change this round).
     */
    private void tick(double intervalMs, long generation) {
        Interval e = intervals.get(key(intervalMs));
        if (e == null || e.generation != generation) {
            return;
        }
        Router router = e.router;
        List<Object> taggers = e.taggers;
        Object posix = Shapes.customJ(0, System.currentTimeMillis()); // Posix ms
        for (Object tagger : taggers) {
            // The message in the tagger's own result kind (PLAT_MSG_001): a Float message stays raw.
            router.sendToApp(new KSlot().set(posix).mapBy(tagger));
        }
        scheduleTick(intervalMs, generation);
    }

    /** {@code timeInitEvaluator}: {@code Task.succeed []}. */
    @Override
    public Task init() {
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code timeOnEffectsEvaluator} (TimeEffectManager.cpp:208-301). Returns {@code Task.succeed []}. */
    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        LongMap<List<Object>> requested = new LongMap<>();
        for (Object sub : subs) {
            if (sub instanceof Custom c && c.tag() == CTOR_TIME_EVERY) {
                double interval = c.getDouble(0);
                if (Double.isNaN(interval)) {
                    continue;
                }
                long k = key(fold(interval));
                List<Object> taggers = requested.get(k);
                if (taggers == null) {
                    taggers = new ArrayList<>();
                    requested.put(k, taggers);
                }
                taggers.add(c.get(1));
            }
        }

        List<EventLoop.Timer> toCancel = new ArrayList<>();
        LongDeque toStart = new LongDeque();
        for (long k : intervals.keys()) {
            if (!requested.containsKey(k)) {
                Interval e = intervals.remove(k);
                if (e.tick != null) {
                    toCancel.add(e.tick);
                }
            }
        }
        for (long k : requested.keys()) {
            List<Object> taggers = requested.get(k);
            Interval e = intervals.get(k);
            if (e == null) {
                intervals.put(k, new Interval(nextGeneration++, taggers, router));
                toStart.add(k);
            } else {
                e.taggers = taggers;
                e.router = router;
            }
        }
        for (EventLoop.Timer t : toCancel) {
            EventLoop.withdraw(t);
        }
        while (!toStart.isEmpty()) {
            long k = toStart.pollFirst();
            scheduleTick(Double.longBitsToDouble(k), intervals.get(k).generation);
        }
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code timeOnSelfMsgEvaluator}: {@code Task.succeed state}; the manager never mails itself. */
    @Override
    public Task onSelfMsg(Router router, Object msg, Object state) {
        return Task.succeed(state);
    }

    /** Time has no commands; natively its {@code cmdMap} is {@code []}. */
    @Override
    public boolean hasCmdMap() {
        return false;
    }

    @Override
    public boolean hasSubMap() {
        return true;
    }

    /**
     * {@code timeSubMapEvaluator} (TimeEffectManager.cpp:303-339): for an {@code Every}, a new one with
     * the same interval whose tagger is {@code mapper (tagger posix)}; any other value unchanged.
     */
    @Override
    public Object subMap(Object mapper, Object sub) {
        if (!(sub instanceof Custom c) || c.tag() != CTOR_TIME_EVERY) {
            return sub;
        }
        double interval = c.getDouble(0);
        Object tagger = c.get(1);
        Object composed = KSlot.compose(mapper, tagger);
        return Shapes.customDO(CTOR_TIME_EVERY, interval, composed);
    }
}
