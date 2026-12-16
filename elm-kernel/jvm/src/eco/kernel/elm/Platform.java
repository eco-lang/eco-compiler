package eco.kernel.elm;

import eco.runtime.platform.Effects;
import eco.runtime.platform.Flags;
import eco.runtime.platform.Ports;
import eco.runtime.platform.Task;
import eco.runtime.Empty;
import eco.runtime.Shapes;

/**
 * The elm/core {@code Platform} kernel ({@code Elm_Kernel_Platform_*}, sub-plan 06 step 3; C++
 * reference elm-kernel/src/core/PlatformExports.cpp). Effect bags are the native Customs
 * ({@link Effects}); {@code worker} starts the program and runs the event loop until the program is
 * quiescent, as {@code PlatformRuntime::initWorker} does; the registration kernels are what the
 * compiler's {@code @__eco_register_ports} preamble calls (CGEN_101): the flags type, and each port
 * ({@link Ports}, runtime/src/platform/PortRuntime.cpp).
 */
public final class Platform {
    private Platform() {}

    /** {@code batch : List (Cmd msg) -> Cmd msg} (also {@code Sub.batch}): {@code Fx_Node}. */
    public static Object batch(Object bags) {
        return Effects.batch(bags);
    }

    /** {@code map : (a -> msg) -> Cmd a -> Cmd msg} (also {@code Sub.map}): {@code Fx_Map}. */
    public static Object map(Object tagger, Object bag) {
        return Effects.map(tagger, bag);
    }

    /** {@code leaf home value}: {@code Fx_Leaf}, the command or subscription of effect module {@code home}. */
    public static Object leaf(Object home, Object value) {
        return Effects.leaf(home, value);
    }

    /** {@code leaf} with an Int payload (an outgoing port's): kept raw in the leaf's slot, as natively. */
    public static Object leaf_Int(Object home, long value) {
        return Shapes.customOJ(Effects.FX_LEAF, home, value);
    }

    /** {@code leaf} with a Float payload. */
    public static Object leaf_Float(Object home, double value) {
        return Shapes.customOD(Effects.FX_LEAF, home, value);
    }

    /** {@code leaf} with a Char payload. */
    public static Object leaf_Char(Object home, int value) {
        return Shapes.customOC(Effects.FX_LEAF, home, value);
    }

    /**
     * {@code worker : { init, update, subscriptions } -> Program flags model msg}: starts the program
     * and returns when it is quiescent (no runnable process, no pending timer), with {@code {}}.
     */
    public static Object worker(Object impl) {
        return Effects.initWorker(impl);
    }

    /** {@code sendToApp : Router msg a -> msg -> Task x ()}: a Binding that delivers {@code msg} each time it runs (KERNEL_TASK_IO_001). */
    public static Object sendToApp(Object router, Object msg) {
        return Task.binding(resume -> {
            Effects.sendToApp(router, msg);
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    /** {@code sendToSelf : Router a msg -> msg -> Task x ()}: a Binding that mails {@code msg} to the manager each time it runs. */
    public static Object sendToSelf(Object router, Object msg) {
        return Task.binding(resume -> {
            resume.resume(Effects.sendToSelf(router, msg));
            return null;
        });
    }

    /**
     * {@code registerIncomingPort name typeId} ({@code (!eco.value, i64) -> !eco.value}): registers
     * incoming port {@code name} (an Elm String) with payload type {@code typeId}; returns {@code ()}.
     */
    public static Object registerIncomingPort(Object name, long typeId) {
        Ports.registerIncoming(eco.runtime.Rt.str(name), typeId);
        return Empty.INSTANCE;
    }

    /** {@code registerOutgoingPort name typeId}: registers outgoing port {@code name}; returns {@code ()}. */
    public static Object registerOutgoingPort(Object name, long typeId) {
        Ports.registerOutgoing(eco.runtime.Rt.str(name), typeId);
        return Empty.INSTANCE;
    }

    /** The type of the flags a host gives the program (PORT_007); returns {@code ()}. */
    public static Object registerFlagsType(long typeId) {
        Flags.registerType(typeId);
        return Empty.INSTANCE;
    }

    /** The {@code () -> flags} closure an eco/system program's flags come from; returns {@code ()}. */
    public static Object registerFlagsInit(Object thunk) {
        Flags.registerInit(thunk);
        return Empty.INSTANCE;
    }
}
