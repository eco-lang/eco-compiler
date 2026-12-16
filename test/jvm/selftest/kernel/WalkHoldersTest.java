package kernel;

import static kernel.support.DynamicFixture.CHAR;
import static kernel.support.DynamicFixture.FLOAT;
import static kernel.support.DynamicFixture.INT;
import static kernel.support.DynamicFixture.LIST_INT;

import eco.kernel.experimental.Dynamic;
import eco.kernel.system.FNV;
import eco.kernel.system.Hashed;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import kernel.support.DynamicFixture;
import kernel.support.KT;

/**
 * The raw value holders of phase 4 sub-plan 08 against their boxed forms: a {@code Hash.Hashed} of an Int,
 * Float or Char (HEAP_089: the value field in its kind) and a {@code Dynamic} payload (HEAP_092) are equal,
 * hash, print and read back exactly as the same value handed in boxed; the typed variants store the value
 * raw (slot kind), and the Dynamic walker reads raw children.
 */
public final class WalkHoldersTest {
    private WalkHoldersTest() {}

    public static void main(String[] args) {
        KT t = KT.start("WalkHoldersTest");
        DynamicFixture.install();
        long[] ints = {0, 1, -1, 127, 128, -129, 1L << 40, Long.MIN_VALUE, Long.MAX_VALUE};
        double[] floats = {0.0, -0.0, 1.5, 0.1, Double.NaN, Double.NEGATIVE_INFINITY, 1e300};
        int[] chars = {'a', '\'', 0, 0xD800, 0x1F600};

        for (long v : ints) {
            Hashed raw = (Hashed) FNV.hashed_Int(v);
            Hashed boxed = (Hashed) FNV.hashed(Long.valueOf(v));
            t.ok("Hashed Int raw " + v, raw.kind == Shapes.KIND_INT && raw.ref == null && raw.bits == v);
            t.ok("Hashed Int == boxed " + v, Structural.equal(raw, boxed));
            t.eq("Hashed Int hash " + v, boxed.hash, raw.hash);
            t.eq("Hashed Int value " + v, v, FNV.value$O_J(raw));
            t.eq("Hashed Int print " + v, Rt.str(Rt.debugToStringUntyped(Long.valueOf(v))), raw.debugRender());
            t.eq("Hashed Int boxed root " + v, Long.valueOf(v), FNV.value(raw));
        }
        for (double v : floats) {
            Hashed raw = (Hashed) FNV.hashed_Float(v);
            Hashed boxed = (Hashed) FNV.hashed(Double.valueOf(v));
            t.ok("Hashed Float raw " + v, raw.kind == Shapes.KIND_FLOAT && raw.ref == null);
            t.eq("Hashed Float == boxed " + v, Structural.equal(Double.valueOf(v), Double.valueOf(v)),
                    Structural.equal(raw, boxed));
            t.eq("Hashed Float hash " + v, boxed.hash, raw.hash);
            t.eq("Hashed Float bits " + v, Double.doubleToRawLongBits(v), Double.doubleToRawLongBits(FNV.value$O_D(raw)));
            t.eq("Hashed Float print " + v, Rt.str(Rt.debugToStringUntyped(Double.valueOf(v))), raw.debugRender());
        }
        for (int c : chars) {
            Hashed raw = (Hashed) FNV.hashed_Char(c);
            Hashed boxed = (Hashed) FNV.hashed(ElmChar.of(c));
            t.ok("Hashed Char == boxed " + c, Structural.equal(raw, boxed) && raw.kind == Shapes.KIND_CHAR);
            t.eq("Hashed Char value " + c, c, FNV.value$O_C(raw));
            t.eq("Hashed Char print " + c, Rt.str(Rt.debugToStringUntyped(ElmChar.of(c))), raw.debugRender());
        }
        t.ok("Hashed of different values differ", !Structural.equal(FNV.hashed_Int(1), FNV.hashed_Int(2)));
        t.ok("Hashed of a String is boxed", ((Hashed) FNV.hashed(KT.s("s"))).kind == Shapes.KIND_BOXED);

        // Dynamic payloads: raw slot kinds, the same object as the boxed make.
        for (long v : ints) {
            Object raw = Dynamic.from_typed_Int(v, INT);
            Object boxed = Dynamic.make(INT, Long.valueOf(v));
            t.eq("Dynamic Int slot kind " + v, Shapes.KIND_INT, ((Custom) raw).kind(1));
            t.ok("Dynamic Int == boxed " + v, Structural.equal(raw, boxed));
            t.eq("Dynamic Int hash " + v, eco.runtime.ValueHash.hash(boxed), eco.runtime.ValueHash.hash(raw));
            t.eq("Dynamic Int unsafeValue_Int " + v, v, Dynamic.unsafeValue_Int(raw));
            t.eq("Dynamic Int toString " + v, Rt.str(Dynamic.toString(boxed)), Rt.str(Dynamic.toString(raw)));
            t.eq("Dynamic Int toString text " + v, Long.toString(v), Rt.str(Dynamic.toString(raw)));
        }
        for (double v : floats) {
            Object raw = Dynamic.from_typed_Float(v, FLOAT);
            t.eq("Dynamic Float slot kind " + v, Shapes.KIND_FLOAT, ((Custom) raw).kind(1));
            t.eq("Dynamic Float bits " + v, Double.doubleToRawLongBits(v),
                    Double.doubleToRawLongBits(Dynamic.unsafeValue_Float(raw)));
        }
        for (int c : chars) {
            Object raw = Dynamic.from_typed_Char(c, CHAR);
            t.eq("Dynamic Char slot kind " + c, Shapes.KIND_CHAR, ((Custom) raw).kind(1));
            t.eq("Dynamic Char value " + c, c, Dynamic.unsafeValue_Char(raw));
        }
        // Children of a List Int read raw: each child a Dynamic of an Int slot.
        Object list = Shapes.cons(3L, Shapes.cons(-4L, Shapes.cons(5L, eco.runtime.Empty.INSTANCE)));
        Object kids = Dynamic.children(Dynamic.make(LIST_INT, list));
        StringBuilder sb = new StringBuilder();
        for (Object p = kids; p instanceof Cons c; p = c.tail()) {
            Custom d = (Custom) c.head();
            sb.append(d.kind(1)).append(':').append(d.getLong(1)).append(' ');
        }
        t.eq("children of a List Int are raw Int slots", "1:3 1:-4 1:5 ", sb.toString());
        t.done();
    }
}
