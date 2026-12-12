package eco.kernel.platform;

import java.util.List;

/**
 * An effect manager (PlatformRuntime::ManagerInfo; scheduler-and-services.md "Effect managers"): its
 * initial state, its handler for each batch of effects, its handler for messages it sends itself,
 * and the maps that apply the program's {@code Cmd.map}/{@code Sub.map} taggers to its commands and
 * subscriptions. Every returned Task must succeed with the manager's new state without parking
 * (LIVE_004): {@link Effects} reads the state back right after draining.
 */
public interface Manager {
    /** {@code init : Task Never state}. */
    Task init();

    /** {@code onEffects router cmds subs state}: the commands and subscriptions in gathered order. */
    Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state);

    /** {@code onSelfMsg router msg state}. */
    Task onSelfMsg(Router router, Object msg, Object state);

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
