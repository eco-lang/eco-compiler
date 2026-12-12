package eco.kernel.elm.regex;

/**
 * SRELL's {@code simple_array<re_state>} (elm-kernel-cpp/vendor/srell.hpp:1031-1456) as the
 * compiler uses it: a growable array of states with value semantics. Every method that stores a
 * state stores a copy, as the C++ {@code memmove}/assignment does, so no two slots share a
 * {@link State}.
 */
final class StateArray {
    private State[] a = new State[16];
    private int size;

    int size() {
        return size;
    }

    State get(int i) {
        return a[i];
    }

    State back() {
        return a[size - 1];
    }

    void clear() {
        size = 0;
    }

    private void ensure(int n) {
        if (n > a.length) {
            a = java.util.Arrays.copyOf(a, Math.max(n, a.length * 2));
        }
    }

    /** {@code resize}: new slots hold reset states (the C++ leaves them uninitialised; no caller reads them unset). */
    void resize(int n) {
        ensure(n);
        for (int i = size; i < n; i++) {
            a[i] = new State();
        }
        size = n;
    }

    /** {@code shrink}. */
    void shrink(int n) {
        size = n;
    }

    void pushBack(State s) {
        ensure(size + 1);
        a[size++] = s.copy();
    }

    /** {@code append(n, s)}: {@code n} copies of {@code s}. */
    void append(long n, State s) {
        ensure(size + (int) n);
        for (long i = 0; i < n; i++) {
            a[size++] = s.copy();
        }
    }

    void append(StateArray r) {
        append(r, 0, r.size);
    }

    /** {@code append(right, pos, len)}. */
    void append(StateArray r, int pos, int len) {
        int len2 = r.size - pos;
        if (len > len2) {
            len = len2;
        }
        State[] src = new State[Math.max(len, 0)];
        for (int i = 0; i < len; i++) {
            src[i] = r.a[pos + i].copy();
        }
        ensure(size + len);
        for (int i = 0; i < len; i++) {
            a[size++] = src[i];
        }
    }

    void erase(int pos) {
        if (pos < size) {
            System.arraycopy(a, pos + 1, a, pos, size - pos - 1);
            --size;
        }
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

    void insert(int pos, State s) {
        ensure(size + 1);
        System.arraycopy(a, pos, a, pos + 1, size - pos);
        a[pos] = s.copy();
        size++;
    }

    void insert(int pos, StateArray r) {
        int n = r.size;
        if (n != 0) {
            State[] src = new State[n];
            for (int i = 0; i < n; i++) {
                src[i] = r.a[i].copy();
            }
            ensure(size + n);
            System.arraycopy(a, pos, a, pos + n, size - pos);
            System.arraycopy(src, 0, a, pos, n);
            size += n;
        }
    }

    /** {@code replace(pos, count, right)} (srell.hpp:1334-1354). */
    void replace(int pos, int count, StateArray r) {
        State[] src = new State[r.size];
        for (int i = 0; i < r.size; i++) {
            src[i] = r.a[i].copy();
        }
        int rs = src.length;
        if (count < rs) {
            int add = rs - count;
            ensure(size + add);
            System.arraycopy(a, pos + count, a, pos + count + add, size - pos - count);
            size += add;
        } else if (count > rs) {
            int rmndr = size - pos - count;
            if (rmndr != 0) {
                System.arraycopy(a, pos + count, a, pos + rs, rmndr);
            }
            size -= count - rs;
        }
        System.arraycopy(src, 0, a, pos, rs);
    }

    void swap(StateArray o) {
        State[] t = a;
        int n = size;
        a = o.a;
        size = o.size;
        o.a = t;
        o.size = n;
    }

    /** Sets slot {@code i} to a copy of {@code s} (a C++ element assignment). */
    void put(int i, State s) {
        a[i] = s.copy();
    }
}
