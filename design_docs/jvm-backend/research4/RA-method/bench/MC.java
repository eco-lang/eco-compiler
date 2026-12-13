import java.lang.invoke.*;
/** L3: a closure is an exactly typed MethodHandle (captures bound with insertArguments) in a final field.
 *  Typed site: compare h.type() with the site's MethodType (interned), invokeExact; else generic. */
public final class MC {
    public final MethodHandle h; public final int arity;
    public MC(MethodHandle h) { this.h = h; this.arity = h.type().parameterCount(); }
    public static final MethodType T_J_J = MethodType.methodType(long.class, long.class);
    public static final MethodType T_JJ_J = MethodType.methodType(long.class, long.class, long.class);
    public static final MethodType T_JJJ_J = MethodType.methodType(long.class, long.class, long.class, long.class);
    public static final MethodType T_J_O = MethodType.methodType(Object.class, long.class);
    public static final MethodType T_JJ_O = MethodType.methodType(Object.class, long.class, long.class);
    public static Object apply1(Object f, Object a) { return apply(f, new Object[] {a}); }
    public static Object apply2(Object f, Object a, Object b) { return apply(f, new Object[] {a, b}); }
    public static Object apply(Object f, Object[] args) {
        int off = 0; final int n = args.length;
        try {
            while (true) {
                MC c = (MC) f; int r = c.arity; int left = n - off;
                if (left == 0) return f;
                if (left < r) { Object[] h = new Object[left]; System.arraycopy(args, off, h, 0, left);
                    return new MC(MethodHandles.insertArguments(c.h, 0, h)); }
                Object[] s = new Object[r]; System.arraycopy(args, off, s, 0, r);
                Object res = c.h.invokeWithArguments(s);
                off += r; if (off == n) return res; f = res;
            }
        } catch (RuntimeException | Error e) { throw e; } catch (Throwable t) { throw new RuntimeException(t); }
    }
    public static MethodHandle st(Class<?> c, String n, MethodType t) {
        try { return MethodHandles.lookup().findStatic(c, n, t); } catch (ReflectiveOperationException e) { throw new ExceptionInInitializerError(e); }
    }
}
