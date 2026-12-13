package runtime;

import static runtime.support.V.*;

import eco.runtime.Closure;
import eco.runtime.DebugOutput;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.TypeTable;
import runtime.support.T;

/**
 * The typed debug printer (eco.dbg / Debug.toString; RuntimeExports.cpp print_typed_value) over
 * hand-built values and type tables. The first three tables are transcriptions
 * (type-table-format.md) of the eco.type_table ops of real tests in the JVM-profile corpus
 * (build/test-jvm/corpus/jvm/elm/<name>.gen.mlir), and the expected lines are those tests'
 * `-- CHECK:` lines (test/elm/src/<name>.elm), with the dbg type ids the corpus passes. The last
 * table is written by hand for the cases the corpus tests leave out.
 */
public final class PrinterTest {
    private PrinterTest() {}

    // test/elm/src/EraseWrapperDebugTest.elm
    static final String ERASE_WRAPPER_DEBUG = """
ecotypetable 1
types 27
0 0 4
1 4 0 1
2 4 1 1
3 1 0
4 1 1
5 0 0
6 2 2 2 2
7 1 5
8 4 2 1
9 3 5 2
10 4 3 2
11 2 2 8 2
12 1 11
13 4 5 2
14 4 7 2
15 0 5
16 4 9 2
17 4 11 1
18 4 12 2
19 4 14 1
20 5 0 1 5
21 4 15 1
22 0 1
23 4 16 1
24 3 29 2
25 4 17 1
26 3 32 2
fields 34
1 0
1 1
0 1
0 5
1 7
3 8
4 1
1 1
0 5
0 1
1 13
11 5
12 1
13 14
14 14
1 13
11 5
12 15
13 16
14 16
1 16
1 13
11 0
12 15
13 18
14 18
1 18
1 20
1 22
18 0
19 23
1 5
21 25
22 0
ctors 18
0 0 0 1
0 0 1 1
0 2 4 1
0 5 7 1
1 6 8 0
0 7 10 0
1 8 10 0
1 9 10 0
65535 10 10 5
1 9 15 0
65535 10 15 5
0 15 20 1
1 9 21 0
65535 10 21 5
0 15 26 1
0 16 27 1
0 17 28 1
0 20 31 1
func_args 1
5
strings 23
Box
field0
Tag
tag
w
Just
Nothing
Red
Black
RBEmpty_elm_builtin
RBNode_elm_builtin
field1
field2
field3
field4
Set_elm_builtin
Fn
Q
a
q
N
n
s
""";

    // test/elm/src/DictTupleListKeyTest.elm
    static final String DICT_TUPLE_LIST_KEY = """
ecotypetable 1
types 11
0 0 0
1 1 0
2 0 4
3 2 2 0 2
4 2 2 2 2
5 1 4
6 1 3
7 0 3
8 4 0 2
9 4 2 2
10 4 4 2
fields 10
0 0
0 1
0 3
0 2
1 2
1 9
7 3
8 2
9 10
10 10
ctors 6
0 0 4 1
1 2 5 0
0 3 5 0
1 4 5 0
1 5 5 0
65535 6 5 5
func_args 0
strings 11
Just
field0
Nothing
Red
Black
RBEmpty_elm_builtin
RBNode_elm_builtin
field1
field2
field3
field4
""";

    // test/elm/src/CharAstralArrayTest.elm (type 12 is Array Char)
    static final String CHAR_ASTRAL_ARRAY = """
ecotypetable 1
types 13
0 0 2
1 1 0
2 0 4
3 0 0
4 4 0 2
5 0 3
6 4 2 1
7 4 3 1
8 4 4 2
9 1 8
10 4 6 2
11 3 6 3
12 4 8 1
fields 13
1 3
1 0
1 8
1 7
1 6
1 0
6 3
7 9
8 6
1 3
10 3
11 7
12 6
ctors 9
0 0 0 1
1 2 1 0
0 3 1 1
0 3 2 1
0 4 3 1
1 5 4 1
0 0 5 1
1 2 6 0
0 9 9 4
func_args 0
strings 13
Just
field0
Nothing
JsArray
SubTree
Leaf
nodeListSize
nodeList
tail
Array_elm_builtin
field1
field2
field3
""";

    // Hand-written: one type of each kind the corpus fixtures above do not cover.
    static final String HAND = """
ecotypetable 1
types 22
0 0 4
1 0 0
2 0 1
3 0 2
4 0 3
5 0 5
6 1 1
7 4 0 2
8 4 2 2
9 3 0 2
10 3 2 0
11 5 0 1 1
12 2 3 2 3
13 4 4 2
14 1 13
15 4 6 3
16 6 1
17 1 6
18 4 9 1
19 4 10 2
20 4 12 1
21 3 12 1
fields 13
4 1
5 4
0 2
0 3
0 0
2 1
2 7
2 1
2 0
2 7
2 19
2 16
22 1
ctors 13
0 0 5 1
1 1 5 0
0 0 6 1
1 1 6 0
0 7 7 1
1 6 8 1
0 9 9 0
1 10 9 0
2 11 9 0
0 12 9 1
0 13 10 1
1 14 10 0
0 15 11 1
func_args 1
1
strings 23
Just
Nothing
field0
field1
count
bold
Err
Ok
not used
LT
EQ
GT
Box
Nest
End
Wrap
x
y
z
w
v
u
\\\\sl\\\\ash\\\\
""";

    /** A kernel value the typed printer shows as the value it wraps. */
    private record Wrapper(Object value) implements eco.runtime.TypedWrapper {
        @Override
        public Object wrappedValue() {
            return value;
        }
    }

    private static String dbg(Object label, long labelType, Object value, long valueType) {
        return DebugOutput.capture(() -> Rt.dbg(new Object[] {label, value}, new long[] {labelType, valueType}));
    }

    private static String show(Object v, long type) {
        return Rt.str(Rt.debugToString(v, type));
    }

    public static void main(String[] args) throws InterruptedException {
        // The printer runs on the Elm thread, whose stack is large (EcoMain); the depth-limit case
        // needs more than the launcher's main thread has.
        T.onThread("printer-test", 512L << 20, PrinterTest::body);
    }

    private static void body() {
        T t = T.start("PrinterTest");

        // --- EraseWrapperDebugTest ----------------------------------------------------------------
        TypeTable.register(new String[] {ERASE_WRAPPER_DEBUG});
        Object box = ctor(0, s("x"));
        t.eq("one", "one: Box \"x\"\n", dbg(s("one"), 0, box, 1));
        t.eq("nested", "nested: Box (Box \"y\")\n", dbg(s("nested"), 0, ctor(0, ctor(0, s("y"))), 2));
        t.eq("list", "list: [Box \"a\",Box \"b\"]\n", dbg(s("list"), 0, list(ctor(0, s("a")), ctor(0, s("b"))), 4));
        t.eq("tuple", "tuple: (Box \"a\",3)\n", dbg(s("tuple"), 0, t2(ctor(0, s("a")), i(3)), 6));
        t.eq("record", "record: { tag = Tag [1,2], w = Box \"r\" }\n",
                dbg(s("record"), 0, rec(ctor(0, list(i(1), i(2))), ctor(0, s("r"))), 9));
        t.eq("maybe", "maybe: Just (Box \"m\")\n", dbg(s("maybe"), 0, just(ctor(0, s("m"))), 10));
        Object dict = dict(new Object[] {i(1)}, new Object[] {ctor(0, s("d"))});
        t.eq("dict", "dict: Dict.fromList [(1,Box \"d\")]\n", dbg(s("dict"), 0, dict, 14));
        Object set = ctor(0, dict(new Object[] {i(1), i(2), i(3)}, new Object[] {UNIT, UNIT, UNIT}));
        t.eq("set", "set: Set.fromList [1,2,3]\n", dbg(s("set"), 0, set, 17));
        Object set2 = ctor(0, dict(new Object[] {s("p"), s("q")}, new Object[] {UNIT, UNIT}));
        t.eq("setOfWrapped", "setOfWrapped: Set.fromList [\"p\",\"q\"]\n", dbg(s("setOfWrapped"), 0, set2, 19));
        t.eq("str", "str: \"Box \\\"s\\\"\"\n", dbg(s("str"), 0, Rt.debugToString(ctor(0, s("s")), 1), 0));
        Object fn = ctor(0, Closure.ofFn1(x -> x));
        t.eq("fn", "fn: Fn <function>\n", dbg(s("fn"), 0, fn, 21));
        t.eq("recFloatWrapper", "recFloatWrapper: { a = \"x\", q = Q 1.5 }\n",
                dbg(s("recFloatWrapper"), 0, rec(s("x"), ctor(0, f(1.5))), 24));
        t.eq("recIntWrapper", "recIntWrapper: { n = N 7, s = \"t\" }\n",
                dbg(s("recIntWrapper"), 0, rec(ctor(0, i(7)), s("t")), 26));
        t.eq("empty Dict", "Dict.fromList []", show(RBEMPTY, 14));
        Object bigDict = dict(new Object[] {i(1), i(2), i(3), i(4), i(5)},
                new Object[] {ctor(0, s("a")), ctor(0, s("b c")), ctor(0, s("")), ctor(0, s("d")), ctor(0, s("e"))});
        t.eq("Dict in key order", "Dict.fromList [(1,Box \"a\"),(2,Box \"b c\"),(3,Box \"\"),(4,Box \"d\"),(5,Box \"e\")]",
                show(bigDict, 14));
        t.eq("Maybe Nothing is Empty", "Nothing", show(NOTHING, 10));

        // --- DictTupleListKeyTest --------------------------------------------------------------------
        TypeTable.register(new String[] {DICT_TUPLE_LIST_KEY.substring(0, 100), DICT_TUPLE_LIST_KEY.substring(100)});
        t.eq("keys", "keys: [(0,[]),(0,[1]),(0,[2])]\n",
                dbg(s("keys"), 2, list(t2(i(0), NIL), t2(i(0), list(i(1))), t2(i(0), list(i(2)))), 6));
        t.eq("hasEmpty", "hasEmpty: True\n", dbg(s("hasEmpty"), 2, b(true), 7));
        t.eq("emptyValue", "emptyValue: Just \"e\"\n", dbg(s("emptyValue"), 2, just(s("e")), 8));
        t.eq("Just \"\"", "Just \"\"", show(just(s("")), 8));

        // --- CharAstralArrayTest: elm/core Array --------------------------------------------------------
        TypeTable.register(new String[] {CHAR_ASTRAL_ARRAY});
        t.eq("arr_push", "arr_push: Just 128512\n", dbg(s("arr_push"), 2, just(i(128512)), 4));
        t.eq("arr_string_ok", "arr_string_ok: True\n", dbg(s("arr_string_ok"), 2, b(true), 5));
        Object arr = ctor(0, i(2), i(5), new Object[0], new Object[] {c('a'), c('b')});
        t.eq("array char", "Array.fromList ['a','b']", show(arr, 12));
        Object leaf1 = ctor(1, (Object) new Object[] {c('x'), c(0x1F600)});
        Object leaf2 = ctor(1, (Object) new Object[] {c('y')});
        Object sub = ctor(0, (Object) new Object[] {leaf2});
        Object arr2 = ctor(0, i(5), i(5), new Object[] {leaf1, sub}, new Object[] {c('a'), c('b')});
        t.eq("array tree then tail", "Array.fromList ['x','😀','y','a','b']", show(arr2, 12));
        t.eq("empty Array", "Array.fromList []", show(ctor(0, i(0), i(5), new Object[0], new Object[0]), 12));
        t.eq("Array shape mismatch", "<internals>", show(ctor(0, i(0)), 12));

        // --- Hand-written table ----------------------------------------------------------------------------
        TypeTable.register(new String[] {HAND});
        t.eq("Int", "-12", show(i(-12), 1));
        t.eq("Float integral", "1", show(f(1.0), 2));
        t.eq("Float", "-0.5", show(f(-0.5), 2));
        t.eq("Float NaN", "NaN", show(f(Double.NaN), 2));
        t.eq("Char", "'a'", show(c('a'), 3));
        t.eq("Char quote", "'\\''", show(c('\''), 3));
        t.eq("Char double quote unescaped", "'\"'", show(c('"'), 3));
        t.eq("Char newline", "'\\n'", show(c('\n'), 3));
        t.eq("Char astral", "'😀'", show(c(0x1F600), 3));
        t.eq("Char lone surrogate", "'�'", show(c(0xD800), 3));
        t.eq("String escapes", "\"a\\\"b\\\\c\\n\\t\\r\\v\\0'é😀�\"",
                show(s("a\"b\\c\n\t\r\u000B\u0000'é😀\uD800"), 0));
        t.eq("empty String", "\"\"", show(NIL, 0));
        t.eq("Bool", "False", show(b(false), 4));
        t.eq("Unit", "()", show(UNIT, 5));
        t.eq("List Int", "[1,-2,3]", show(list(i(1), i(-2), i(3)), 6));
        t.eq("empty list", "[]", show(NIL, 6));
        t.eq("List (List Int)", "[[1],[],[2,3]]", show(list(list(i(1)), NIL, list(i(2), i(3))), 17));
        t.eq("Just -1 without parentheses", "Just -1", show(just(i(-1)), 7));
        t.eq("Nothing", "Nothing", show(NOTHING, 7));
        t.eq("Just (Just 1)", "Just (Just 1)", show(just(just(i(1))), 8));
        t.eq("Just Nothing", "Just Nothing", show(just(NOTHING), 8));
        t.eq("record fields by name", "{ bold = True, count = 42 }", show(rec(i(42), b(true)), 9));
        t.eq("empty record", "{}", show(UNIT, 10));
        t.eq("function", "<function>", show(Closure.ofFn1(x -> x), 11));
        t.eq("tuple3", "(2.5,'z',\"s p\")", show(t3(f(2.5), c('z'), s("s p")), 12));
        t.eq("Results", "[Ok 1,Err \"bad\",Err \"\"]", show(list(ctor(0, i(1)), ctor(1, s("bad")), ctor(1, NIL)), 14));
        t.eq("Order", "LT EQ GT", show(Rt.LT, 15) + " " + show(Rt.EQ, 15) + " " + show(Rt.GT, 15));
        t.eq("unknown nullary tag", "<ctor 7>", show(ctor(7), 15));
        t.eq("constructor of another type", "<internals>", show(ctor(9, i(1)), 15));
        t.eq("type variable: untyped", "[1,2.5,'c',\"s\",True,<empty>]",
                show(list(i(1), f(2.5), c('c'), s("s"), b(true), NIL), 16));
        t.eq("parenthesised record-free argument", "Box (Just 2)", show(ctor(0, just(i(2))), 18));
        t.eq("bracketed argument is not parenthesised", "Wrap [1,2]", show(ctor(0, list(i(1), i(2))), 20));
        t.eq("string argument with a space", "Wrap \"a b\"", show(ctor(0, s("a b")), 20));
        t.eq("escaped field name", "{ \\sl\\ash\\ = 1 }", show(rec(i(1)), 21));

        // Nesting deeper than 1000 prints "..." (kMaxPrintDepth).
        Object nest = ctor(1);
        for (int k = 0; k < 1100; k++) {
            nest = ctor(0, nest);
        }
        String expected = "...";
        for (int level = 1000; level >= 0; level--) {
            expected = "Nest " + (expected.indexOf(' ') >= 0 ? "(" + expected + ")" : expected);
        }
        t.eq("depth limit", expected, show(nest, 19));
        Object shallow = ctor(0, ctor(0, ctor(1)));
        t.eq("nested ctor", "Nest (Nest End)", show(shallow, 19));

        // eco.dbg forms.
        t.eq("raw Int operand (kind bits)", "n: 5\n", dbg(s("n"), 0, i(5), (1L << 30) | 1));
        t.eq("raw Float operand", "x: 2.5\n", dbg(s("x"), 0, f(2.5), (2L << 30) | 2));
        t.eq("raw Char operand", "c: 'q'\n", dbg(s("c"), 0, c('q'), (3L << 30) | 3));
        t.eq("raw operand of a polymorphic type", "p: 7\n", dbg(s("p"), 0, i(7), (1L << 30) | 16));
        t.eq("empty label is the Empty constant", "<null>: 1\n", dbg(NIL, 0, i(1), 1));
        t.eq("label with a lone surrogate", "a�b: 1\n", dbg(s("a\uD800b"), 0, i(1), 1));
        t.eq("not a String label: one value per line", "1\n2\n", dbg(i(1), 1, i(2), 1));
        t.eq("three operands", "\"a\"\n1\n[]\n",
                DebugOutput.capture(() -> Rt.dbg(new Object[] {s("a"), i(1), NIL}, new long[] {0, 1, 6})));

        // Debug.toString of a raw slot, and the untyped printer.
        t.eq("toString raw Float slot", "0.1", Rt.str(Rt.debugToStringSlot(f(0.1), 2, 2)));
        t.eq("toString raw Char slot without a type", "'x'", Rt.str(Rt.debugToStringSlot(c('x'), 3, -1)));
        t.eq("untyped Custom", "Ctor3 1 (Ctor0 \"a\") <empty>",
                Rt.str(Rt.debugToStringUntyped(ctor(3, i(1), ctor(0, s("a")), NIL))));
        t.eq("untyped list-shaped Custom prints as a list", "[1]", Rt.str(Rt.debugToStringUntyped(ctor(1, i(1), NIL))));
        t.eq("untyped Record", "{ f0 = 1, f1 = \"x\" }", Rt.str(Rt.debugToStringUntyped(rec(i(1), s("x")))));
        t.eq("untyped NullCons", "<ctor 2>", Rt.str(Rt.debugToStringUntyped(ctor(2))));
        t.eq("untyped JsArray", "Array.fromList [1,'c']",
                Rt.str(Rt.debugToStringUntyped(new Object[] {i(1), c('c')})));
        t.eq("type id out of range: untyped", "(1,2)", show(t2(i(1), i(2)), 999));
        t.eq("Debug.toString sanitises", "\"�\"", show(s("\uDC00"), 0));

        // A TypedWrapper (eco/system's Hash.Hashed) prints as its value at the type of the type's one
        // constructor field (RuntimeExports.cpp:4503-4525); untyped when there is no such field.
        TypeTable.register(new String[] {"ecotypetable 1\ntypes 4\n0 0 0\n1 4 0 1\n2 4 1 1\n3 0 4\n"
                + "fields 1\n1 0\nctors 2\n0 0 0 1\n0 0 1 0\nstrings 2\nHashed\nfield0\n"});
        t.eq("TypedWrapper prints its value typed", "5", show(new Wrapper(i(5)), 1));
        t.eq("TypedWrapper in dbg", "h: 5\n", dbg(s("h"), 3, new Wrapper(i(5)), 1));
        t.eq("TypedWrapper without a field type prints untyped", "\"s\"", show(new Wrapper(s("s")), 2));

        // A long list prints iteratively.
        Object longList = NIL;
        for (int k = 0; k < 300_000; k++) {
            longList = Shapes.cons(i(1), longList);
        }
        t.eq("300000-element list length", 2 * 300_000 + 1, show(longList, 6).length());
        t.done();
    }
}
