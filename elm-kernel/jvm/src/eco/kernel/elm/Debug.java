package eco.kernel.elm;

import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.ElmCrash;
import eco.runtime.Printer;
import eco.runtime.Rt;
import java.nio.charset.StandardCharsets;

/**
 * The elm/core {@code Debug} kernel ({@code Elm_Kernel_Debug_*}, sub-plan 06), a port of
 * elm-kernel/src/core/DebugExports.cpp (R3 §5).
 *
 * <p>A saturated {@code Debug.log} is the {@code eco.dbg} op, not this kernel; {@link #log} is the
 * kernel used as a function value. {@code Debug.toString} at a call is
 * {@code toString_typed[_Int|_Float|_Char]} with the value's type id in the program's type table;
 * the untyped {@link #toString} is the closure-value form. Printing is the runtime's
 * ({@link Rt#debugToString} and friends), so the kernel and the op agree byte for byte.
 */
public final class Debug {
    private Debug() {}

    /**
     * {@code Elm_Kernel_Debug_log}: writes {@code label: <value>} and a newline to the Debug output
     * (the thread's capture buffer, else stderr; {@link DebugOutput}), the value by the untyped printer
     * ({@code eco_print_elm_value}), and returns the value.
     */
    public static Object log(Object label, Object value) {
        DebugOutput.write(Rt.str(label) + ": " + Printer.toStringUntyped(value) + "\n");
        return value;
    }

    /** {@code Elm_Kernel_Debug_toString}: the untyped printer (a {@code Debug.toString} closure value). */
    public static Object toString(Object value) {
        return Rt.debugToStringUntyped(value);
    }

    /** {@code Elm_Kernel_Debug_toString_typed}: the typed printer at type {@code typeId}. */
    public static Object toString_typed(Object value, long typeId) {
        return Rt.debugToString(value, typeId);
    }

    /** {@code Elm_Kernel_Debug_toString_typed_Int}: a raw Int (slot kind 1). */
    public static Object toString_typed_Int(long value, long typeId) {
        return slot(1, value, typeId);
    }

    /** {@code Elm_Kernel_Debug_toString_typed_Float}: a raw Float (slot kind 2). */
    public static Object toString_typed_Float(double value, long typeId) {
        return slot(2, Double.doubleToRawLongBits(value), typeId);
    }

    /** {@code Elm_Kernel_Debug_toString_typed_Char}: a raw Char (slot kind 3). */
    public static Object toString_typed_Char(int value, long typeId) {
        return slot(3, value, typeId);
    }

    /** {@code eco_value_to_string_typed_slot} of a raw slot (kind 1..3, its bits), printed without a box. */
    private static Object slot(int kind, long bits, long typeId) {
        return Rt.fromJavaString(DebugOutput.sanitize(Printer.toStringTypedSlotRaw(kind, bits, typeId)));
    }

    /**
     * {@code Elm_Kernel_Debug_todo} (DebugExports.cpp:44-53): writes {@code Debug.todo: <message>} and a
     * newline straight to stderr (not the capture buffer, as natively: the process ends before anyone
     * reads it), as UTF-8 with a lone surrogate as U+FFFD, and ends the process with status 1. As
     * natively ({@code fprintf("%s")} of the UTF-8 text) the message stops at its first U+0000. stdout
     * is flushed first, as {@link Rt#crash} does, so earlier output is not lost. Never returns. Inside
     * elm-explorations/test's {@code runThunk} ({@link ElmCrash#active}) it writes nothing and throws
     * {@link ElmCrash} {@code "Error: TODO: <message>"} instead, the whole message (ruling M1).
     */
    public static Object todo(Object message) {
        if (ElmCrash.active()) {
            throw new ElmCrash("Error: TODO: " + Rt.str(message));
        }
        java.lang.String msg = Rt.str(message);
        int nul = msg.indexOf('\0');
        if (nul >= 0) {
            msg = msg.substring(0, nul);
        }
        System.out.flush();
        byte[] bytes = DebugOutput.sanitize("Debug.todo: " + msg + "\n").getBytes(StandardCharsets.UTF_8);
        System.err.writeBytes(bytes);
        System.err.flush();
        throw EcoMain.terminate(1);
    }

    /** {@code Elm_Kernel_Debug_todo_Int}: {@link #todo} at a call whose result is an Int. */
    public static long todo_Int(Object message) {
        throw new AssertionError(todo(message));
    }

    /** {@code Elm_Kernel_Debug_todo_Float}. */
    public static double todo_Float(Object message) {
        throw new AssertionError(todo(message));
    }

    /** {@code Elm_Kernel_Debug_todo_Char}. */
    public static int todo_Char(Object message) {
        throw new AssertionError(todo(message));
    }
}
