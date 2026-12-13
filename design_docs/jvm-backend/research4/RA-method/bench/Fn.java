/** L1/L2 root interface: every closure. Generic apply needs only these. A typed interface below
 *  supplies them as default methods, so a javac/LambdaMetafactory lambda (one abstract method) and an
 *  AOT-generated class both satisfy it. */
public interface Fn {
    /** Remaining arity of the current stage. */
    int arity();
    /** Saturate with exactly arity() boxed values; boxed result. */
    Object satN(Object[] a);
    default Object sat1(Object a) { return satN(new Object[] {a}); }
    default Object sat2(Object a, Object b) { return satN(new Object[] {a, b}); }
    default Object sat3(Object a, Object b, Object c) { return satN(new Object[] {a, b, c}); }
    /** Under-application: generic PAP by default; a generated class may return a typed PAP class. */
    default Fn pap(Object[] held) { return Rt1.Pap.of(this, held); }
}
