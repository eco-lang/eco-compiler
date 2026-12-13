import java.lang.invoke.*;
import java.lang.reflect.UndeclaredThrowableException;

/** L0: a copy of eco.runtime.Closure (Eco's JVM closure today): MethodHandle to a (Object[])Object
 *  entry in an instance field, stage arity, Object[] of applied values; every application boxes its
 *  arguments into a fresh Object[] and goes through apply(). */
public final class C0 {
    public final MethodHandle entry; public final int arity; public final Object[] applied;
    public static final MethodType ENTRY_TYPE = MethodType.methodType(Object.class, Object[].class);
    private C0(MethodHandle e, int a, Object[] ap) { entry = e; arity = a; applied = ap; }
    public static Object create(MethodHandle entry, int arity, Object[] captured) { return new C0(entry, arity, captured); }
    public static Object apply(Object closure, Object[] args) {
        Object f = closure; int off = 0; final int n = args.length;
        while (true) {
            C0 c = (C0) f; int have = c.applied.length; int remaining = c.arity - have; int left = n - off;
            if (left == 0) return f;
            if (left < remaining) {
                Object[] slots = new Object[have + left];
                System.arraycopy(c.applied, 0, slots, 0, have); System.arraycopy(args, off, slots, have, left);
                return new C0(c.entry, c.arity, slots);
            }
            Object[] slots = new Object[c.arity];
            System.arraycopy(c.applied, 0, slots, 0, have); System.arraycopy(args, off, slots, have, remaining);
            Object result = invoke(c.entry, slots);
            off += remaining;
            if (off == n) return result;
            f = result;
        }
    }
    public static Object apply1(Object c, Object a) { return apply(c, new Object[] {a}); }
    public static Object apply2(Object c, Object a, Object b) { return apply(c, new Object[] {a, b}); }
    public static Object apply3(Object c, Object a, Object b, Object d) { return apply(c, new Object[] {a, b, d}); }
    public static void patchSelf(Object closure, int slot, Object value) { ((C0) closure).applied[slot] = value; }
    private static Object invoke(MethodHandle entry, Object[] slots) {
        try { return (Object) entry.invokeExact(slots); }
        catch (RuntimeException | Error e) { throw e; }
        catch (Throwable t) { throw new UndeclaredThrowableException(t); }
    }
    /** Lookup helper for "ldc MethodHandle" of a generated entry. */
    public static MethodHandle entry(Class<?> owner, String name) {
        try { return MethodHandles.lookup().findStatic(owner, name, ENTRY_TYPE); }
        catch (ReflectiveOperationException e) { throw new ExceptionInInitializerError(e); }
    }
}
