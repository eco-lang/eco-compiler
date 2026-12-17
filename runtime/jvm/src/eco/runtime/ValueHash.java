package eco.runtime;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.FNV;
import eco.kernel.system.Hashed;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.HashSlot;
import eco.runtime.JsArrays;
import eco.runtime.ListCursor;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.platform.ElmProcess;
import eco.runtime.platform.Task;
import java.util.zip.CRC32C;

/**
 * eco's value hash over JVM values: a port of the walker in runtime/src/allocator/ValueHash.cpp
 * (definition v7, design_docs/theory/runtime/value-hash.md), the function behind {@code FNV.hash},
 * {@code Hash.hashed}, every SeqDict, SeqSet, HashedDict and HashedSet, and the typed hash helpers that
 * generated code calls ({@link HashOps}, which must give exactly these numbers: CGEN_095).
 *
 * <p>The walk follows the value's content exactly as the native walker reads the native heap form of the
 * same value. The JVM representation (D4) is the native representation the JVM compiler profile selects
 * (test/jvm/eco-jvm-profile.json: no erased wrappers, nullable Maybe, tagged unions; every field boxed),
 * read through these correspondences:
 * <ul>
 *   <li>Long, Double, ElmChar: an Int, Float, Char, boxed or unboxed alike ({@code kInt}/{@code kFloat}/{@code kChar});
 *   <li>Empty: the Empty constant 0x6 ({@code kEmpty}: unit, [], Nothing, "", {}, empty Bytes);
 *   <li>Boolean: the constants False 0x4 and True 0x5 ({@code kConst}, then the word);
 *   <li>NullCons(tag): the null-cons word {@code (tag << 43) | 0b111} (Heap.hpp:398): for a non-zero
 *       tag {@code kTag, tag}, then {@code kConst, 7};
 *   <li>a String ({@link #stringHash}): {@code kString}, the CRC32C-based String hash, definition v4;
 *   <li>ElmBytes: any Bytes form ({@code kBytes}, length, CRC32C, definition v5);
 *   <li>{@link ElmTensor}: {@code kTensor}, dtype, rank, each dim (two words), the CRC32C register of the
 *       element bytes with -0 fed as +0 (definition v7, HEAP_099);
 *   <li>Tuple2/Tuple3, Cons, Custom, Record, a JsArray: as the heap objects of those tags;
 *       Customs with tag 0xFFFF (Dict nodes) and 0xFFFB (SeqDict) and the elm/json Value forms
 *       (0xFFF0-0xFFF4, eco.kernel.elm.json.JsonValue) as the walker treats them;
 *   <li>{@link Hashed}: {@code kHashed} and its stored hash;
 *   <li>a Closure, ElmProcess, Task: {@code kOther} and the native heap tag (11, 12, 13); any other Java
 *       object (a kernel's opaque handle) {@code kOther} and Tag_Custom (7).
 * </ul>
 * So the numbers equal the native ones for the same value under the same representation; values whose
 * native default-config representation differs (an erased wrapper, a nullable Maybe, a tagged union)
 * hash differently from a default-config native build, as two native builds with different
 * representations do (value-hash.md "Guarantees"). A Json.Auto view (0xFFF5, eco/experimental) hashes as
 * the Value it maps to, through {@code JsonValue.expandView}.
 *
 * <p><b>Hash slots</b> (HEAP_090 analogue, JVM phase 5 H10). A constructor built with {@code hash_slot}
 * is an instance of a generated {@code <Layout>$H} subclass implementing {@link HashSlot}: an int that
 * holds this function's result for the object (0: not computed yet). Only a top-level hash reads or fills
 * it ({@link #hash}, {@link FNV#hashed}, {@code eco.hashed.view}); the walker never trusts a nested slot,
 * it walks every nested object field by field, as natively. A slot is filled with the number the walk
 * gives, so reading it never changes a result; concurrent fills write the same int (benign race).
 *
 * <p>Dispatch is by {@code instanceof} chains (no pattern {@code switch}, which compiles to
 * {@code invokedynamic}: D10), split so each hot method stays under HotSpot's 325-byte inlining limit.
 * Pure; allocates only a long String's or a tensor's CRC scratch; any thread.
 */
public final class ValueHash {
    private ValueHash() {}

    static final int K_INT = 1, K_FLOAT = 2, K_CHAR = 3, K_STRING = 4, K_EMPTY = 5, K_CONST = 6, K_TUPLE = 7,
            K_LIST = 8, K_LIST_END = 9, K_CUSTOM = 10, K_RECORD = 11, K_ARRAY = 12, K_DICT = 13,
            K_SEQDICT = 14, K_OTHER = 15, K_TAG = 16, K_BYTES = 17, K_HASHED = 18, K_JSON_ARRAY = 19,
            K_JSON_OBJECT = 20, K_TENSOR = 21;

    static final int MAX_DEPTH = 16;
    static final int MAX_ITEMS = 256;
    static final int JSON_OBJECT_MEMBERS_HASHED = 32;
    static final int JSON_MEMBER_ITEMS = 8;

    static final int CTOR_DICT_NODE = 0xFFFF;
    static final int CTOR_SEQDICT = 0xFFFB;
    static final int JSON_INT = 0xFFF0, JSON_FLOAT = 0xFFF1, JSON_ARRAY = 0xFFF2, JSON_ARRAY_CHUNKED = 0xFFF3,
            JSON_OBJECT = 0xFFF4;
    /** A Json.Auto view (eco/experimental), hashed through its expansion. */
    static final int JSON_VIEW = 0xFFF5;
    /** Native heap tags (Heap.hpp:94-129) mixed for values the walker does not open. */
    static final int TAG_CUSTOM = 7, TAG_CLOSURE = 11, TAG_PROCESS = 12, TAG_TASK = 13;
    /** The native words of False and True (Heap.hpp:19-21) and a null-cons word's low bits. */
    static final long WORD_FALSE = 0x4, WORD_TRUE = 0x5, WORD_NULL_CONS = 0x7;
    static final int NULL_CONS_MAX = 1023;
    static final int FNV_OFFSET = 0x811C9DC5; // 2166136261
    static final int FNV_PRIME = 16777619;
    static final long U32 = 0xFFFFFFFFL;

    static {
        // A SeqDict exists only after its first hash, and every hash (FNV.hash, the typed helpers of
        // HashOps, a hash slot) runs code of this class first, so the class is initialised before any
        // SeqDict `==`.
        eco.runtime.Structural.registerCustomEquality(CTOR_SEQDICT, CTOR_SEQDICT, new SeqDictEquality());
    }

    /** {@link FNV#seqDictEqual} as the equality the runtime calls (a class, not a method reference: D10). */
    private static final class SeqDictEquality implements java.util.function.BiPredicate<Object, Object> {
        @Override
        public boolean test(Object a, Object b) {
            return FNV.seqDictEqual(a, b);
        }
    }

    // ---- the entry points (ValueHash.hpp) --------------------------------------------------------

    /**
     * {@code eco_hash_value} (ValueHash.cpp:689-700): the hash of any value, in [1, 2^32); a Hashed is its
     * stored hash. A top-level hash-slotted object answers (and on first use fills) its slot.
     */
    public static long hash(Object v) {
        if (v instanceof Hashed h) {
            return h.hash & U32;
        }
        if (v instanceof HashSlot s) {
            return slotHash(s) & U32;
        }
        return walkHash(v);
    }

    /** The walker's hash of {@code v} (never reads a slot, not even {@code v}'s own). */
    static long walkHash(Object v) {
        Hasher w = new Hasher();
        w.boxed(v, 0);
        return finish(w.h) & U32;
    }

    /**
     * The value hash of the hash-slotted object {@code s} as an int: its slot, filled from one walk when
     * empty. The walk reads no slot and no lazy hash, so the fill never recurses into other fills.
     */
    public static int slotHash(HashSlot s) {
        int h = s.getHashSlot();
        if (h == 0) {
            h = (int) walkHash(s);
            s.setHashSlot(h);
        }
        return h;
    }

    /** {@code eco_hash_i64} (ValueHash.cpp:721-727): {@code kInt}, the Int's halves, finished. */
    public static long hashInt(long v) {
        int h = mix64(mix(FNV_OFFSET, K_INT), v);
        return finish(h) & U32;
    }

    /** {@code eco_hash_f64} (ValueHash.cpp:729-733). */
    public static long hashFloat(double v) {
        return finish(mixFloatValue(FNV_OFFSET, v)) & U32;
    }

    /** {@code eco_hash_char} (ValueHash.cpp:735-741). */
    public static long hashChar(int c) {
        return finish(mix(mix(FNV_OFFSET, K_CHAR), c)) & U32;
    }

    /**
     * The entry nodes of the SeqDict {@code sd} in insertion order (key in slot 2, value in slot 3), as
     * {@code forEachSeqDictEntry} visits them (SeqDictLayout.hpp).
     */
    public static java.util.List<Custom> seqDictEntryNodes(Custom sd) {
        Collect c = new Collect(false);
        Hasher.forEachSeqDictEntry(sd, c);
        @SuppressWarnings("unchecked")
        java.util.List<Custom> out = (java.util.List<Custom>) (java.util.List<?>) c.out;
        return out;
    }

    /**
     * The keys and values of the SeqDict {@code sd} in insertion order, flattened (key, value, key, ...), as
     * {@code forEachSeqDictEntry} visits them (SeqDictLayout.hpp). Boxes typed keys; see {@link #seqDictEntryNodes}.
     */
    static java.util.List<Object> seqDictEntries(Custom sd) {
        Collect c = new Collect(true);
        Hasher.forEachSeqDictEntry(sd, c);
        return c.out;
    }

    /** A visitor collecting the entry nodes, or their keys and values. */
    private static final class Collect implements Hasher.EntryVisitor {
        final java.util.List<Object> out = new java.util.ArrayList<>();
        final boolean keysAndValues;

        Collect(boolean keysAndValues) {
            this.keysAndValues = keysAndValues;
        }

        @Override
        public boolean visit(Custom e) {
            if (keysAndValues) {
                out.add(e.get(2));
                out.add(e.get(3));
            } else {
                out.add(e);
            }
            return true;
        }
    }

    // ---- primitives (ValueHash.cpp mix/mix64/fmix32/finish; EcoToLLVMArith.cpp valuehash 954-1079) ----

    /** One FNV-1a step: {@code (h ^ x) * 16777619} over u32. */
    static int mix(int h, int x) {
        return (h ^ x) * FNV_PRIME;
    }

    /** The low half, then the high half. */
    static int mix64(int h, long x) {
        return mix(mix(h, (int) x), (int) (x >>> 32));
    }

    /** {@code floatValue}: {@code kFloat}, -0.0 as 0.0, then the raw bits (NaN not canonicalised). */
    static int mixFloatValue(int h, double f) {
        if (f == 0.0) {
            f = 0.0; // -0.0 == 0.0
        }
        return mix64(mix(h, K_FLOAT), Double.doubleToRawLongBits(f));
    }

    /** MurmurHash3's {@code fmix32}. */
    static int fmix32(int h) {
        h ^= h >>> 16;
        h *= 0x85ebca6b;
        h ^= h >>> 13;
        h *= 0xc2b2ae35;
        h ^= h >>> 16;
        return h;
    }

    static int nonZero(int h) {
        return h == 0 ? 1 : h;
    }

    static int finish(int h) {
        return nonZero(fmix32(h));
    }

    // ---- Strings (definition v4; Crc32c.hpp; ValueHash.cpp hashFromRaw) ----------------------------

    /**
     * THE String entry of the value hash: the hash of {@code v} when it is a non-empty Elm String
     * ({@code hashFromRaw}: {@code nonZero(fmix32(raw ^ n))} with {@code raw} the CRC32C register over its
     * UTF-16 units as little-endian byte pairs, {@code n} the number of units), else 0 (a computed hash is
     * never 0; the empty String, {@code Empty}, is not a String here: it hashes as {@code kEmpty}). Every String test and String hash of the walker and of {@link HashOps} goes through this
     * one method, so a change of the String representation changes only its body. Small, so that it
     * inlines into the walker's dispatch.
     */
    public static int stringHash(Object v) {
        if (v instanceof eco.runtime.EStr || v instanceof eco.runtime.ERope) {
            return eco.runtime.EStrs.hash(v); // the String forms: their cached hashFromRaw (H5)
        }
        return 0; // not a String (a stray java.lang.String fails in Walker.otherLeaf)
    }

    /** {@code hashFromRaw}: a String's hash from its raw CRC state and its length in units. */
    public static int hashFromRaw(int raw, int units) {
        return nonZero(fmix32(raw ^ units));
    }

    private static int stringHashOf(String s) {
        int n = s.length();
        return hashFromRaw(n <= SHORT_STRING ? rawTable(s, n) : rawLong(s, n), n);
    }

    /** Strings of at most this many units take the table loop (no allocation); longer ones the intrinsic. */
    static final int SHORT_STRING = 64;

    /** The CRC32C (reflected 0x82F63B78) byte table. */
    private static final int[] CRC_TABLE = crcTable();

    private static int[] crcTable() {
        int[] t = new int[256];
        for (int i = 0; i < 256; i++) {
            int c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1) != 0 ? (c >>> 1) ^ 0x82F63B78 : c >>> 1;
            }
            t[i] = c;
        }
        return t;
    }

    /** The CRC32C register after the unit {@code u} as two little-endian bytes, from register {@code crc}. */
    public static int crcUnit(int crc, char u) {
        int[] t = CRC_TABLE;
        crc = t[(crc ^ u) & 0xFF] ^ (crc >>> 8);
        return t[(crc ^ (u >>> 8)) & 0xFF] ^ (crc >>> 8);
    }

    private static int rawTable(String s, int n) {
        int crc = 0xFFFFFFFF;
        for (int i = 0; i < n; i++) {
            crc = crcUnit(crc, s.charAt(i));
        }
        return crc;
    }

    /**
     * The raw state of a long String: java.util.zip.CRC32C (the same polynomial with the standard initial
     * value and final inversion, so the raw state is its value inverted) over a widened scratch copy.
     */
    private static int rawLong(String s, int n) {
        CRC32C crc = new CRC32C();
        byte[] buf = new byte[Math.min(2 * n, 8192)];
        int i = 0;
        while (i < n) {
            int k = 0;
            while (i < n && k < buf.length) {
                char c = s.charAt(i++);
                buf[k++] = (byte) c;
                buf[k++] = (byte) (c >>> 8);
            }
            crc.update(buf, 0, k);
        }
        return ~(int) crc.getValue();
    }

    /** CRC32C register of {@code data} from 0xFFFFFFFF, no final inversion (Bytes, definition v5). */
    static int bytesRaw(byte[] data) {
        CRC32C crc = new CRC32C();
        crc.update(data, 0, data.length);
        return ~(int) crc.getValue();
    }

    /**
     * The CRC32C register (from 0xFFFFFFFF, no final inversion) of a tensor's element bytes, each byte fed
     * once, -0 fed as +0 (definition v7; ValueHash.cpp {@code tensorHashBytes}). A bounded scratch buffer.
     */
    static int tensorRaw(ElmTensor t) {
        CRC32C crc = new CRC32C();
        int n = t.count();
        byte[] buf = new byte[Math.min(Math.max(n, 1) * ElmTensor.elemWidth(t.dtype), 4096)];
        int per = buf.length / ElmTensor.elemWidth(t.dtype);
        for (int i = 0; i < n; i += per) {
            crc.update(buf, 0, t.hashBytes(buf, i));
        }
        return ~(int) crc.getValue();
    }

    /** {@code json::floatIsInt} (JsonValue.hpp:165-171). */
    static boolean floatIsInt(double d) {
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) {
            return false;
        }
        if ((double) (long) d != d) {
            return false;
        }
        return !(d == 0.0 && 1.0 / d < 0);
    }

    // ---- the walker (struct Hasher, ValueHash.cpp) ------------------------------------------------

    static final class Hasher {
        int h = FNV_OFFSET;
        int items = MAX_ITEMS;

        void mix(int x) {
            h = (h ^ x) * FNV_PRIME;
        }

        void mix64(long x) {
            mix((int) x);
            mix((int) (x >>> 32));
        }

        void floatValue(double f) {
            h = mixFloatValue(h, f);
        }

        /**
         * {@code boxed} (ValueHash.cpp): one value at nesting {@code depth}. The leaves the walker always
         * hashes (whatever the depth and items) come first, then the aggregates.
         */
        void boxed(Object p, int depth) {
            if (p instanceof Custom c) {
                custom(c, depth);
                return;
            }
            int sh = stringHash(p);
            if (sh != 0) {
                mix(K_STRING);
                mix(sh);
                return;
            }
            if (p instanceof Long l) {
                mix(K_INT);
                mix64(l.longValue());
                return;
            }
            if (p instanceof Hashed hd) {
                mix(K_HASHED);
                mix(hd.hash);
                return;
            }
            if (p instanceof Empty) {
                mix(K_EMPTY);
                return;
            }
            if (p instanceof Boolean b) {
                mix(K_CONST);
                mix64(b.booleanValue() ? WORD_TRUE : WORD_FALSE);
                return;
            }
            otherLeaf(p, depth);
        }

        /** The rarer leaves (NullCons, Bytes, Float, Char, a zero-length String), then {@link #aggregate}. */
        private void otherLeaf(Object p, int depth) {
            if (p instanceof NullCons nc) {
                nullCons(nc, depth);
            } else if (p instanceof Double d) {
                floatValue(d.doubleValue());
            } else if (p instanceof ElmChar c) {
                mix(K_CHAR);
                mix(c.code);
            } else if (p instanceof ElmBytes bytes) {
                byte[] data = ElmBytes.toByteArray(bytes);
                mix(K_BYTES);
                mix(data.length);
                mix(bytesRaw(data));
            } else if (p instanceof ElmTensor t) {
                // Definition v7 (HEAP_099): whatever the bounds, as Bytes are.
                mix(K_TENSOR);
                mix(t.dtype);
                mix(t.rank());
                for (long d : t.dims) {
                    mix64(d);
                }
                mix(tensorRaw(t));
            } else if (p instanceof String) {
                throw eco.runtime.StrCheck.stray(p); // not an Elm value (H8 step 4)
            } else if
 (depth < MAX_DEPTH && items > 0) {
                aggregate(p, depth);
            }
        }

        private void nullCons(NullCons nc, int depth) {
            if (nc.tag > NULL_CONS_MAX || nc.tag < 0) {
                // No null-cons word holds it natively; a heap Custom with no fields.
                if (depth >= MAX_DEPTH || items <= 0) {
                    return;
                }
                mix(K_CUSTOM);
                mix(nc.tag);
                return;
            }
            if (nc.tag != 0) {
                mix(K_TAG);
                mix(nc.tag);
            }
            mix(K_CONST);
            mix64(WORD_NULL_CONS);
        }

        /** A constructor: the Json forms (at any depth), else within the bounds a Dict, a SeqDict or fields. */
        private void custom(Custom c, int depth) {
            int tag = c.tag();
            if (tag >= JSON_INT && tag <= JSON_VIEW) {
                jsonNode(c, depth);
                return;
            }
            if (depth >= MAX_DEPTH || items <= 0) {
                return;
            }
            if (tag == CTOR_DICT_NODE) {
                mix(K_DICT);
                dict(c, depth);
                return;
            }
            if (tag == CTOR_SEQDICT) {
                mix(K_SEQDICT);
                seqDict(c, depth);
                return;
            }
            mix(K_CUSTOM);
            mix(tag);
            for (int i = 0, n = c.arity(); i < n && items > 0; ++i, --items) {
                slot(c, i, depth + 1);
            }
        }

        /** The aggregates other than constructors, within the bounds (checked by the caller). */
        private void aggregate(Object p, int depth) {
            if (p instanceof Cons first) {
                list(first, depth);
            } else if (p instanceof Tuple2 t) {
                mix(K_TUPLE);
                slot(t, 0, depth + 1);
                slot(t, 1, depth + 1);
            } else if (p instanceof Record r) {
                mix(K_RECORD);
                for (int i = 0, n = r.arity(); i < n && items > 0; ++i, --items) {
                    slot(r, i, depth + 1);
                }
            } else if (p instanceof Tuple3 t) {
                mix(K_TUPLE);
                slot(t, 0, depth + 1);
                slot(t, 1, depth + 1);
                slot(t, 2, depth + 1);
            } else if (JsArrays.isArray(p)) {
                array(p, depth);
            } else {
                mix(K_OTHER);
                mix(p instanceof Closure ? TAG_CLOSURE
                        : p instanceof ElmProcess ? TAG_PROCESS
                        : p instanceof Task ? TAG_TASK : TAG_CUSTOM);
            }
        }

        /** A list: {@code kList}, the elements (one item each) read in their cells' kinds, {@code kListEnd}. */
        private void list(Cons first, int depth) {
            mix(K_LIST);
            // A ListCursor walks cells and chunk runs alike (JVM phase 6 K7): no view per element.
            for (ListCursor c = new ListCursor(first); c.more() && items > 0; c.advance()) {
                items--;
                switch (c.headKind()) {
                    case Shapes.KIND_INT -> {
                        mix(K_INT);
                        mix64(c.headLong());
                    }
                    case Shapes.KIND_FLOAT -> floatValue(c.headDouble());
                    case Shapes.KIND_CHAR -> {
                        mix(K_CHAR);
                        mix(c.headChar());
                    }
                    default -> boxed(c.head(), depth + 1);
                }
            }
            mix(K_LIST_END);
        }

        /**
         * A JsArray: kArray, then each element as {@link #boxed} hashes it, a raw Int, Float or Char element
         * read in the array's kind (the same words as its box: kInt/kFloat/kChar), so the hash does not
         * depend on the array's class.
         */
        private void array(Object p, int depth) {
            mix(K_ARRAY);
            switch (JsArrays.kind(p)) {
                case Shapes.KIND_BOXED -> {
                    Object[] a = JsArrays.objectsOf(p);
                    for (int i = 0; i < a.length && items > 0; ++i, --items) {
                        boxed(a[i], depth + 1);
                    }
                }
                case Shapes.KIND_INT -> {
                    long[] a = JsArrays.longsOf(p);
                    for (int i = 0; i < a.length && items > 0; ++i, --items) {
                        mix(K_INT);
                        mix64(a[i]);
                    }
                }
                case Shapes.KIND_FLOAT -> {
                    double[] a = JsArrays.doublesOf(p);
                    for (int i = 0; i < a.length && items > 0; ++i, --items) {
                        floatValue(a[i]);
                    }
                }
                case Shapes.KIND_CHAR -> {
                    int[] a = JsArrays.charsOf(p);
                    for (int i = 0; i < a.length && items > 0; ++i, --items) {
                        mix(K_CHAR);
                        mix(a[i]);
                    }
                }
                default -> { }
            }
        }

        /**
         * Slot {@code i} of a shape as {@link #boxed} hashes its boxed value, without boxing a typed slot
         * (an Int, Float or Char hashes the same boxed or unboxed: kInt/kFloat/kChar).
         */
        void slot(Shape s, int i, int depth) {
            switch (s.kind(i)) {
                case Shapes.KIND_INT -> {
                    mix(K_INT);
                    mix64(s.getLong(i));
                }
                case Shapes.KIND_FLOAT -> floatValue(s.getDouble(i));
                case Shapes.KIND_CHAR -> {
                    mix(K_CHAR);
                    mix(s.getChar(i));
                }
                default -> boxed(s.get(i), depth);
            }
        }

        /** The Dict entries in key order: left subtree, key, value, right subtree (ValueHash.cpp {@code dict}). */
        void dict(Object p, int depth) {
            while (items > 0 && p instanceof Custom n && n.tag() == CTOR_DICT_NODE && n.arity() == 5) {
                dict(n.get(3), depth);
                if (items <= 0) {
                    return;
                }
                items--;
                slot(n, 1, depth + 1);
                slot(n, 2, depth + 1);
                p = n.get(4);
            }
        }

        /** A SeqDict's entries in insertion order (SeqDictLayout.hpp {@code forEachSeqDictEntry}). */
        void seqDict(Custom sd, int depth) {
            forEachSeqDictEntry(sd, new SeqDictEntries(this, depth));
        }

        /** {@link #seqDict}'s visitor: the key and value slots (2, 3) of each entry while items last. */
        private static final class SeqDictEntries implements EntryVisitor {
            private final Hasher w;
            private final int depth;

            SeqDictEntries(Hasher w, int depth) {
                this.w = w;
                this.depth = depth;
            }

            @Override
            public boolean visit(Custom e) {
                if (w.items <= 0) {
                    return false;
                }
                w.items--;
                // The key and value slots hashed in their kinds: no box for an Int key or value.
                w.slot(e, 2, depth + 1);
                w.slot(e, 3, depth + 1);
                return true;
            }
        }

        interface EntryVisitor {
            /** One entry node; its key is slot 2 and its value slot 3. */
            boolean visit(Custom entry);
        }

        /** Calls {@code f} on each entry of the SeqDict {@code sd} in insertion order, until it returns false. */
        static boolean forEachSeqDictEntry(Custom sd, EntryVisitor f) {
            if (sd.arity() < 2 || !(sd.get(1) instanceof Record order)) {
                return true;
            }
            Custom array = null;
            for (int i = 0, n = order.arity(); i < n; i++) {
                if (order.kind(i) == 0 && order.get(i) instanceof Custom c) {
                    array = c;
                }
            }
            if (array == null || array.arity() < 4) {
                return true;
            }
            return entriesInTree(array.get(2), f) && entriesIn(array.get(3), f);
        }

        private static boolean entriesInTree(Object nodes, EntryVisitor f) {
            if (!JsArrays.isArray(nodes)) {
                return true;
            }
            for (Object o : JsArrays.objects(nodes)) {
                Custom node = (Custom) o;
                boolean ok = node.tag() == 0 ? entriesInTree(node.get(0), f) : entriesIn(node.get(0), f);
                if (!ok) {
                    return false;
                }
            }
            return true;
        }

        private static boolean entriesIn(Object elems, EntryVisitor f) {
            if (!JsArrays.isArray(elems)) {
                return true;
            }
            for (Object elem : JsArrays.objects(elems)) {
                if (!(elem instanceof Custom obj)) {
                    continue; // Nothing: a removed entry
                }
                if (obj.arity() == 1) {
                    obj = (Custom) obj.get(0);
                }
                if (!f.visit(obj)) {
                    return false;
                }
            }
            return true;
        }

        /** {@code jsonNode} (ValueHash.cpp): a Json.Value hashed as JSON's equality compares (definition v6). */
        void jsonNode(Object w, int depth) {
            if (w instanceof Custom v && v.tag() == JSON_VIEW) {
                // A Json.Auto view hashes like the Value it maps to, one level at a time (ValueHash.cpp).
                w = eco.kernel.elm.json.JsonValue.expandView(w);
            }
            if (!(w instanceof Custom c) || c.tag() < JSON_INT || c.tag() > JSON_OBJECT) {
                boxed(w, depth);
                return;
            }
            switch (c.tag()) {
                case JSON_INT -> {
                    mix(K_INT);
                    mix64(c.getLong(0));
                }
                case JSON_FLOAT -> {
                    double d = c.getDouble(0);
                    if (d == 0.0 || floatIsInt(d)) {
                        mix(K_INT);
                        mix64(d == 0.0 ? 0 : (long) d);
                    } else {
                        floatValue(d);
                    }
                }
                case JSON_ARRAY, JSON_ARRAY_CHUNKED -> {
                    if (depth >= MAX_DEPTH || items <= 0) {
                        return;
                    }
                    mix(K_JSON_ARRAY);
                    Object[] elems = jsonElements(c);
                    for (int i = 0; i < elems.length && items > 0; i++) {
                        --items;
                        jsonNode(elems[i], depth + 1);
                    }
                }
                default -> jsonObject(c, depth); // JSON_OBJECT
            }
        }

        private void jsonObject(Custom c, int depth) {
            if (depth >= MAX_DEPTH || items <= 0) {
                return;
            }
            Object[] keys = jsonElements(c.get(0));
            Object[] values = jsonElements(c.get(1));
            int count = 0;
            int sum = 0;
            int n = Math.min(keys.length, values.length);
            for (int i = 0; count <= JSON_OBJECT_MEMBERS_HASHED && i < n; i++) {
                ++count;
                if (count > JSON_OBJECT_MEMBERS_HASHED) {
                    break;
                }
                Hasher member = new Hasher();
                member.items = JSON_MEMBER_ITEMS;
                member.jsonNode(keys[i], depth + 1);
                member.jsonNode(values[i], depth + 1);
                sum += member.h;
            }
            mix(K_JSON_OBJECT);
            mix(count);
            items -= count;
            if (count <= JSON_OBJECT_MEMBERS_HASHED) {
                mix(sum);
            }
        }

        /** The elements of an elm/json array form: the Object[] itself, or the one held by a kArray Custom. */
        private static Object[] jsonElements(Object form) {
            if (JsArrays.isArray(form)) {
                return JsArrays.objects(form);
            }
            if (form instanceof Custom c && c.arity() > 0) {
                return jsonElements(c.get(0));
            }
            return new Object[0];
        }
    }
}
