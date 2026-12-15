package eco.runtime.shape;

import eco.runtime.Cons;
import eco.runtime.ListChunk;

/** R4 prototype: a chunk view over {@code a[off, end)} followed by {@code next}; a ConsD whose tail is computed. */
public final class ChunkD extends ConsD implements ListChunk {
    static final boolean MEMO = Boolean.getBoolean("r4.memo");
    public final double[] a;
    public final int off;
    public final int end;
    public final Object next;

    public ChunkD(double[] a, int off, int end, Object next) {
        super(a[off], off + 1 == end ? next : null);
        this.a = a;
        this.off = off;
        this.end = end;
        this.next = next;
    }

    @Override
    protected Object rest() {
        ChunkD r = new ChunkD(a, off + 1, end, next);
        if (MEMO) {
            tail = r;
        }
        return r;
    }

    @Override
    public int run() {
        return end - off;
    }

    @Override
    public Object next() {
        return next;
    }

    @Override
    public Cons viewAt(int k) {
        return new ChunkD(a, off + k, end, next);
    }

    @Override
    public Cons withTail(Object newTail) {
        return new ConsD(head, newTail);
    }
}
