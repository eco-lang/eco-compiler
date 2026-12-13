package rcbench;

import eco.runtime.Custom;

/** A three-boxed-field constructor with an int hash slot: what CustomO3 would be with a JVM HEAP_090 slot. */
public final class NodeO3H extends Custom implements TypedHash.Slotted {
    public final Object f0;
    public final Object f1;
    public final Object f2;
    private int hash;

    public NodeO3H(int tag, Object f0, Object f1, Object f2) {
        super(tag);
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
    }

    @Override
    public int arity() { return 3; }

    @Override
    public int kind(int i) {
        if (i < 0 || i > 2) {
            throw new IndexOutOfBoundsException(i);
        }
        return 0;
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> f1;
            case 2 -> f2;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public int slot() { return hash; }

    @Override
    public void fill(int h) { hash = h; }
}
