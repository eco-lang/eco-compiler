package eco.runtime;

/**
 * A constructor object with a hash slot (the JVM's HEAP_090; JVM phase 5 H10): an instance of a generated
 * {@code eco/program/shapes/<Layout>$H} class, the subclass of a layout class that the lowering makes for
 * every layout a program constructs with {@code hash_slot} (the {@code Hash.hashed (Ctor ...)} and
 * {@code $hashed} worker leaves). The subclass adds only the slot: fields, accessors, equality, ordering and
 * printing are its layout class's, so a slotted object is the same Elm value as an unslotted one.
 *
 * <p>The slot holds the object's value hash ({@code eco.kernel.eco.ValueHash.hash} of the object as a u32
 * in an int) or 0 when it has not been computed. Only the value hash reads or writes it, and only for the
 * top-level object (a slot is never trusted for a nested object). A slot is written at most with the one
 * number its object hashes to, so racing writers write the same int: no synchronisation is needed.
 */
public interface HashSlot {
    /** The slot: the object's value hash, or 0 when not computed yet. */
    int getHashSlot();

    /** Fills the slot with {@code hash} (the object's value hash, never 0). */
    void setHashSlot(int hash);
}
