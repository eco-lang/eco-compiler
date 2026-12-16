package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Basics;
import eco.kernel.elm.Bitwise;
import eco.kernel.elm.VirtualDom;
import kernel.support.KT;

/**
 * eco.kernel.elm.Basics and Bitwise (the kernel twins of eco ops, sharing Rt's helpers: modBy 0 = 0,
 * x // 0 = 0, JS round, saturating conversions, C pow) and the VirtualDom.text stub.
 */
public final class BasicsTest {
    private BasicsTest() {}

    public static void main(String[] args) {
        KT t = KT.start("BasicsTest");
        final long MIN = Long.MIN_VALUE;
        final long MAX = Long.MAX_VALUE;

        t.eq("idiv", -2L, Basics.idiv(-7, 3));
        t.eq("idiv by 0", 0L, Basics.idiv(7, 0));
        t.eq("idiv MIN -1 wraps", MIN, Basics.idiv(MIN, -1));
        t.eq("modBy 3 -7 (floored)", 2L, Basics.modBy(3, -7));
        t.eq("modBy -3 7", -2L, Basics.modBy(-3, 7));
        t.eq("modBy 0 (deliberate)", 0L, Basics.modBy(0, 5));
        t.eq("remainderBy 3 -7 (truncated)", -1L, Basics.remainderBy(3, -7));
        t.eq("remainderBy 0", 0L, Basics.remainderBy(0, 5));
        t.eq("remainderBy -1 MIN", 0L, Basics.remainderBy(-1, MIN));
        t.eq("round 2.5", 3L, Basics.round(2.5));
        t.eq("round -2.5 (ties up)", -2L, Basics.round(-2.5));
        t.eq("round 0.49999999999999994", 0L, Basics.round(0.49999999999999994));
        t.eq("round NaN", 0L, Basics.round(Double.NaN));
        t.eq("floor -0.5", -1L, Basics.floor(-0.5));
        t.eq("ceiling 0.1", 1L, Basics.ceiling(0.1));
        t.eq("truncate -1.9", -1L, Basics.truncate(-1.9));
        t.eq("truncate 1e300 saturates", MAX, Basics.truncate(1e300));
        t.eq("floor -inf saturates", MIN, Basics.floor(Double.NEGATIVE_INFINITY));
        t.eq("toFloat", 3.0, Basics.toFloat(3));
        t.eq("pow_Int", 1024L, Basics.pow_Int(2, 10));
        t.eq("pow_Int negative exponent", 0L, Basics.pow_Int(2, -1));
        t.eq("pow_Float 1 NaN (C pow)", 1.0, Basics.pow_Float(1, Double.NaN));
        t.eq("add_Int wraps", MIN, Basics.add_Int(MAX, 1));
        t.eq("sub_Int", -1L, Basics.sub_Int(1, 2));
        t.eq("mul_Int", 6L, Basics.mul_Int(2, 3));
        t.eq("add_Float", 0.30000000000000004, Basics.add_Float(0.1, 0.2));
        t.eq("add boxed Int", 5L, Basics.add(i(2), i(3)));
        t.eq("add boxed Float", 5.5, Basics.add(f(2), f(3.5)));
        t.eq("sub boxed", 1L, Basics.sub(i(3), i(2)));
        t.eq("mul boxed Float", 6.0, Basics.mul(f(2), f(3)));
        t.eq("pow boxed Int", 8L, Basics.pow(i(2), i(3)));
        t.eq("fdiv 1 0", Double.POSITIVE_INFINITY, Basics.fdiv(1, 0));
        t.same("isNaN", Boolean.TRUE, Basics.isNaN(Double.NaN));
        t.same("isInfinite", Boolean.FALSE, Basics.isInfinite(1));
        t.same("not", Boolean.FALSE, Basics.not(Boolean.TRUE));
        t.same("and", Boolean.FALSE, Basics.and(Boolean.TRUE, Boolean.FALSE));
        t.same("or", Boolean.TRUE, Basics.or(Boolean.FALSE, Boolean.TRUE));
        t.same("xor", Boolean.FALSE, Basics.xor(Boolean.TRUE, Boolean.TRUE));
        t.eq("pi", Math.PI, Basics.pi());
        t.eq("e", Math.E, Basics.e());
        t.eq("sqrt", 3.0, Basics.sqrt(9));
        t.eq("tan as sin/cos", Math.sin(1) / Math.cos(1), Basics.tan(1));
        t.eq("atan2", Math.atan2(1, 2), Basics.atan2(1, 2));

        t.eq("and", 0b1000L, Bitwise.and(0b1100, 0b1010));
        t.eq("or", 0b1110L, Bitwise.or(0b1100, 0b1010));
        t.eq("xor", 0b0110L, Bitwise.xor(0b1100, 0b1010));
        t.eq("complement", -1L, Bitwise.complement(0));
        t.eq("shiftLeftBy 40 (64-bit)", 1L << 40, Bitwise.shiftLeftBy(40, 1));
        t.eq("shiftLeftBy 64 is by 0", 1L, Bitwise.shiftLeftBy(64, 1));
        t.eq("shiftRightBy sign", -1L, Bitwise.shiftRightBy(4, -16));
        t.eq("shiftRightZfBy", 0x0FFFFFFFFFFFFFFFL, Bitwise.shiftRightZfBy(4, -1));

        Object node = VirtualDom.text("hello");
        t.ok("VirtualDom.text gives a node", node instanceof eco.runtime.Custom c && c.tag() == 0);
        t.ok("VirtualDom.text of \"\"", VirtualDom.text(NIL) != null);

        t.done();
    }
}
