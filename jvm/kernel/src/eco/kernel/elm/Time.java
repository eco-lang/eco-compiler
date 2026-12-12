package eco.kernel.elm;

import eco.kernel.elm.time.LocalZone;
import eco.kernel.elm.time.TimeManager;
import eco.kernel.platform.Managers;
import eco.kernel.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/time kernel ({@code Elm_Kernel_Time_*}), a port of elm-kernel-cpp/src/time/TimeExports.cpp,
 * and the declaration of the {@code "Time"} effect manager ({@link TimeManager},
 * TimeEffectManager.cpp). The static initialiser registers the manager as a built-in
 * ({@link Managers#registerBuiltin}), so it takes the native place in the dispatch order (Time, Http,
 * Task: EffectManagerRegistry.cpp:13-22); {@code Effects} loads this class at worker start.
 *
 * <p>{@code now}, {@code here} and {@code getZoneName} return Binding Tasks that read the clock or the
 * zone each time they are stepped, never when built ({@link Tasks#sync}). Values (D4): a {@code Posix}
 * is constructor 0 with a {@code Long}; a {@code Zone} constructor 0 with the offset in minutes east
 * ({@code Long}) and an empty eras list; a {@code ZoneName} is {@code Name String} (0) or
 * {@code Offset Int} (1).
 */
public final class Time {
    private Time() {}

    static {
        Managers.registerBuiltin("Time", TimeManager::new);
    }

    /**
     * {@code Time.now} ({@code Elm_Kernel_Time_now} + {@code timeNowBindingEvaluator},
     * TimeExports.cpp:209-243, 285-302): a Task that, each time it runs, reads the system clock in
     * milliseconds since the epoch and succeeds with {@code millisToPosix ms}.
     */
    public static Object now(Object millisToPosix) {
        return Tasks.sync(() -> Tasks.succeed(Closure.apply1(millisToPosix, System.currentTimeMillis())));
    }

    /**
     * {@code Time.here} ({@code timeHereBody}, TimeExports.cpp:245-251, 304-308): a Task succeeding with
     * the local {@code Zone}: the offset {@code localtime_r} gives now, no eras. The argument is the
     * {@code ()} elm/time applies it to.
     */
    public static Object here(Object unit) {
        return Tasks.sync(() -> Tasks.succeed(Shapes.custom(0, new Object[] {(long) LocalZone.offsetMinutes(), Empty.INSTANCE})));
    }

    /**
     * {@code Time.getZoneName} ({@code timeGetZoneNameBody}, TimeExports.cpp:253-267, 310-315): a Task
     * succeeding with {@code Name} of the local zone's name, or {@code Offset} of the current offset in
     * minutes when no name is found ({@link LocalZone#name}).
     */
    public static Object getZoneName(Object unit) {
        return Tasks.sync(() -> {
            java.lang.String name = LocalZone.name();
            if (!name.isEmpty()) {
                return Tasks.succeed(Shapes.custom(0, new Object[] {name}));
            }
            return Tasks.succeed(Shapes.custom(1, new Object[] {(long) LocalZone.offsetMinutes()}));
        });
    }

    /**
     * {@code Time.setInterval} (TimeExports.cpp:317-326): the {@code Every interval task} value (field 0
     * the interval as a {@code Double}). Never reached natively or here: the Elm {@code onEffects} that
     * calls it is replaced by the Java manager.
     */
    public static Object setInterval(double intervalMs, Object task) {
        return Shapes.custom(0, new Object[] {intervalMs, task});
    }
}
