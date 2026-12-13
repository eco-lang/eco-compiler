package b;
import java.lang.invoke.*;
/** A copy of eco.runtime.Closure's create/apply core (Eco today). */
public final class Clo {
    final MethodHandle entry; final int arity; final Object[] applied;
    private Clo(MethodHandle e, int a, Object[] ap) { entry = e; arity = a; applied = ap; }
    public static Object create(MethodHandle e, int arity, Object[] cap) { return new Clo(e, arity, cap); }
    public static Object apply1(Object f, Object a) { return apply(f, new Object[] {a}); }
    public static Object apply(Object closure, Object[] args) {
        Object f = closure; int off = 0; final int n = args.length;
        while (true) {
            Clo c = (Clo) f; int have = c.applied.length; int remaining = c.arity - have; int left = n - off;
            if (left == 0) return f;
            if (left < remaining) { Object[] s = new Object[have + left]; System.arraycopy(c.applied, 0, s, 0, have); System.arraycopy(args, off, s, have, left); return new Clo(c.entry, c.arity, s); }
            Object[] s = new Object[c.arity]; System.arraycopy(c.applied, 0, s, 0, have); System.arraycopy(args, off, s, have, remaining);
            Object r; try { r = (Object) c.entry.invokeExact(s); } catch (Throwable t) { throw new RuntimeException(t); }
            off += remaining; if (off == n) return r; f = r;
        }
    }
}
