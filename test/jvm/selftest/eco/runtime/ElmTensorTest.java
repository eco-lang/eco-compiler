package eco.runtime;

import kernel.support.KT;

/**
 * The JVM tensor value class {@link ElmTensor} (HEAP_099, plans/eco-0.3.0-elm-explorations-02-tensor-heap-object.md):
 * Elm's {@code ==} through {@link Structural#equal} (dtype, dims, elements; NaN, -0; nested in a list), the
 * value hash of definition v7 against the numbers the native unit test pins (test/allocator/TensorObjectTest.cpp,
 * computed from the definition text), the untyped printer and both render forms, and the limits.
 */
public final class ElmTensorTest {
    private ElmTensorTest() {}

    static long[] dims(long... ds) {
        return ds;
    }

    public static void main(String[] args) {
        KT t = KT.start("ElmTensorTest");
        equality(t);
        hashes(t);
        printing(t);
        limits(t);
        t.done();
    }

    static void equality(KT t) {
        ElmTensor a = ElmTensor.ofF64(dims(2, 2), new double[] {1, 2, 3, 4});
        ElmTensor b = ElmTensor.ofF64(dims(2, 2), new double[] {1, 2, 3, 4});
        t.ok("equal tensors built separately", Structural.equal(a, b));
        t.ok("same count, other dims", !Structural.equal(a, ElmTensor.ofF64(dims(4), new double[] {1, 2, 3, 4})));
        t.ok("other dtype, same values", !Structural.equal(a, ElmTensor.ofI32(dims(2, 2), new int[] {1, 2, 3, 4})));
        t.ok("one element differs", !Structural.equal(a, ElmTensor.ofF64(dims(2, 2), new double[] {1, 2, 3, 5})));
        ElmTensor nan1 = ElmTensor.ofF64(dims(2), new double[] {1, Double.NaN});
        ElmTensor nan2 = ElmTensor.ofF64(dims(2), new double[] {1, Double.NaN});
        t.ok("a NaN element: unequal", !Structural.equal(nan1, nan2));
        t.ok("a NaN tensor equals itself (the same object)", Structural.equal(nan1, nan1));
        t.ok("-0 equals 0", Structural.equal(ElmTensor.ofF64(dims(2), new double[] {-0.0, 1}),
                ElmTensor.ofF64(dims(2), new double[] {0.0, 1})));
        t.ok("F32 -0 equals 0", Structural.equal(ElmTensor.ofF32(dims(1), new float[] {-0.0f}),
                ElmTensor.ofF32(dims(1), new float[] {0.0f})));
        t.ok("Bool tensors", Structural.equal(ElmTensor.ofBool(dims(3), new byte[] {1, 0, 1}),
                ElmTensor.ofBool(dims(3), new byte[] {1, 0, 1})));
        t.ok("empty tensors, same dims", Structural.equal(ElmTensor.ofF64(dims(3, 0), new double[0]),
                ElmTensor.ofF64(dims(3, 0), new double[0])));
        t.ok("empty tensors, other dims", !Structural.equal(ElmTensor.ofF64(dims(3, 0), new double[0]),
                ElmTensor.ofF64(dims(0, 3), new double[0])));
        t.ok("nested in a list", Structural.equal(KT.list(a, KT.i(1)), KT.list(b, KT.i(1))));
        t.ok("nested in a list, unequal", !Structural.equal(KT.list(a), KT.list(nan1)));
        t.ok("/= through notEqual", !Structural.equal(KT.list(nan1), KT.list(nan2)));
    }

    static void hashes(KT t) {
        // The native unit test's pinned numbers (TensorObjectTest.cpp test_hash), from value-hash.md v7.
        t.eq("F64 [2,2] [1.5,-0,3,-4.25]", 884222966L,
                ValueHash.hash(ElmTensor.ofF64(dims(2, 2), new double[] {1.5, -0.0, 3.0, -4.25})));
        t.eq("I32 [3] [1,-2,3]", 3654286446L, ValueHash.hash(ElmTensor.ofI32(dims(3), new int[] {1, -2, 3})));
        t.eq("Bool [] [True]", 3357911656L, ValueHash.hash(ElmTensor.ofBool(dims(), new byte[] {1})));
        t.eq("-0 and 0 hash alike",
                ValueHash.hash(ElmTensor.ofF64(dims(2, 2), new double[] {1.5, 0.0, 3.0, -4.25})),
                ValueHash.hash(ElmTensor.ofF64(dims(2, 2), new double[] {1.5, -0.0, 3.0, -4.25})));
        t.ok("other dims hash differently",
                ValueHash.hash(ElmTensor.ofF64(dims(4), new double[] {1.5, 0.0, 3.0, -4.25}))
                        != ValueHash.hash(ElmTensor.ofF64(dims(2, 2), new double[] {1.5, 0.0, 3.0, -4.25})));
        double[] big = new double[4000];
        java.util.Arrays.fill(big, 2.0);
        double[] big2 = big.clone();
        big2[3999] = -0.0;
        double[] big3 = big.clone();
        big3[3999] = 0.0;
        t.eq("a 4,000-element tensor (several scratch buffers), -0 rule",
                ValueHash.hash(ElmTensor.ofF64(dims(4000), big2)), ValueHash.hash(ElmTensor.ofF64(dims(4000), big3)));
        t.eq("U8 odd byte count", ValueHash.hash(ElmTensor.ofU8(dims(3), new byte[] {1, (byte) 200, 3})),
                ValueHash.hash(ElmTensor.ofU8(dims(3), new byte[] {1, (byte) 200, 3})));
    }

    static void printing(KT t) {
        ElmTensor f = ElmTensor.ofF64(dims(2, 2), new double[] {1.5, -0.0, 3.0, -4.25});
        t.eq("Tensor form", "<tensor F64 [2,2] [1.5,0,3,-4.25]>", f.debugRender());
        t.eq("untyped printer", "<tensor F64 [2,2] [1.5,0,3,-4.25]>", Printer.toStringUntyped(f));
        t.eq("I32", "<tensor I32 [3] [1,-2,3]>", ElmTensor.ofI32(dims(3), new int[] {1, -2, 3}).debugRender());
        t.eq("Bool", "<tensor Boolean [2] [True,False]>", ElmTensor.ofBool(dims(2), new byte[] {1, 0}).debugRender());
        t.eq("rank 0", "<tensor F64 [] [0.1]>", ElmTensor.ofF64(dims(), new double[] {0.1}).debugRender());
        t.eq("U8 unsigned", "<tensor U8 [2] [200,7]>", ElmTensor.ofU8(dims(2), new byte[] {(byte) 200, 7}).debugRender());
        t.eq("MJS form", "{ 0 = 1, 1 = 2.5, 2 = -3 }",
                ElmTensor.ofF64(dims(3), new double[] {1, 2.5, -3}).render(true));
        t.eq("MJS form, empty", "{}", ElmTensor.ofF64(dims(0), new double[0]).render(true));
        t.ok("MJS names", ElmTensor.isMjsTypeName("Math.Vector3.Vec3") && ElmTensor.isMjsTypeName("Math.Matrix4.Mat4")
                && !ElmTensor.isMjsTypeName("Tensor.Tensor") && !ElmTensor.isMjsTypeName(null));
    }

    static void limits(KT t) {
        t.eq("MAX_ELEMENTS = kTensorMaxElements", 2147483639L, ElmTensor.MAX_ELEMENTS);
        t.throwsA("negative dimension", IllegalArgumentException.class, () -> ElmTensor.checkedCount(dims(3, -1)));
        t.throwsA("rank 9", IllegalArgumentException.class, () -> ElmTensor.checkedCount(new long[9]));
        t.throwsA("past the element limit", IllegalArgumentException.class,
                () -> ElmTensor.checkedCount(dims(ElmTensor.MAX_ELEMENTS + 1)));
        t.throwsA("overflowing product", IllegalArgumentException.class,
                () -> ElmTensor.checkedCount(dims(1L << 40, 1L << 40)));
        t.eq("the limit itself is accepted", (int) ElmTensor.MAX_ELEMENTS, ElmTensor.checkedCount(dims(ElmTensor.MAX_ELEMENTS)));
        t.throwsA("data length must match dims", IllegalArgumentException.class,
                () -> ElmTensor.ofF64(dims(2, 2), new double[3]));
        t.throwsA("Bool elements are 0 or 1", IllegalArgumentException.class,
                () -> ElmTensor.ofBool(dims(1), new byte[] {2}));
    }
}
