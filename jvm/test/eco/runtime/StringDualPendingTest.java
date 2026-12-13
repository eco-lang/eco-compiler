package eco.runtime;

import eco.kernel.eco.ValueHash;
import runtime.support.T;

/**
 * The step-A check that needs ValueHash.stringHash to accept EStr/ERope (C++-lane owner): the value
 * hash of a String in every form equals its Java text's, also nested in a tuple, list and Custom.
 */
public final class StringDualPendingTest {
    private StringDualPendingTest() {}

    public static void main(String[] args) {
        T t = T.start("StringDualPendingTest");
        StringDualTest.t = t;
        for (String a : StringDualTest.PAIR) {
            StringDualTest.check("ValueHash.hash", in -> ValueHash.hash(in[0]), a);
            StringDualTest.check("ValueHash.hash nested", in -> ValueHash.hash(
                    Shapes.tuple2(StringDualTest.list(in[0]), Shapes.custom(1, new Object[] {in[0]}))), a);
        }
        for (String s : StringDualTest.TEXTS) {
            StringDualTest.check("ValueHash.hash", in -> ValueHash.hash(in[0]), s);
        }
        t.done();
    }
}
