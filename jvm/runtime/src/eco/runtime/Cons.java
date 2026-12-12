package eco.runtime;

/**
 * A list cell (D4): {@code head} boxed (Long, Double, ElmChar, Boolean or any value), {@code tail}
 * another Cons or {@link Empty#INSTANCE}. Immutable once published.
 */
public final class Cons {
    public final Object head;
    public final Object tail;

    public Cons(Object head, Object tail) {
        this.head = head;
        this.tail = tail;
    }
}
