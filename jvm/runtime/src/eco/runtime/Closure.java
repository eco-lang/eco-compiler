package eco.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.UndeclaredThrowableException;

/**
 * An Elm function value (D5). It holds a {@link MethodHandle} to a generic entry of type
 * {@code (Object[])Object}, the stage arity, and the values applied so far (captures first, then
 * arguments of a partial application).
 *
 * <p>The entry takes exactly {@link #arity} boxed values (D4: Int {@code Long}, Float {@code Double},
 * Char {@link ElmChar}, Bool {@code Boolean}) and returns the stage's result boxed. For a compiled
 * closure it is the generated generic entry that unboxes each slot to the target's parameter type and
 * calls the typed static method (the JVM analogue of {@code __closure_wrapper_typed_*},
 * closures-and-calls.md "The closure object").
 *
 * <p>Natively the header records {@code n_values} (applied count) and {@code max_values} (stage
 * arity); here they are {@code applied.length} and {@code arity}, and the remaining arity is their
 * difference (closures-and-calls.md: "the remaining arity is max_values - n_values, read from the
 * header alone").
 *
 * <p>A closure is immutable once published: {@link #apply} never writes one, it copies (as
 * {@code eco_pap_extend_l} does). The only write is {@link #patchSelf}, for
 * {@code self_capture_indices} and {@code papCreateGroup} sibling wiring before the closure escapes.
 */
public final class Closure {
    /** The generic entry, type {@code (Object[])Object}. */
    public final MethodHandle entry;
    /** The stage arity: the number of values the entry takes, captures included. */
    public final int arity;
    /** The values applied so far, captures first; never written after publication. */
    public final Object[] applied;

    /** The type every generic entry has. */
    public static final MethodType ENTRY_TYPE = MethodType.methodType(Object.class, Object[].class);

    private static final Object[] NO_ARGS = new Object[0];

    private Closure(MethodHandle entry, int arity, Object[] applied) {
        this.entry = entry;
        this.arity = arity;
        this.applied = applied;
    }

    /**
     * Returns a new closure over {@code entry} with stage arity {@code arity} and the captured values
     * {@code captured} ({@code eco.papCreate}: {@code arity} is the op's {@code arity}, captures
     * included, and {@code captured.length} its {@code num_captured}). The array is kept, not copied:
     * the caller passes a fresh one and does not write it afterwards (except through
     * {@link #patchSelf}).
     */
    public static Object create(MethodHandle entry, int arity, Object[] captured) {
        if (!ENTRY_TYPE.equals(entry.type())) {
            throw new IllegalArgumentException("closure entry has type " + entry.type() + ", not " + ENTRY_TYPE);
        }
        if (captured.length > arity) {
            throw new IllegalArgumentException("closure captures " + captured.length + " values for arity " + arity);
        }
        return new Closure(entry, arity, captured);
    }

    /**
     * Applies {@code closure} to {@code args} ({@code eco.papExtend}; R1 §8.4;
     * closures-and-calls.md "Applying a closure at run time", {@code eco_apply_closure_eval}). With
     * {@code r} the closure's remaining arity: no arguments give the closure itself; fewer than
     * {@code r} give a new closure holding copies of the applied slots plus {@code args}; exactly
     * {@code r} call the entry; more than {@code r} saturate the stage with the first {@code r} and
     * apply the result, which must be a closure, to the rest. All of it is read from the closure
     * alone, so this is correct whatever the call site knows. Arguments and result are boxed (D4).
     */
    public static Object apply(Object closure, Object[] args) {
        Object f = closure;
        int off = 0;
        final int n = args.length;
        while (true) {
            Closure c = (Closure) f;
            int have = c.applied.length;
            int remaining = c.arity - have;
            int left = n - off;
            if (left == 0) {
                return f;
            }
            if (left < remaining) {
                Object[] slots = new Object[have + left];
                System.arraycopy(c.applied, 0, slots, 0, have);
                System.arraycopy(args, off, slots, have, left);
                return new Closure(c.entry, c.arity, slots);
            }
            Object[] slots = new Object[c.arity];
            System.arraycopy(c.applied, 0, slots, 0, have);
            System.arraycopy(args, off, slots, have, remaining);
            Object result = invoke(c.entry, slots);
            off += remaining;
            if (off == n) {
                return result;
            }
            f = result;
        }
    }

    /** {@link #apply} with one argument. */
    public static Object apply1(Object closure, Object a) {
        return apply(closure, new Object[] {a});
    }

    /** {@link #apply} with two arguments. */
    public static Object apply2(Object closure, Object a, Object b) {
        return apply(closure, new Object[] {a, b});
    }

    /** {@link #apply} with three arguments. */
    public static Object apply3(Object closure, Object a, Object b, Object c) {
        return apply(closure, new Object[] {a, b, c});
    }

    /** {@link #apply} with four arguments. */
    public static Object apply4(Object closure, Object a, Object b, Object c, Object d) {
        return apply(closure, new Object[] {a, b, c, d});
    }

    /**
     * Sets applied slot {@code slot} of {@code closure} to {@code value}. Only for wiring a closure
     * to itself ({@code self_capture_indices}) or to its siblings ({@code papCreateGroup}
     * {@code cross_edges}) after allocation and before the closure escapes, as the native lowering
     * fills those captures before publication (closures-and-calls.md, "Lowering a call").
     */
    public static void patchSelf(Object closure, int slot, Object value) {
        ((Closure) closure).applied[slot] = value;
    }

    /** Returns the number of arguments {@code closure} still takes in its current stage. */
    public static int remainingArity(Object closure) {
        Closure c = (Closure) closure;
        return c.arity - c.applied.length;
    }

    private static Object invoke(MethodHandle entry, Object[] slots) {
        try {
            return (Object) entry.invokeExact(slots);
        } catch (RuntimeException | Error e) {
            throw e;
        } catch (Throwable t) {
            throw new UndeclaredThrowableException(t);
        }
    }

    // --- Closures over Java code, for kernels ------------------------------------------------------

    /** A one-argument Java function a kernel wraps as a closure. */
    @FunctionalInterface
    public interface Fn1 {
        Object apply(Object a);
    }

    /** A two-argument Java function a kernel wraps as a closure. */
    @FunctionalInterface
    public interface Fn2 {
        Object apply(Object a, Object b);
    }

    /** A three-argument Java function a kernel wraps as a closure. */
    @FunctionalInterface
    public interface Fn3 {
        Object apply(Object a, Object b, Object c);
    }

    private static final MethodHandle CALL_FN1;
    private static final MethodHandle CALL_FN2;
    private static final MethodHandle CALL_FN3;

    static {
        MethodHandles.Lookup l = MethodHandles.lookup();
        try {
            CALL_FN1 = l.findStatic(Closure.class, "callFn1",
                    MethodType.methodType(Object.class, Fn1.class, Object[].class));
            CALL_FN2 = l.findStatic(Closure.class, "callFn2",
                    MethodType.methodType(Object.class, Fn2.class, Object[].class));
            CALL_FN3 = l.findStatic(Closure.class, "callFn3",
                    MethodType.methodType(Object.class, Fn3.class, Object[].class));
        } catch (ReflectiveOperationException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    private static Object callFn1(Fn1 f, Object[] a) {
        return f.apply(a[0]);
    }

    private static Object callFn2(Fn2 f, Object[] a) {
        return f.apply(a[0], a[1]);
    }

    private static Object callFn3(Fn3 f, Object[] a) {
        return f.apply(a[0], a[1], a[2]);
    }

    /** Returns a closure of stage arity 1 that calls {@code f} (arguments and result boxed, D4). */
    public static Object ofFn1(Fn1 f) {
        return new Closure(MethodHandles.insertArguments(CALL_FN1, 0, f), 1, NO_ARGS);
    }

    /** Returns a closure of stage arity 2 that calls {@code f}. */
    public static Object ofFn2(Fn2 f) {
        return new Closure(MethodHandles.insertArguments(CALL_FN2, 0, f), 2, NO_ARGS);
    }

    /** Returns a closure of stage arity 3 that calls {@code f}. */
    public static Object ofFn3(Fn3 f) {
        return new Closure(MethodHandles.insertArguments(CALL_FN3, 0, f), 3, NO_ARGS);
    }

    @Override
    public String toString() {
        return "<function>";
    }
}
