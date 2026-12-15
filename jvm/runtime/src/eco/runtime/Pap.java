package eco.runtime;

/**
 * The generic partial application (G5; closures-and-calls.md §7.1): a closure {@link #fn} with the boxed values
 * {@link #held} applied to its current stage, which still takes {@code fn.arity - held.length}
 * arguments. Natively {@code eco_pap_extend_l} copies the closure with more slots filled; here the
 * applied values sit beside the function, which is never written. A partial application of a
 * {@code Pap} is flattened, so {@link #fn} is never a {@code Pap}.
 *
 * <p>Saturating it calls {@link #fn}'s boxed entry for the combined count when that is at most 4, so
 * a closure class's own override runs with no argument array, else {@link Closure#sat}. Its typed entries
 * are the base ones (box, call the boxed entry): the compiler builds a typed PAP class instead when held
 * values, remaining parameters or the result are primitive and the target is known (closures-and-calls.md §7.2).
 */
public final class Pap extends Closure {
    /** The partially applied closure (never a {@code Pap}). */
    public final Closure fn;
    /** The values applied so far, boxed, in order; never written. */
    public final Object[] held;

    private Pap(Closure fn, Object[] held) {
        // Saturating the rest of fn's stage returns what fn's stage returns.
        super(fn.arity - held.length, fn.resultKind);
        this.fn = fn;
        this.held = held;
    }

    /**
     * {@code fn} partially applied to {@code held} (at least one value, fewer than {@code fn.arity}),
     * flattening a {@code Pap}. The array is kept: the caller passes a fresh one.
     */
    static Closure of(Closure fn, Object[] held) {
        if (held.length == 0 || held.length >= fn.arity) {
            throw new IllegalArgumentException("partial application of " + held.length + " values to a stage of "
                    + fn.arity);
        }
        if (fn instanceof Pap p) {
            return new Pap(p.fn, concat(p.held, held));
        }
        return new Pap(fn, held);
    }

    @Override
    public Object sat(Object[] a) {
        return fn.sat(concat(held, a));
    }

    @Override
    public Object call1(Object a) {
        if (arity != 1) {
            return super.call1(a);
        }
        Object[] h = held;
        return switch (h.length) {
            case 1 -> fn.call2(h[0], a);
            case 2 -> fn.call3(h[0], h[1], a);
            case 3 -> fn.call4(h[0], h[1], h[2], a);
            default -> fn.sat(concat(h, new Object[] {a}));
        };
    }

    @Override
    public Object call2(Object a, Object b) {
        if (arity != 2) {
            return super.call2(a, b);
        }
        Object[] h = held;
        return switch (h.length) {
            case 1 -> fn.call3(h[0], a, b);
            case 2 -> fn.call4(h[0], h[1], a, b);
            default -> fn.sat(concat(h, new Object[] {a, b}));
        };
    }

    @Override
    public Object call3(Object a, Object b, Object c) {
        if (arity != 3) {
            return super.call3(a, b, c);
        }
        Object[] h = held;
        return h.length == 1 ? fn.call4(h[0], a, b, c) : fn.sat(concat(h, new Object[] {a, b, c}));
    }

    @Override
    public Object call4(Object a, Object b, Object c, Object d) {
        if (arity != 4) {
            return super.call4(a, b, c, d);
        }
        return fn.sat(concat(held, new Object[] {a, b, c, d}));
    }

    @Override
    protected Closure pap(Object[] more) {
        return new Pap(fn, concat(held, more));
    }

    @Override
    public int heldCount() {
        return fn.heldCount() + held.length;
    }

    @Override
    public Object heldValue(int i) {
        int inner = fn.heldCount();
        return i < inner ? fn.heldValue(i) : held[i - inner];
    }

    // --- Typed entries (generated): the Pap's own last stage, saturated through the function's typed
    // entries. One held value and one argument: the function's two-argument entry (R has them all); more
    // held values: its typed tail sat_<x>_<y> or sat_<xy>_<z> (Closure; every generated class of stage
    // three or more overrides its own). A boxed value (a held one, or an O argument) goes as the kind its
    // class names: an Int never flows through an erased parameter (MONO_028), so a Long is an Int and
    // the target's parameter for it is J (D4: kinds are canonical). Nothing is boxed when the target
    // overrides the callee; a generic Pap holds boxed values only (G5).

    @Override
    public long call_O_J(Object a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return oneJ_O_J(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return oneD_O_J(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return oneC_O_J(v0.code, a);
            }
            return oneO_O_J(h, a);
        }
        if (arity == 1) {
            if (a instanceof Long v0) {
                return fn.sat_J_J(held, v0.longValue());
            }
            if (a instanceof Double v0) {
                return fn.sat_D_J(held, v0.doubleValue());
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_C_J(held, v0.code);
            }
            return fn.sat_O_J(held, a);
        }
        return super.call_O_J(a);
    }

    /** {@link #call_O_J} with one held value {@code v0} (an Int), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long oneJ_O_J(long v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_JJ_J(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_JD_J(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_JC_J(v0, v1.code);
        }
        return fn.call_JO_J(v0, a);
    }

    /** {@link #call_O_J} with one held value {@code v0} (a Float), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long oneD_O_J(double v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_DJ_J(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_DD_J(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_DC_J(v0, v1.code);
        }
        return fn.call_DO_J(v0, a);
    }

    /** {@link #call_O_J} with one held value {@code v0} (a Char), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long oneC_O_J(int v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_CJ_J(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_CD_J(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_CC_J(v0, v1.code);
        }
        return fn.call_CO_J(v0, a);
    }

    /** {@link #call_O_J} with one held value {@code v0} (boxed), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long oneO_O_J(Object v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_OJ_J(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_OD_J(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_OC_J(v0, v1.code);
        }
        return fn.call_OO_J(v0, a);
    }

    @Override
    public double call_O_D(Object a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return oneJ_O_D(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return oneD_O_D(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return oneC_O_D(v0.code, a);
            }
            return oneO_O_D(h, a);
        }
        if (arity == 1) {
            if (a instanceof Long v0) {
                return fn.sat_J_D(held, v0.longValue());
            }
            if (a instanceof Double v0) {
                return fn.sat_D_D(held, v0.doubleValue());
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_C_D(held, v0.code);
            }
            return fn.sat_O_D(held, a);
        }
        return super.call_O_D(a);
    }

    /** {@link #call_O_D} with one held value {@code v0} (an Int), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double oneJ_O_D(long v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_JJ_D(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_JD_D(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_JC_D(v0, v1.code);
        }
        return fn.call_JO_D(v0, a);
    }

    /** {@link #call_O_D} with one held value {@code v0} (a Float), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double oneD_O_D(double v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_DJ_D(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_DD_D(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_DC_D(v0, v1.code);
        }
        return fn.call_DO_D(v0, a);
    }

    /** {@link #call_O_D} with one held value {@code v0} (a Char), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double oneC_O_D(int v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_CJ_D(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_CD_D(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_CC_D(v0, v1.code);
        }
        return fn.call_CO_D(v0, a);
    }

    /** {@link #call_O_D} with one held value {@code v0} (boxed), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double oneO_O_D(Object v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_OJ_D(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_OD_D(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_OC_D(v0, v1.code);
        }
        return fn.call_OO_D(v0, a);
    }

    @Override
    public int call_O_C(Object a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return oneJ_O_C(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return oneD_O_C(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return oneC_O_C(v0.code, a);
            }
            return oneO_O_C(h, a);
        }
        if (arity == 1) {
            if (a instanceof Long v0) {
                return fn.sat_J_C(held, v0.longValue());
            }
            if (a instanceof Double v0) {
                return fn.sat_D_C(held, v0.doubleValue());
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_C_C(held, v0.code);
            }
            return fn.sat_O_C(held, a);
        }
        return super.call_O_C(a);
    }

    /** {@link #call_O_C} with one held value {@code v0} (an Int), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int oneJ_O_C(long v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_JJ_C(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_JD_C(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_JC_C(v0, v1.code);
        }
        return fn.call_JO_C(v0, a);
    }

    /** {@link #call_O_C} with one held value {@code v0} (a Float), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int oneD_O_C(double v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_DJ_C(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_DD_C(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_DC_C(v0, v1.code);
        }
        return fn.call_DO_C(v0, a);
    }

    /** {@link #call_O_C} with one held value {@code v0} (a Char), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int oneC_O_C(int v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_CJ_C(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_CD_C(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_CC_C(v0, v1.code);
        }
        return fn.call_CO_C(v0, a);
    }

    /** {@link #call_O_C} with one held value {@code v0} (boxed), by the argument's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int oneO_O_C(Object v0, Object a) {
        if (a instanceof Long v1) {
            return fn.call_OJ_C(v0, v1.longValue());
        }
        if (a instanceof Double v1) {
            return fn.call_OD_C(v0, v1.doubleValue());
        }
        if (a instanceof ElmChar v1) {
            return fn.call_OC_C(v0, v1.code);
        }
        return fn.call_OO_C(v0, a);
    }

    @Override
    public Object call_J_O(long a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JJ_O(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DJ_O(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CJ_O(v0.code, a);
            }
            return fn.call_OJ_O(h, a);
        }
        if (arity == 1) {
            return fn.sat_J_O(held, a);
        }
        return super.call_J_O(a);
    }

    @Override
    public long call_J_J(long a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JJ_J(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DJ_J(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CJ_J(v0.code, a);
            }
            return fn.call_OJ_J(h, a);
        }
        if (arity == 1) {
            return fn.sat_J_J(held, a);
        }
        return super.call_J_J(a);
    }

    @Override
    public double call_J_D(long a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JJ_D(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DJ_D(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CJ_D(v0.code, a);
            }
            return fn.call_OJ_D(h, a);
        }
        if (arity == 1) {
            return fn.sat_J_D(held, a);
        }
        return super.call_J_D(a);
    }

    @Override
    public int call_J_C(long a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JJ_C(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DJ_C(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CJ_C(v0.code, a);
            }
            return fn.call_OJ_C(h, a);
        }
        if (arity == 1) {
            return fn.sat_J_C(held, a);
        }
        return super.call_J_C(a);
    }

    @Override
    public Object call_D_O(double a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JD_O(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DD_O(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CD_O(v0.code, a);
            }
            return fn.call_OD_O(h, a);
        }
        if (arity == 1) {
            return fn.sat_D_O(held, a);
        }
        return super.call_D_O(a);
    }

    @Override
    public long call_D_J(double a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JD_J(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DD_J(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CD_J(v0.code, a);
            }
            return fn.call_OD_J(h, a);
        }
        if (arity == 1) {
            return fn.sat_D_J(held, a);
        }
        return super.call_D_J(a);
    }

    @Override
    public double call_D_D(double a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JD_D(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DD_D(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CD_D(v0.code, a);
            }
            return fn.call_OD_D(h, a);
        }
        if (arity == 1) {
            return fn.sat_D_D(held, a);
        }
        return super.call_D_D(a);
    }

    @Override
    public int call_D_C(double a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JD_C(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DD_C(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CD_C(v0.code, a);
            }
            return fn.call_OD_C(h, a);
        }
        if (arity == 1) {
            return fn.sat_D_C(held, a);
        }
        return super.call_D_C(a);
    }

    @Override
    public Object call_C_O(int a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JC_O(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DC_O(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CC_O(v0.code, a);
            }
            return fn.call_OC_O(h, a);
        }
        if (arity == 1) {
            return fn.sat_C_O(held, a);
        }
        return super.call_C_O(a);
    }

    @Override
    public long call_C_J(int a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JC_J(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DC_J(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CC_J(v0.code, a);
            }
            return fn.call_OC_J(h, a);
        }
        if (arity == 1) {
            return fn.sat_C_J(held, a);
        }
        return super.call_C_J(a);
    }

    @Override
    public double call_C_D(int a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JC_D(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DC_D(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CC_D(v0.code, a);
            }
            return fn.call_OC_D(h, a);
        }
        if (arity == 1) {
            return fn.sat_C_D(held, a);
        }
        return super.call_C_D(a);
    }

    @Override
    public int call_C_C(int a) {
        if (arity == 1 && held.length == 1) {
            Object h = held[0];
            if (h instanceof Long v0) {
                return fn.call_JC_C(v0.longValue(), a);
            }
            if (h instanceof Double v0) {
                return fn.call_DC_C(v0.doubleValue(), a);
            }
            if (h instanceof ElmChar v0) {
                return fn.call_CC_C(v0.code, a);
            }
            return fn.call_OC_C(h, a);
        }
        if (arity == 1) {
            return fn.sat_C_C(held, a);
        }
        return super.call_C_C(a);
    }

    @Override
    public long call_OO_J(Object a, Object b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return satJ_OO_J(v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return satD_OO_J(v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return satC_OO_J(v0.code, b);
            }
            return satO_OO_J(a, b);
        }
        return super.call_OO_J(a, b);
    }

    /** {@link #call_OO_J} with the first argument {@code v0} (an Int), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long satJ_OO_J(long v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_JJ_J(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_JD_J(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_JC_J(held, v0, v1.code);
        }
        return fn.sat_JO_J(held, v0, b);
    }

    /** {@link #call_OO_J} with the first argument {@code v0} (a Float), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long satD_OO_J(double v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_DJ_J(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_DD_J(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_DC_J(held, v0, v1.code);
        }
        return fn.sat_DO_J(held, v0, b);
    }

    /** {@link #call_OO_J} with the first argument {@code v0} (a Char), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long satC_OO_J(int v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_CJ_J(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_CD_J(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_CC_J(held, v0, v1.code);
        }
        return fn.sat_CO_J(held, v0, b);
    }

    /** {@link #call_OO_J} with the first argument {@code v0} (boxed), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private long satO_OO_J(Object v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_OJ_J(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_OD_J(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_OC_J(held, v0, v1.code);
        }
        return fn.sat_OO_J(held, v0, b);
    }

    @Override
    public double call_OO_D(Object a, Object b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return satJ_OO_D(v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return satD_OO_D(v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return satC_OO_D(v0.code, b);
            }
            return satO_OO_D(a, b);
        }
        return super.call_OO_D(a, b);
    }

    /** {@link #call_OO_D} with the first argument {@code v0} (an Int), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double satJ_OO_D(long v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_JJ_D(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_JD_D(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_JC_D(held, v0, v1.code);
        }
        return fn.sat_JO_D(held, v0, b);
    }

    /** {@link #call_OO_D} with the first argument {@code v0} (a Float), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double satD_OO_D(double v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_DJ_D(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_DD_D(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_DC_D(held, v0, v1.code);
        }
        return fn.sat_DO_D(held, v0, b);
    }

    /** {@link #call_OO_D} with the first argument {@code v0} (a Char), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double satC_OO_D(int v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_CJ_D(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_CD_D(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_CC_D(held, v0, v1.code);
        }
        return fn.sat_CO_D(held, v0, b);
    }

    /** {@link #call_OO_D} with the first argument {@code v0} (boxed), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private double satO_OO_D(Object v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_OJ_D(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_OD_D(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_OC_D(held, v0, v1.code);
        }
        return fn.sat_OO_D(held, v0, b);
    }

    @Override
    public int call_OO_C(Object a, Object b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return satJ_OO_C(v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return satD_OO_C(v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return satC_OO_C(v0.code, b);
            }
            return satO_OO_C(a, b);
        }
        return super.call_OO_C(a, b);
    }

    /** {@link #call_OO_C} with the first argument {@code v0} (an Int), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int satJ_OO_C(long v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_JJ_C(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_JD_C(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_JC_C(held, v0, v1.code);
        }
        return fn.sat_JO_C(held, v0, b);
    }

    /** {@link #call_OO_C} with the first argument {@code v0} (a Float), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int satD_OO_C(double v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_DJ_C(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_DD_C(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_DC_C(held, v0, v1.code);
        }
        return fn.sat_DO_C(held, v0, b);
    }

    /** {@link #call_OO_C} with the first argument {@code v0} (a Char), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int satC_OO_C(int v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_CJ_C(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_CD_C(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_CC_C(held, v0, v1.code);
        }
        return fn.sat_CO_C(held, v0, b);
    }

    /** {@link #call_OO_C} with the first argument {@code v0} (boxed), by the second's class: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private int satO_OO_C(Object v0, Object b) {
        if (b instanceof Long v1) {
            return fn.sat_OJ_C(held, v0, v1.longValue());
        }
        if (b instanceof Double v1) {
            return fn.sat_OD_C(held, v0, v1.doubleValue());
        }
        if (b instanceof ElmChar v1) {
            return fn.sat_OC_C(held, v0, v1.code);
        }
        return fn.sat_OO_C(held, v0, b);
    }

    @Override
    public Object call_OJ_O(Object a, long b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JJ_O(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DJ_O(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CJ_O(held, v0.code, b);
            }
            return fn.sat_OJ_O(held, a, b);
        }
        return super.call_OJ_O(a, b);
    }

    @Override
    public long call_OJ_J(Object a, long b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JJ_J(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DJ_J(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CJ_J(held, v0.code, b);
            }
            return fn.sat_OJ_J(held, a, b);
        }
        return super.call_OJ_J(a, b);
    }

    @Override
    public double call_OJ_D(Object a, long b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JJ_D(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DJ_D(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CJ_D(held, v0.code, b);
            }
            return fn.sat_OJ_D(held, a, b);
        }
        return super.call_OJ_D(a, b);
    }

    @Override
    public int call_OJ_C(Object a, long b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JJ_C(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DJ_C(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CJ_C(held, v0.code, b);
            }
            return fn.sat_OJ_C(held, a, b);
        }
        return super.call_OJ_C(a, b);
    }

    @Override
    public Object call_OD_O(Object a, double b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JD_O(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DD_O(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CD_O(held, v0.code, b);
            }
            return fn.sat_OD_O(held, a, b);
        }
        return super.call_OD_O(a, b);
    }

    @Override
    public long call_OD_J(Object a, double b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JD_J(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DD_J(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CD_J(held, v0.code, b);
            }
            return fn.sat_OD_J(held, a, b);
        }
        return super.call_OD_J(a, b);
    }

    @Override
    public double call_OD_D(Object a, double b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JD_D(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DD_D(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CD_D(held, v0.code, b);
            }
            return fn.sat_OD_D(held, a, b);
        }
        return super.call_OD_D(a, b);
    }

    @Override
    public int call_OD_C(Object a, double b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JD_C(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DD_C(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CD_C(held, v0.code, b);
            }
            return fn.sat_OD_C(held, a, b);
        }
        return super.call_OD_C(a, b);
    }

    @Override
    public Object call_OC_O(Object a, int b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JC_O(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DC_O(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CC_O(held, v0.code, b);
            }
            return fn.sat_OC_O(held, a, b);
        }
        return super.call_OC_O(a, b);
    }

    @Override
    public long call_OC_J(Object a, int b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JC_J(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DC_J(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CC_J(held, v0.code, b);
            }
            return fn.sat_OC_J(held, a, b);
        }
        return super.call_OC_J(a, b);
    }

    @Override
    public double call_OC_D(Object a, int b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JC_D(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DC_D(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CC_D(held, v0.code, b);
            }
            return fn.sat_OC_D(held, a, b);
        }
        return super.call_OC_D(a, b);
    }

    @Override
    public int call_OC_C(Object a, int b) {
        if (arity == 2) {
            if (a instanceof Long v0) {
                return fn.sat_JC_C(held, v0.longValue(), b);
            }
            if (a instanceof Double v0) {
                return fn.sat_DC_C(held, v0.doubleValue(), b);
            }
            if (a instanceof ElmChar v0) {
                return fn.sat_CC_C(held, v0.code, b);
            }
            return fn.sat_OC_C(held, a, b);
        }
        return super.call_OC_C(a, b);
    }

    @Override
    public Object call_JO_O(long a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_JJ_O(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_JD_O(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_JC_O(held, a, v1.code);
            }
            return fn.sat_JO_O(held, a, b);
        }
        return super.call_JO_O(a, b);
    }

    @Override
    public long call_JO_J(long a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_JJ_J(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_JD_J(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_JC_J(held, a, v1.code);
            }
            return fn.sat_JO_J(held, a, b);
        }
        return super.call_JO_J(a, b);
    }

    @Override
    public double call_JO_D(long a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_JJ_D(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_JD_D(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_JC_D(held, a, v1.code);
            }
            return fn.sat_JO_D(held, a, b);
        }
        return super.call_JO_D(a, b);
    }

    @Override
    public int call_JO_C(long a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_JJ_C(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_JD_C(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_JC_C(held, a, v1.code);
            }
            return fn.sat_JO_C(held, a, b);
        }
        return super.call_JO_C(a, b);
    }

    @Override
    public Object call_JJ_O(long a, long b) {
        if (arity == 2) {
            return fn.sat_JJ_O(held, a, b);
        }
        return super.call_JJ_O(a, b);
    }

    @Override
    public long call_JJ_J(long a, long b) {
        if (arity == 2) {
            return fn.sat_JJ_J(held, a, b);
        }
        return super.call_JJ_J(a, b);
    }

    @Override
    public double call_JJ_D(long a, long b) {
        if (arity == 2) {
            return fn.sat_JJ_D(held, a, b);
        }
        return super.call_JJ_D(a, b);
    }

    @Override
    public int call_JJ_C(long a, long b) {
        if (arity == 2) {
            return fn.sat_JJ_C(held, a, b);
        }
        return super.call_JJ_C(a, b);
    }

    @Override
    public Object call_JD_O(long a, double b) {
        if (arity == 2) {
            return fn.sat_JD_O(held, a, b);
        }
        return super.call_JD_O(a, b);
    }

    @Override
    public long call_JD_J(long a, double b) {
        if (arity == 2) {
            return fn.sat_JD_J(held, a, b);
        }
        return super.call_JD_J(a, b);
    }

    @Override
    public double call_JD_D(long a, double b) {
        if (arity == 2) {
            return fn.sat_JD_D(held, a, b);
        }
        return super.call_JD_D(a, b);
    }

    @Override
    public int call_JD_C(long a, double b) {
        if (arity == 2) {
            return fn.sat_JD_C(held, a, b);
        }
        return super.call_JD_C(a, b);
    }

    @Override
    public Object call_JC_O(long a, int b) {
        if (arity == 2) {
            return fn.sat_JC_O(held, a, b);
        }
        return super.call_JC_O(a, b);
    }

    @Override
    public long call_JC_J(long a, int b) {
        if (arity == 2) {
            return fn.sat_JC_J(held, a, b);
        }
        return super.call_JC_J(a, b);
    }

    @Override
    public double call_JC_D(long a, int b) {
        if (arity == 2) {
            return fn.sat_JC_D(held, a, b);
        }
        return super.call_JC_D(a, b);
    }

    @Override
    public int call_JC_C(long a, int b) {
        if (arity == 2) {
            return fn.sat_JC_C(held, a, b);
        }
        return super.call_JC_C(a, b);
    }

    @Override
    public Object call_DO_O(double a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_DJ_O(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_DD_O(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_DC_O(held, a, v1.code);
            }
            return fn.sat_DO_O(held, a, b);
        }
        return super.call_DO_O(a, b);
    }

    @Override
    public long call_DO_J(double a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_DJ_J(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_DD_J(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_DC_J(held, a, v1.code);
            }
            return fn.sat_DO_J(held, a, b);
        }
        return super.call_DO_J(a, b);
    }

    @Override
    public double call_DO_D(double a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_DJ_D(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_DD_D(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_DC_D(held, a, v1.code);
            }
            return fn.sat_DO_D(held, a, b);
        }
        return super.call_DO_D(a, b);
    }

    @Override
    public int call_DO_C(double a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_DJ_C(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_DD_C(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_DC_C(held, a, v1.code);
            }
            return fn.sat_DO_C(held, a, b);
        }
        return super.call_DO_C(a, b);
    }

    @Override
    public Object call_DJ_O(double a, long b) {
        if (arity == 2) {
            return fn.sat_DJ_O(held, a, b);
        }
        return super.call_DJ_O(a, b);
    }

    @Override
    public long call_DJ_J(double a, long b) {
        if (arity == 2) {
            return fn.sat_DJ_J(held, a, b);
        }
        return super.call_DJ_J(a, b);
    }

    @Override
    public double call_DJ_D(double a, long b) {
        if (arity == 2) {
            return fn.sat_DJ_D(held, a, b);
        }
        return super.call_DJ_D(a, b);
    }

    @Override
    public int call_DJ_C(double a, long b) {
        if (arity == 2) {
            return fn.sat_DJ_C(held, a, b);
        }
        return super.call_DJ_C(a, b);
    }

    @Override
    public Object call_DD_O(double a, double b) {
        if (arity == 2) {
            return fn.sat_DD_O(held, a, b);
        }
        return super.call_DD_O(a, b);
    }

    @Override
    public long call_DD_J(double a, double b) {
        if (arity == 2) {
            return fn.sat_DD_J(held, a, b);
        }
        return super.call_DD_J(a, b);
    }

    @Override
    public double call_DD_D(double a, double b) {
        if (arity == 2) {
            return fn.sat_DD_D(held, a, b);
        }
        return super.call_DD_D(a, b);
    }

    @Override
    public int call_DD_C(double a, double b) {
        if (arity == 2) {
            return fn.sat_DD_C(held, a, b);
        }
        return super.call_DD_C(a, b);
    }

    @Override
    public Object call_DC_O(double a, int b) {
        if (arity == 2) {
            return fn.sat_DC_O(held, a, b);
        }
        return super.call_DC_O(a, b);
    }

    @Override
    public long call_DC_J(double a, int b) {
        if (arity == 2) {
            return fn.sat_DC_J(held, a, b);
        }
        return super.call_DC_J(a, b);
    }

    @Override
    public double call_DC_D(double a, int b) {
        if (arity == 2) {
            return fn.sat_DC_D(held, a, b);
        }
        return super.call_DC_D(a, b);
    }

    @Override
    public int call_DC_C(double a, int b) {
        if (arity == 2) {
            return fn.sat_DC_C(held, a, b);
        }
        return super.call_DC_C(a, b);
    }

    @Override
    public Object call_CO_O(int a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_CJ_O(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_CD_O(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_CC_O(held, a, v1.code);
            }
            return fn.sat_CO_O(held, a, b);
        }
        return super.call_CO_O(a, b);
    }

    @Override
    public long call_CO_J(int a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_CJ_J(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_CD_J(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_CC_J(held, a, v1.code);
            }
            return fn.sat_CO_J(held, a, b);
        }
        return super.call_CO_J(a, b);
    }

    @Override
    public double call_CO_D(int a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_CJ_D(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_CD_D(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_CC_D(held, a, v1.code);
            }
            return fn.sat_CO_D(held, a, b);
        }
        return super.call_CO_D(a, b);
    }

    @Override
    public int call_CO_C(int a, Object b) {
        if (arity == 2) {
            if (b instanceof Long v1) {
                return fn.sat_CJ_C(held, a, v1.longValue());
            }
            if (b instanceof Double v1) {
                return fn.sat_CD_C(held, a, v1.doubleValue());
            }
            if (b instanceof ElmChar v1) {
                return fn.sat_CC_C(held, a, v1.code);
            }
            return fn.sat_CO_C(held, a, b);
        }
        return super.call_CO_C(a, b);
    }

    @Override
    public Object call_CJ_O(int a, long b) {
        if (arity == 2) {
            return fn.sat_CJ_O(held, a, b);
        }
        return super.call_CJ_O(a, b);
    }

    @Override
    public long call_CJ_J(int a, long b) {
        if (arity == 2) {
            return fn.sat_CJ_J(held, a, b);
        }
        return super.call_CJ_J(a, b);
    }

    @Override
    public double call_CJ_D(int a, long b) {
        if (arity == 2) {
            return fn.sat_CJ_D(held, a, b);
        }
        return super.call_CJ_D(a, b);
    }

    @Override
    public int call_CJ_C(int a, long b) {
        if (arity == 2) {
            return fn.sat_CJ_C(held, a, b);
        }
        return super.call_CJ_C(a, b);
    }

    @Override
    public Object call_CD_O(int a, double b) {
        if (arity == 2) {
            return fn.sat_CD_O(held, a, b);
        }
        return super.call_CD_O(a, b);
    }

    @Override
    public long call_CD_J(int a, double b) {
        if (arity == 2) {
            return fn.sat_CD_J(held, a, b);
        }
        return super.call_CD_J(a, b);
    }

    @Override
    public double call_CD_D(int a, double b) {
        if (arity == 2) {
            return fn.sat_CD_D(held, a, b);
        }
        return super.call_CD_D(a, b);
    }

    @Override
    public int call_CD_C(int a, double b) {
        if (arity == 2) {
            return fn.sat_CD_C(held, a, b);
        }
        return super.call_CD_C(a, b);
    }

    @Override
    public Object call_CC_O(int a, int b) {
        if (arity == 2) {
            return fn.sat_CC_O(held, a, b);
        }
        return super.call_CC_O(a, b);
    }

    @Override
    public long call_CC_J(int a, int b) {
        if (arity == 2) {
            return fn.sat_CC_J(held, a, b);
        }
        return super.call_CC_J(a, b);
    }

    @Override
    public double call_CC_D(int a, int b) {
        if (arity == 2) {
            return fn.sat_CC_D(held, a, b);
        }
        return super.call_CC_D(a, b);
    }

    @Override
    public int call_CC_C(int a, int b) {
        if (arity == 2) {
            return fn.sat_CC_C(held, a, b);
        }
        return super.call_CC_C(a, b);
    }
}
