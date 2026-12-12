# JVM backend: the serialised type table

Status: defined by sub-plan 03 ([plans/jvm-backend-03-runtime.md](../../plans/jvm-backend-03-runtime.md)),
2026-12-12. Producer: the C++ lowering (sub-plan 05). Consumer: `eco.runtime.TypeTable`
(`jvm/runtime/src/eco/runtime/TypeTable.java`), read by the typed printer behind `eco.dbg` and
`Debug.toString` (`Printer.java`).

## Why it exists

The heap records no Elm types, so the debug printer needs the program's `eco.type_table` op to name
constructors and record fields, to find the element types of containers, and to tell apart the values
that share one representation (on the JVM, as natively, `()`, `{}`, `[]`, `Nothing` and `""` are all
`Empty.INSTANCE`; a `Long` may be an Int or a `Char`-free number, and so on). Natively the op becomes
the `EcoTypeGraph` globals (`runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp:157-520`, layout in
`runtime/src/allocator/TypeInfo.hpp`). On the JVM the lowering writes the op's attributes as **one
text payload**, and the program's static initialiser passes it to the runtime once:

```java
// descriptor ([Ljava/lang/String;)V
eco.runtime.TypeTable.register(new String[] { chunk0, chunk1, ... });
```

The runtime concatenates the chunks and parses the result. A few `ldc` constants are far smaller than
the bytecode that would build the arrays one element at a time.

## The transcription rule

The payload is a **mechanical transcription of the op's six attributes**, with no interpretation:

- `types`, `fields`, `ctors`, `type_meta`: each is an `ArrayAttr` of `ArrayAttr`s of `IntegerAttr`s.
  Each inner array becomes one line: its integers in order, in decimal (an optional leading `-`, no
  `+`, no leading zeros except `0` itself), separated by one space (U+0020). An empty inner array
  becomes an empty line.
- `func_args`: an `ArrayAttr` of `IntegerAttr`s. Each integer becomes one line.
- `strings`: an `ArrayAttr` of `StringAttr`s. Each string becomes one line, escaped as below.

Integers are written as the attribute's signed 64-bit value (`IntegerAttr::getInt()`); for example a
`type_meta` name index of -1 is `-1`, the reserved Dict constructor tag is `65535`, and a Tagged
type's bare constructor count with bit 31 set is written as the positive number the attribute holds.
The runtime reads each as a Java `long` and narrows to `int` where the native layout has a `u32`.

An attribute element that is not of the shape above (an inner element that is not an
`IntegerAttr`, a `strings` element that is not a `StringAttr`) is a compiler bug: the lowering
reports it as an error naming the op and the attribute. It never writes a placeholder. (The native
lowering writes zero bytes for such an entry; the runtime reproduces that only for entries that are
too short for their kind, below.)

## Grammar

```
payload  = header { section }
header   = "ecotypetable 1" LF
section  = name SP count LF { line LF }      ; exactly `count` lines follow
name     = "types" | "fields" | "ctors" | "func_args" | "strings" | "type_meta"
count    = decimal integer >= 0
line     = ints | string
ints     = [ int { SP int } ]                 ; types, fields, ctors, type_meta, func_args (one int)
int      = [ "-" ] digit { digit }
string   = { char | "\\" | "\n" | "\r" }      ; strings section only, escaped as below
```

- Every line, the last included, ends with LF (U+000A). The payload ends with the LF of its last line.
- Each section appears **at most once**, in any order; the lowering writes them in the order above.
  An attribute that is absent from the op is simply left out; the runtime treats a missing section as
  empty, except `type_meta`, whose absence the runtime records (the printer then recognises elm/core's
  Dict, Set and Array by constructor name, exactly as the native `builtinOf` does without metadata).
  An attribute that is present but empty is written as `name 0`.
- **String escaping**: backslash is written `\\`, LF `\n`, CR `\r`. Every other character, non-ASCII
  included, is written as itself. No other escape exists; a backslash followed by anything else is a
  malformed table. (Names in practice are Elm identifiers and `Module.Name`s, so escapes are rare.)
- Unknown section names, a count that runs past the end, or a missing header line are malformed: the
  runtime throws `IllegalArgumentException` from `register`, which fails the program's class
  initialisation loudly.

## Chunking

A `CONSTANT_Utf8` entry holds at most 65,535 bytes of modified UTF-8, so the lowering splits the
payload into chunks of at most that many encoded bytes and passes them in order. **A chunk boundary
may fall anywhere between two Unicode code points** (it must not split a UTF-8 sequence of the source
string, which a byte-counting splitter on the attribute text would do); it need not fall at a line
end. The runtime concatenates the chunks before parsing, so the split carries no meaning. A program
with an empty type table passes `new String[] { "ecotypetable 1\n" }` or the transcription of the
empty attributes.

`register` is called exactly once, before any code that can run `eco.dbg` or `Debug.toString`: put the
call first in the static initialiser of the class that holds `main` (or of a class `main`'s class
initialiser touches first). A second call replaces the table (tests use this).

## What the runtime reads (for reviewers of the transcription)

| Section | Entry | Meaning (TypeInfo.hpp) |
|---|---|---|
| `types` | `id kind ...` | One per type, **indexed by position** (the id field is ignored, as natively). `kind`: 0 Primitive `prim` (0 Int, 1 Float, 2 Char, 3 Bool, 4 String, 5 Unit); 1 List `elem`; 2 Tuple `arity firstField count`; 3 Record `firstField count`; 4 Custom `firstCtor count`; 5 Function `firstArg count result`; 6 Polymorphic `constraint`; 7 Wrapper and 9 Tagged as Custom; 8 Nullable `fieldType nullName valueName nullCons index`. An entry with fewer than 3 integers reads as Primitive Int; an entry too short for its kind has all its data read as 0 (EcoToLLVMGlobals.cpp:383-468). |
| `fields` | `nameIndex typeId` | Tuple elements, record fields (in heap layout order: unboxable first, each group by name), constructor fields (`field0`, ...). |
| `ctors` | `tag nameIndex firstField fieldCount` | Constructors of custom types, listed by tag; `tag` is matched against `Custom.tag` / `NullCons.tag` (Dict nodes have 65535). |
| `func_args` | `typeId` | Argument types of function types (not read by the printer). |
| `strings` | text | Names. |
| `type_meta` | `nameIndex builtin flags item...` | One per type, by position: `builtin` 1 Maybe, 2 Dict, 3 Set, 4 Array, ... |

The type ids that `eco.dbg` (`arg_type_ids`) and `Debug.toString_typed` (its `i64` operand) pass index
`types`. The op's `arg_type_ids` are plain type ids, also for an Int, Float or Char operand passed
unboxed (`i64`/`f64`/`i32`): natively the LLVM lowering adds that operand's slot kind in bits 31:30
itself, from its SSA type (EcoToLLVMErrorDebug.cpp). The JVM lowering boxes such an operand by its SSA
type (`i32` as an `ElmChar`, D4) and passes the ids unchanged to `Rt.dbg(Object[], long[])` (or
`Rt.dbg2` for the usual two operands); the printer reads a boxed value with a plain id through the
typed path. `Rt.dbg` still accepts kind bits in 31:30 (`printDbgOperand`), which the lowering never
sets.

## Worked example

`test/elm/src/DictTupleListKeyTest.elm` logs a list of `( Int, List Int )` keys of a
`Dict ( Int, List Int ) String`, a Bool and a `Maybe String`. Its op (generic form, from the JVM-profile
corpus `build/test-jvm/corpus/jvm/elm/DictTupleListKeyTest.gen.mlir`):

```mlir
"eco.type_table"() {ctors = [[0, 0, 4, 1], [1, 2, 5, 0], [0, 3, 5, 0], [1, 4, 5, 0], [1, 5, 5, 0],
  [65535, 6, 5, 5]], fields = [[0, 0], [0, 1], [0, 3], [0, 2], [1, 2], [1, 9], [7, 3], [8, 2], [9, 10],
  [10, 10]], func_args = [], strings = ["Just", "field0", "Nothing", "Red", "Black",
  "RBEmpty_elm_builtin", "RBNode_elm_builtin", "field1", "field2", "field3", "field4"],
  types = [[0, 0, 0], [1, 1, 0], [2, 0, 4], [3, 2, 2, 0, 2], [4, 2, 2, 2, 2], [5, 1, 4], [6, 1, 3],
  [7, 0, 3], [8, 4, 0, 2], [9, 4, 2, 2], [10, 4, 4, 2]]} : () -> ()
```

Its payload (shown one line per line; each line ends with LF):

```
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
```

As a Java constant: `"ecotypetable 1\ntypes 11\n0 0 0\n1 1 0\n...\nfield4\n"`, one chunk. Reading it:
type 6 is `List` of type 3, a pair (fields 0 and 1: Int and type 1, `List Int`); so
`eco.dbg "keys" ks` with `arg_type_ids = [2, 6]` (type 2 is String, so the first operand is the label)
prints `keys: [(0,[]),(0,[1]),(0,[2])]`. Type 8 is `Maybe String`: constructor 0 is `Just` (tag 0, one
field of type 2) and constructor 1 `Nothing` (tag 1, no field); the value `Nothing` is
`Empty.INSTANCE`, which the printer names as the type's first nullary constructor. Type 10 is the
Dict: its constructors are `RBEmpty_elm_builtin` (tag 1, a `NullCons`) and `RBNode_elm_builtin` (tag
65535, five fields: colour of type 9, key of type 3, value of type 2, left and right of type 10); there
is no `type_meta`, so the name `RBNode_elm_builtin` marks it as a Dict and it prints as
`Dict.fromList [...]`.

A string that needs escaping: `["a\\b", "x\ny"]` (the StringAttr values `a\b` and `x`, LF, `y`) is
written

```
strings 2
a\\b
x\ny
```

## Reference implementations

- Writer prototype (Python, from text MLIR in generic form): the self-test fixtures in
  `jvm/test/runtime/PrinterTest.java` were produced this way from the corpus files named in each
  fixture; the C++ writer in sub-plan 05 does the same from the op's attributes.
- Reader: `TypeTable.parse` / `TypeTable.register`; self-test `jvm/test/runtime/TypeTableTest.java`.
