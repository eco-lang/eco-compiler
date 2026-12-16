package kernel;

import eco.kernel.system.FNV;
import eco.kernel.elm.JsArray;
import eco.runtime.Closure;
import eco.runtime.ElmChar;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.HashSet;
import java.util.Set;
import java.util.SplittableRandom;
import java.util.TreeSet;
import kernel.support.KT;
import kernel.support.TypedFn;

/**
 * Kernel twins (design_docs/jvm-backend/closures-and-calls.md §14, sub-plan 07): every twin of the kernel classes
 * gives, on shared inputs, the unboxed result of its original applied to the boxed inputs, and every
 * public static method named like a twin ({@code m$<P>_<R>}) in those classes is exercised here.
 */
public final class KernelTwinsTest {
    private KernelTwinsTest() {}

    private static KT t;
    private static final Set<String> TESTED = new HashSet<>();

    private static void tested(Class<?> c, String name) {
        TESTED.add(c.getName() + "." + name);
    }

    public static void main(String[] args) {
        t = KT.start("KernelTwinsTest");
        SplittableRandom rnd = new SplittableRandom(4);

        // --- FNV.hash / FNV.value ----------------------------------------------------------------
        long[] ls = {0, 1, -1, 127, 128, -128, -129, Long.MAX_VALUE, Long.MIN_VALUE, 1L << 32, 0xFFFFFFFFL};
        for (int k = 0; k < 2000 + ls.length; k++) {
            long v = k < ls.length ? ls[k] : rnd.nextLong();
            t.eq("FNV.hash$J_J " + v, FNV.hash(Long.valueOf(v)), FNV.hash$J_J(v));
            t.eq("FNV.value$O_J " + v, v, FNV.value$O_J(FNV.hashed_Int(v)));
        }
        double[] ds = {0.0, -0.0, 1.5, -2.25, Double.NaN, Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY,
                Double.MIN_VALUE, Double.MAX_VALUE, 1e300, Double.longBitsToDouble(0x7ff8000000000123L)};
        for (int k = 0; k < 2000 + ds.length; k++) {
            double v = k < ds.length ? ds[k] : Double.longBitsToDouble(rnd.nextLong());
            t.eq("FNV.hash$D_J " + v, FNV.hash(Double.valueOf(v)), FNV.hash$D_J(v));
            t.eq("FNV.value$O_D " + v, Double.doubleToRawLongBits((Double) FNV.value(FNV.hashed_Float(v))),
                    Double.doubleToRawLongBits(FNV.value$O_D(FNV.hashed_Float(v))));
        }
        for (int c = 0; c <= 0x10FFFF; c += (c < 0x10000 ? 1 : 97)) {
            if (FNV.hash(ElmChar.of(c)) != FNV.hash$C_J(c)) {
                t.eq("FNV.hash$C_J " + c, FNV.hash(ElmChar.of(c)), FNV.hash$C_J(c));
            }
            if (c % 1024 == 0) {
                t.eq("FNV.value$O_C " + c, c, FNV.value$O_C(FNV.hashed_Char(c)));
            }
        }
        t.eq("FNV.hash$C_J max", FNV.hash(ElmChar.of(0x10FFFF)), FNV.hash$C_J(0x10FFFF));
        for (String n : new String[] {"hash$J_J", "hash$D_J", "hash$C_J", "value$O_J", "value$O_D", "value$O_C"}) {
            tested(FNV.class, n);
        }

        // --- String.foldl / foldr ------------------------------------------------------------------
        Object[] strs = {KT.NIL, KT.s("a"), KT.s("hello, world"), KT.s("😀x􏿿y"),
                KT.s("lone \uD800 high, lone \uDC00 low")};
        Closure.Fn2 intStep = (c, acc) -> KT.l(acc) * 1_000_003L + ((ElmChar) c).code;
        Closure.Fn2 floatStep = (c, acc) -> (Double) acc * 0.5 + ((ElmChar) c).code;
        Closure.Fn2 charStep = (c, acc) -> ((ElmChar) c).code > ((ElmChar) acc).code ? c : acc;
        for (Object s : strs) {
            for (long acc : new long[] {0, -7, Long.MAX_VALUE}) {
                Closure typed = TypedFn.of2("CJ_J", intStep);
                Closure boxed = Closure.ofFn2(intStep);
                t.eq("String.foldl$OJO_J", KT.l(eco.kernel.elm.String.foldl(boxed, acc, s)),
                        eco.kernel.elm.String.foldl$OJO_J(typed, acc, s));
                t.eq("String.foldr$OJO_J", KT.l(eco.kernel.elm.String.foldr(boxed, acc, s)),
                        eco.kernel.elm.String.foldr$OJO_J(typed, acc, s));
                t.eq("String.foldl$OJO_J (boxed callback)", KT.l(eco.kernel.elm.String.foldl(boxed, acc, s)),
                        eco.kernel.elm.String.foldl$OJO_J(boxed, acc, s));
            }
            for (double acc : new double[] {0.0, -0.0, Double.NaN, 3.5}) {
                Closure typed = TypedFn.of2("CD_D", floatStep);
                Closure boxed = Closure.ofFn2(floatStep);
                t.eq("String.foldl$ODO_D", eco.kernel.elm.String.foldl(boxed, acc, s),
                        eco.kernel.elm.String.foldl$ODO_D(typed, acc, s));
                t.eq("String.foldr$ODO_D", eco.kernel.elm.String.foldr(boxed, acc, s),
                        eco.kernel.elm.String.foldr$ODO_D(typed, acc, s));
            }
            for (int acc : new int[] {0, 'm', 0x10FFFF}) {
                Closure typed = TypedFn.of2("CC_C", charStep);
                Closure boxed = Closure.ofFn2(charStep);
                t.eq("String.foldl$OCO_C", ((ElmChar) eco.kernel.elm.String.foldl(boxed, ElmChar.of(acc), s)).code,
                        eco.kernel.elm.String.foldl$OCO_C(typed, acc, s));
                t.eq("String.foldr$OCO_C", ((ElmChar) eco.kernel.elm.String.foldr(boxed, ElmChar.of(acc), s)).code,
                        eco.kernel.elm.String.foldr$OCO_C(typed, acc, s));
            }
        }
        for (String n : new String[] {"foldl$OJO_J", "foldl$ODO_D", "foldl$OCO_C", "foldr$OJO_J", "foldr$ODO_D", "foldr$OCO_C"}) {
            tested(eco.kernel.elm.String.class, n);
        }

        // --- JsArray.foldl / foldr / unsafeGet_Int -------------------------------------------------------
        Object longs = JsArray.initialize_Int_Int(50, -25, Closure.ofFn1(i -> KT.l(i) * KT.l(i) - 7));
        Object doubles = JsArray.initialize_Int_Float(50, -25, Closure.ofFn1(i -> KT.l(i) / 3.0));
        Object chars = JsArray.initialize_Int_Char(50, 0x1F5F0, Closure.ofFn1(i -> ElmChar.of((int) KT.l(i))));
        Object objs = JsArray.initialize(KT.i(5), KT.i(0), Closure.ofFn1(i -> KT.s("s" + KT.l(i))));
        Object[] arrays = {longs, doubles, chars, objs, JsArray.empty()};
        Closure.Fn2 any2j = (x, acc) -> KT.l(acc) * 31 + KT.show(x).hashCode();
        Closure.Fn2 any2d = (x, acc) -> (Double) acc / 2 + KT.show(x).hashCode();
        Closure.Fn2 any2c = (x, acc) -> ElmChar.of((((ElmChar) acc).code + KT.show(x).hashCode()) & 0xFFFF);
        for (Object a : arrays) {
            Closure bj = Closure.ofFn2(any2j);
            Closure bd = Closure.ofFn2(any2d);
            Closure bc = Closure.ofFn2(any2c);
            t.eq("JsArray.foldl$OJO_J", KT.l(JsArray.foldl(bj, KT.i(11), a)), JsArray.foldl$OJO_J(bj, 11, a));
            t.eq("JsArray.foldr$OJO_J", KT.l(JsArray.foldr(bj, KT.i(11), a)), JsArray.foldr$OJO_J(bj, 11, a));
            t.eq("JsArray.foldl$ODO_D", JsArray.foldl(bd, KT.f(1.5), a), JsArray.foldl$ODO_D(bd, 1.5, a));
            t.eq("JsArray.foldr$ODO_D", JsArray.foldr(bd, KT.f(1.5), a), JsArray.foldr$ODO_D(bd, 1.5, a));
            t.eq("JsArray.foldl$OCO_C", ((ElmChar) JsArray.foldl(bc, ElmChar.of('a'), a)).code, JsArray.foldl$OCO_C(bc, 'a', a));
            t.eq("JsArray.foldr$OCO_C", ((ElmChar) JsArray.foldr(bc, ElmChar.of('a'), a)).code, JsArray.foldr$OCO_C(bc, 'a', a));
        }
        for (String n : new String[] {"foldl$OJO_J", "foldl$ODO_D", "foldl$OCO_C", "foldr$OJO_J", "foldr$ODO_D", "foldr$OCO_C"}) {
            tested(JsArray.class, n);
        }
        for (int i = 0; i < 50; i++) {
            t.eq("JsArray.unsafeGet_Int$JO_J " + i, KT.l(JsArray.unsafeGet_Int(i, longs)), JsArray.unsafeGet_Int$JO_J(i, longs));
            t.eq("JsArray.unsafeGet_Int$JO_D " + i, JsArray.unsafeGet_Int(i, doubles), JsArray.unsafeGet_Int$JO_D(i, doubles));
            t.eq("JsArray.unsafeGet_Int$JO_C " + i, ((ElmChar) JsArray.unsafeGet_Int(i, chars)).code,
                    JsArray.unsafeGet_Int$JO_C(i, chars));
        }
        for (long bad : new long[] {-1, 50, 1L << 32, Long.MIN_VALUE}) {
            t.throwsA("JsArray.unsafeGet_Int " + bad, ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int(bad, longs));
            t.throwsA("JsArray.unsafeGet_Int$JO_J " + bad, ArrayIndexOutOfBoundsException.class,
                    () -> JsArray.unsafeGet_Int$JO_J(bad, longs));
            t.throwsA("JsArray.unsafeGet_Int$JO_D " + bad, ArrayIndexOutOfBoundsException.class,
                    () -> JsArray.unsafeGet_Int$JO_D(bad, doubles));
            t.throwsA("JsArray.unsafeGet_Int$JO_C " + bad, ArrayIndexOutOfBoundsException.class,
                    () -> JsArray.unsafeGet_Int$JO_C(bad, chars));
        }
        for (String n : new String[] {"unsafeGet_Int$JO_J", "unsafeGet_Int$JO_D", "unsafeGet_Int$JO_C"}) {
            tested(JsArray.class, n);
        }

        // --- Every twin of these classes is covered -------------------------------------------------
        TreeSet<String> missing = new TreeSet<>();
        for (Class<?> c : new Class<?>[] {FNV.class, eco.kernel.elm.String.class, JsArray.class}) {
            for (Method m : c.getDeclaredMethods()) {
                int mod = m.getModifiers();
                if (Modifier.isPublic(mod) && Modifier.isStatic(mod) && m.getName().matches(".+\\$[OJDC]*_[OJDC]")
                        && !TESTED.contains(c.getName() + "." + m.getName())) {
                    missing.add(c.getName() + "." + m.getName());
                }
            }
        }
        t.eq("twins without a comparison", "[]", missing.toString());
        t.done();
    }
}
