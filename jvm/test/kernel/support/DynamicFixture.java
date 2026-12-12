package kernel.support;

import eco.runtime.TypeTable;

/**
 * A small type table for the Dynamic and Json.Auto self-tests (kernel/DynamicTest, kernel/JsonAutoTest), in the
 * format of design_docs/jvm-backend/type-table-format.md, shaped as the compiler writes it under the JVM
 * profile (records in layout order, a {@code type_meta} row per type).
 */
public final class DynamicFixture {
    private DynamicFixture() {}

    public static final int INT = 0;
    public static final int FLOAT = 1;
    public static final int CHAR = 2;
    public static final int STRING = 3;
    public static final int BOOL = 4;
    public static final int UNIT = 5;
    public static final int LIST_INT = 6;
    /** {@code { a : Int, b : String }}. */
    public static final int RECORD_AB = 7;
    /** {@code Maybe Int}: Just tag 0 (one Int field), Nothing tag 1. */
    public static final int MAYBE_INT = 8;
    /** {@code Main.Shape = Circle Float | Rect Int Int | Dot}. */
    public static final int SHAPE = 9;
    /** {@code ( Int, String )}. */
    public static final int TUPLE_IS = 10;
    /** {@code Int -> String}. */
    public static final int FN_INT_STRING = 11;
    /** {@code Json.Encode.Value}. */
    public static final int JSON_VALUE = 12;
    /** {@code Dict String Int}. */
    public static final int DICT_SI = 13;
    public static final int NCOLOR = 14;
    public static final int VAR = 15;
    /** {@code Maybe (Maybe Int)}. */
    public static final int MAYBE_MAYBE_INT = 16;
    /** {@code List Shape}. */
    public static final int LIST_SHAPE = 17;

    static final String PAYLOAD = String.join("\n",
            "ecotypetable 1",
            "types 18",
            "0 0 0",
            "1 0 1",
            "2 0 2",
            "3 0 4",
            "4 0 3",
            "5 0 5",
            "6 1 0",
            "7 3 0 2",
            "8 4 0 2",
            "9 4 2 3",
            "10 2 2 6 2",
            "11 5 0 1 3",
            "12 4 5 0",
            "13 4 5 2",
            "14 4 7 2",
            "15 6 0",
            "16 4 9 2",
            "17 1 9",
            "fields 14",
            "0 0", // 0: record a : Int
            "1 3", // 1: record b : String
            "4 0", // 2: Just's field0 : Int
            "4 1", // 3: Circle's field0 : Float
            "4 0", // 4: Rect's field0 : Int
            "9 0", // 5: Rect's field1 : Int
            "4 0", // 6: tuple field0 : Int
            "9 3", // 7: tuple field1 : String
            "4 14", // 8: RBNode colour
            "9 3", // 9: RBNode key : String
            "18 0", // 10: RBNode value : Int
            "19 13", // 11: RBNode left
            "20 13", // 12: RBNode right
            "4 8", // 13: Just's field0 : Maybe Int (of Maybe (Maybe Int))
            "ctors 11",
            "0 2 2 1", // 0: Just (Maybe Int)
            "1 3 3 0", // 1: Nothing
            "0 5 3 1", // 2: Circle
            "1 6 4 2", // 3: Rect
            "2 7 6 0", // 4: Dot
            "1 12 8 0", // 5: RBEmpty_elm_builtin
            "65535 13 8 5", // 6: RBNode_elm_builtin
            "0 15 8 0", // 7: Red
            "1 16 8 0", // 8: Black
            "0 2 13 1", // 9: Just (Maybe (Maybe Int))
            "1 3 13 0", // 10: Nothing
            "func_args 1",
            "0",
            "strings 21",
            "a",
            "b",
            "Just",
            "Nothing",
            "field0",
            "Circle",
            "Rect",
            "Dot",
            "Main.Shape",
            "field1",
            "Maybe.Maybe",
            "Json.Encode.Value",
            "RBEmpty_elm_builtin",
            "RBNode_elm_builtin",
            "Dict.Dict",
            "Red",
            "Black",
            "Dict.NColor",
            "field2",
            "field3",
            "field4",
            "type_meta 18",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0",
            "-1 0 0 0 1",
            "10 1 0 0",
            "8 0 0",
            "-1 0 0",
            "-1 0 0",
            "11 5 0",
            "14 2 0 3 0",
            "17 0 0",
            "-1 0 0",
            "10 1 0 8",
            "-1 0 0",
            "");

    /** Registers the fixture as the program's type table. */
    public static void install() {
        TypeTable.register(new String[] {PAYLOAD});
    }
}
