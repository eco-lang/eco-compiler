package runtime.support;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;

/** Shorthands that build Elm values in the JVM representation (D4) for the self-tests. */
public final class V {
    private V() {}

    public static final Object NIL = Empty.INSTANCE;
    public static final Object UNIT = Empty.INSTANCE;
    public static final Object NOTHING = Empty.INSTANCE;

    public static Object i(long v) {
        return Long.valueOf(v);
    }

    public static Object f(double v) {
        return Double.valueOf(v);
    }

    public static Object c(int code) {
        return ElmChar.of(code);
    }

    public static Object b(boolean v) {
        return Boolean.valueOf(v);
    }

    /** A String value ({@code EStrs.fromJava}): Empty for "", else an EStr. */
    public static Object s(String v) {
        return eco.runtime.EStrs.fromJava(v);
    }


    public static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.length - 1; k >= 0; k--) {
            l = Shapes.cons(xs[k], l);
        }
        return l;
    }

    public static Object t2(Object a, Object b) {
        return Shapes.tuple2(a, b);
    }

    public static Object t3(Object a, Object b, Object c) {
        return Shapes.tuple3(a, b, c);
    }

    /** A record with fields in layout order. */
    public static Object rec(Object... fields) {
        return fields.length == 0 ? Empty.INSTANCE : Shapes.record(fields);
    }

    /** A constructor: a Custom with fields, or a NullCons without. */
    public static Object ctor(int tag, Object... fields) {
        return fields.length == 0 ? NullCons.of(tag) : Shapes.custom(tag, fields);
    }

    /** Maybe as the compiler builds it here: Just is tag 0 with one field, Nothing is Empty. */
    public static Object just(Object v) {
        return Shapes.custom(0, new Object[] {v});
    }

    /** elm/core's Dict colours in the corpus tables: Red tag 0, Black tag 1. */
    public static final Object RED = NullCons.of(0);
    public static final Object BLACK = NullCons.of(1);
    /** RBEmpty_elm_builtin, tag 1. */
    public static final Object RBEMPTY = NullCons.of(1);

    /** RBNode_elm_builtin colour key value left right, tag 0xFFFF. */
    public static Object node(Object color, Object k, Object v, Object left, Object right) {
        return Shapes.custom(0xFFFF, color, k, v, left, right);
    }

    /** A balanced-enough Dict of the given sorted keys and values (shape does not matter to printing). */
    public static Object dict(Object[] keys, Object[] values) {
        return build(keys, values, 0, keys.length);
    }

    private static Object build(Object[] keys, Object[] values, int lo, int hi) {
        if (lo >= hi) {
            return RBEMPTY;
        }
        int mid = (lo + hi) >>> 1;
        return node(BLACK, keys[mid], values[mid], build(keys, values, lo, mid), build(keys, values, mid + 1, hi));
    }

    /** A closure over {@code f} with stage arity 1. */
    public static Object fn(Closure.Fn1 f) {
        return Closure.ofFn1(f);
    }
}
