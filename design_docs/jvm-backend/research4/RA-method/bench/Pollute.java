/** Makes every runtime's GENERIC paths see many closure classes before measurement, as they do in a
 *  real program (Eco's compiler has ~18,700 closure targets; the generic apply's internal call sites
 *  are megamorphic). Without this, C2 inlines through the generic path as if the program had one closure. */
public final class Pollute {
    static volatile long sink;
    public static void run() {
        long s = 0;
        for (int r = 0; r < 30000; r++) {
            int i = r & 7; long k = r & 15;
            // L0
            s += (Long) C0.apply1(Tg.l0t(i, k), (long) r);
            s += C0.apply1(Tg.l0p(i, k), (long) r) == Boolean.TRUE ? 1 : 0;
            Object pu = C0.apply1(Tg.l0u(i), (long) r); s += (Long) C0.apply1(pu, 3L);   // PAP + saturate
            s += (Long) C0.apply2(Tg.l0u(i), (long) r, 5L);
            // L1 / L2 generic
            s += (Long) Rt1.apply1(Tg.l1t(i, k), (long) r);
            s += (Long) Rt1.apply1(Tg.l2t(i, k), (long) r);
            s += Rt1.apply1(Tg.l1p(i, k), (long) r) == Boolean.TRUE ? 1 : 0;
            s += Rt1.apply1(Tg.l2p(i, k), (long) r) == Boolean.TRUE ? 1 : 0;
            Object p1 = Rt1.apply1(Tg.l1u(i), (long) r); s += (Long) Rt1.apply1(p1, 3L);
            Object p2 = Rt1.apply1(Tg.l2u(i), (long) r); s += (Long) Rt1.apply1(p2, 3L);
            s += (Long) Rt1.apply2(Tg.l1u(i), (long) r, 5L);
            s += (Long) Rt1.apply2(Tg.l2u(i), (long) r, 5L);
            s += (Long) Rt1.apply(Tg.l1u(i), new Object[] {(long) r, 5L});
            // L3
            s += (Long) MC.apply1(Tg.l3t(i, k), (long) r);
            Object p3 = MC.apply1(Tg.l3u(i), (long) r); s += (Long) MC.apply1(p3, 3L);
            // L4
            K f4 = (K) Tg.l4t(i, k); s += (Long) f4.call1((long) r); s += f4.call_J_J(r);
            K g4 = (K) Tg.l4u(i); Object p4 = g4.call1((long) r); s += (Long) ((K) p4).call1(3L); s += ((K) p4).call_J_J(3L);
            s += (Long) g4.call2((long) r, 5L); s += g4.call_JJ_J(r, 5L);
            s += ((K) Tg.l4p(i, k)).call_J_O(r) == Boolean.TRUE ? 1 : 0;
            s += (Long) Rt4.apply(g4, new Object[] {(long) r, 5L});
        }
        sink = s;
    }
}
