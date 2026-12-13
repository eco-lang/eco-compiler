package eco.runtime;

import kernel.support.KT;

/**
 * The typed views of the array templates (JsArrays.longsOf/doublesOf/charsOf/objectsOf, JVM phase 5 H11;
 * EcoToJvmArray.cpp) and JsArrays.templateSize: an array of the view's class is itself, any zero-length
 * array (the shared empty JsArray is an Object[]) is the empty array of the view's class, a non-empty
 * array of another class is a ClassCastException (a kind mismatch is never read as empty), and a size at
 * most 0 initializes nothing.
 */
public final class JsArraysViewTest {
    private JsArraysViewTest() {}

    public static void main(String[] args) {
        KT t = KT.start("JsArraysViewTest");
        Object ints = KT.arr(KT.i(1), KT.i(2));
        Object floats = KT.arr(KT.f(1.5));
        Object chars = KT.arr(KT.c('x'));
        Object boxed = KT.arr(KT.s("a"), KT.s("b"));
        Object empty = JsArrays.empty();
        t.ok("longsOf of an Int array is the array", JsArrays.longsOf(ints) == ints);
        t.ok("doublesOf of a Float array", JsArrays.doublesOf(floats) == floats);
        t.ok("charsOf of a Char array", JsArrays.charsOf(chars) == chars);
        t.ok("objectsOf of a boxed array", JsArrays.objectsOf(boxed) == boxed);
        t.eq("longsOf of the shared empty array", 0, JsArrays.longsOf(empty).length);
        t.eq("doublesOf of the shared empty array", 0, JsArrays.doublesOf(empty).length);
        t.eq("charsOf of the shared empty array", 0, JsArrays.charsOf(empty).length);
        t.ok("objectsOf of the shared empty array", JsArrays.objectsOf(empty) == empty);
        t.eq("objectsOf of a zero-length long[]", 0, JsArrays.objectsOf(new long[0]).length);
        t.throwsA("longsOf of a boxed array", ClassCastException.class, () -> JsArrays.longsOf(boxed));
        t.throwsA("doublesOf of an Int array", ClassCastException.class, () -> JsArrays.doublesOf(ints));
        t.throwsA("charsOf of a Float array", ClassCastException.class, () -> JsArrays.charsOf(floats));
        t.throwsA("objectsOf of a Char array", ClassCastException.class, () -> JsArrays.objectsOf(chars));
        t.throwsA("longsOf of a non-array", IllegalArgumentException.class, () -> JsArrays.longsOf("x"));
        t.eq("templateSize of a negative size", 0, JsArrays.templateSize(-3));
        t.eq("templateSize of 0", 0, JsArrays.templateSize(0));
        t.eq("templateSize of 32", 32, JsArrays.templateSize(32));
        t.throwsA("templateSize beyond an int", ArithmeticException.class, () -> JsArrays.templateSize(1L << 40));
        t.ok("ofLongs of none is the shared empty array", JsArrays.ofLongs(new long[0]) == empty);
        t.done();
    }
}
