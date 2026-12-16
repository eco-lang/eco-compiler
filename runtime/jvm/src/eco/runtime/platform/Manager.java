package eco.runtime.platform;

import eco.runtime.Empty;
import java.util.List;

/**
 * An effect manager (PlatformRuntime::ManagerInfo, PlatformRuntime.hpp:70-95;
 * scheduler-and-services.md "Effect managers"), registered with {@link Managers#register} under the
 * home string the compiler passes to {@code Platform.leaf} for its commands and subscriptions. Every
 * effect manager of every package is Java on the JVM, as natively every one is C++: the compiler
 * never emits the Elm {@code onEffects}/{@code onSelfMsg} of an {@code effect module}
 * (Monomorphize.elm:4113, RA-kernels.md §3).
 *
 * <p>Every method runs on the eco thread. Every returned Task must succeed with the manager's new
 * state without parking (LIVE_004): {@link Effects} spawns it, drains the run queue and reads the
 * state back at once; a Task that parks or fails leaves the state unchanged (PlatformRuntime.cpp:458-476).
 * A manager that keeps its real state in Java fields may return {@code Task.succeed(state)} unchanged.
 */
public interface Manager {
    /** {@code init : Task Never state}; by default succeeds with {@code []}. */
    default Task init() {
        return Task.succeed(Empty.INSTANCE);
    }

    /**
     * {@code onEffects router cmds subs state}: the commands and subscriptions of one dispatch, in
     * gathered order (a batch's leaves first to last, the program's taggers already applied, see
     * {@link #hasCmdMap}). Called on every dispatch, with empty lists too: a manager whose
     * subscription list became empty must stop its subscriptions here. Natively the commands of
     * {@code Cmd.batch} are handled last first by the managers that care (PORT_005); the lists here
     * are in bag order and a manager reverses them itself if it must.
     */
    Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state);

    /** {@code onSelfMsg router msg state}: a message the manager mailed itself; by default ignored. */
    default Task onSelfMsg(Router router, Object msg, Object state) {
        return Task.succeed(state);
    }

    /**
     * Whether {@link #cmdMap} is the manager's map for commands. Without one, a mapped command's
     * value gets the taggers applied directly, as a native manager whose {@code cmdMap} is Empty.
     */
    default boolean hasCmdMap() {
        return false;
    }

    /** {@code cmdMap tagger cmd}; {@code tagger} is an Elm closure of one argument. */
    default Object cmdMap(Object tagger, Object cmd) {
        throw new UnsupportedOperationException("cmdMap");
    }

    /** Whether {@link #subMap} is the manager's map for subscriptions. */
    default boolean hasSubMap() {
        return false;
    }

    /** {@code subMap tagger sub}. */
    default Object subMap(Object tagger, Object sub) {
        throw new UnsupportedOperationException("subMap");
    }
}
