package eco.runtime;

/**
 * The one place where a kernel boxes an Int, Float or Char to pass it to a callback of three or more
 * arguments: such an application takes its arguments in one {@code Object[]} ({@link Closure#apply}),
 * because the runtime set of typed entries stops at two arguments (closures-and-calls.md §5.2). The box census
 * attributes a box made here to cause K3 (allow-listed: one box per primitive argument per call; the
 * removal route is typed entries of three or more arguments). Nothing else may call these.
 */
public final class ApplyArgs {
    private ApplyArgs() {}

    /** An Int argument for a 3+-argument callback's {@code Object[]}. */
    public static Object boxJ(long v) {
        return Long.valueOf(v);
    }

    /** A Float argument for a 3+-argument callback's {@code Object[]}. */
    public static Object boxD(double v) {
        return Double.valueOf(v);
    }

    /** A Char argument (its code point) for a 3+-argument callback's {@code Object[]}. */
    public static Object boxC(int v) {
        return ElmChar.of(v);
    }

    /** Slot {@code i} of a shape as an argument for a 3+-argument callback: read by its kind, boxed here. */
    public static Object slot(Shape s, int i) {
        return switch (s.kind(i)) {
            case Shapes.KIND_INT -> boxJ(s.getLong(i));
            case Shapes.KIND_FLOAT -> boxD(s.getDouble(i));
            case Shapes.KIND_CHAR -> boxC(s.getChar(i));
            default -> s.get(i);
        };
    }

    /** The head of a list cell as an argument for a 3+-argument callback: read by its kind, boxed here. */
    public static Object head(Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> boxJ(c.headLong());
            case Shapes.KIND_FLOAT -> boxD(c.headDouble());
            case Shapes.KIND_CHAR -> boxC(c.headChar());
            default -> c.head();
        };
    }
}
