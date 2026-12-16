package kernel;

import static kernel.support.KT.fn1;
import static kernel.support.KT.fn2;
import static kernel.support.KT.list;

import eco.kernel.elm.Platform;
import eco.kernel.elm.Time;
import eco.kernel.elm.time.LocalZone;
import eco.runtime.platform.Effects;
import eco.runtime.platform.ElmProcess;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Instant;
import java.time.ZoneId;
import java.time.ZonedDateTime;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * Self-test of the elm/time kernel (eco.kernel.elm.Time) and its effect manager
 * (eco.kernel.elm.time.TimeManager), ports of elm-kernel/src/time/TimeExports.cpp and
 * TimeEffectManager.cpp.
 *
 * <ul>
 *   <li>{@code now}/{@code here}/{@code getZoneName} are Binding Tasks that read afresh each run.
 *   <li>The offset follows glibc's {@code localtime_r} for POSIX {@code TZ} rules (checked against the
 *       JDK's rules for zones whose current rules the POSIX string states, over 2010-2037, and at the
 *       exact transitions) and TZif files (checked against the JDK for stable zones), as the native
 *       kernel's {@code tm_gmtoff}. Pinned by test/eco-divergence/src/TimeZoneNamePosixTzTest.elm
 *       ({@code CET-1CEST,M3.5.0,M10.5.0/3} gives 60 or 120) and test/elm-time/src/TimeHereTzUtcTest.elm
 *       ({@code UTC0} gives 0).
 *   <li>The zone name: {@code zoneNameFromTz} cases, including TimeZoneNamePathTzTest's path form.
 *   <li>{@code Time.every} through a worker: one entry per interval, taggers in subscription order
 *       with the same time per round (TimeEveryDuplicateIntervalTest), -0 and +0 coalesced, NaN
 *       skipped, {@code Sub.map} through {@code subMap}, ticks bounded at 1 ms for 0/negative/infinite
 *       intervals (TimeEveryZeroIntervalTest), and the program ending once the subscription is dropped.
 * </ul>
 */
public final class TimeTest {
    private TimeTest() {}

    private static final KT t = KT.start("TimeTest");

    private static long epoch(String iso) {
        return Instant.parse(iso).getEpochSecond();
    }

    /** Runs {@code task} as a process to quiescence and returns its result value. */
    private static Object run(Object task) {
        ElmProcess p = EventLoop.rawSpawn((Task) task);
        EventLoop.runEventLoop();
        t.ok("task finished", !p.isLive() && p.root().ctor == Task.SUCCEED);
        return p.root().value();
    }

    private static void reset() {
        EventLoop.reset();
        Effects.reset();
    }

    public static void main(String[] args) {
        tasks();
        posixRules();
        tzifFiles();
        zoneNames();
        every();
        t.done();
    }

    private static void tasks() {
        reset();
        Object millisToPosix = fn1(ms -> Shapes.custom(0, new Object[] {ms}));
        Object now = Time.now(millisToPosix);
        long before = System.currentTimeMillis();
        Object p1 = run(now);
        long after = System.currentTimeMillis();
        long ms1 = (Long) ((Custom) p1).get(0);
        t.ok("now reads the clock when run", ms1 >= before && ms1 <= after);
        try {
            Thread.sleep(5);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        long ms2 = (Long) ((Custom) run(now)).get(0);
        t.ok("the same now Task reads the clock again", ms2 >= ms1 + 5);

        Custom zone = (Custom) run(Time.here(Empty.INSTANCE));
        t.eq("here: Zone ctor 0", 0, zone.tag());
        t.eq("here: offset is LocalZone's", (long) LocalZone.offsetMinutes(), zone.get(0));
        t.ok("here: offset is a Long", zone.get(0) instanceof Long);
        t.same("here: no eras", Empty.INSTANCE, zone.get(1));

        Custom name = (Custom) run(Time.getZoneName(Empty.INSTANCE));
        String n = LocalZone.name();
        if (n.isEmpty()) {
            t.eq("getZoneName: Offset", 1, name.tag());
            t.eq("getZoneName: offset", (long) LocalZone.offsetMinutes(), name.get(0));
        } else {
            t.eq("getZoneName: Name", 0, name.tag());
            t.eq("getZoneName: the name", n, name.get(0));
        }
        Custom every = (Custom) Time.setInterval(20.0, Empty.INSTANCE);
        t.eq("setInterval builds Every", 0, every.tag());
        t.eq("setInterval interval", 20.0, every.get(0));
    }

    private static void at(String tz, String iso, long want) {
        t.eq("TZ=" + tz + " at " + iso, want, LocalZone.gmtoff(tz, epoch(iso)));
    }

    /** Compares the POSIX rule {@code tz} with the JDK's {@code zone} every 7 hours over [from, to). */
    private static void sameAsJdk(String tz, String zone, int fromYear, int toYear) {
        ZoneId z = ZoneId.of(zone);
        long start = ZonedDateTime.of(fromYear, 1, 1, 0, 0, 0, 0, ZoneId.of("UTC")).toEpochSecond();
        long end = ZonedDateTime.of(toYear, 1, 1, 0, 0, 0, 0, ZoneId.of("UTC")).toEpochSecond();
        int bad = 0;
        String first = null;
        for (long s = start; s < end; s += 7 * 3600 + 13) {
            long want = z.getRules().getOffset(Instant.ofEpochSecond(s)).getTotalSeconds();
            long got = LocalZone.gmtoff(tz, s);
            if (want != got) {
                bad++;
                if (first == null) {
                    first = Instant.ofEpochSecond(s) + " want " + want + " got " + got;
                }
            }
        }
        t.ok(tz + " agrees with " + zone + " " + fromYear + "-" + toYear + (first == null ? "" : ": " + bad + " differ, first " + first), bad == 0);
        // Every transition in the span, to the second.
        int badT = 0;
        String firstT = null;
        var rules = z.getRules();
        var tr = rules.nextTransition(Instant.ofEpochSecond(start));
        while (tr != null && tr.getInstant().getEpochSecond() < end) {
            long s = tr.getInstant().getEpochSecond();
            for (long d : new long[] {-1, 0}) {
                long want = rules.getOffset(Instant.ofEpochSecond(s + d)).getTotalSeconds();
                long got = LocalZone.gmtoff(tz, s + d);
                if (want != got) {
                    badT++;
                    if (firstT == null) {
                        firstT = Instant.ofEpochSecond(s + d) + " want " + want + " got " + got;
                    }
                }
            }
            tr = rules.nextTransition(tr.getInstant());
        }
        t.ok(tz + " transitions as " + zone + (firstT == null ? "" : ": " + badT + " differ, first " + firstT), badT == 0);
    }

    private static void posixRules() {
        // TimeZoneNamePosixTzTest's rule: CET in winter, CEST in summer, switching at 01:00 UTC.
        String cet = "CET-1CEST,M3.5.0,M10.5.0/3";
        at(cet, "2026-01-15T12:00:00Z", 3600);
        at(cet, "2026-07-01T12:00:00Z", 7200);
        at(cet, "2026-03-29T00:59:59Z", 3600);
        at(cet, "2026-03-29T01:00:00Z", 7200);
        at(cet, "2026-10-25T00:59:59Z", 7200);
        at(cet, "2026-10-25T01:00:00Z", 3600);
        sameAsJdk(cet, "Europe/Paris", 2000, 2038);
        sameAsJdk("EST5EDT,M3.2.0,M11.1.0", "America/New_York", 2008, 2038);
        sameAsJdk("AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia/Sydney", 2009, 2038);
        sameAsJdk("NZST-12NZDT,M9.5.0,M4.1.0/3", "Pacific/Auckland", 2008, 2038);
        sameAsJdk("<+0530>-5:30", "Asia/Kolkata", 1990, 2038);
        sameAsJdk("<-03>3", "America/Argentina/Buenos_Aires", 2010, 2038);
        // TimeHereTzUtcTest
        at("UTC0", "2026-06-01T00:00:00Z", 0);
        // A DST name without an offset is one hour ahead; without rules, glibc's US default.
        at("ABC3DEF", "2026-01-15T12:00:00Z", -3 * 3600);
        at("ABC3DEF", "2026-07-01T12:00:00Z", -2 * 3600);
        at("ABC3DEF", "2026-03-08T04:59:59Z", -3 * 3600);
        at("ABC3DEF", "2026-03-08T05:00:00Z", -2 * 3600);
        // Offsets with minutes and seconds; hours clamp at 24, minutes and seconds at 59.
        at("XYZ-5:30:15", "2026-01-01T00:00:00Z", 5 * 3600 + 30 * 60 + 15);
        at("XYZ+99:99:99", "2026-01-01T00:00:00Z", -(24 * 3600 + 59 * 60 + 59));
        // Names: fewer than three letters, or an unquoted digit, is no zone: UTC.
        at("AB1", "2026-01-01T00:00:00Z", 0);
        at("XYZ", "2026-01-01T00:00:00Z", 0);
        at("<AB>-1", "2026-01-01T00:00:00Z", 0);
        at("<ABC>-1", "2026-01-01T00:00:00Z", 3600);
        // Jn ignores Feb 29; n counts it.
        at("AAA0BBB,J60/0,J300/0", "2024-02-29T23:59:59Z", 0);
        at("AAA0BBB,J60/0,J300/0", "2024-03-01T00:00:00Z", 3600);
        at("AAA0BBB,59/0,300/0", "2024-02-29T00:00:00Z", 3600);
        at("AAA0BBB,59/0,300/0", "2025-02-28T23:59:59Z", 0);
        at("AAA0BBB,59/0,300/0", "2025-03-01T00:00:00Z", 3600);
        // A rule that does not parse leaves glibc's zeroed rules (day 0, 00:00): the start, at 00:00 CET
        // on 1 January, is after the end, at 00:00 CEST, so all year is CEST.
        at("CET-1CEST,X", "2026-07-01T00:00:00Z", 7200);
    }

    private static void tzifFiles() {
        String zi = "/usr/share/zoneinfo";
        if (!Files.isRegularFile(Path.of(zi, "Europe/Paris"))) {
            System.out.println("TimeTest: no " + zi + "; TZif checks skipped");
            return;
        }
        for (String z : List.of("Europe/Paris", "America/New_York", "Australia/Sydney", "Asia/Kolkata",
                "Europe/London", "Asia/Tokyo", "Pacific/Auckland")) {
            if (System.getenv("TZDIR") == null) {
                sameAsJdk(z, z, 1980, 2045);
            }
            sameAsJdk(":" + zi + "/" + z, z, 1980, 2045);
        }
        // TimeZoneNamePathTzTest's TZ, at a summer and a winter instant.
        at(":/usr/share/zoneinfo/Europe/Paris", "2026-07-01T00:00:00Z", 7200);
        at(":/usr/share/zoneinfo/Europe/Paris", "2026-01-01T00:00:00Z", 3600);
        // UTC files; the empty TZ is UTC; a missing file falls back to the POSIX parse.
        at(":" + zi + "/Etc/UTC", "2026-07-01T00:00:00Z", 0);
        at("", "2026-07-01T00:00:00Z", 0);
        at(":/no/such/file", "2026-07-01T00:00:00Z", 0);
        at(zi, "2026-07-01T00:00:00Z", 0); // a directory is not a TZif file
    }

    private static void zoneNames() {
        t.eq("IANA id", "Europe/Paris", LocalZone.zoneNameFromTz("Europe/Paris"));
        t.eq("IANA id with a colon", "Europe/Paris", LocalZone.zoneNameFromTz(":Europe/Paris"));
        // TimeZoneNamePathTzTest
        t.eq("path form", "Europe/Paris", LocalZone.zoneNameFromTz(":/usr/share/zoneinfo/Europe/Paris"));
        t.eq("path form, no colon", "America/New_York", LocalZone.zoneNameFromTz("/x/zoneinfo/America/New_York"));
        // TimeZoneNamePosixTzTest: a POSIX rule names no zone.
        t.eq("POSIX rule", "", LocalZone.zoneNameFromTz("CET-1CEST,M3.5.0,M10.5.0/3"));
        t.eq("UTC0", "", LocalZone.zoneNameFromTz("UTC0"));
        t.eq("Etc/GMT+5", "Etc/GMT+5", LocalZone.zoneNameFromTz("Etc/GMT+5"));
        t.eq("GMT-14", "GMT-14", LocalZone.zoneNameFromTz("GMT-14"));
        t.eq("Port-au-Prince", "America/Port-au-Prince", LocalZone.zoneNameFromTz("America/Port-au-Prince"));
        t.eq("lone colon", "", LocalZone.zoneNameFromTz(":"));
        t.eq("dot-dot", "", LocalZone.zoneNameFromTz("../../etc/passwd"));
        t.eq("absolute path outside zoneinfo", "", LocalZone.zoneNameFromTz("/etc/localtime"));
        t.ok("double slash is not IANA-shaped", !LocalZone.isIanaShapedZoneId("a//b"));
        t.ok("trailing slash", !LocalZone.isIanaShapedZoneId("Europe/"));
        t.ok("GMT+ without digits", !LocalZone.isIanaShapedZoneId("GMT+"));
        t.ok("GMT+5x", !LocalZone.isIanaShapedZoneId("GMT+5x"));
        t.ok("GMT+5 not last", !LocalZone.isIanaShapedZoneId("GMT+5/X"));
        t.ok("digit start", !LocalZone.isIanaShapedZoneId("1abc"));
        t.ok("underscore and dash", LocalZone.isIanaShapedZoneId("A_b-c/D"));
        if (System.getenv("TZDIR") == null && Files.isRegularFile(Path.of("/usr/share/zoneinfo/EST5EDT"))) {
            t.eq("legacy id named by a file", "EST5EDT", LocalZone.zoneNameFromTz("EST5EDT"));
        }
    }

    // --- Time.every through a worker -------------------------------------------------------------

    private record Msg(String name, long ms) {}

    private static final List<Msg> msgs = new ArrayList<>();

    private static Object every(double interval, String name) {
        Object tagger = fn1(posix -> new Msg(name, (Long) ((Custom) posix).get(0)));
        return Platform.leaf(KT.s("Time"), Shapes.custom(0, interval, tagger));
    }

    /** Runs a worker whose subscriptions are {@code subs} while fewer than {@code stopAfter} messages arrived. */
    private static void worker(java.util.function.Supplier<Object> subs, int stopAfter) {
        reset();
        msgs.clear();
        Object none = Platform.batch(Empty.INSTANCE);
        Object init = fn1(flags -> Shapes.tuple2(0L, none));
        Object update = fn2((msg, model) -> {
            msgs.add((Msg) msg);
            return Shapes.tuple2((Long) model + 1, none);
        });
        Object subscriptions = fn1(model -> (Long) model >= stopAfter ? none : subs.get());
        Object ret = Platform.worker(Shapes.record(init, subscriptions, update));
        t.same("worker returns {}", Empty.INSTANCE, ret);
        t.eq("no hold remains after the worker", 0, EventLoop.holds());
    }

    private static String names() {
        StringBuilder sb = new StringBuilder();
        for (Msg m : msgs) {
            sb.append(m.name);
        }
        return sb.toString();
    }

    private static void every() {
        // TimeEveryDuplicateIntervalTest: A, B and C (through Sub.map) share 20 ms.
        Object wrap = fn1(m -> new Msg("W" + ((Msg) m).name, ((Msg) m).ms));
        worker(() -> Platform.batch(list(every(20, "A"), every(20, "B"), Platform.map(wrap, every(20, "C")))), 9);
        t.eq("three rounds in subscription order, Sub.map applied", "ABWCABWCABWC", names());
        boolean same = true;
        boolean later = true;
        for (int r = 0; r < 3; r++) {
            same &= msgs.get(3 * r).ms == msgs.get(3 * r + 1).ms && msgs.get(3 * r).ms == msgs.get(3 * r + 2).ms;
            if (r > 0) {
                later &= msgs.get(3 * r).ms >= msgs.get(3 * r - 3).ms + 19;
            }
        }
        t.ok("same time per round", same);
        t.ok("rounds about 20 ms apart", later);

        // -0 and +0 are one interval (taggers in order); NaN never ticks.
        worker(() -> Platform.batch(list(every(-0.0, "N"), every(Double.NaN, "X"), every(0.0, "P"))), 4);
        t.eq("-0 and +0 coalesce, NaN skipped", "NPNP", names());

        // TimeEveryZeroIntervalTest: 0, -5 and infinity tick at most once a millisecond each.
        long start = System.nanoTime();
        worker(() -> Platform.batch(list(every(0, "Z"), every(-5, "M"), every(Double.POSITIVE_INFINITY, "I"))), 60);
        long elapsedMs = (System.nanoTime() - start) / 1_000_000;
        t.eq("sixty messages", 60, msgs.size());
        t.ok("bounded at 1 ms per tick (" + elapsedMs + " ms for 20 rounds)", elapsedMs >= 19);
        t.ok("each interval ticks", names().contains("Z") && names().contains("M") && names().contains("I"));

        // A changed tagger takes effect on the running chain (the entry is kept, its taggers replaced).
        worker(() -> {
            Object a = every(10, msgs.size() < 2 ? "a" : "b");
            return Platform.batch(list(a));
        }, 4);
        t.eq("taggers replaced on a surviving interval", "aabb", names());
    }
}
