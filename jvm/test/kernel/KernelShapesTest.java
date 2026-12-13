package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Bytes;
import eco.kernel.elm.Json;
import eco.kernel.elm.Parser;
import eco.kernel.elm.Regex;
import eco.kernel.elm.Time;
import eco.kernel.elm.bytes.Reads;
import eco.kernel.elm.json.JsonParser;
import eco.kernel.elm.json.JsonValue;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.LongDeque;
import eco.runtime.LongLongMap;
import eco.runtime.LongMap;
import eco.runtime.LongSet;
import eco.runtime.NullCons;
import eco.runtime.Printer;
import eco.runtime.Rt;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.TypeTable;
import eco.runtime.shape.Families;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Random;
import kernel.support.BytesBuild;
import kernel.support.KT;

/**
 * Kernel-built values without boxes (JVM phase 4, sub-plan 05): every migrated construction site
 * builds the value it built before (same layout key, same print, structurally equal to the boxed
 * build), now through the typed factories; Debug.log's typed entry prints exactly what the boxed one
 * prints for every type word; the primitive-keyed tables behave as the java.util collections they
 * replace, iteration order included.
 */
public final class KernelShapesTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private KernelShapesTest() {}

    static KT t;

    /** {@code v} has layout {@code key}, prints {@code want}, and equals the varargs build {@code boxed}. */
    static void same(String what, String key, String want, Object v, Object boxed) {
        // want documents the value; the check compares with the boxed build's print
        assert want != null;
        t.eq(what + ": layout", key, Shapes.layoutKeyOf(v));
        t.eq(what + ": print", Printer.toStringUntyped(boxed), Printer.toStringUntyped(v));
        t.ok(what + ": equal to the boxed build", Structural.equal(v, boxed) && Structural.equal(boxed, v)
                && Shapes.layoutKeyOf(boxed).equals(key));
    }

    public static void main(String[] args) throws Throwable {
        t = KT.start("KernelShapesTest");
        bytes();
        json();
        textKernels();
        dbg();
        tables();
        t.done();
    }

    // --- Bytes ------------------------------------------------------------------------------------------

    static void bytes() {
        Object le = NullCons.of(0);
        Object buf = Bytes.encode(BytesBuild.seq(BytesBuild.u8(200), BytesBuild.i16(le, -2), BytesBuild.f64(le, 2.5),
                BytesBuild.f32(le, -0.5), BytesBuild.string("héllo")));
        same("read u8", "T2:JJ", "(1,200)", Reads.u8(buf, 0), Shapes.tuple2(i(1), i(200)));
        same("read i8", "T2:JJ", "(1,-56)", Reads.i8(buf, 0), Shapes.tuple2(i(1), i(-56)));
        same("read i16", "T2:JJ", "(3,-2)", Reads.i16(Boolean.TRUE, buf, 1), Shapes.tuple2(i(3), i(-2)));
        same("read u16", "T2:JJ", "(3,65534)", Reads.u16(Boolean.TRUE, buf, 1), Shapes.tuple2(i(3), i(65534)));
        same("read f64", "T2:JD", "(11,2.5)", Reads.f64(Boolean.TRUE, buf, 3), Shapes.tuple2(i(11), f(2.5)));
        same("read f32", "T2:JD", "(15,-0.5)", Reads.f32(Boolean.TRUE, buf, 11), Shapes.tuple2(i(15), f(-0.5)));
        same("read string", "T2:JO", "(21,\"héllo\")", Reads.string(6, buf, 15), Shapes.tuple2(i(21), s("héllo")));
        same("read empty string", "T2:JO", "(-4,\"\")", Reads.string(0, buf, -4), Shapes.tuple2(i(-4), Empty.INSTANCE));
        same("read bytes", "T2:JO", "(3,<2 bytes>)", Reads.bytes(2, buf, 1), Shapes.tuple2(i(3), ((eco.runtime.Tuple2) Reads.bytes(2, buf, 1)).get(1)));

        // Encoder nodes: the constructors the Elm Encoder type has, typed.
        same("write_i8", "C:J", "I8 -3", Bytes.write_i8(-3), Shapes.custom(0, i(-3)));
        same("write_u32", "C:OJ", "U32 BE 7", Bytes.write_u32(NullCons.of(1), 7), Shapes.custom(5, NullCons.of(1), i(7)));
        same("write_f64", "C:OD", "F64 LE 1.5", Bytes.write_f64(le, 1.5), Shapes.custom(7, le, f(1.5)));
        same("write_string", "C:JO", "Utf8 2 \"é\"", Bytes.write_string(s("é")), Shapes.custom(9, i(2), s("é")));
        Object enc = Bytes.encode(BytesBuild.seq(Bytes.write_i8(-3), Bytes.write_u32(NullCons.of(1), 7),
                Bytes.write_f64(le, 1.5), Bytes.write_string(s("é"))));
        Object enc2 = Bytes.encode(BytesBuild.seq(BytesBuild.i8(-3), BytesBuild.u32(NullCons.of(1), 7),
                BytesBuild.f64(le, 1.5), BytesBuild.string("é")));
        t.ok("typed encoder nodes encode as the boxed ones", Bytes.width(enc) == 15 && Structural.equal(enc, enc2));

        // Bytes.decode: Just the decoded value, of the value's kind.
        Object decoded = Bytes.decode(fn2((b, o) -> Reads.u8(b, (Long) o)), buf);
        same("decode Just Int", "C:J", "Just 200", decoded, Shapes.custom(0, i(200)));
        Object decodedF = Bytes.decode(fn2((b, o) -> Reads.f64(Boolean.TRUE, b, 3)), buf);
        same("decode Just Float", "C:D", "Just 2.5", decodedF, Shapes.custom(0, f(2.5)));
        Object decodedS = Bytes.decode(fn2((b, o) -> Reads.string(6, b, 15)), buf);
        same("decode Just String", "C:O", "Just \"héllo\"", decodedS, Shapes.custom(0, s("héllo")));
    }

    // --- Json --------------------------------------------------------------------------------------------

    static Object parse(String text) {
        return JsonParser.parse(es(text)).value();
    }

    static void json() {
        Object n = JsonValue.makeInt(-5);
        t.eq("makeInt layout and tag", "C:J", Shapes.layoutKeyOf(n));
        t.eq("makeInt tag", JsonValue.K_INT, ((Custom) n).tag());
        t.eq("intOf", -5L, JsonValue.intOf(n));
        Object x = JsonValue.makeFloat(0.25);
        t.eq("makeFloat layout", "C:D", Shapes.layoutKeyOf(x));
        t.eq("makeFloat tag", JsonValue.K_FLOAT, ((Custom) x).tag());
        t.same("makeFloat NaN is null", JsonValue.NULL, JsonValue.makeFloat(Double.NaN));
        t.ok("Int and Float Values equal mathematically", JsonValue.equal(JsonValue.makeInt(2), JsonValue.makeFloat(2.0))
                && !JsonValue.equal(JsonValue.makeInt(2), JsonValue.makeFloat(2.5)));
        t.ok("typed Json Int equals the boxed form", JsonValue.equal(n, Shapes.custom(JsonValue.K_INT, new Object[] {i(-5)}))
                && Structural.equal(n, Shapes.custom(JsonValue.K_INT, new Object[] {i(-5)})));
        t.eq("html JsonRead.number of an Int Value", -5.0, eco.kernel.elm.html.JsonRead.number(n));
        t.eq("html JsonRead.number of a Float Value", 0.25, eco.kernel.elm.html.JsonRead.number(x));
        t.eq("encode", "[1,2.5,-3]", Rt.str(Json.encode(0, parse("[1, 2.5, -3]"))));

        Object v = parse("{\"a\": 1, \"b\": [3, 4, 5], \"c\": 2.5, \"d\": null, \"e\": {\"x\": 7, \"y\": 8}}");
        same("decode int", "C:J", "Ok 1", Json.run(Json.decodeField(s("a"), Json.decodeInt()), v), Shapes.custom(0, i(1)));
        same("decode float of an Int", "C:D", "Ok 1", Json.run(Json.decodeField(s("a"), Json.decodeFloat()), v),
                Shapes.custom(0, f(1.0)));
        same("decode float", "C:D", "Ok 2.5", Json.run(Json.decodeField(s("c"), Json.decodeFloat()), v),
                Shapes.custom(0, f(2.5)));
        same("decode list of ints", "C:O", "Ok [3,4,5]", Json.run(Json.decodeField(s("b"), Json.decodeList(Json.decodeInt())), v),
                Shapes.custom(0, list(i(3), i(4), i(5))));
        Object l = ((Custom) Json.run(Json.decodeField(s("b"), Json.decodeList(Json.decodeInt())), v)).get(0);
        t.eq("decoded list cells are Int cells", "L:J", Shapes.layoutKeyOf(l));
        same("decode keyValuePairs of ints", "C:O", "Ok [(\"x\",7),(\"y\",8)]",
                Json.run(Json.decodeField(s("e"), Json.decodeKeyValuePairs(Json.decodeInt())), v),
                Shapes.custom(0, list(Shapes.tuple2(s("x"), i(7)), Shapes.tuple2(s("y"), i(8)))));
        Object kv = ((eco.runtime.Cons) ((Custom) Json.run(Json.decodeField(s("e"),
                Json.decodeKeyValuePairs(Json.decodeInt())), v)).get(0)).head();
        t.eq("keyValuePairs pair is typed", "T2:OJ", Shapes.layoutKeyOf(kv));
        same("decode index", "C:J", "Ok 4", Json.run(Json.decodeField(s("b"), Json.decodeIndex(1, Json.decodeInt())), v),
                Shapes.custom(0, i(4)));
        Custom indexErr = (Custom) ((Custom) Json.run(Json.decodeIndex(7, Json.decodeString()),
                parse("[0,1,2,3,4,5,6,7]"))).get(0);
        t.ok("decode index error: Index 7 (C:JO)", Shapes.layoutKeyOf(indexErr).equals("C:JO") && indexErr.tag() == 1
                && indexErr.getLong(0) == 7);
        same("succeed_Int", "C:J", "Ok 42", Json.run(Json.succeed_Int(42), v), Shapes.custom(0, i(42)));
        same("succeed_Float", "C:D", "Ok -1.5", Json.run(Json.succeed_Float(-1.5), v), Shapes.custom(0, f(-1.5)));
        same("succeed_Char", "C:C", "Ok 'q'", Json.run(Json.succeed_Char('q'), v), Shapes.custom(0, c('q')));
        same("null_Int", "C:J", "Ok 9", Json.run(Json.decodeField(s("d"), Json.decodeNull_Int(9)), v), Shapes.custom(0, i(9)));
        same("null_Float", "C:D", "Ok 0.5", Json.run(Json.decodeField(s("d"), Json.decodeNull_Float(0.5)), v),
                Shapes.custom(0, f(0.5)));
        same("decoder node of succeed_Int", "C:J", Printer.toStringUntyped(Json.succeed(i(42))), Json.succeed_Int(42),
                Json.succeed(i(42)));
        same("decoder node of index", "C:JO", Printer.toStringUntyped(Json.decodeIndex(2, Json.decodeInt())),
                Json.decodeIndex(2, Json.decodeInt()), Shapes.custom(8, i(2), Json.decodeInt()));
        Object arr = ((Custom) Json.run(Json.decodeArray(Json.decodeInt()), parse("[1,2]"))).get(0);
        t.eq("decoded Array layout", "C:JJOO", Shapes.layoutKeyOf(arr));
        t.ok("decoded Array fields", ((Custom) arr).getLong(0) == 2 && ((Custom) arr).getLong(1) == 5);
    }

    // --- String, Parser, Regex, Time, Http ---------------------------------------------------------------

    static void textKernels() throws ReflectiveOperationException {
        same("uncons", "C:O", "Just ('h',\"i\")", eco.kernel.elm.String.uncons(s("hi")),
                Shapes.custom(0, Shapes.tuple2(c('h'), s("i"))));
        t.eq("uncons pair", "T2:CO", Shapes.layoutKeyOf(((Custom) eco.kernel.elm.String.uncons(s("😀!"))).get(0)));
        same("toInt", "C:J", "Just -12", eco.kernel.elm.String.toInt(s("-12")), Shapes.custom(0, i(-12)));
        same("toFloat", "C:D", "Just 0.5", eco.kernel.elm.String.toFloat(s(".5")), Shapes.custom(0, f(0.5)));
        same("indexes", "L:J", "[0,2,4]", eco.kernel.elm.String.indexes(s("a"), s("abacad")), ints(0, 2, 4));
        t.same("indexes of nothing", Empty.INSTANCE, eco.kernel.elm.String.indexes(s("z"), s("abc")));
        Object many = eco.kernel.elm.String.indexes(s("x"), s("x".repeat(40)));
        t.eq("indexes past the first buffer", 40L, eco.runtime.ListOps.length(many));

        same("List.concat keeps Int cells", "L:J", "[1,2,3]", eco.kernel.elm.List.concat(list(ints(1), NIL, ints(2, 3))),
                ints(1, 2, 3));
        same("List.take keeps Char cells", "L:C", "['a','b']", eco.kernel.elm.List.take(2, list(c('a'), c('b'), c('c'))),
                list(c('a'), c('b')));
        t.same("List.take 0", Empty.INSTANCE, eco.kernel.elm.List.take(0, ints(1)));

        same("isSubString", "T3:JJJ", "(3,1,4)", Parser.isSubString(s("abc"), 0, 1, 1, s("abcd")),
                Shapes.tuple3(i(3), i(1), i(4)));
        same("consumeBase", "T2:JJ", "(2,10)", Parser.consumeBase(8, 0, s("12")), Shapes.tuple2(i(2), i(10)));
        same("consumeBase16", "T2:JJ", "(2,255)", Parser.consumeBase16(0, s("ff")), Shapes.tuple2(i(2), i(255)));
        same("findSubString", "T3:JJJ", "(2,1,4)", Parser.findSubString(s("c"), 0, 1, 1, s("abc")),
                Shapes.tuple3(i(2), i(1), i(4)));

        Object re = ((Custom) Regex.fromStringWith(Shapes.record(Boolean.FALSE, Boolean.FALSE), s("b+"))).get(0);
        t.eq("Regex value layout", "C:JJJ", Shapes.layoutKeyOf(re));
        Object found = Regex.findAtMost(Regex.infinity(), re, s("abbcb"));
        eco.runtime.Record m0 = (eco.runtime.Record) ((eco.runtime.Cons) found).head();
        t.ok("Regex first match", m0.getLong(0) == 1 && m0.getLong(1) == 1 && Rt.str(m0.get(2)).equals("bb"));
        t.eq("Regex match count", 2L, eco.runtime.ListOps.length(found));
        t.eq("Match layout", "R:JJOO", Shapes.layoutKeyOf(((eco.runtime.Cons) found).head()));

        Object tagger = fn1(a -> a);
        Custom every = (Custom) Time.setInterval(1000.0, tagger);
        t.ok("setInterval", Shapes.layoutKeyOf(every).equals("C:DO") && every.getDouble(0) == 1000.0 && every.get(1) == tagger);

        java.lang.reflect.Method progress = Class.forName("eco.kernel.elm.http.HttpKernel")
                .getDeclaredMethod("buildProgress", boolean.class, long.class, long.class);
        progress.setAccessible(true);
        Object sending = progress.invoke(null, true, 3L, 10L);
        t.eq("Sending record", "R:JJ", Shapes.layoutKeyOf(((Custom) sending).get(0)));
        eco.runtime.Record sr = (eco.runtime.Record) ((Custom) sending).get(0);
        t.ok("Sending fields", sr.getLong(0) == 3 && sr.getLong(1) == 10);
        Object receiving = progress.invoke(null, false, 3L, 10L);
        t.eq("Receiving record", "R:JO", Shapes.layoutKeyOf(((Custom) receiving).get(0)));
        eco.runtime.Record rr = (eco.runtime.Record) ((Custom) receiving).get(0);
        t.ok("Receiving fields", rr.getLong(0) == 3 && Shapes.layoutKeyOf(rr.get(1)).equals("C:J") && ((Custom) rr.get(1)).getLong(0) == 10);
        eco.runtime.Record ru = (eco.runtime.Record) ((Custom) progress.invoke(null, false, 3L, 0L)).get(0);
        t.ok("Receiving unknown size", ru.getLong(0) == 3 && ru.get(1) == Empty.INSTANCE);
    }

    // --- Debug.log of a raw primitive ---------------------------------------------------------------------

    static void dbg() throws ReflectiveOperationException {
        java.lang.reflect.Field fld = Class.forName("runtime.PrinterTest").getDeclaredField("HAND");
        fld.setAccessible(true);
        TypeTable.register(new String[] {(String) fld.get(null)});
        int types = TypeTable.current().typeCount();
        Object[] labels = {s("label"), Empty.INSTANCE, i(3)};
        long[] js = {0, -7, Long.MIN_VALUE, 1234567890123L};
        double[] ds = {0.0, -0.0, 2.5, Double.NaN, Double.POSITIVE_INFINITY, 1e21, 1.0 / 3};
        int[] cs = {'a', '\n', 0x1F600, 0xD800, '\''};
        int checked = 0;
        int mismatches = 0;
        for (int labelId = -1; labelId <= types; labelId++) {
            for (Object label : labels) {
                for (int id = -1; id <= types + 1; id++) {
                    for (int wordKind = 0; wordKind <= 3; wordKind++) {
                        long valueWord = id < 0 ? ((long) wordKind << 30) | 0x3FFFFFFF : ((long) wordKind << 30) | id;
                        long labelWord = labelId < 0 ? 0x3FFFFFFF : labelId;
                        for (long j : js) {
                            mismatches += differs(label, labelWord, 1, j, 0, 0, valueWord, i(j)) ? 1 : 0;
                            checked++;
                        }
                        for (double d : ds) {
                            mismatches += differs(label, labelWord, 2, 0, d, 0, valueWord, f(d)) ? 1 : 0;
                            checked++;
                        }
                        for (int ch : cs) {
                            mismatches += differs(label, labelWord, 3, 0, 0, ch, valueWord, c(ch)) ? 1 : 0;
                            checked++;
                        }
                    }
                }
            }
        }
        t.eq("dbgTextRaw = dbgText over " + checked + " (label, value, type word) cases", 0, mismatches);
    }

    static boolean differs(Object label, long labelWord, int kind, long j, double d, int ch, long valueWord, Object boxed) {
        String want = Printer.dbgText(new Object[] {label, boxed}, new long[] {labelWord, valueWord});
        String got = Printer.dbgTextRaw(label, labelWord, kind, j, d, ch, valueWord);
        if (!want.equals(got)) {
            System.out.println("dbg mismatch: label word " + labelWord + " value word " + Long.toHexString(valueWord)
                    + " value " + Printer.toStringUntyped(boxed) + "\n  want " + want + "  got  " + got);
            return true;
        }
        return false;
    }

    // --- Primitive-keyed tables -------------------------------------------------------------------------

    static void tables() {
        Random rnd = new Random(42);
        LongMap<String> m = new LongMap<>();
        LinkedHashMap<Long, String> ref = new LinkedHashMap<>();
        LongSet set = new LongSet();
        LinkedHashSet<Long> refSet = new LinkedHashSet<>();
        LongLongMap mm = new LongLongMap();
        HashMap<Long, Long> refMm = new HashMap<>();
        boolean ok = true;
        for (int step = 0; step < 200_000; step++) {
            long k = rnd.nextInt(step < 100_000 ? 64 : 5000) - 20;
            if (rnd.nextInt(10) == 0) {
                k = rnd.nextLong();
            }
            switch (rnd.nextInt(4)) {
                case 0, 1 -> {
                    String v = "v" + step;
                    ok &= java.util.Objects.equals(ref.put(k, v), m.put(k, v));
                    ok &= set.add(k) == refSet.add(k);
                    mm.put(k, step);
                    refMm.put(k, (long) step);
                }
                case 2 -> {
                    ok &= java.util.Objects.equals(ref.remove(k), m.remove(k));
                    ok &= set.remove(k) == refSet.remove(k);
                    ok &= mm.remove(k) == (refMm.remove(k) != null);
                }
                default -> {
                    ok &= java.util.Objects.equals(ref.get(k), m.get(k)) && m.containsKey(k) == ref.containsKey(k);
                    ok &= set.contains(k) == refSet.contains(k);
                    Long want = refMm.get(k);
                    ok &= mm.get(k, Long.MIN_VALUE) == (want == null ? Long.MIN_VALUE : want);
                }
            }
            if (!ok) {
                t.ok("tables diverge at step " + step, false);
                return;
            }
            if (step % 9973 == 0) {
                ok &= m.size() == ref.size() && set.size() == refSet.size() && mm.size() == refMm.size();
                List<Long> refKeys = new ArrayList<>(ref.keySet());
                long[] keys = m.keys();
                ok &= keys.length == refKeys.size();
                for (int a = 0; ok && a < keys.length; a++) {
                    ok &= keys[a] == refKeys.get(a);
                }
                ok &= m.values().equals(new ArrayList<>(ref.values()));
                long[] sk = set.toArray();
                List<Long> refSk = new ArrayList<>(refSet);
                for (int a = 0; ok && a < sk.length; a++) {
                    ok &= sk[a] == refSk.get(a);
                }
                if (!ref.isEmpty()) {
                    ok &= m.firstKey() == ref.keySet().iterator().next();
                }
            }
        }
        t.ok("LongMap/LongSet/LongLongMap agree with LinkedHashMap/LinkedHashSet/HashMap, insertion order included", ok);
        List<String> seen = new ArrayList<>();
        Map<Long, String> copy = new LinkedHashMap<>(ref);
        m.forEach((k, v) -> {
            seen.add(k + "=" + v);
            m.remove(k); // the walk is over a snapshot
        });
        List<String> want = new ArrayList<>();
        copy.forEach((k, v) -> want.add(k + "=" + v));
        t.eq("forEach over a snapshot, in insertion order", want, seen);
        t.ok("forEach could empty the map", m.isEmpty());
        t.throwsA("null values are rejected", NullPointerException.class, () -> m.put(1, null));

        LongDeque q = new LongDeque();
        ArrayDeque<Long> refQ = new ArrayDeque<>();
        boolean qok = true;
        for (int step = 0; step < 50_000; step++) {
            long v = rnd.nextInt(100);
            switch (rnd.nextInt(5)) {
                case 0, 1 -> {
                    q.add(v);
                    refQ.add(v);
                }
                case 2 -> {
                    if (!refQ.isEmpty()) {
                        qok &= q.pollFirst() == refQ.pollFirst();
                    }
                }
                case 3 -> qok &= q.contains(v) == refQ.contains(v);
                default -> qok &= q.remove(v) == refQ.removeFirstOccurrence(v);
            }
            qok &= q.size() == refQ.size();
        }
        long[] qa = q.toArray();
        int a = 0;
        for (Long v : refQ) {
            qok &= qa[a++] == v;
        }
        t.ok("LongDeque agrees with ArrayDeque", qok);
        t.ok("Families of the typed tuples", Families.tuple2(i(1), i(2)).getClass() == Shapes.tuple2JJ(1, 2).getClass());
        t.ok("Shape view of a fixed constructor", Shapes.customJ(0, 3) instanceof Shape sh && sh.getLong(0) == 3);
    }
}
