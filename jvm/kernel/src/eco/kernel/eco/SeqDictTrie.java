package eco.kernel.eco;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.Shapes;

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
        return node(JsArrays.objects(flat), (Custom) root);
    }

    private static Object node(Object[] flat, Custom n) {
        if (n.tag() == 1) {
            // Collision: the entries in list order.
            java.util.ArrayList<Object> entries = new java.util.ArrayList<>();
            for (Object p = n.get(1); p instanceof Cons c; p = c.tail()) {
                entries.add(newEntry(flat, (Custom) c.head()));
            }
            Object list = Empty.INSTANCE;
            for (int i = entries.size() - 1; i >= 0; i--) {
                list = Shapes.cons(entries.get(i), list);
            }
            return Shapes.customOfSlotAnd(n.tag(), n, 0, list);
        }
        Object[] slots = JsArrays.objects(n.get(1));
        Object[] out = new Object[slots.length];
        for (int i = 0; i < slots.length; i++) {
            Custom w = (Custom) slots[i];
            Object target;
            boolean sub;
            if (w.arity() == 1) {
                target = w.get(0);
                sub = w.tag() == 1;
            } else {
                target = w;
                sub = w.arity() == 2;
            }
            out[i] = sub
                    ? Shapes.custom(1, node(flat, (Custom) target))
                    : Shapes.custom(0, newEntry(flat, (Custom) target));
        }
        return Shapes.customOfSlotAnd(n.tag(), n, 0, JsArrays.ofObjects(out));
    }

    private static Object newEntry(Object[] flat, Custom e) {
        long idx = e.getLong(1);
        if (idx < 0 || idx >= flat.length) {
            throw abort("SeqDictTrie.remap: entry index " + idx + " outside the order array\n");
        }
        Object w = flat[(int) idx];
        if (!(w instanceof Custom obj)) {
            throw abort("SeqDictTrie.remap: no new entry at index " + idx + "\n");
        }
        return obj.arity() == 1 ? obj.get(0) : obj;
    }

    private static Error abort(String message) {
        DebugOutput.write(message);
        throw EcoMain.terminate(134);
    }
}
