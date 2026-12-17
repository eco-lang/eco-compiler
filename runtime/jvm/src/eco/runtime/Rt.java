package eco.runtime;

/**
 * The helpers generated code calls with {@code invokestatic} (sub-plan 03, "Interface the lowering
 * targets"): construction, tags, boxing, equality and ordering, Elm arithmetic that is not one JVM
 * instruction, String and List intrinsics, crash and {@code eco.dbg}. Each cites its eco op and the
 * C++ it reproduces. Representation (D4): Int {@code long}/{@code Long}, Float
 * {@code double}/{@code Double}, Char {@code int}/{@link ElmChar}, Bool {@code int} 0/1 as {@code i1}
 * and {@code Boolean.TRUE}/{@code FALSE} as a value; a String is an {@link EStr} or an {@link ERope}
 * (phase 5; a {@code java.lang.String} is still accepted, see {@link StrCheck}), and {@code ""} is
 * always {@link Empty#INSTANCE}.
 */
public final class Rt {
    private Rt() {}

    // --- Order (elm-kernel/src/core/Utils.cpp:20-35: LT 0, EQ 1, GT 2, nullary constructors) ----

    /** {@code LT}, the nullary constructor 0 of Order. */
    public static final Object LT = NullCons.of(0);
    /** {@code EQ}, the nullary constructor 1 of Order. */
    public static final Object EQ = NullCons.of(1);
    /** {@code GT}, the nullary constructor 2 of Order. */
    public static final Object GT = NullCons.of(2);

    /** Returns the Order for the sign of {@code c} ({@code eco_order_from_sign}, UtilsExports.cpp:53). */
    public static Object orderFromSign(long c) {
        return c < 0 ? LT : (c > 0 ? GT : EQ);
    }

    // --- Construction (eco.construct.*, eco.constant) -------------------------------------------------
    // Generated code calls these with fixed descriptors; Java code uses {@link Shapes} instead.

    /** {@code eco.constant Empty}. */
    public static Object empty() {
        return Empty.INSTANCE;
    }

    /** {@code eco.constant.null_cons tag}. */
    public static Object nullCons(int tag) {
        return NullCons.of(tag);
    }

    /** {@code eco.construct.list}: a list cell. */
    public static Cons cons(Object head, Object tail) {
        return Shapes.cons(head, tail);
    }

    /** {@code eco.construct.tuple2} / {@code eco.make.tuple2}. */
    public static Tuple2 tuple2(Object a, Object b) {
        return Shapes.tuple2(a, b);
    }

    /** {@code eco.construct.tuple3} / {@code eco.make.tuple3}. */
    public static Tuple3 tuple3(Object a, Object b, Object c) {
        return Shapes.tuple3(a, b, c);
    }

    /**
     * {@code eco.construct.record}: {@code fields} in layout order; zero fields give
     * {@link Empty#INSTANCE} (the empty record is the Empty constant, D4). The array is kept.
     */
    public static Object record(Object[] fields) {
        return Shapes.record(fields);
    }

    /**
     * {@code eco.construct.custom} / {@code eco.make.custom}: a constructor with at least one field
     * (zero-field constructors are constants, R1 B). The array is kept.
     */
    public static Object custom(int tag, Object[] fields) {
        assert fields.length > 0 : "Rt.custom: a nullary constructor is NullCons or Empty, not a Custom";
        return Shapes.custom(tag, fields);
    }

    // --- Tags ------------------------------------------------------------------------------------------

    /**
     * {@code eco.get_tag} ({@code eco_get_tag}, RuntimeExports.cpp:4820-4850): a Custom's tag; True 1,
     * False 0; a nullary constructor its tag; Empty 0xFFFD; a list cell 1; anything else 0.
     */
    public static int getTag(Object v) {
        // The generic class first: an instanceof of the final class is one klass compare, while one of
        // the abstract base is a supertype-display load (measured +5% on BenchDictInt without it,
        // values-and-shapes.md §9). Generated code reads Custom.tag directly where it knows it has a Custom.
        if (v instanceof GenericCustom g) {
            return g.tag;
        }
        if (v instanceof Custom c) {
            return c.tag;
        }
        if (v instanceof NullCons n) {
            return n.tag;
        }
        if (v == Empty.INSTANCE) {
            return Structural.CONSTANT_TAG;
        }
        if (v instanceof Boolean b) {
            return b ? 1 : 0;
        }
        if (v instanceof Cons) {
            return 1;
        }
        return 0;
    }

    // --- Boxing (eco.box / eco.unbox; D4) ---------------------------------------------------------------

    public static Object boxInt(long v) {
        return Long.valueOf(v);
    }

    public static Object boxFloat(double v) {
        return Double.valueOf(v);
    }

    public static Object boxChar(int v) {
        return ElmChar.of(v);
    }

    /** {@code eco.box} of an {@code i1}: {@code Boolean.TRUE} or {@code FALSE}, never a new Boolean. */
    public static Object boxBool(int v) {
        return v != 0 ? Boolean.TRUE : Boolean.FALSE;
    }

    public static long unboxInt(Object v) {
        return ((Long) v).longValue();
    }

    public static double unboxFloat(Object v) {
        return ((Double) v).doubleValue();
    }

    public static int unboxChar(Object v) {
        return ((ElmChar) v).code;
    }

    /** {@code eco.unbox} to {@code i1}: 1 exactly for True (the native word == True). */
    public static int unboxBool(Object v) {
        return v == Boolean.TRUE ? 1 : 0;
    }

    // --- Equality and order ------------------------------------------------------------------------------

    /**
     * {@code eco.value.eq} and {@code Elm_Kernel_Utils_equal}: 1 when {@code a} and {@code b} are equal
     * Elm values ({@link Structural#equal}; R3 §6, Utils.cpp:521-813). An identical reference is
     * equal even when it holds a NaN.
     */
    public static int valueEq(Object a, Object b) {
        return Structural.equal(a, b) ? 1 : 0;
    }

    /** {@code Elm_Kernel_Utils_compare}: the Order of {@code a} and {@code b} (Utils.cpp:505). */
    public static Object compare(Object a, Object b) {
        return orderFromSign(Structural.cmp(a, b));
    }

    /** {@code Elm_Kernel_Utils_cmp3}: the unclamped sign of {@code compare} (Utils.cpp:513). */
    public static int cmp3(Object a, Object b) {
        return Structural.cmp(a, b);
    }

    // --- Int (R1 §2.1; runtime/src/codegen/Passes/EcoToLLVMArith.cpp) ---------------------------------

    /** {@code eco.int.div}: truncating; {@code x // 0 = 0}; {@code MIN // -1 = MIN} (EcoToLLVMArith.cpp:93-123, CGEN_084). */
    public static long intDiv(long x, long d) {
        return d == 0 ? 0 : x / d;
    }

    /**
     * {@code eco.int.modby modulus x}: floored, the sign of {@code modulus}; {@code modBy 0 x = 0}
     * (deliberate, CGEN_084) and {@code modBy -1 x = 0} (EcoToLLVMArith.cpp:127-168).
     */
    public static long intModBy(long modulus, long x) {
        return modulus == 0 ? 0 : Math.floorMod(x, modulus);
    }

    /** {@code eco.int.remainderby divisor x}: truncated, the sign of {@code x}; 0 for divisor 0 or -1 (EcoToLLVMArith.cpp:171-190). */
    public static long intRemainderBy(long divisor, long x) {
        return divisor == 0 ? 0 : x % divisor;
    }

    /**
     * {@code eco.int.pow} ({@code eco_int_pow}, runtime/src/allocator/IntArith.hpp:37-66):
     * exponentiation by squaring, wrapping; a negative exponent gives 1 for base 1, 1 or -1 by parity
     * for base -1, 0 otherwise (ruling A43).
     */
    public static long intPow(long base, long exp) {
        if (exp < 0) {
            if (base == 1) {
                return 1;
            }
            if (base == -1) {
                return (exp & 1) != 0 ? -1 : 1;
            }
            return 0;
        }
        long result = 1;
        long b = base;
        long e = exp;
        while (e != 0) {
            if ((e & 1) != 0) {
                result *= b;
            }
            e >>>= 1;
            if (e != 0) {
                b *= b;
            }
        }
        return result;
    }

    /** {@code eco.int.cmp_order}: the Order of two Ints. */
    public static Object intCmpOrder(long a, long b) {
        return a < b ? LT : (a > b ? GT : EQ);
    }

    // --- Float -----------------------------------------------------------------------------------------

    /**
     * The saturating Float to Int conversion every Float-to-Int op ends with ({@code emitSatFPToSI},
     * EcoToLLVMArith.cpp:586-610, CGEN_086): NaN 0, at or above 2^63 {@code MAX}, below -2^63
     * {@code MIN}, else truncated toward zero. Java's {@code (long)} cast is exactly that.
     */
    public static long floatToIntSat(double d) {
        return (long) d;
    }

    /** {@code eco.float.truncate}. */
    public static long floatTruncate(double d) {
        return (long) d;
    }

    /** {@code eco.float.floor}: libm floor, then the saturating conversion. */
    public static long floatFloor(double d) {
        return (long) Math.floor(d);
    }

    /** {@code eco.float.ceiling}: libm ceil, then the saturating conversion. */
    public static long floatCeiling(double d) {
        return (long) Math.ceil(d);
    }

    /**
     * {@code eco.float.round}: JavaScript {@code Math.round}, {@code floor(x)} plus 1 when
     * {@code x - floor(x) >= 0.5} (ties toward +infinity), then the saturating conversion
     * (EcoToLLVMArith.cpp:612-637). Open-coded, not Java's {@code Math.round}.
     */
    public static long floatRound(double d) {
        double fl = Math.floor(d);
        double r = (d - fl >= 0.5) ? fl + 1.0 : fl;
        return (long) r;
    }

    /** {@code eco.float.cmp_order}: Float's total order (NaN == NaN, NaN above all, -0 == +0). */
    public static Object floatCmpOrder(double a, double b) {
        return orderFromSign(Structural.compareFloat(a, b));
    }

    /** Float's total order as an int (Utils.hpp:89-96 {@code compareFloat}). */
    public static int floatCompare(double a, double b) {
        return Structural.compareFloat(a, b);
    }

    /** {@code eco.float.tan}: lowered as {@code sin(x) / cos(x)}, not libm tan (EcoToLLVMArith). */
    public static double floatTan(double x) {
        return Math.sin(x) / Math.cos(x);
    }

    /**
     * {@code eco.float.pow}: C {@code pow} ({@code llvm.pow}). Java's {@code Math.pow} differs where C
     * gives 1: {@code pow(1, y)} for every y (NaN included) and {@code pow(-1, ±Infinity)}.
     */
    public static double floatPow(double x, double y) {
        if (x == 1.0) {
            return 1.0;
        }
        if (x == -1.0 && Double.isInfinite(y)) {
            return 1.0;
        }
        return Math.pow(x, y);
    }

    // --- Char ------------------------------------------------------------------------------------------

    /** {@code eco.char.fromInt}: the value when in 0..0x10FFFF (surrogates included), else U+FFFD. */
    public static int charFromInt(long v) {
        return (v >= 0 && v <= 0x10FFFF) ? (int) v : 0xFFFD;
    }

    /** {@code eco.char.cmp_order}: code-point order. */
    public static Object charCmpOrder(int a, int b) {
        return orderFromSign(Integer.compareUnsigned(a, b));
    }

    // --- String (Empty is "") ------------------------------------------------------------------------

    // Phase 5 (H8 step 4): an Elm String is Empty, an EStr or an ERope, nothing else. The fast paths
    // test only those; a stray java.lang.String (a missed producer) fails loudly in an out-of-line
    // slow path (StrCheck.stray: recorded first in the check mode, a Violation either way), and any
    // other object as a ClassCastException.

    /**
     * Returns the Java text of a String value, for a JDK API (H7): {@code ""} for Empty; an
     * {@link EStr} copied once, an {@link ERope} flattened (cached) then copied. Anything else fails
     * ({@link StrCheck#stray}).
     */
    public static String str(Object v) {
        if (v instanceof EStr e) {
            return e.toString();
        }
        return strSlow(v);
    }

    private static String strSlow(Object v) {
        if (v == Empty.INSTANCE) {
            return "";
        }
        if (v instanceof ERope r) {
            return EStrs.flat(r).toString();
        }
        throw StrCheck.stray(v);
    }

    /**
     * Whether {@code v} is a String object, i.e. a non-empty Elm String: an {@link EStr} or an
     * {@link ERope}. False for {@link Empty#INSTANCE} (also unit, [] and Nothing), which callers
     * that mean {@code ""} test themselves, and for every other value; a stray
     * {@code java.lang.String} fails ({@link StrCheck#stray}).
     */
    public static boolean isStr(Object v) {
        if (v instanceof EStr || v instanceof ERope) {
            return true;
        }
        return notStr(v);
    }

    private static boolean notStr(Object v) {
        if (v instanceof String) {
            throw StrCheck.stray(v);
        }
        return false;
    }

    /**
     * Returns the String value of {@code s} ({@link EStrs#fromJava}): Empty for {@code ""} (D4: no
     * zero-length String exists), else an {@link EStr}, byte form when all ASCII.
     */
    public static Object fromJavaString(String s) {
        return EStrs.fromJava(s);
    }

    /** {@code eco.string.append} ({@code eco_string_append}, UtilsExports.cpp:179): {@link EStrs#append}. */
    public static Object stringAppend(Object a, Object b) {
        return EStrs.append(StrCheck.v(a), StrCheck.v(b));
    }

    /**
     * {@code s} itself, an Elm String value (Empty, EStr or ERope), checked in the check mode
     * ({@link StrCheck#v}; the test folds away when the mode is off). Kernels call it at entry, so
     * a stray {@code java.lang.String} is reported where it arrives; it then fails in the first
     * {@link EStrs} operation (a ClassCastException).
     */
    public static Object estr(Object s) {
        return StrCheck.v(s);
    }

    /** {@code eco.string.length}: the length in UTF-16 units. */
    public static long stringLength(Object s) {
        return EStrs.length(StrCheck.v(s));
    }

    /** {@code eco.string.eq}: 1 when equal by UTF-16 units ({@link EStrs#equal}); Empty equals itself. */
    public static int stringEq(Object a, Object b) {
        return EStrs.equal(StrCheck.v(a), StrCheck.v(b)) ? 1 : 0;
    }

    /** {@code eco.string.from_int} ({@code elm_string_from_int}): decimal, in the byte form. */
    public static Object stringFromInt(long v) {
        if (v >= 0 && v < 10) {
            return EStrs.fromUnit('0' + (int) v);
        }
        byte[] b = Long.toString(v).getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
        return EStrs.ownAscii(b, 0, b.length);
    }

    /**
     * {@code eco.string.from_float} ({@code elm_string_from_double}): JavaScript formatting
     * ({@link JsNumber}), always ASCII, in the byte form.
     */
    public static Object stringFromFloat(double v) {
        byte[] b = JsNumber.toString(v).getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
        return EStrs.ownAscii(b, 0, b.length);
    }

    /**
     * {@code eco.string.cmp3}: the unclamped sign of comparing by unsigned UTF-16 units
     * (StringOps.hpp:2173-2178); Empty is below every non-empty String.
     */
    public static long stringCmp3(Object a, Object b) {
        return stringCompare(a, b);
    }

    /** {@code eco.string.cmp_order}: the Order of two Strings ({@code eco_string_cmp_order}). */
    public static Object stringCmpOrder(Object a, Object b) {
        return orderFromSign(stringCompare(a, b));
    }

    /**
     * The unclamped sign of comparing two String values by unsigned UTF-16 units, first difference
     * wins, a proper prefix first, Empty first ({@link EStrs#compare}, StringOps.hpp:2179-2230).
     */
    public static int stringCompare(Object a, Object b) {
        return EStrs.compare(StrCheck.v(a), StrCheck.v(b));
    }

    // --- List ------------------------------------------------------------------------------------------

    /**
     * {@code eco.list.append} ({@code eco_list_append}, UtilsExports.cpp:192): {@code a ++ b}, sharing
     * {@code b}; an empty side gives the other.
     */
    public static Object listAppend(Object a, Object b) {
        if (a == Empty.INSTANCE) {
            return b;
        }
        if (b == Empty.INSTANCE) {
            return a;
        }
        // a's elements copied onto the shared b (ListOps.copyOnto): a chunk chain from ChunkBuilder.MIN
        // elements (plan 04 S4), else cells copied forward (plans/jvm-phase6-03-forward-lists.md).
        return ListOps.copyOnto((Cons) a, b);
    }

    // --- Crash and Debug ---------------------------------------------------------------------------------

    /**
     * Ends the program as {@code eco_crash} does (RuntimeExports.cpp:3184-3200): writes
     * {@code Elm runtime error: <msg>} and a newline to stderr, every UTF-16 unit of the message above
     * 127 as {@code ?}, flushes stdout and stderr, and exits with status 1. Never returns; the result
     * type lets generated code write {@code athrow} after the call. Inside elm-explorations/test's
     * {@code runThunk} ({@link ElmCrash#active}) it writes nothing and throws {@link ElmCrash}
     * {@code "Error: <msg>"} instead, which {@code runThunk} reports as the test's failure (ruling M1).
     */
    public static Error crash(Object msg) {
        if (ElmCrash.active()) {
            throw new ElmCrash("Error: " + (isStr(msg) ? str(msg) : ""));
        }
        StringBuilder sb = new StringBuilder("Elm runtime error: ");
        if (isStr(msg)) {
            String s = str(msg);
            for (int i = 0; i < s.length(); i++) {
                char c = s.charAt(i);
                sb.append(c < 128 ? c : '?');
            }
        }
        sb.append('\n');
        EcoMain.flushStdout();
        DebugOutput.write(sb);
        throw EcoMain.terminate(1);
    }

    /**
     * {@code eco.dbg} ({@code eco_dbg_print_typed}, RuntimeExports.cpp:3882-3895; {@code Debug.log}):
     * prints {@code values} with the types {@code typeIds} (the op's {@code arg_type_ids}: type id in
     * bits 29:0, slot kind of a raw Int, Float or Char in bits 31:30; such a value arrives boxed).
     */
    public static void dbg(Object[] values, long[] typeIds) {
        DebugOutput.write(Printer.dbgText(values, typeIds));
    }

    /**
     * {@code eco.dbg} with exactly two operands (label, value), as {@code Debug.log} emits it: the same
     * output as {@code dbg(new Object[] {label, value}, new long[] {labelTypeId, valueTypeId})}. The
     * value comes first so the lowering can pass it straight from the op that computed it (a code-size
     * measure for very large functions, sub-plan 05).
     */
    public static void dbg2(Object value, long valueTypeId, Object label, long labelTypeId) {
        dbg(new Object[] {label, value}, new long[] {labelTypeId, valueTypeId});
    }

    /**
     * {@link #dbg2} of a raw Int value (phase 4, D1): {@code Debug.log label n} with no box; the same
     * output. The lowering calls it when the value operand is an {@code i64}.
     */
    public static void dbg2J(long value, long valueTypeId, Object label, long labelTypeId) {
        DebugOutput.write(Printer.dbgTextRaw(label, labelTypeId, 1, value, 0.0, 0, valueTypeId));
    }

    /** {@link #dbg2} of a raw Float value (an {@code f64} operand). */
    public static void dbg2D(double value, long valueTypeId, Object label, long labelTypeId) {
        DebugOutput.write(Printer.dbgTextRaw(label, labelTypeId, 2, 0L, value, 0, valueTypeId));
    }

    /** {@link #dbg2} of a raw Char value (an {@code i32} operand, a code point). */
    public static void dbg2C(int value, long valueTypeId, Object label, long labelTypeId) {
        DebugOutput.write(Printer.dbgTextRaw(label, labelTypeId, 3, 0L, 0.0, value, valueTypeId));
    }

    /**
     * Untyped {@code eco.dbg} of one operand (no {@code arg_type_ids}; hand-written fixtures): one line
     * {@code "[eco.dbg] " + text}, as {@code eco_dbg_print} prints a value through the untyped printer
     * and {@code eco_dbg_print_int / _float / _char} print a raw Int, Float or Char
     * (RuntimeExports.cpp:3798-3821). A raw operand arrives boxed (Long, Double, ElmChar), which the
     * untyped printer prints exactly as those three do ({@code %lld}, {@code print_float},
     * {@code print_char}).
     */
    public static void dbgUntyped(Object value) {
        DebugOutput.write("[eco.dbg] " + Printer.toStringUntyped(value) + "\n");
    }

    /**
     * {@code arith.uitofp} from i64 to f64: the unsigned value of {@code v} rounded to the nearest
     * double, ties to even, as LLVM's {@code uitofp} does. A value at or above 2^63 is halved with its
     * low bit kept sticky, converted (exact rounding of the halved value) and doubled.
     */
    public static double unsignedToFloat(long v) {
        if (v >= 0) {
            return (double) v;
        }
        return (double) ((v >>> 1) | (v & 1L)) * 2.0;
    }

    /** {@code Debug.toString} at type {@code typeId} ({@code Elm_Kernel_Debug_toString_typed}). */
    public static Object debugToString(Object value, long typeId) {
        return fromJavaString(DebugOutput.sanitize(Printer.toStringTyped(value, typeId)));
    }

    /** {@code Debug.toString} of a raw Int, Float or Char (slot kind 1, 2, 3) at type {@code typeId}. */
    public static Object debugToStringSlot(Object value, int kind, long typeId) {
        return fromJavaString(DebugOutput.sanitize(Printer.toStringTypedSlot(value, kind, typeId)));
    }

    /** Untyped {@code Debug.toString} ({@code Elm_Kernel_Debug_toString}). */
    public static Object debugToStringUntyped(Object value) {
        return fromJavaString(DebugOutput.sanitize(Printer.toStringUntyped(value)));
    }
}
