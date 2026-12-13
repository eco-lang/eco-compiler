/** Stand-ins for the runtime's Empty constant and the {@code Just (c, rest)} that uncons returns. */
final class E {
    static final E I = new E();

    private E() {}
}

final class Just {
    final Object v;

    Just(Object v) {
        this.v = v;
    }
}

final class TupCO {
    final int c;
    final Object o;

    TupCO(int c, Object o) {
        this.c = c;
        this.o = o;
    }
}

/** Shared code-point helpers. */
final class U {
    private U() {}

    static boolean hi(int u) {
        return u >= 0xD800 && u <= 0xDBFF;
    }

    static boolean lo(int u) {
        return u >= 0xDC00 && u <= 0xDFFF;
    }

    static final long FNV_OFF = 0xcbf29ce484222325L;
    static final long FNV_PRIME = 1099511628211L;
}
