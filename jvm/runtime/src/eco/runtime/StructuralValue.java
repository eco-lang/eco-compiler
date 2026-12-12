package eco.runtime;

/**
 * Implemented by runtime objects of kernel value types that Elm's {@code ==} compares by content
 * rather than by identity, as natively {@code eqHelp} compares two ByteBuffers byte for byte
 * (elm-kernel-cpp/src/core/Utils.cpp:610-616). {@link Structural#equal} calls
 * {@link #structEquals} when it meets such an object where it would otherwise answer False (its
 * default branch), at any depth (inside lists, tuples, records, Customs) and so also for {@code /=}.
 * eco.kernel.elm.bytes.ElmBytes implements it.
 *
 * <p>Only equality: natively {@code compare} orders such values as equal (Utils::cmp's default), so
 * no ordering hook exists. A kernel value that is an {@link Custom} with reserved tags (elm/json's
 * Value) cannot implement an interface; it registers a tag range with
 * {@link Structural#registerCustomEquality} instead.
 */
public interface StructuralValue {
    /**
     * Whether this value equals {@code other} as Elm's {@code ==} decides. {@code other} may be any
     * object (another class answers false); it is never {@code this}, which is equal before this is
     * called.
     */
    boolean structEquals(Object other);
}
