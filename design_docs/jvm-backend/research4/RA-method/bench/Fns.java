/** The typed functional interfaces of L1/L2 (kinds J=Int(long), D=Float, C=Char(int), O=boxed). */
public final class Fns {
    private Fns() {}
    public interface Fn1_J_J extends Fn { long call(long x);
        default int arity() { return 1; }
        default Object satN(Object[] a) { return call((Long) a[0]); }
        default Object sat1(Object a) { return call((Long) a); } }
    public interface Fn2_JJ_J extends Fn { long call(long x, long y);
        default int arity() { return 2; }
        default Object satN(Object[] a) { return call((Long) a[0], (Long) a[1]); }
        default Object sat2(Object a, Object b) { return call((Long) a, (Long) b); } }
    public interface Fn3_JJJ_J extends Fn { long call(long x, long y, long z);
        default int arity() { return 3; }
        default Object satN(Object[] a) { return call((Long) a[0], (Long) a[1], (Long) a[2]); }
        default Object sat3(Object a, Object b, Object c) { return call((Long) a, (Long) b, (Long) c); } }
    public interface Fn1_J_O extends Fn { Object call(long x);
        default int arity() { return 1; }
        default Object satN(Object[] a) { return call((Long) a[0]); }
        default Object sat1(Object a) { return call((Long) a); } }
    public interface Fn2_JJ_O extends Fn { Object call(long x, long y);
        default int arity() { return 2; }
        default Object satN(Object[] a) { return call((Long) a[0], (Long) a[1]); }
        default Object sat2(Object a, Object b) { return call((Long) a, (Long) b); } }
    public interface Fn1_O_O extends Fn { Object call(Object x);
        default int arity() { return 1; }
        default Object satN(Object[] a) { return call(a[0]); }
        default Object sat1(Object a) { return call(a); } }
    public interface Fn2_OO_O extends Fn { Object call(Object x, Object y);
        default int arity() { return 2; }
        default Object satN(Object[] a) { return call(a[0], a[1]); }
        default Object sat2(Object a, Object b) { return call(a, b); } }
}
