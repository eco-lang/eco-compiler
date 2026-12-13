import java.lang.invoke.MethodHandle;

/** P4: kernel callback. Java kernel foldl over a List Int, callback f : Int -> Int -> Int (a typed,
 *  zero-capture lambda from generated code). "poly" kernels (List.foldl : (a -> b -> b) -> b -> List a -> b)
 *  apply f generically with boxed values; "typed" kernels (a foldl_Int variant) take the closure as
 *  Object, check its typed interface ONCE per call and loop over typed calls. POLL = distinct callbacks
 *  that reach the kernel (kernels see every callback of the program, so 8 is the realistic case). */
public final class P4 {
    static final Lst.J LIST = Lst.range(1000, 1000);
    public static Case make(String v, int poll) {
        java.util.function.IntFunction<Long> body = switch (v) {
            case "D" -> poll != 1 ? null : it -> foldD(0, LIST);
            case "L0" -> it -> (Long) foldl0(Tg.l0u(it % poll), 0L, LIST);
            case "L1poly" -> it -> (Long) foldl1(Tg.l1u(it % poll), 0L, LIST);
            case "L1typed" -> it -> foldl1J(Tg.l1u(it % poll), 0L, LIST);
            case "L2poly" -> it -> (Long) foldl1(Tg.l2u(it % poll), 0L, LIST);
            case "L2typed" -> it -> foldl1J(Tg.l2u(it % poll), 0L, LIST);
            case "L3typed" -> it -> foldl3J(Tg.l3u(it % poll), 0L, LIST);
            case "L4poly" -> it -> (Long) foldl4(Tg.l4u(it % poll), 0L, LIST);
            case "L4typed" -> it -> foldl4J(Tg.l4u(it % poll), 0L, LIST);
            default -> null;
        };
        if (body == null) return null;
        return new Case() { public long run(int it) { return body.apply(it); } public long callsPerRun() { return 1000; } };
    }
    static long foldD(long acc, Lst.J l) { for (Lst.J c = l; c != null; c = c.tail) acc = Tg.u0(c.head, acc); return acc; }
    /** Today: eco.runtime.ListOps.foldl. */
    static Object foldl0(Object f, Object acc, Lst.J l) { for (Lst.J c = l; c != null; c = c.tail) acc = C0.apply2(f, Long.valueOf(c.head), acc); return acc; }
    static Object foldl1(Object f, Object acc, Lst.J l) { for (Lst.J c = l; c != null; c = c.tail) acc = Rt1.apply2(f, Long.valueOf(c.head), acc); return acc; }
    static long foldl1J(Object f, long acc, Lst.J l) {
        if (f instanceof Fns.Fn2_JJ_J g) { for (Lst.J c = l; c != null; c = c.tail) acc = g.call(c.head, acc); return acc; }
        Object a = acc; for (Lst.J c = l; c != null; c = c.tail) a = Rt1.apply2(f, c.head, a); return (Long) a;
    }
    static long foldl3J(Object f, long acc, Lst.J l) {
        MethodHandle h = ((MC) f).h;
        try {
            if (h.type() == MC.T_JJ_J) { for (Lst.J c = l; c != null; c = c.tail) acc = (long) h.invokeExact(c.head, acc); return acc; }
        } catch (Throwable t) { throw new RuntimeException(t); }
        Object a = acc; for (Lst.J c = l; c != null; c = c.tail) a = MC.apply2(f, c.head, a); return (Long) a;
    }
    static Object foldl4(Object f, Object acc, Lst.J l) { K k = (K) f; for (Lst.J c = l; c != null; c = c.tail) acc = k.call2(Long.valueOf(c.head), acc); return acc; }
    static long foldl4J(Object f, long acc, Lst.J l) { K k = (K) f; for (Lst.J c = l; c != null; c = c.tail) acc = k.call_JJ_J(c.head, acc); return acc; }
}
