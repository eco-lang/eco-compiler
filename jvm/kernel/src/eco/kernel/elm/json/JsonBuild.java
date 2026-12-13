package eco.kernel.elm.json;

import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.Rt;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;

/**
 * Objects in JavaScript's member order, and Json.Encode's builders: ports of {@code json::arrayIndexOf} and
 * {@code json::jsMemberOrder} (runtime/src/allocator/JsonValue.hpp:236-304) and of
 * {@code finishArrayBuilder}/{@code finishObjectBuilder} (elm-kernel-cpp/src/json/JsonExports.cpp:729-844).
 */
public final class JsonBuild {
    private JsonBuild() {}

    /** The key {@code __proto__}. */
    private static final Object PROTO = EStrs.lit("__proto__");

    /** {@code json::kNoIndex}: a key that is no array index. */
    static final long NO_INDEX = -1L;

    /**
     * {@code json::arrayIndexOf}: the array index a key names, "0" to "4294967294" without leading zeros (the
     * keys a JavaScript object lists first, in numeric order), or {@link #NO_INDEX}.
     */
    static long arrayIndexOf(Object key) {
        Object k = Rt.estr(key);
        int n = EStrs.length(k);
        if (n == 0 || n > 10) {
            return NO_INDEX;
        }
        if (n > 1 && EStrs.unitAt(k, 0) == '0') {
            return NO_INDEX;
        }
        long v = 0;
        for (int i = 0; i < n; i++) {
            int c = EStrs.unitAt(k, i);
            if (c < '0' || c > '9') {
                return NO_INDEX;
            }
            v = v * 10 + (c - '0');
        }
        return v > 4294967294L ? NO_INDEX : v;
    }

    /**
     * The object of the {@code n} (key, value) pairs given in insertion order, as JavaScript builds it
     * ({@code json::jsMemberOrder}): a repeated key keeps its first position and takes its last value, and
     * array-index keys come first, ascending. Keys are Elm Strings (Empty for ""); equal texts are one key.
     */
    static Object objectOf(Object[] keys, Object[] values, int n) {
        Object[] text = new Object[n];
        long[] index = new long[n];
        boolean anyIndex = false;
        for (int i = 0; i < n; i++) {
            text[i] = Rt.estr(keys[i]); // EStr/ERope/Empty: content equals and hashCode
            index[i] = arrayIndexOf(text[i]);
            anyIndex |= index[i] != NO_INDEX;
        }
        // For each key text: its first and last pair.
        HashMap<Object, int[]> firstLast = new HashMap<>();
        boolean repeat = false;
        for (int i = 0; i < n; i++) {
            int[] fl = firstLast.get(text[i]);
            if (fl == null) {
                firstLast.put(text[i], new int[] {i, i});
            } else {
                fl[1] = i;
                repeat = true;
            }
        }
        if (!repeat && !anyIndex) {
            return JsonValue.objectForm(Arrays.copyOf(keys, n), Arrays.copyOf(values, n));
        }
        // First occurrences in insertion order; then the array-index keys moved to the front (a stable
        // partition) and sorted by index.
        ArrayList<Integer> indexed = new ArrayList<>();
        ArrayList<Integer> named = new ArrayList<>();
        for (int i = 0; i < n; i++) {
            if (firstLast.get(text[i])[0] == i) {
                (index[i] != NO_INDEX ? indexed : named).add(i);
            }
        }
        indexed.sort((p, q) -> Long.compare(index[p], index[q]));
        int m = indexed.size() + named.size();
        Object[] k = new Object[m];
        Object[] v = new Object[m];
        int j = 0;
        for (ArrayList<Integer> part : java.util.List.of(indexed, named)) {
            for (int i : part) {
                k[j] = keys[i];
                v[j] = values[firstLast.get(text[i])[1]];
                j++;
            }
        }
        return JsonValue.objectForm(k, v);
    }

    /**
     * {@code finishArrayBuilder}: the array Value of the builder {@code b}, a chain of
     * {@code kEncArrayCell}s, newest first, ending in {@code kEncArrayEnd}.
     */
    public static Object finishArray(Object b) {
        ArrayList<Object> s = new ArrayList<>();
        for (Object p = b; p instanceof Custom c && c.tag() == JsonValue.K_ENC_ARRAY_CELL; p = c.get(1)) {
            s.add(c.get(0));
        }
        int n = s.size();
        Object[] out = new Object[n];
        for (int i = 0; i < n; i++) {
            out[i] = s.get(n - 1 - i);
        }
        return JsonValue.arrayForm(n == 0 ? JsonValue.NO_ELEMENTS : out);
    }

    /**
     * {@code finishObjectBuilder}: the object Value of the builder {@code b} (a chain of
     * {@code kEncObjectCell}s, newest first, ending in {@code kEncObjectEnd}) in JavaScript's member order.
     * A {@code __proto__} field is dropped, as elm/json's {@code object[key] = value} assigns it to the
     * object's prototype in JavaScript (the parser keeps one, as JSON.parse does).
     */
    public static Object finishObject(Object b) {
        ArrayList<Object> ks = new ArrayList<>();
        ArrayList<Object> vs = new ArrayList<>();
        for (Object p = b; p instanceof Custom c && c.tag() == JsonValue.K_ENC_OBJECT_CELL; p = c.get(2)) {
            if (JsonValue.strEq(PROTO, c.get(0))) {
                continue;
            }
            ks.add(c.get(0));
            vs.add(c.get(1));
        }
        int n = ks.size();
        Object[] keys = new Object[n];
        Object[] values = new Object[n];
        for (int i = 0; i < n; i++) {
            keys[i] = ks.get(n - 1 - i);
            values[i] = vs.get(n - 1 - i);
        }
        return objectOf(keys, values, n);
    }
}
