package eco.runtime;

/** A pair {@code (a, b)} (D4); fields boxed. Immutable once published. */
public final class Tuple2 {
    public final Object a;
    public final Object b;

    public Tuple2(Object a, Object b) {
        this.a = a;
        this.b = b;
    }
}
