package eco.kernel.eco;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Empty;

/**
 * eco/system's {@code SeqDictTrie.remap flat probe root} (system-kernel-cpp/src/eco-system/SeqDictTrie/
 * SeqDictTrieExports.cpp), for {@code SeqDict.map}: a copy of the hash trie {@code root} with every entry
 * replaced by the entry at its order index (the entry's field 1) in {@code flat}, a
 * {@code JsArray (Maybe (Entry k b))}. Nodes ({@code Branch} 0 / {@code Collision} 1, two fields) keep their
 * constructor and first field. Under the JVM profile tagged unions and nullable Maybe are off, so a slot is
 * always a one-field Custom ({@code Data} 0 / {@code Sub} 1) and a {@code flat} element a {@code Just}
 * Custom; the kernel still reads a bare entry or node word as native does, and builds Custom slots
 * ({@code probe}, which natively selects a tagged form, is not needed). An index outside {@code flat} or
 * with no entry ends the process with native's message and status 134 ({@code std::abort}). The recursion
 * is the trie's depth (at most 13 levels of 5 bits).
 */
public final class SeqDictTrie {
    private SeqDictTrie() {}

    /** {@code Eco_Kernel_SeqDictTrie_remap flat probe root}. */
    public static Object remap(Object flat, Object probe, Object root) {
        return node((Object[]) flat, (Custom) root);
    }

    private static Object node(Object[] flat, Custom n) {
        if (n.tag == 1) {
            // Collision: the entries in list order.
            java.util.ArrayList<Object> entries = new java.util.ArrayList<>();
            for (Object p = n.fields[1]; p instanceof Cons c; p = c.tail) {
                entries.add(newEntry(flat, (Custom) c.head));
            }
            Object list = Empty.INSTANCE;
            for (int i = entries.size() - 1; i >= 0; i--) {
                list = new Cons(entries.get(i), list);
            }
            return new Custom(n.tag, new Object[] {n.fields[0], list});
        }
        Object[] slots = (Object[]) n.fields[1];
        Object[] out = new Object[slots.length];
        for (int i = 0; i < slots.length; i++) {
            Custom w = (Custom) slots[i];
            Object target;
            boolean sub;
            if (w.fields.length == 1) {
                target = w.fields[0];
                sub = w.tag == 1;
            } else {
                target = w;
                sub = w.fields.length == 2;
            }
            out[i] = sub
                    ? new Custom(1, new Object[] {node(flat, (Custom) target)})
                    : new Custom(0, new Object[] {newEntry(flat, (Custom) target)});
        }
        return new Custom(n.tag, new Object[] {n.fields[0], out});
    }

    private static Object newEntry(Object[] flat, Custom e) {
        long idx = (Long) e.fields[1];
        if (idx < 0 || idx >= flat.length) {
            throw abort("SeqDictTrie.remap: entry index " + idx + " outside the order array\n");
        }
        Object w = flat[(int) idx];
        if (!(w instanceof Custom obj)) {
            throw abort("SeqDictTrie.remap: no new entry at index " + idx + "\n");
        }
        return obj.fields.length == 1 ? obj.fields[0] : obj;
    }

    private static Error abort(String message) {
        DebugOutput.write(message);
        throw EcoMain.terminate(134);
    }
}
