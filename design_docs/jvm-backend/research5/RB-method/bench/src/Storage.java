import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * B2 (byte[] vs ByteBuffer vs MemorySegment as backing storage) and B3 (reading UTF-16 units: manual
 * two-byte assembly vs a byteArrayView VarHandle vs a char[]).
 */
final class Storage {
    private Storage() {}

    static final VarHandle CHARS_LE = MethodHandles.byteArrayViewVarHandle(char[].class, ByteOrder.LITTLE_ENDIAN);

    // ---- B2: one-byte units, sequential sum and dependent chain ----

    static long sumArr(byte[] v, int off, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += v[off + i] & 0xff;
        }
        return s;
    }

    static long sumBuf(ByteBuffer b, int off, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += b.get(off + i) & 0xff;
        }
        return s;
    }

    static long sumSeg(MemorySegment m, int off, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += m.get(ValueLayout.JAVA_BYTE, off + i) & 0xff;
        }
        return s;
    }

    /** A data-dependent walk (no vectorization): i = (i * 31 + unit + 1) & (n - 1), n a power of two. */
    static long chainArr(byte[] v, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int u = v[i] & 0xff;
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    static long chainBuf(ByteBuffer b, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int u = b.get(i) & 0xff;
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    static long chainSeg(MemorySegment m, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int u = m.get(ValueLayout.JAVA_BYTE, i) & 0xff;
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    // ---- B3: two-byte units ----

    static long sumManual(byte[] v, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            int j = i << 1;
            s += (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
        }
        return s;
    }

    static long sumVh(byte[] v, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += (char) CHARS_LE.get(v, i << 1);
        }
        return s;
    }

    static long sumChars(char[] w, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += w[i];
        }
        return s;
    }

    static long chainManual(byte[] v, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int j = i << 1;
            int u = (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    static long chainVh(byte[] v, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int u = (char) CHARS_LE.get(v, i << 1);
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    static long chainChars(char[] w, int n, int steps) {
        int i = 0;
        long s = 0;
        for (int k = 0; k < steps; k++) {
            int u = w[i];
            s += u;
            i = (i * 31 + u + 1) & (n - 1);
        }
        return s;
    }

    /** A flat string holding either a byte[] (ASCII) or a char[] (wide): one null test per read. */
    static final class Two {
        final byte[] b;
        final char[] c;
        final int off;
        final int len;

        Two(byte[] b, char[] c, int off, int len) {
            this.b = b;
            this.c = c;
            this.off = off;
            this.len = len;
        }

        int unit(int i) {
            byte[] x = b;
            return x != null ? x[off + i] & 0xff : c[off + i];
        }
    }

    /** The same with one byte[] and a coder (candidate a's read). */
    static final class One {
        final byte[] v;
        final int off;
        final int len;
        final byte coder;

        One(byte[] v, int off, int len, byte coder) {
            this.v = v;
            this.off = off;
            this.len = len;
            this.coder = coder;
        }

        int unit(int i) {
            int j = off + i;
            if (coder == 0) {
                return v[j] & 0xff;
            }
            j <<= 1;
            return (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
        }
    }

    static long chainTwo(Object[] ss, int steps) {
        long s = 0;
        int i = 0;
        for (int k = 0; k < steps; k++) {
            Two t = (Two) ss[k & 1];
            int u = t.unit(i);
            s += u;
            i = (i * 31 + u + 1) & (t.len - 1);
        }
        return s;
    }

    static long chainOne(Object[] ss, int steps) {
        long s = 0;
        int i = 0;
        for (int k = 0; k < steps; k++) {
            One t = (One) ss[k & 1];
            int u = t.unit(i);
            s += u;
            i = (i * 31 + u + 1) & (t.len - 1);
        }
        return s;
    }

    public static void main(String[] args) {
        int n = 262_144;
        byte[] v = H.text(n);
        ByteBuffer hb = ByteBuffer.wrap(v);
        ByteBuffer db = ByteBuffer.allocateDirect(n);
        db.put(0, v);
        MemorySegment hs = MemorySegment.ofArray(v);
        MemorySegment ns = Arena.global().allocate(n);
        MemorySegment.copy(hs, 0, ns, 0, n);
        int steps = 1_000_000;
        String what = args.length > 0 ? args[0] : "all";
        if (what.equals("all") || what.equals("b2")) {
            H.measure("B2\tsum byte[]", n, 20, 15, () -> sumArr(v, 0, n));
            H.measure("B2\tsum heap ByteBuffer", n, 20, 15, () -> sumBuf(hb, 0, n));
            H.measure("B2\tsum direct ByteBuffer", n, 20, 15, () -> sumBuf(db, 0, n));
            H.measure("B2\tsum heap MemorySegment", n, 20, 15, () -> sumSeg(hs, 0, n));
            H.measure("B2\tsum native MemorySegment", n, 20, 15, () -> sumSeg(ns, 0, n));
            H.measure("B2\tchain byte[]", steps, 10, 15, () -> chainArr(v, n, steps));
            H.measure("B2\tchain heap ByteBuffer", steps, 10, 15, () -> chainBuf(hb, n, steps));
            H.measure("B2\tchain direct ByteBuffer", steps, 10, 15, () -> chainBuf(db, n, steps));
            H.measure("B2\tchain heap MemorySegment", steps, 10, 15, () -> chainSeg(hs, n, steps));
            H.measure("B2\tchain native MemorySegment", steps, 10, 15, () -> chainSeg(ns, n, steps));
            // Object overhead: bytes allocated per slice view (kept in a sink, so not scalar-replaced).
            Object[] sink = new Object[4096];
            int views = 1 << 20;
            H.measure("B2\tview SA-like (byte[] ref+off+len+coder)", views, 5, 7, () -> {
                for (int i = 0; i < views; i++) {
                    sink[i & 4095] = new One(v, i & 1023, 1000, (byte) 0);
                }
                return sink.length;
            });
            H.measure("B2\tview ByteBuffer.slice(off,len)", views, 5, 7, () -> {
                for (int i = 0; i < views; i++) {
                    sink[i & 4095] = hb.slice(i & 1023, 1000);
                }
                return sink.length;
            });
            H.measure("B2\tview MemorySegment.asSlice(off,len)", views, 5, 7, () -> {
                for (int i = 0; i < views; i++) {
                    sink[i & 4095] = hs.asSlice(i & 1023, 1000);
                }
                return sink.length;
            });
            H.measure("B2\tnew byte[20] (array header)", views, 5, 7, () -> {
                for (int i = 0; i < views; i++) {
                    sink[i & 4095] = new byte[20];
                }
                return sink.length;
            });
        }
        if (what.equals("all") || what.equals("b3")) {
            int m = 131_072;
            String wide = new String(v, 0, m, java.nio.charset.StandardCharsets.ISO_8859_1).replace('x', 'λ');
            byte[] wv = wide.getBytes(java.nio.charset.StandardCharsets.UTF_16LE);
            char[] wc = wide.toCharArray();
            H.measure("B3\tsum manual 2-byte", m, 20, 15, () -> sumManual(wv, m));
            H.measure("B3\tsum VarHandle char LE", m, 20, 15, () -> sumVh(wv, m));
            H.measure("B3\tsum char[]", m, 20, 15, () -> sumChars(wc, m));
            H.measure("B3\tchain manual 2-byte", steps, 10, 15, () -> chainManual(wv, m, steps));
            H.measure("B3\tchain VarHandle char LE", steps, 10, 15, () -> chainVh(wv, m, steps));
            H.measure("B3\tchain char[]", steps, 10, 15, () -> chainChars(wc, m, steps));
            Object[] ones = {new One(v, 0, m, (byte) 0), new One(wv, 0, m, (byte) 1)};
            Object[] twos = {new Two(v, null, 0, m), new Two(null, wc, 0, m)};
            H.measure("B3\tchain mixed One(byte[]+coder)", steps, 10, 15, () -> chainOne(ones, steps));
            H.measure("B3\tchain mixed Two(byte[]|char[])", steps, 10, 15, () -> chainTwo(twos, steps));
        }
    }
}
