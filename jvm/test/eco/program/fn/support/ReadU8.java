package eco.program.fn.support;

import eco.kernel.elm.Bytes;
import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the kernel target {@code Elm_Kernel_Bytes_read_u8} (stage OJ_O, in the runtime set). Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class ReadU8 extends Fn {
    public static final ReadU8 INSTANCE = new ReadU8();

    public ReadU8() {
        super(2, KIND_BOXED);
    }

    @Override
    public Object call2(Object a, Object b) {
        return Bytes.read_u8(a, Rt.unboxInt(b));
    }

    @Override
    public Object call_OJ_O(Object a, long b) {
        return Bytes.read_u8(a, b);
    }
}
