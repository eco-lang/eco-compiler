package eco.kernel.elm.regex;

/** SRELL's {@code u32array} ({@code simple_array<ui_l32>}, elm-kernel-cpp/vendor/srell.hpp:1031-1462), holding each value in a long. */
final class LongArray {
    long[] a;
    int size;

    LongArray() {
        a = new long[8];
    }

    LongArray(int n) {
        a = new long[Math.max(n, 8)];
        size = n;
    }

    LongArray(LongArray o) {
        a = java.util.Arrays.copyOf(o.a, Math.max(o.size, 8));
        size = o.size;
    }

    int size() {
        return size;
    }

    long get(int i) {
        return a[i];
    }

    void set(int i, long v) {
        a[i] = v;
    }

    long back() {
        return a[size - 1];
    }

    void setBack(long v) {
        a[size - 1] = v;
    }

    void clear() {
        size = 0;
    }

    private void ensure(int n) {
        if (n > a.length) {
            a = java.util.Arrays.copyOf(a, Math.max(n, a.length * 2));
        }
    }

    /** {@code resize}: new slots are zero (the C++ leaves them uninitialised; every caller writes them first). */
    void resize(int n) {
        ensure(n);
        if (n > size) {
            java.util.Arrays.fill(a, size, n, 0);
        }
        size = n;
    }

    void pushBack(long v) {
        ensure(size + 1);
        a[size++] = v;
    }

    void append(LongArray o) {
        ensure(size + o.size);
        System.arraycopy(o.a, 0, a, size, o.size);
        size += o.size;
    }

    void insert(int pos, LongArray o) {
        ensure(size + o.size);
        System.arraycopy(a, pos, a, pos + o.size, size - pos);
        System.arraycopy(o.a, 0, a, pos, o.size);
        size += o.size;
    }

    void erase(int pos, int len) {
        if (pos < size) {
            int rmndr = size - pos;
            if (rmndr > len) {
                rmndr -= len;
                System.arraycopy(a, pos + len, a, pos, rmndr);
                size -= len;
            } else {
                size = pos;
            }
        }
    }

    void reverse() {
        int half = size >> 1;
        for (int i = 0; i < half; ++i) {
            long t = a[i];
            a[i] = a[size - i - 1];
            a[size - i - 1] = t;
        }
    }

    void swap(LongArray o) {
        long[] t = a;
        int n = size;
        a = o.a;
        size = o.size;
        o.a = t;
        o.size = n;
    }
}
