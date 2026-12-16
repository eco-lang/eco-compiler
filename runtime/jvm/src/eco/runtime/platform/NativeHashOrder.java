package eco.runtime.platform;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The iteration order of a libstdc++ {@code std::unordered_map<std::string, T>} (64-bit, max load
 * factor 1), simulated for its keys, so that the JVM visits effect managers in the order the native
 * runtime does. Natively the manager table and the per-dispatch scratch table are unordered maps
 * (PlatformRuntime.hpp:280 {@code managers_}, :303 {@code effectsScratch_}) iterated by
 * {@code setupEffects} (PlatformRuntime.cpp:234) and {@code dispatchEffects} (:413-427); with
 * several managers, that order decides the order of their output. The reference build (the
 * {@code build} preset, which produced the E2E expectations) links libstdc++; the {@code release}
 * preset links libc++, whose order differs (and is not modelled).
 *
 * <p>The model follows libstdc++'s {@code _Hashtable} (bits/hashtable.h, hashtable_policy.h,
 * hashtable_c++0x.cc): {@code std::hash<std::string>} is {@code _Hash_bytes(data, len, 0xc70f6907)};
 * the first insertion grows the table to 13 buckets ({@code _M_need_rehash} with its initial 11),
 * then to {@code _M_next_bkt(max(n + 1, 2 * buckets))}; all nodes sit in one forward list, a node
 * inserted into a non-empty bucket goes at the front of that bucket's run, one into an empty bucket
 * at the front of the list; a rehash walks the old list in order re-inserting the same way.
 * {@code clear} keeps the bucket count. Verified against the real container
 * (test/jvm/selftest/kernel/NativeHashOrderTest.java holds orders the C++ printed).
 */
final class NativeHashOrder {
    /** The start of libstdc++'s {@code __prime_list} (hashtable-aux.cc), as the library holds it. */
    private static final long[] PRIMES = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67,
        71, 73, 79, 83, 89, 97, 103, 109, 113, 127, 137, 139, 149, 157, 167, 179, 193, 199, 211, 227, 241, 257,
        277, 293, 313, 337, 359, 383, 409, 439, 467, 503, 541, 577, 619, 661, 709, 761, 823, 887, 953, 1031, 1109,
        1193, 1289, 1381, 1493, 1613, 1741, 1879, 2029, 2179, 2357, 2549, 2753, 2971, 3209, 3469, 3739, 4027,
        4349};
    private static final int[] FAST_BKT = {2, 2, 2, 3, 5, 5, 7, 7, 11, 11, 11, 11, 13, 13};

    private static final class Node {
        final String key;
        final long hash;
        Node next;

        Node(String key, long hash) {
            this.key = key;
            this.hash = hash;
        }
    }

    private final Node beforeBegin = new Node(null, 0);
    private Node[] buckets = new Node[1];
    private long nextResize;
    private int count;
    private final Map<String, Node> index = new HashMap<>();

    /** {@code operator[]}/{@code emplace}: inserts {@code key} unless present. */
    void insert(String key) {
        if (index.containsKey(key)) {
            return;
        }
        Node n = new Node(key, hash(key));
        long rehashTo = needRehash(buckets.length, count, 1);
        if (rehashTo > 0) {
            rehash((int) rehashTo);
        }
        int bkt = bucket(n.hash, buckets.length);
        if (buckets[bkt] != null) {
            n.next = buckets[bkt].next;
            buckets[bkt].next = n;
        } else {
            n.next = beforeBegin.next;
            beforeBegin.next = n;
            if (n.next != null) {
                buckets[bucket(n.next.hash, buckets.length)] = n;
            }
            buckets[bkt] = beforeBegin;
        }
        index.put(key, n);
        count++;
    }

    /** {@code clear()}: drops the elements, keeps the bucket count and the resize threshold. */
    void clear() {
        beforeBegin.next = null;
        java.util.Arrays.fill(buckets, null);
        index.clear();
        count = 0;
    }

    /** The keys in iteration order. */
    List<String> order() {
        List<String> out = new ArrayList<>(count);
        for (Node n = beforeBegin.next; n != null; n = n.next) {
            out.add(n.key);
        }
        return out;
    }

    private static int bucket(long hash, int n) {
        return (int) Long.remainderUnsigned(hash, n);
    }

    /** {@code _Prime_rehash_policy::_M_need_rehash}: the new bucket count, or 0 for none. */
    private long needRehash(long nBkt, long nElt, long nIns) {
        if (nElt + nIns > nextResize) {
            double minBkts = Math.max(nElt + nIns, nextResize != 0 ? 0 : 11) / 1.0;
            if (minBkts >= nBkt) {
                return nextBkt(Math.max((long) Math.floor(minBkts) + 1, nBkt * 2));
            }
            nextResize = (long) Math.floor(nBkt * 1.0);
            return 0;
        }
        return 0;
    }

    /** {@code _Prime_rehash_policy::_M_next_bkt}. */
    private long nextBkt(long n) {
        if (n < FAST_BKT.length) {
            if (n == 0) {
                return 1;
            }
            nextResize = FAST_BKT[(int) n];
            return FAST_BKT[(int) n];
        }
        for (int i = 6; i < PRIMES.length - 1; i++) {
            if (PRIMES[i] >= n) {
                nextResize = PRIMES[i];
                return PRIMES[i];
            }
        }
        throw new IllegalStateException("NativeHashOrder: more keys than modelled");
    }

    /** {@code _M_rehash_aux(n, true_type)}. */
    private void rehash(int n) {
        Node[] nb = new Node[n];
        Node p = beforeBegin.next;
        beforeBegin.next = null;
        int bbeginBkt = 0;
        while (p != null) {
            Node next = p.next;
            int bkt = bucket(p.hash, n);
            if (nb[bkt] == null) {
                p.next = beforeBegin.next;
                beforeBegin.next = p;
                nb[bkt] = beforeBegin;
                if (p.next != null) {
                    nb[bbeginBkt] = p;
                }
                bbeginBkt = bkt;
            } else {
                p.next = nb[bkt].next;
                nb[bkt].next = p;
            }
            p = next;
        }
        buckets = nb;
    }

    /** {@code std::_Hash_bytes(ptr, len, 0xc70f6907)} over the UTF-8 bytes of {@code s} (hash_bytes.cc, 64-bit). */
    static long hash(String s) {
        byte[] buf = s.getBytes(StandardCharsets.UTF_8);
        final long mul = (0xc6a4a793L << 32) + 0x5bd1e995L;
        long len = buf.length;
        int lenAligned = (int) (len & ~7L);
        long hash = 0xc70f6907L ^ (len * mul);
        for (int p = 0; p < lenAligned; p += 8) {
            long data = 0;
            for (int i = 7; i >= 0; i--) {
                data = (data << 8) | (buf[p + i] & 0xffL);
            }
            data = shiftMix(data * mul) * mul;
            hash ^= data;
            hash *= mul;
        }
        int rest = (int) (len & 7);
        if (rest != 0) {
            long data = 0;
            for (int i = rest - 1; i >= 0; i--) {
                data = (data << 8) + (buf[lenAligned + i] & 0xffL);
            }
            hash ^= data;
            hash *= mul;
        }
        hash = shiftMix(hash) * mul;
        hash = shiftMix(hash);
        return hash;
    }

    private static long shiftMix(long v) {
        return v ^ (v >>> 47);
    }
}
