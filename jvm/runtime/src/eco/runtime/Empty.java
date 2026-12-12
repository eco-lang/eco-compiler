package eco.runtime;

/**
 * The one Empty value (D4): unit {@code ()}, the empty record {@code {}}, the empty list {@code []},
 * {@code Nothing} and the empty String {@code ""} are all this singleton, as they are all the one
 * native constant word 0x6 (runtime/src/allocator/Heap.hpp, HEAP_010). No zero-length String, empty
 * record or zero-field object exists beside it: every producer returns {@link #INSTANCE}.
 *
 * <p>Equality and printing never use {@code equals}: they go through {@link Rt#valueEq} and the
 * typed printer, which tell the five meanings apart by static type.
 */
public final class Empty {
    /** The singleton. */
    public static final Empty INSTANCE = new Empty();

    private Empty() {}

    @Override
    public String toString() {
        return "<empty>";
    }
}
