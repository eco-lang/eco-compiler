package eco.kernel.platform;

import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import java.util.List;

/**
 * elm/core's one effect manager, home {@code "Task"}, in Java as natively it is C++
 * (elm-kernel-cpp/src/core/TaskEffectManager.cpp), not elm/core's Elm {@code Task.onEffects}.
 * A command is {@code Perform task} (a Custom, constructor 0, field 0 the task); carrying it out
 * spawns {@code task |> andThen (sendToApp router)}. No subscriptions; the state is {@code []}.
 */
public final class TaskManager implements Manager {
    /** The home string {@code Task.command} passes to {@code Platform.leaf}. */
    public static final String HOME = "Task";

    /** {@code taskInitEvaluator}: succeeds with {@code []}. */
    @Override
    public Task init() {
        return Task.succeed(Empty.INSTANCE);
    }

    /**
     * {@code taskOnEffectsEvaluator}: for each {@code Perform task}, last first, spawns (queues, does
     * not run) a process running {@code task |> andThen (\v -> sendToApp router v; succeed ())}.
     * Last first because Elm 0.19.1 hands a manager a batch's commands in reverse (PORT_005,
     * test/elm/src/CmdBatchOrderTest.elm). Succeeds with the state unchanged.
     */
    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        Object sendToApp = new SlotCallback() {
            @Override
            Object apply(KSlot msg) {
                router.sendToApp(msg);
                return Task.succeed(Empty.INSTANCE);
            }
        };
        for (int i = cmds.size() - 1; i >= 0; i--) {
            Object inner = ((Custom) cmds.get(i)).get(0);
            EventLoop.rawSpawn(Task.andThen(sendToApp, inner));
        }
        return Task.succeed(state);
    }

    /** {@code taskOnSelfMsgEvaluator}: ignores the message. */
    @Override
    public Task onSelfMsg(Router router, Object msg, Object state) {
        return Task.succeed(state);
    }

    @Override
    public boolean hasCmdMap() {
        return true;
    }

    /**
     * {@code taskCmdMapEvaluator}: {@code Perform task} becomes
     * {@code Perform (task |> andThen (\v -> succeed (tagger v)))}; the tagger runs when the task does.
     */
    @Override
    public Object cmdMap(Object tagger, Object cmd) {
        Object inner = ((Custom) cmd).get(0);
        return Shapes.custom(0, Task.andThen(succeedWith(tagger), inner));
    }

    /** {@code \v -> succeed (tagger v)}: the tagger runs when the task does. */
    public static Closure succeedWith(Object tagger) {
        return new SlotCallback() {
            @Override
            Object apply(KSlot v) {
                return v.mapBy(tagger).succeed();
            }
        };
    }

    /**
     * A kernel continuation that takes its argument in its own kind (native {@code setClosureParamKind}):
     * it overrides the entries the scheduler calls for a result of each kind ({@code call1},
     * {@code call_J_O}, {@code call_D_O}, {@code call_C_O}), so a raw Int, Float or Char result reaches
     * {@link #apply} without a box.
     */
    abstract static class SlotCallback extends Closure.Of1 {
        abstract Object apply(KSlot v);

        @Override
        public Object call1(Object v) {
            return apply(new KSlot().set(v));
        }

        @Override
        public Object call_J_O(long v) {
            return apply(new KSlot().setJ(v));
        }

        @Override
        public Object call_D_O(double v) {
            return apply(new KSlot().setD(v));
        }

        @Override
        public Object call_C_O(int v) {
            return apply(new KSlot().setC(v));
        }
    }
}
