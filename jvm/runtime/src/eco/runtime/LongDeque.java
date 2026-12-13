package eco.runtime;

import java.util.NoSuchElementException;

/**
 * A double-ended queue of {@code long}s (a ring buffer): the kernels' work lists and parked-token
 * queues, an {@code ArrayDeque<Long>} without a box per element.
 */
public final class LongDeque {
    private long[] a = new long[16];
    private int head;
    private int size;

    /** Adds {@code v} at the end. */
    public void addLast(long v) {
        if (size == a.length) {
            long[] b = new long[a.length * 2];
            for (int i = 0; i < size; i++) {
                b[i] = a[(head + i) & (a.length - 1)];
            }
            a = b;
            head = 0;
        }
        a[(head + size) & (a.length - 1)] = v;
        size++;
    }

    /** Adds {@code v} at the end ({@link #addLast}). */
    public void add(long v) {
        addLast(v);
    }

    /** Removes and returns the first element. */
    public long pollFirst() {
        if (size == 0) {
            throw new NoSuchElementException();
        }
        long v = a[head];
        head = (head + 1) & (a.length - 1);
        size--;
        return v;
    }

    /** The first element, not removed. */
    public long peekFirst() {
        if (size == 0) {
            throw new NoSuchElementException();
        }
        return a[head];
    }

    /** Whether {@code v} is in the queue (a linear scan, as {@code ArrayDeque.contains}). */
    public boolean contains(long v) {
        for (int i = 0; i < size; i++) {
            if (a[(head + i) & (a.length - 1)] == v) {
                return true;
            }
        }
        return false;
    }

    /** Removes the first occurrence of {@code v}; returns whether there was one. */
    public boolean remove(long v) {
        for (int i = 0; i < size; i++) {
            if (a[(head + i) & (a.length - 1)] == v) {
                for (int j = i; j < size - 1; j++) {
                    a[(head + j) & (a.length - 1)] = a[(head + j + 1) & (a.length - 1)];
                }
                size--;
                return true;
            }
        }
        return false;
    }

    /** The number of elements. */
    public int size() {
        return size;
    }

    /** Whether the queue is empty. */
    public boolean isEmpty() {
        return size == 0;
    }

    /** Removes every element. */
    public void clear() {
        head = 0;
        size = 0;
    }

    /** The elements, first to last (a copy). */
    public long[] toArray() {
        long[] out = new long[size];
        for (int i = 0; i < size; i++) {
            out[i] = a[(head + i) & (a.length - 1)];
        }
        return out;
    }
}
