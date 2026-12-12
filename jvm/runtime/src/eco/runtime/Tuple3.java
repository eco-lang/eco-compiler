package eco.runtime;

/** A triple {@code (a, b, c)} (D4); fields boxed. Immutable once published. */
public final class Tuple3 {
    public final Object a;
    public final Object b;
    public final Object c;

    public Tuple3(Object a, Object b, Object c) {
        this.a = a;
        this.b = b;
        this.c = c;
    }
}
