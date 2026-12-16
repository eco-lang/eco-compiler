package eco.runtime;

/**
 * A concatenation node of an Elm String (phase-5 decisions H1, H4): {@code left ++ right}, made by
 * {@link EStrs#append} when the result is longer than {@link EStrs#APPEND_COPY_MAX} units and by
 * {@link EStrs#concat}/{@link EStrs#join} above their copy limit (native {@code ElmStringRope},
 * Heap.hpp:558-565). Each child is an {@link EStr} or an {@code ERope}, never Empty, so
 * {@code len >= 2}.
 *
 * <p>The height (1 + the taller child's, a flat child counting 0) saturates at 63 as native's
 * {@code kRopeHeightMax} (Heap.hpp:1188); nothing bounds the depth of an append chain and nothing
 * walks a rope recursively: every reader uses a loop or an explicit stack (H4). A reader that
 * needs indexed access flattens the rope once through {@link EStrs#flat(ERope)}, which caches the
 * copy in {@link #flat} (written once, racy-benign: an {@code EStr} has final fields). The raw
 * CRC32C state is cached in {@link #hash} (0 = not computed): given at build from the parts'
 * states when native would give it (HEAP_088 policy 4, {@link EStrs#composeTwo}), else composed
 * from the children's on first hash (native {@code rawFill}), never by flattening; {@link EStrs#equal}
 * answers two long Strings with differing cached states without reading a unit.
 *
 * <p>Not a {@code CharSequence}: a rope never goes to a JDK API; flatten it first
 * ({@link EStrs#flat(Object)}) or convert it ({@link EStrs#toJava}). {@code equals}/{@code hashCode}
 * are by content, as {@link EStr}'s, so an {@code EStr} and an {@code ERope} with the same units
 * are equal keys of a Java map.
 */
public final class ERope {
    /** The left part: an {@link EStr} or {@code ERope}. */
    final Object left;
    /** The right part: an {@link EStr} or {@code ERope}. */
    final Object right;
    /** Total length in UTF-16 units. */
    final int len;
    /** Bits 0-7: the height (1..63, saturated). Bit 8: every leaf is in the byte form. */
    final int meta;
    /** The flattened copy, once made; never cleared. */
    EStr flat;
    /** The raw CRC32C state, or 0 when not yet computed. */
    int hash;

    static final int HEIGHT_MAX = 63;
    static final int ALL_BYTES = 0x100;

    ERope(Object left, Object right, int len, int meta) {
        this.left = left;
        this.right = right;
        this.len = len;
        this.meta = meta;
    }

    /** The length in UTF-16 units. */
    public int length() {
        return len;
    }

    /** The height, 1..63 (saturated). */
    public int height() {
        return meta & 0xFF;
    }

    /** Content equality with an {@link EStr} or {@code ERope} ({@link EStrs#equal}). */
    @Override
    public boolean equals(Object o) {
        return (o instanceof EStr || o instanceof ERope) && EStrs.equal(this, o);
    }

    /** The finished value hash ({@link EStrs#hash}). */
    @Override
    public int hashCode() {
        return EStrs.hash(this);
    }

    /** The Java text of the units (flattens the rope, then copies). */
    @Override
    public String toString() {
        return EStrs.flat(this).toString();
    }
}
