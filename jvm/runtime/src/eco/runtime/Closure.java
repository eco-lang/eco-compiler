package eco.runtime;

import java.util.Arrays;
import java.util.List;

/**
 * An Elm function value (G1, G2; design_docs/jvm-backend/closures-and-calls.md, the contract). Every closure is an
 * instance of a subclass: a class generated for its target (one per closure target, forwarding to the
 * target's static method), a typed or generic partial application ({@link Pap}), a kernel's closure
 * ({@link Of1}..{@link Of4}, {@link #compose}).
 *
 * <p>{@link #arity} is the number of arguments the current stage still takes: natively
 * {@code max_values - n_values} (closures-and-calls.md, "The closure object"). Captures are not part of
 * it: a generated class's arity is its target's parameter count minus its captures, a partial
 * application's is its function's arity minus the values it holds.
 *
 * <p>Applying a closure goes through virtual entries. The boxed entries {@link #call1}..{@link #call4}
 * take their arguments boxed (D4: Int {@code Long}, Float {@code Double}, Char {@link ElmChar}, Bool
 * {@code Boolean}) and return the result boxed. The typed entries {@code call_<params>_<result>} (kind
 * letters O boxed, J Int {@code long}, D Float {@code double}, C Char {@code int}; Bool is always O)
 * take and return raw values; {@link #TYPED_ENTRIES} lists the ones declared here, and a program adds
 * its own in a generated {@code eco.program.Fn}. A class overrides the entries of its own stage; every
 * other entry falls to the implementations here, which are the generic apply of
 * {@code eco_apply_closure_eval} (RuntimeExports.cpp, "Closure Operations"): too few arguments build a
 * partial application, exactly enough call the stage, too many call the stage and apply its result,
 * which must be a closure, to the rest; a typed entry boxes its raw arguments by their kinds, calls the
 * boxed entry, and unboxes the result by the kind it returns ({@link #resultJ}: a result of another
 * class is the canonical-kind defect native aborts on). So any closure answers any entry correctly, and
 * a call site needs no guard: dispatch to the override is the guard.
 *
 * <p>A closure is immutable once published, except that a generated group sibling's sibling fields are
 * written after allocation and before it escapes (closures-and-calls.md §6.7), as is a self slot of a capture-layout
 * class (§4.2, §4.5). Equality is identity ({@link Structural}: functions are never equal unless
 * identical), and every closure prints as {@code <function>}.
 */
public abstract class Closure {
    /** The arguments the current stage still takes: at least 1. */
    public final int arity;

    /** Result kinds ({@link #resultKind}): the letters O, J, D, C of the typed entries. */
    public static final int KIND_BOXED = 0;
    public static final int KIND_INT = 1;
    public static final int KIND_FLOAT = 2;
    public static final int KIND_CHAR = 3;

    /**
     * The kind of the value this closure returns when its current stage is exactly saturated, as its own
     * typed entry returns it: {@link #KIND_BOXED} (O; Bool too), {@link #KIND_INT} (J), {@link #KIND_FLOAT}
     * (D), {@link #KIND_CHAR} (C). Natively the closure header's result kind (closures-and-calls.md): a
     * kernel holding an argument but not knowing the result's kind (a tagger) reads it and calls the
     * typed entry {@code call_<argument letters>_<result letter>}, which the class overrides when the
     * signature is in R or P. {@link #KIND_BOXED} for a closure that does not say (the default).
     */
    public final int resultKind;

    /** The kinds-and-arity signatures of the typed entries declared here, in declaration order. */
    public static final List<String> TYPED_ENTRIES = List.of(
            "O_J", "O_D", "O_C", "J_O", "J_J", "J_D", "J_C", "D_O", "D_J", "D_D", "D_C", "C_O", "C_J",
            "C_D", "C_C", "CC_C", "CD_D", "CJ_J", "CO_O", "DC_C", "DD_D", "DJ_J", "DO_O", "JC_C", "JC_D",
            "JC_J", "JC_O", "JD_C", "JD_D", "JD_J", "JD_O", "JJ_C", "JJ_D", "JJ_J", "JJ_O", "JO_C", "JO_D",
            "JO_J", "JO_O", "OC_C", "OD_D", "OJ_J", "OJ_O", "OJ_D", "OJ_C", "OD_O", "OD_J", "OD_C", "OC_O",
            "OC_J", "OC_D", "OO_J", "OO_D", "OO_C", "DJ_O", "DD_O", "DC_O", "CJ_O", "CD_O", "CC_O", "DO_J",
            "DO_D", "DO_C", "DJ_D", "DJ_C", "DD_J", "DD_C", "DC_J", "DC_D", "CO_J", "CO_D", "CO_C", "CJ_D",
            "CJ_C", "CD_J", "CD_C", "CC_J", "CC_D");

    /** The widest boxed entry: {@code call4}. Wider applications go through {@link #apply} or {@link #sat}. */
    public static final int MAX_ENTRY_ARITY = 4;

    /** A closure whose current stage takes {@code arity} more arguments. */
    protected Closure(int arity) {
        this(arity, KIND_BOXED);
    }

    /** A closure whose current stage takes {@code arity} more arguments and returns {@code resultKind}. */
    protected Closure(int arity, int resultKind) {
        if (arity < 1) {
            throw new IllegalArgumentException("closure stage arity " + arity + " is not positive");
        }
        if (resultKind < KIND_BOXED || resultKind > KIND_CHAR) {
            throw new IllegalArgumentException("closure result kind " + resultKind + " is not 0..3");
        }
        this.arity = arity;
        this.resultKind = resultKind;
    }

    /** The letter of a result kind: O, J, D, C. */
    public static char kindLetter(int kind) {
        return "OJDC".charAt(kind);
    }

    // --- Saturation and the boxed entries ------------------------------------------------------------

    /**
     * Calls the stage with exactly {@link #arity} boxed arguments and returns its boxed result. Reads
     * {@code a} only: it neither keeps nor writes it. Every class overrides this or, when its stage arity
     * N is at most 4, {@code callN}; the implementation here calls {@code callN} for N up to 4, whose
     * implementation here calls this one, so a class that overrides neither recurses until the stack
     * overflows.
     */
    public Object sat(Object[] a) {
        return switch (arity) {
            case 1 -> call1(a[0]);
            case 2 -> call2(a[0], a[1]);
            case 3 -> call3(a[0], a[1], a[2]);
            case 4 -> call4(a[0], a[1], a[2], a[3]);
            default -> throw new AbstractMethodError(getClass().getName() + " has stage arity " + arity
                    + " and does not implement sat");
        };
    }

    /** Applies this closure to one boxed argument. */
    public Object call1(Object a) {
        if (arity == 1) {
            return sat(new Object[] {a});
        }
        return pap(new Object[] {a});
    }

    /** Applies this closure to two boxed arguments. */
    public Object call2(Object a, Object b) {
        return switch (arity) {
            case 1 -> ((Closure) call1(a)).call1(b);
            case 2 -> sat(new Object[] {a, b});
            default -> pap(new Object[] {a, b});
        };
    }

    /** Applies this closure to three boxed arguments. */
    public Object call3(Object a, Object b, Object c) {
        return switch (arity) {
            case 1 -> ((Closure) call1(a)).call2(b, c);
            case 2 -> ((Closure) call2(a, b)).call1(c);
            case 3 -> sat(new Object[] {a, b, c});
            default -> pap(new Object[] {a, b, c});
        };
    }

    /** Applies this closure to four boxed arguments. */
    public Object call4(Object a, Object b, Object c, Object d) {
        return switch (arity) {
            case 1 -> ((Closure) call1(a)).call3(b, c, d);
            case 2 -> ((Closure) call2(a, b)).call2(c, d);
            case 3 -> ((Closure) call3(a, b, c)).call1(d);
            case 4 -> sat(new Object[] {a, b, c, d});
            default -> pap(new Object[] {a, b, c, d});
        };
    }

    /**
     * Returns this closure partially applied to {@code held} (fewer than {@link #arity} boxed values;
     * the array is kept, so the caller passes a fresh one): a {@link Pap}, never a mutation
     * ({@code eco_pap_extend_l} copies).
     */
    protected Closure pap(Object[] held) {
        return Pap.of(this, held);
    }

    /**
     * The number of arguments partial application has applied to this closure's target (captures are
     * not counted): 0 here, {@link Pap} and typed PAP classes override it. The slow path of
     * {@code eco.project.closure} on a partial application (closures-and-calls.md §10).
     */
    public int heldCount() {
        return 0;
    }

    /** Held argument {@code i} (0 &lt;= i &lt; {@link #heldCount}), boxed. */
    public Object heldValue(int i) {
        throw new IndexOutOfBoundsException("closure holds no argument " + i);
    }

    // --- Typed entries: the runtime set R (closures-and-calls.md §5.2); here box, call the boxed entry, unbox ------
    // (A two-argument entry on a closure of stage arity 1 applies the stages one at a time through their
    // typed entries instead.)

    public long call_O_J(Object a) {
        return resultJ(call1(a));
    }

    public double call_O_D(Object a) {
        return resultD(call1(a));
    }

    public int call_O_C(Object a) {
        return resultC(call1(a));
    }

    public Object call_J_O(long a) {
        if (arity > 1) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdJ(a)});
        }
        return call1(Rt.boxInt(a));
    }

    public long call_J_J(long a) {
        return resultJ(call1(Rt.boxInt(a)));
    }

    public double call_J_D(long a) {
        return resultD(call1(Rt.boxInt(a)));
    }

    public int call_J_C(long a) {
        return resultC(call1(Rt.boxInt(a)));
    }

    public Object call_D_O(double a) {
        if (arity > 1) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdD(a)});
        }
        return call1(Rt.boxFloat(a));
    }

    public long call_D_J(double a) {
        return resultJ(call1(Rt.boxFloat(a)));
    }

    public double call_D_D(double a) {
        return resultD(call1(Rt.boxFloat(a)));
    }

    public int call_D_C(double a) {
        return resultC(call1(Rt.boxFloat(a)));
    }

    public Object call_C_O(int a) {
        if (arity > 1) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdC(a)});
        }
        return call1(Rt.boxChar(a));
    }

    public long call_C_J(int a) {
        return resultJ(call1(Rt.boxChar(a)));
    }

    public double call_C_D(int a) {
        return resultD(call1(Rt.boxChar(a)));
    }

    public int call_C_C(int a) {
        return resultC(call1(Rt.boxChar(a)));
    }

    public int call_CC_C(int a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_C_C(b);
        }
        return resultC(call2(Rt.boxChar(a), Rt.boxChar(b)));
    }

    public double call_CD_D(int a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_D_D(b);
        }
        return resultD(call2(Rt.boxChar(a), Rt.boxFloat(b)));
    }

    public long call_CJ_J(int a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_J_J(b);
        }
        return resultJ(call2(Rt.boxChar(a), Rt.boxInt(b)));
    }

    public Object call_CO_O(int a, Object b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdC(a), b});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call1(b);
        }
        return call2(Rt.boxChar(a), b);
    }

    public int call_DC_C(double a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_C_C(b);
        }
        return resultC(call2(Rt.boxFloat(a), Rt.boxChar(b)));
    }

    public double call_DD_D(double a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_D_D(b);
        }
        return resultD(call2(Rt.boxFloat(a), Rt.boxFloat(b)));
    }

    public long call_DJ_J(double a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_J_J(b);
        }
        return resultJ(call2(Rt.boxFloat(a), Rt.boxInt(b)));
    }

    public Object call_DO_O(double a, Object b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdD(a), b});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call1(b);
        }
        return call2(Rt.boxFloat(a), b);
    }

    public int call_JC_C(long a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_C_C(b);
        }
        return resultC(call2(Rt.boxInt(a), Rt.boxChar(b)));
    }

    public double call_JC_D(long a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_C_D(b);
        }
        return resultD(call2(Rt.boxInt(a), Rt.boxChar(b)));
    }

    public long call_JC_J(long a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_C_J(b);
        }
        return resultJ(call2(Rt.boxInt(a), Rt.boxChar(b)));
    }

    public Object call_JC_O(long a, int b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdJ(a), holdC(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_C_O(b);
        }
        return call2(Rt.boxInt(a), Rt.boxChar(b));
    }

    public int call_JD_C(long a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_D_C(b);
        }
        return resultC(call2(Rt.boxInt(a), Rt.boxFloat(b)));
    }

    public double call_JD_D(long a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_D_D(b);
        }
        return resultD(call2(Rt.boxInt(a), Rt.boxFloat(b)));
    }

    public long call_JD_J(long a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_D_J(b);
        }
        return resultJ(call2(Rt.boxInt(a), Rt.boxFloat(b)));
    }

    public Object call_JD_O(long a, double b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdJ(a), holdD(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_D_O(b);
        }
        return call2(Rt.boxInt(a), Rt.boxFloat(b));
    }

    public int call_JJ_C(long a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_J_C(b);
        }
        return resultC(call2(Rt.boxInt(a), Rt.boxInt(b)));
    }

    public double call_JJ_D(long a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_J_D(b);
        }
        return resultD(call2(Rt.boxInt(a), Rt.boxInt(b)));
    }

    public long call_JJ_J(long a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_J_J(b);
        }
        return resultJ(call2(Rt.boxInt(a), Rt.boxInt(b)));
    }

    public Object call_JJ_O(long a, long b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdJ(a), holdJ(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_J_O(b);
        }
        return call2(Rt.boxInt(a), Rt.boxInt(b));
    }

    public int call_JO_C(long a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_O_C(b);
        }
        return resultC(call2(Rt.boxInt(a), b));
    }

    public double call_JO_D(long a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_O_D(b);
        }
        return resultD(call2(Rt.boxInt(a), b));
    }

    public long call_JO_J(long a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call_O_J(b);
        }
        return resultJ(call2(Rt.boxInt(a), b));
    }

    public Object call_JO_O(long a, Object b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdJ(a), b});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_J_O(a)).call1(b);
        }
        return call2(Rt.boxInt(a), b);
    }

    public int call_OC_C(Object a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_C_C(b);
        }
        return resultC(call2(a, Rt.boxChar(b)));
    }

    public double call_OD_D(Object a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_D_D(b);
        }
        return resultD(call2(a, Rt.boxFloat(b)));
    }

    public long call_OJ_J(Object a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_J_J(b);
        }
        return resultJ(call2(a, Rt.boxInt(b)));
    }

    public Object call_OJ_O(Object a, long b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {a, holdJ(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_J_O(b);
        }
        return call2(a, Rt.boxInt(b));
    }

    public double call_OJ_D(Object a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_J_D(b);
        }
        return resultD(call2(a, Rt.boxInt(b)));
    }

    public int call_OJ_C(Object a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_J_C(b);
        }
        return resultC(call2(a, Rt.boxInt(b)));
    }

    public Object call_OD_O(Object a, double b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {a, holdD(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_D_O(b);
        }
        return call2(a, Rt.boxFloat(b));
    }

    public long call_OD_J(Object a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_D_J(b);
        }
        return resultJ(call2(a, Rt.boxFloat(b)));
    }

    public int call_OD_C(Object a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_D_C(b);
        }
        return resultC(call2(a, Rt.boxFloat(b)));
    }

    public Object call_OC_O(Object a, int b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {a, holdC(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_C_O(b);
        }
        return call2(a, Rt.boxChar(b));
    }

    public long call_OC_J(Object a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_C_J(b);
        }
        return resultJ(call2(a, Rt.boxChar(b)));
    }

    public double call_OC_D(Object a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_C_D(b);
        }
        return resultD(call2(a, Rt.boxChar(b)));
    }

    public long call_OO_J(Object a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_O_J(b);
        }
        return resultJ(call2(a, b));
    }

    public double call_OO_D(Object a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_O_D(b);
        }
        return resultD(call2(a, b));
    }

    public int call_OO_C(Object a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call1(a)).call_O_C(b);
        }
        return resultC(call2(a, b));
    }

    public Object call_DJ_O(double a, long b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdD(a), holdJ(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_J_O(b);
        }
        return call2(Rt.boxFloat(a), Rt.boxInt(b));
    }

    public Object call_DD_O(double a, double b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdD(a), holdD(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_D_O(b);
        }
        return call2(Rt.boxFloat(a), Rt.boxFloat(b));
    }

    public Object call_DC_O(double a, int b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdD(a), holdC(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_C_O(b);
        }
        return call2(Rt.boxFloat(a), Rt.boxChar(b));
    }

    public Object call_CJ_O(int a, long b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdC(a), holdJ(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_J_O(b);
        }
        return call2(Rt.boxChar(a), Rt.boxInt(b));
    }

    public Object call_CD_O(int a, double b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdC(a), holdD(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_D_O(b);
        }
        return call2(Rt.boxChar(a), Rt.boxFloat(b));
    }

    public Object call_CC_O(int a, int b) {
        if (arity > 2) {
            // Under-application: the result is a generic Pap, which holds boxed values (G5; U1).
            return pap(new Object[] {holdC(a), holdC(b)});
        }
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_C_O(b);
        }
        return call2(Rt.boxChar(a), Rt.boxChar(b));
    }

    public long call_DO_J(double a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_O_J(b);
        }
        return resultJ(call2(Rt.boxFloat(a), b));
    }

    public double call_DO_D(double a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_O_D(b);
        }
        return resultD(call2(Rt.boxFloat(a), b));
    }

    public int call_DO_C(double a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_O_C(b);
        }
        return resultC(call2(Rt.boxFloat(a), b));
    }

    public double call_DJ_D(double a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_J_D(b);
        }
        return resultD(call2(Rt.boxFloat(a), Rt.boxInt(b)));
    }

    public int call_DJ_C(double a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_J_C(b);
        }
        return resultC(call2(Rt.boxFloat(a), Rt.boxInt(b)));
    }

    public long call_DD_J(double a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_D_J(b);
        }
        return resultJ(call2(Rt.boxFloat(a), Rt.boxFloat(b)));
    }

    public int call_DD_C(double a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_D_C(b);
        }
        return resultC(call2(Rt.boxFloat(a), Rt.boxFloat(b)));
    }

    public long call_DC_J(double a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_C_J(b);
        }
        return resultJ(call2(Rt.boxFloat(a), Rt.boxChar(b)));
    }

    public double call_DC_D(double a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_D_O(a)).call_C_D(b);
        }
        return resultD(call2(Rt.boxFloat(a), Rt.boxChar(b)));
    }

    public long call_CO_J(int a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_O_J(b);
        }
        return resultJ(call2(Rt.boxChar(a), b));
    }

    public double call_CO_D(int a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_O_D(b);
        }
        return resultD(call2(Rt.boxChar(a), b));
    }

    public int call_CO_C(int a, Object b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_O_C(b);
        }
        return resultC(call2(Rt.boxChar(a), b));
    }

    public double call_CJ_D(int a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_J_D(b);
        }
        return resultD(call2(Rt.boxChar(a), Rt.boxInt(b)));
    }

    public int call_CJ_C(int a, long b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_J_C(b);
        }
        return resultC(call2(Rt.boxChar(a), Rt.boxInt(b)));
    }

    public long call_CD_J(int a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_D_J(b);
        }
        return resultJ(call2(Rt.boxChar(a), Rt.boxFloat(b)));
    }

    public int call_CD_C(int a, double b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_D_C(b);
        }
        return resultC(call2(Rt.boxChar(a), Rt.boxFloat(b)));
    }

    public long call_CC_J(int a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_C_J(b);
        }
        return resultJ(call2(Rt.boxChar(a), Rt.boxChar(b)));
    }

    public double call_CC_D(int a, int b) {
        if (arity == 1) {
            // Over-application: each stage through its typed entry, nothing boxed when they are overridden.
            return ((Closure) this.call_C_O(a)).call_C_D(b);
        }
        return resultD(call2(Rt.boxChar(a), Rt.boxChar(b)));
    }

    // --- Typed tails: a stage applied to boxed leading arguments and one or two raw last arguments ---------

    /**
     * Applies this closure's stage ({@link #arity} arguments) to {@code held} (the leading ones, boxed)
     * and the raw last one or two: what a generic {@link Pap} does when its own typed entry saturates it.
     * A generated class of stage three or more overrides the ones matching its stage's last parameters
     * and result (no box); here, box the raw ones (a stage wider than eight: {@code wideJ/D/C}, W3), concatenate and apply.
     */
    public long sat_O_J(Object[] held, Object a) {
        return resultJ(sat(concat(held, new Object[] {a})));
    }

    public double sat_O_D(Object[] held, Object a) {
        return resultD(sat(concat(held, new Object[] {a})));
    }

    public int sat_O_C(Object[] held, Object a) {
        return resultC(sat(concat(held, new Object[] {a})));
    }

    public Object sat_J_O(Object[] held, long a) {
        return sat(concat(held, new Object[] {held.length >= 8 ? wideJ(a) : Rt.boxInt(a)}));
    }

    public long sat_J_J(Object[] held, long a) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 8 ? wideJ(a) : Rt.boxInt(a)})));
    }

    public double sat_J_D(Object[] held, long a) {
        return resultD(sat(concat(held, new Object[] {held.length >= 8 ? wideJ(a) : Rt.boxInt(a)})));
    }

    public int sat_J_C(Object[] held, long a) {
        return resultC(sat(concat(held, new Object[] {held.length >= 8 ? wideJ(a) : Rt.boxInt(a)})));
    }

    public Object sat_D_O(Object[] held, double a) {
        return sat(concat(held, new Object[] {held.length >= 8 ? wideD(a) : Rt.boxFloat(a)}));
    }

    public long sat_D_J(Object[] held, double a) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 8 ? wideD(a) : Rt.boxFloat(a)})));
    }

    public double sat_D_D(Object[] held, double a) {
        return resultD(sat(concat(held, new Object[] {held.length >= 8 ? wideD(a) : Rt.boxFloat(a)})));
    }

    public int sat_D_C(Object[] held, double a) {
        return resultC(sat(concat(held, new Object[] {held.length >= 8 ? wideD(a) : Rt.boxFloat(a)})));
    }

    public Object sat_C_O(Object[] held, int a) {
        return sat(concat(held, new Object[] {held.length >= 8 ? wideC(a) : Rt.boxChar(a)}));
    }

    public long sat_C_J(Object[] held, int a) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 8 ? wideC(a) : Rt.boxChar(a)})));
    }

    public double sat_C_D(Object[] held, int a) {
        return resultD(sat(concat(held, new Object[] {held.length >= 8 ? wideC(a) : Rt.boxChar(a)})));
    }

    public int sat_C_C(Object[] held, int a) {
        return resultC(sat(concat(held, new Object[] {held.length >= 8 ? wideC(a) : Rt.boxChar(a)})));
    }

    public long sat_OO_J(Object[] held, Object a, Object b) {
        return resultJ(sat(concat(held, new Object[] {a, b})));
    }

    public double sat_OO_D(Object[] held, Object a, Object b) {
        return resultD(sat(concat(held, new Object[] {a, b})));
    }

    public int sat_OO_C(Object[] held, Object a, Object b) {
        return resultC(sat(concat(held, new Object[] {a, b})));
    }

    public Object sat_OJ_O(Object[] held, Object a, long b) {
        return sat(concat(held, new Object[] {a, held.length >= 7 ? wideJ(b) : Rt.boxInt(b)}));
    }

    public long sat_OJ_J(Object[] held, Object a, long b) {
        return resultJ(sat(concat(held, new Object[] {a, held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public double sat_OJ_D(Object[] held, Object a, long b) {
        return resultD(sat(concat(held, new Object[] {a, held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public int sat_OJ_C(Object[] held, Object a, long b) {
        return resultC(sat(concat(held, new Object[] {a, held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public Object sat_OD_O(Object[] held, Object a, double b) {
        return sat(concat(held, new Object[] {a, held.length >= 7 ? wideD(b) : Rt.boxFloat(b)}));
    }

    public long sat_OD_J(Object[] held, Object a, double b) {
        return resultJ(sat(concat(held, new Object[] {a, held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public double sat_OD_D(Object[] held, Object a, double b) {
        return resultD(sat(concat(held, new Object[] {a, held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public int sat_OD_C(Object[] held, Object a, double b) {
        return resultC(sat(concat(held, new Object[] {a, held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public Object sat_OC_O(Object[] held, Object a, int b) {
        return sat(concat(held, new Object[] {a, held.length >= 7 ? wideC(b) : Rt.boxChar(b)}));
    }

    public long sat_OC_J(Object[] held, Object a, int b) {
        return resultJ(sat(concat(held, new Object[] {a, held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public double sat_OC_D(Object[] held, Object a, int b) {
        return resultD(sat(concat(held, new Object[] {a, held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public int sat_OC_C(Object[] held, Object a, int b) {
        return resultC(sat(concat(held, new Object[] {a, held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public Object sat_JO_O(Object[] held, long a, Object b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), b}));
    }

    public long sat_JO_J(Object[] held, long a, Object b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), b})));
    }

    public double sat_JO_D(Object[] held, long a, Object b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), b})));
    }

    public int sat_JO_C(Object[] held, long a, Object b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), b})));
    }

    public Object sat_JJ_O(Object[] held, long a, long b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)}));
    }

    public long sat_JJ_J(Object[] held, long a, long b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public double sat_JJ_D(Object[] held, long a, long b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public int sat_JJ_C(Object[] held, long a, long b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public Object sat_JD_O(Object[] held, long a, double b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)}));
    }

    public long sat_JD_J(Object[] held, long a, double b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public double sat_JD_D(Object[] held, long a, double b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public int sat_JD_C(Object[] held, long a, double b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public Object sat_JC_O(Object[] held, long a, int b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)}));
    }

    public long sat_JC_J(Object[] held, long a, int b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public double sat_JC_D(Object[] held, long a, int b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public int sat_JC_C(Object[] held, long a, int b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideJ(a) : Rt.boxInt(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public Object sat_DO_O(Object[] held, double a, Object b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), b}));
    }

    public long sat_DO_J(Object[] held, double a, Object b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), b})));
    }

    public double sat_DO_D(Object[] held, double a, Object b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), b})));
    }

    public int sat_DO_C(Object[] held, double a, Object b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), b})));
    }

    public Object sat_DJ_O(Object[] held, double a, long b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)}));
    }

    public long sat_DJ_J(Object[] held, double a, long b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public double sat_DJ_D(Object[] held, double a, long b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public int sat_DJ_C(Object[] held, double a, long b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public Object sat_DD_O(Object[] held, double a, double b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)}));
    }

    public long sat_DD_J(Object[] held, double a, double b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public double sat_DD_D(Object[] held, double a, double b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public int sat_DD_C(Object[] held, double a, double b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public Object sat_DC_O(Object[] held, double a, int b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)}));
    }

    public long sat_DC_J(Object[] held, double a, int b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public double sat_DC_D(Object[] held, double a, int b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public int sat_DC_C(Object[] held, double a, int b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideD(a) : Rt.boxFloat(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public Object sat_CO_O(Object[] held, int a, Object b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), b}));
    }

    public long sat_CO_J(Object[] held, int a, Object b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), b})));
    }

    public double sat_CO_D(Object[] held, int a, Object b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), b})));
    }

    public int sat_CO_C(Object[] held, int a, Object b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), b})));
    }

    public Object sat_CJ_O(Object[] held, int a, long b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)}));
    }

    public long sat_CJ_J(Object[] held, int a, long b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public double sat_CJ_D(Object[] held, int a, long b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public int sat_CJ_C(Object[] held, int a, long b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideJ(b) : Rt.boxInt(b)})));
    }

    public Object sat_CD_O(Object[] held, int a, double b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)}));
    }

    public long sat_CD_J(Object[] held, int a, double b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public double sat_CD_D(Object[] held, int a, double b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public int sat_CD_C(Object[] held, int a, double b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideD(b) : Rt.boxFloat(b)})));
    }

    public Object sat_CC_O(Object[] held, int a, int b) {
        return sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)}));
    }

    public long sat_CC_J(Object[] held, int a, int b) {
        return resultJ(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public double sat_CC_D(Object[] held, int a, int b) {
        return resultD(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    public int sat_CC_C(Object[] held, int a, int b) {
        return resultC(sat(concat(held, new Object[] {held.length >= 7 ? wideC(a) : Rt.boxChar(a), held.length >= 7 ? wideC(b) : Rt.boxChar(b)})));
    }

    // --- A raw argument of a stage wider than the program entries (W3) --------------------------------

    /** The last argument of a stage of more than eight parameters reached through a typed tail: boxed (W3). */
    protected static Object wideJ(long a) {
        return Rt.boxInt(a);
    }

    /** As {@link #wideJ}, a Float. */
    protected static Object wideD(double a) {
        return Rt.boxFloat(a);
    }

    /** As {@link #wideJ}, a Char. */
    protected static Object wideC(int a) {
        return Rt.boxChar(a);
    }

    // --- Holding a raw argument in a generic Pap (under-application, the census's U1) ----------------

    /** An Int argument held by a generic {@link Pap}: boxed (G5). */
    protected static Object holdJ(long a) {
        return Rt.boxInt(a);
    }

    /** A Float argument held by a generic {@link Pap}: boxed (G5). */
    protected static Object holdD(double a) {
        return Rt.boxFloat(a);
    }

    /** A Char argument held by a generic {@link Pap}: boxed (G5). */
    protected static Object holdC(int a) {
        return Rt.boxChar(a);
    }

    // --- Result conversion -----------------------------------------------------------------------------

    /**
     * The Int a closure returned boxed, for a caller that wants it raw. Any other class is the defect
     * native aborts on (RuntimeExports.cpp {@code boxedPrimitiveResultDefect}, REP_CLOSURE_003).
     */
    public static long resultJ(Object r) {
        if (r instanceof Long v) {
            return v.longValue();
        }
        throw kindDefect("Int", r);
    }

    /** {@link #resultJ} for a Float. */
    public static double resultD(Object r) {
        if (r instanceof Double v) {
            return v.doubleValue();
        }
        throw kindDefect("Float", r);
    }

    /** {@link #resultJ} for a Char (its code point). */
    public static int resultC(Object r) {
        if (r instanceof ElmChar v) {
            return v.code;
        }
        throw kindDefect("Char", r);
    }

    private static IllegalStateException kindDefect(String wanted, Object r) {
        return new IllegalStateException("eco: canonical-kind defect (REP_CLOSURE_003): a closure returned "
                + (r == null ? "null" : r.getClass().getName()) + " where the caller wants an " + wanted);
    }

    // --- Generic apply -----------------------------------------------------------------------------------

    /**
     * Applies {@code closure} to {@code args}, any number of boxed values ({@code eco.papExtend}; R1 §8.4;
     * {@code eco_apply_closure_eval}): no arguments give the closure itself; fewer than its stage arity
     * a partial application; exactly that many call the stage; more call the stage and apply its result
     * to the rest, in a loop, so the number of stages never deepens the stack. Decided from the closure
     * alone. Reads {@code args} only.
     */
    public static Object apply(Object closure, Object[] args) {
        Closure c = (Closure) closure;
        final int n = args.length;
        if (n == 0) {
            return c;
        }
        int off = 0;
        while (true) {
            int r = c.arity;
            int left = n - off;
            if (left < r) {
                return c.pap(Arrays.copyOfRange(args, off, n));
            }
            Object result = switch (r) {
                case 1 -> c.call1(args[off]);
                case 2 -> c.call2(args[off], args[off + 1]);
                case 3 -> c.call3(args[off], args[off + 1], args[off + 2]);
                case 4 -> c.call4(args[off], args[off + 1], args[off + 2], args[off + 3]);
                default -> c.sat(off == 0 && r == n ? args : Arrays.copyOfRange(args, off, off + r));
            };
            off += r;
            if (off == n) {
                return result;
            }
            c = (Closure) result;
        }
    }

    /** A fresh array: {@code a} then {@code b} (wide closure classes join captures and arguments). */
    public static Object[] concat(Object[] a, Object[] b) {
        Object[] all = Arrays.copyOf(a, a.length + b.length);
        System.arraycopy(b, 0, all, a.length, b.length);
        return all;
    }

    /** {@code ((Closure) closure).call1(a)}: a convenience for kernels and tests. */
    public static Object apply1(Object closure, Object a) {
        return ((Closure) closure).call1(a);
    }

    /** {@code ((Closure) closure).call2(a, b)}: a convenience for kernels and tests. */
    public static Object apply2(Object closure, Object a, Object b) {
        return ((Closure) closure).call2(a, b);
    }

    /** {@code ((Closure) closure).call3(a, b, c)}: a convenience for kernels and tests. */
    public static Object apply3(Object closure, Object a, Object b, Object c) {
        return ((Closure) closure).call3(a, b, c);
    }

    /** {@code ((Closure) closure).call4(a, b, c, d)}: a convenience for kernels and tests. */
    public static Object apply4(Object closure, Object a, Object b, Object c, Object d) {
        return ((Closure) closure).call4(a, b, c, d);
    }

    // --- Closures over Java code, for kernels --------------------------------------------------------------

    /**
     * A kernel closure of stage arity 1: a subclass overrides {@link #call1}, and a typed entry too when
     * it takes or returns a raw value (closures-and-calls.md §11).
     */
    public abstract static class Of1 extends Closure {
        protected Of1() {
            super(1);
        }

        /** A kernel closure whose stage returns {@code resultKind} ({@link Closure#resultKind}). */
        protected Of1(int resultKind) {
            super(1, resultKind);
        }

        @Override
        public abstract Object call1(Object a);
    }

    /** A kernel closure of stage arity 2: a subclass overrides {@link #call2}. */
    public abstract static class Of2 extends Closure {
        protected Of2() {
            super(2);
        }

        /** A kernel closure whose stage returns {@code resultKind} ({@link Closure#resultKind}). */
        protected Of2(int resultKind) {
            super(2, resultKind);
        }

        @Override
        public abstract Object call2(Object a, Object b);
    }

    /** A kernel closure of stage arity 3: a subclass overrides {@link #call3}. */
    public abstract static class Of3 extends Closure {
        protected Of3() {
            super(3);
        }

        /** A kernel closure whose stage returns {@code resultKind} ({@link Closure#resultKind}). */
        protected Of3(int resultKind) {
            super(3, resultKind);
        }

        @Override
        public abstract Object call3(Object a, Object b, Object c);
    }

    /** A kernel closure of stage arity 4: a subclass overrides {@link #call4}. */
    public abstract static class Of4 extends Closure {
        protected Of4() {
            super(4);
        }

        /** A kernel closure whose stage returns {@code resultKind} ({@link Closure#resultKind}). */
        protected Of4(int resultKind) {
            super(4, resultKind);
        }

        @Override
        public abstract Object call4(Object a, Object b, Object c, Object d);
    }

    /**
     * {@code \x -> f (g x)}: {@code g} applied first, then {@code f}, both through {@link #call1}; the
     * native {@code composeTaggers} (PLAT_MSG_001), used by every {@code map} of a manager's tagger.
     */
    public static Closure compose(Object f, Object g) {
        return new Compose(f, g);
    }

    private static final class Compose extends Of1 {
        private final Object f;
        private final Object g;

        Compose(Object f, Object g) {
            // f applied to one argument ends f's stage when its arity is 1: then f's result is ours.
            super(f instanceof Closure c && c.arity == 1 ? c.resultKind : KIND_BOXED);
            this.f = f;
            this.g = g;
        }

        @Override
        public Object call1(Object a) {
            return ((Closure) f).call1(((Closure) g).call1(a));
        }
    }

    /** A one-argument Java function, for {@link #ofFn1} (tests; kernels subclass {@link Of1}). */
    @FunctionalInterface
    public interface Fn1 {
        Object apply(Object a);
    }

    /** A two-argument Java function, for {@link #ofFn2}. */
    @FunctionalInterface
    public interface Fn2 {
        Object apply(Object a, Object b);
    }

    /** A three-argument Java function, for {@link #ofFn3}. */
    @FunctionalInterface
    public interface Fn3 {
        Object apply(Object a, Object b, Object c);
    }

    /** Returns a closure of stage arity 1 that calls {@code f} (arguments and result boxed, D4). */
    public static Closure ofFn1(Fn1 f) {
        return new Of1() {
            @Override
            public Object call1(Object a) {
                return f.apply(a);
            }
        };
    }

    /** Returns a closure of stage arity 2 that calls {@code f}. */
    public static Closure ofFn2(Fn2 f) {
        return new Of2() {
            @Override
            public Object call2(Object a, Object b) {
                return f.apply(a, b);
            }
        };
    }

    /** Returns a closure of stage arity 3 that calls {@code f}. */
    public static Closure ofFn3(Fn3 f) {
        return new Of3() {
            @Override
            public Object call3(Object a, Object b, Object c) {
                return f.apply(a, b, c);
            }
        };
    }

    // --- Identity ----------------------------------------------------------------------------------------

    @Override
    public final String toString() {
        return "<function>";
    }

    @Override
    public final boolean equals(Object o) {
        return this == o;
    }

    @Override
    public final int hashCode() {
        return System.identityHashCode(this);
    }
}
