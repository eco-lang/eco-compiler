package eco.runtime;

import jdk.incubator.vector.ByteVector;
import jdk.incubator.vector.VectorOperators;
import jdk.incubator.vector.VectorSpecies;

/** Raw scan rate of block-filter formulations over the 1 MiB byte haystack, for a unit that is absent ('Z'). */
public final class R1Scan {
    private R1Scan() {}

    static final int BLK = Integer.getInteger("blk", 1024);

    static boolean minXor(byte[] b, int i, int n, int u) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) acc = Math.min(acc, b[k] ^ u);
        return acc != 0;
    }

    static boolean andAdd(byte[] b, int i, int n, int u) {
        int acc = 0x80;
        for (int k = i, e = i + n; k < e; k++) acc &= (b[k] ^ u) + 0x7F;
        return (acc & 0x80) != 0;
    }

    static boolean andAddByte(byte[] b, int i, int n, int u) {
        byte acc = (byte) 0x80;
        for (int k = i, e = i + n; k < e; k++) acc &= (byte) ((b[k] ^ u) + 0x7F);
        return (acc & 0x80) != 0;
    }

    static boolean countEq(byte[] b, int i, int n, int u) {
        int c = 0;
        for (int k = i, e = i + n; k < e; k++) c += b[k] == u ? 1 : 0;
        return c == 0;
    }

    static boolean minXorPair(byte[] b, int i, int off, int n, int f, int l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) acc = Math.min(acc, (b[k] ^ f) | (b[k + off] ^ l));
        return acc != 0;
    }

    static boolean minXor2(byte[] b, int i, int off, int n, int f, int l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) acc = Math.min(acc, Math.max(b[k] ^ f, b[k + off] ^ l));
        return acc != 0;
    }

    static final VectorSpecies<Byte> S = ByteVector.SPECIES_256;

    static boolean vec(byte[] b, int i, int n, int u) {
        ByteVector vu = ByteVector.broadcast(S, (byte) u);
        for (int k = i, e = i + n; k < e; k += 64) {
            var m = ByteVector.fromArray(S, b, k).compare(VectorOperators.EQ, vu)
                    .or(ByteVector.fromArray(S, b, k + 32).compare(VectorOperators.EQ, vu));
            if (m.anyTrue()) return false;
        }
        return true;
    }

    static boolean vecPair(byte[] b, int i, int off, int n, int f, int l) {
        ByteVector vf = ByteVector.broadcast(S, (byte) f), vl = ByteVector.broadcast(S, (byte) l);
        for (int k = i, e = i + n; k < e; k += 32) {
            var m = ByteVector.fromArray(S, b, k).compare(VectorOperators.EQ, vf)
                    .and(ByteVector.fromArray(S, b, k + off).compare(VectorOperators.EQ, vl));
            if (m.anyTrue()) return false;
        }
        return true;
    }

    static int scan(String v, byte[] b, int n) {
        int found = 0;
        int u = 'Z', off = 16;
        for (int i = 0; i + BLK + off <= n; i += BLK) {
            boolean none = switch (v) {
                case "minXor" -> minXor(b, i, BLK, u);
                case "andAdd" -> andAdd(b, i, BLK, u);
                case "andAddByte" -> andAddByte(b, i, BLK, u);
                case "countEq" -> countEq(b, i, BLK, u);
                case "minXorPair" -> minXorPair(b, i, off, BLK, 'a', u);
                case "minXor2" -> minXor2(b, i, off, BLK, 'a', u);
                case "vec" -> vec(b, i, BLK, u);
                case "vecPair" -> vecPair(b, i, off, BLK, 'a', u);
                case "kernelB" -> R1Vec2.scanB(b, i, i + BLK - 1, off, (byte) 'a', (byte) u) > i + BLK - 64;
                case "kernelB1" -> R1Vec2.scanB1(b, i, i + BLK - 1, (byte) u) > i + BLK - 64;
                default -> throw new IllegalArgumentException(v);
            };
            if (!none) found++;
        }
        return found;
    }

    public static void main(String[] args) {
        String v = args[0];
        byte[] b = R1Data.utf8().a;
        double t = R1Bench.time(() -> scan(v, b, b.length), 1500_000_000L);
        System.out.printf("scan %-11s blk %5d: %8.0f ns per MiB  (%.1f B/ns)%n", v, BLK, t, b.length / t);
    }
}
