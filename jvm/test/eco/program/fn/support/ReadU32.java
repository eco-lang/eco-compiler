package eco.program.fn.support;

import eco.kernel.elm.Bytes;
import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the kernel target {@code Elm_Kernel_Bytes_read_u32} (kernel in closure position: one stage of the
 * flattened arity 3, signature OOJ_O of the declaration, forwarding to the kernel's static method). Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class ReadU32 extends Fn {
    public static final ReadU32 INSTANCE = new ReadU32();

    public ReadU32() {
        super(3, KIND_BOXED);
    }

    @Override
    public Object call3(Object a, Object b, Object c) {
        return Bytes.read_u32(a, b, Rt.unboxInt(c));
    }

    @Override
    public Object call_OOJ_O(Object a, Object b, long c) {
        return Bytes.read_u32(a, b, c);
    }
}
