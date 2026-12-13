package eco.kernel.eco;

/** Scratch-only access to the package-private Hashed constructor (a lazy "view" wrapper prototype). */
public final class RcHashedAccess {
    private RcHashedAccess() {}

    public static Object wrap(int hash, Object value) {
        return new Hashed(hash, value);
    }
}
