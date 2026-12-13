/** L4: abstract base class of every closure. Boxed per-arity entries and typed entries for the commonest
 *  signatures are VIRTUAL methods whose base implementation is the generic (always correct) path, so a
 *  call site needs no guard: a target class overrides exactly the entries matching its stage signature,
 *  every other entry (wrong arity, PAP, kind mismatch) falls back to generic apply with conversion. */
public abstract class K {
    /** Remaining arity of the current stage. */
    public abstract int arity();
    /** Saturate with exactly arity() boxed values. */
    public abstract Object satN(Object[] a);
    public Object call1(Object a) { return Rt4.apply(this, new Object[] {a}); }
    public Object call2(Object a, Object b) { return Rt4.apply(this, new Object[] {a, b}); }
    public Object call3(Object a, Object b, Object c) { return Rt4.apply(this, new Object[] {a, b, c}); }
    public long call_J_J(long x) { return (Long) call1(x); }
    public long call_JJ_J(long x, long y) { return (Long) call2(x, y); }
    public long call_JJJ_J(long x, long y, long z) { return (Long) call3(x, y, z); }
    public Object call_J_O(long x) { return call1(x); }
    public Object call_JJ_O(long x, long y) { return call2(x, y); }
    public boolean call_J_Z(long x) { return call1(x) == Boolean.TRUE; }
    @Override public final String toString() { return "<function>"; }
}
