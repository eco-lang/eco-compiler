package eco.kernel.elm.random;

import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.platform.KSlot;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Managers;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import java.util.List;

/**
 * elm/random's effect manager, home {@code "Random"}, a port of
 * elm-kernel/src/random/RandomEffectManager.cpp. A command is {@code Generate (Generator f)} (two Customs,
 * constructor 0, one field each) with {@code f : Seed -> (msg, Seed)}, which has the tagger of
 * {@code Random.generate} in it already. The state is the seed for the next command, {@code Seed state
 * increment}, two 32-bit numbers held as raw Ints.
 *
 * <p>elm/random has no kernel functions, so this class declares the manager itself: {@code Effects} loads it
 * at worker start.
 */
public final class RandomManager implements Manager {
    static {
        Managers.registerBuiltin("Random", RandomManager::new);
    }

    /** The increment {@code Random.initialSeed} gives every seed. */
    private static final long SEED_INCREMENT = 1013904223L;

    /** {@code nextSeedState}: {@code Random.next} on the state alone, in 32 bits as in stock Elm. */
    private static long nextSeedState(long state) {
        return (state * 1664525L + SEED_INCREMENT) & 0xFFFFFFFFL;
    }

    /** {@code initialSeedState}: the state of {@code Random.initialSeed x} in stock Elm, which has 32 bits. */
    static long initialSeedState(long x) {
        return nextSeedState((nextSeedState(0) + x) & 0xFFFFFFFFL);
    }

    /** {@code unwrap}: the function of a command, {@code f} in {@code Generate (Generator f)}. */
    private static Closure generatorOf(Object cmd) {
        return (Closure) ((Custom) ((Custom) cmd).get(0)).get(0);
    }

    /** {@code randomInitEvaluator}: the initial seed of the time now, in milliseconds since 1970. */
    @Override
    public Task init() {
        return Task.succeed(Shapes.customJJ(0, initialSeedState(System.currentTimeMillis()), SEED_INCREMENT));
    }

    /**
     * {@code randomOnEffectsEvaluator}: runs each command's generator, last first (Elm 0.19.1 hands a manager a
     * batch's commands in reverse), each with the seed the one before it left, and sends its value before the
     * next runs. Succeeds with the last seed.
     */
    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        Object seed = state;
        for (int i = cmds.size() - 1; i >= 0; i--) {
            Tuple2 pair = (Tuple2) generatorOf(cmds.get(i)).call1(seed);
            seed = pair.get(1);
            router.sendToApp(new KSlot().setFrom(pair, 0));
        }
        return Task.succeed(seed);
    }

    /** {@code randomOnSelfMsgEvaluator}: ignores the message; nothing sends this manager one. */
    @Override
    public Task onSelfMsg(Router router, Object msg, Object state) {
        return Task.succeed(state);
    }

    @Override
    public boolean hasCmdMap() {
        return true;
    }

    /**
     * {@code randomCmdMapEvaluator}: {@code Generate generator} becomes
     * {@code Generate (Random.map tagger generator)}; the tagger runs when the generator does.
     */
    @Override
    public Object cmdMap(Object tagger, Object cmd) {
        Closure generate = generatorOf(cmd);
        Closure mapped = new Closure.Of1() {
            @Override
            public Object call1(Object seed) {
                Tuple2 pair = (Tuple2) generate.call1(seed);
                return pairOf(new KSlot().setFrom(pair, 0).mapBy(tagger), pair.get(1));
            }
        };
        return Shapes.custom(0, Shapes.custom(0, mapped));
    }

    /** The pair {@code (v, seed)}, with {@code v} held in its own kind as compiled code reads it. */
    private static Tuple2 pairOf(KSlot v, Object seed) {
        return switch (v.kind) {
            case Shapes.KIND_INT -> Shapes.tuple2JO(v.j(), seed);
            case Shapes.KIND_FLOAT -> Shapes.tuple2DO(v.d(), seed);
            case Shapes.KIND_CHAR -> Shapes.tuple2CO(v.c(), seed);
            default -> Shapes.tuple2(v.ref, seed);
        };
    }
}
