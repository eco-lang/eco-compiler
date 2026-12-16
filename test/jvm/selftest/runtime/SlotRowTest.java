package runtime;

import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;
import eco.runtime.Structural;

/**
 * Shapes.record/custom/tuple(SlotRow) (phase 4 sub-plan 08): a value built from slots in their kinds is
 * the same class, layout and value as the boxed factory's, for every small layout and the tuples.
 */
public final class SlotRowTest {
    private static int checks;
    private static int failures;

    private static void ok(String what, boolean cond) {
        checks++;
        if (!cond) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }

    private static Object sample(char letter, int i) {
        return switch (letter) {
            case 'J' -> Long.valueOf(1000L + i);
            case 'D' -> Double.valueOf(0.5 + i);
            case 'C' -> ElmChar.of(0x1F600 + i);
            default -> i % 2 == 0 ? eco.runtime.EStrs.fromJava("s" + i) : Empty.INSTANCE;
        };
    }

    private static SlotRow row(String letters) {
        SlotRow r = new SlotRow(letters.length());
        for (int i = 0; i < letters.length(); i++) {
            Object v = sample(letters.charAt(i), i);
            switch (letters.charAt(i)) {
                case 'J' -> r.setJ(i, (Long) v);
                case 'D' -> r.setD(i, (Double) v);
                case 'C' -> r.setC(i, ((ElmChar) v).code);
                default -> r.set(i, v);
            }
        }
        return r;
    }

    private static Object[] boxed(String letters) {
        Object[] a = new Object[letters.length()];
        for (int i = 0; i < a.length; i++) {
            a[i] = sample(letters.charAt(i), i);
        }
        return a;
    }

    private static void all(String prefix, int n) {
        if (prefix.length() == n) {
            String l = prefix;
            Object r1 = Shapes.record(row(l));
            Object r2 = Shapes.record(boxed(l));
            ok("record " + l + " class", r1.getClass() == r2.getClass());
            ok("record " + l + " equal", Structural.equal(r1, r2));
            Object c1 = Shapes.custom(3, row(l));
            Object c2 = Shapes.custom(3, boxed(l));
            ok("custom " + l + " class", c1.getClass() == c2.getClass());
            ok("custom " + l + " equal", Structural.equal(c1, c2));
            if (n == 2 || n == 3) {
                Object t1 = Shapes.tuple(row(l));
                Object b[] = boxed(l);
                Object t2 = n == 2 ? Shapes.tuple2(b[0], b[1]) : Shapes.tuple3(b[0], b[1], b[2]);
                ok("tuple " + l + " class", t1.getClass() == t2.getClass());
                ok("tuple " + l + " equal", Structural.equal(t1, t2));
            }
            return;
        }
        for (char c : "OJDC".toCharArray()) {
            all(prefix + c, n);
        }
    }

    public static void main(String[] args) {
        for (int n = 1; n <= 3; n++) {
            all("", n);
        }
        ok("empty record", Shapes.record(new SlotRow(0)) == Empty.INSTANCE);
        System.out.println("SlotRowTest: " + checks + " checks, " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
