package eco.program.shapes.support;

import eco.runtime.HashSlot;
import eco.runtime.shape.CustomO2;

/**
 * A hand-written instance of the hash-slotted generated class (JVM phase 5 H10, eco.runtime.HashSlot) for
 * the layout key C:O2: what the lowering emits as eco/program/shapes/CustomO2$H (EcoToJvmShapes.cpp
 * emitSlottedClass), the layout class plus an int slot. Used by eco.kernel.eco.HashOpsTest.
 */
public final class SlottedO2 extends CustomO2 implements HashSlot {
    /** The slot: the value hash, or 0 when not computed. */
    public int slot;

    public SlottedO2(int tag, Object a, Object b) {
        super(tag, a, b);
    }

    @Override
    public int getHashSlot() {
        return slot;
    }

    @Override
    public void setHashSlot(int h) {
        slot = h;
    }
}
