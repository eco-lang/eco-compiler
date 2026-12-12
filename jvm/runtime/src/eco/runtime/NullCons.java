package eco.runtime;

/**
 * A nullary constructor (D4, {@code eco.constant.null_cons tag}): one interned object per tag, never a
 * heap {@link Custom} with zero fields. Natively it is the null-cons word {@code (tag << 43) | 0b111}
 * (HEAP_044); {@code eco.get_tag} reports its {@link #tag}.
 *
 * <p>Interning makes reference identity equality: two nullary constructors of one type are equal
 * exactly when they are the same object, as two equal native constant words are.
 */
public final class NullCons {
    /** The constructor's tag (its index in its type's declaration, or a reserved tag). */
    public final int tag;

    private static final int CACHED = 1024;
    private static final NullCons[] SMALL = new NullCons[CACHED];
    private static final java.util.concurrent.ConcurrentHashMap<Integer, NullCons> LARGE =
            new java.util.concurrent.ConcurrentHashMap<>();

    static {
        for (int i = 0; i < CACHED; i++) {
            SMALL[i] = new NullCons(i);
        }
    }

    private NullCons(int tag) {
        this.tag = tag;
    }

    /** Returns the interned nullary constructor with tag {@code tag}. */
    public static NullCons of(int tag) {
        if (tag >= 0 && tag < CACHED) {
            return SMALL[tag];
        }
        return LARGE.computeIfAbsent(tag, NullCons::new);
    }

    @Override
    public String toString() {
        return "<ctor " + tag + ">";
    }
}
