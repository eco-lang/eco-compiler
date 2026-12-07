---
status: partial
updated: 2026-12-07
remaining: "Implemented and tested (targeted: unit, JIT, AOT, JS, elm-tests); owed on the user's go: the full gate (corpus, self-compile/bootstrap, to confirm step 0.4's no-missing-type-id claim everywhere) and the ECO_HEAP_VALIDATE build's unit tests and stress (step 2/6 exits)."
---

# Dynamic: values with their types, and type introspection (native only)

The JSON plan (plans/json-value-native-representation.md) builds Json.Auto, its steps 5-6, on this plan's steps
0-6. This plan was reviewed adversarially three times on 2026-12-07 and lowered against the code the same day; the
review log at the end lists what changed. Each step names its files, the code to copy, its tests and its exit
check. Line numbers are as of 2026-12-07; re-find them by the names given.

Read before starting: design_docs/invariants.csv (MONO_009, MONO_021, MONO_032, CGEN_035, CGEN_036, CGEN_038,
KERN_006, REP_ABI_001, HEAP_010, HEAP_029, HEAP_044, HEAP_046, HEAP_086, HEAP_091, FORBID_HEAP_005),
`design_docs/theory/compiler/mlir-generation.md` (the debug type table), and the `Debug.toString` path this plan
copies: `GenerateMlir/Expr.elm:4241-4297` and `elm-kernel-cpp/src/core/DebugExports.cpp:55-66`.

## What it achieves

- Any Elm value can be wrapped as one type, `Dynamic`, in O(1) and without copying, and recovered with a checked
  `to`: a typed `Ok` when the type matches, an `Err` naming both types when it doesn't. This is Haskell's
  `Data.Dynamic` for Elm.
- Values can be inspected generically: one level at a time (`inspect`, `field`, `ctorName`, `elements`), printed
  (`toString`, Debug.toString's output, allowed in production code), compared and hashed.
- Types can be inspected: `Dynamic.describe` and `typeName` read the type table the compiler already emits for
  `Debug.toString`, extended with type names, builtin kinds and an opaque flag.
- A C++ API in the runtime (make and read Dynamics, a non-allocating one-level walker over the type table, and an
  iterative builder that makes a value of a given type from its parts) on which Json.Auto (the JSON plan) derives
  encoders and decoders from types.
- Native only: under JS the modules compile and run, `isSupported` is `False`, and `to` returns
  `Err NotSupported`.

## Decisions (taken with the user, 2026-12-07)

1. Haskell's names: `Dynamic`, `from`, `to`.
2. Equality: a Dynamic follows eco's `==` (the type-directed structural equality every Elm value has). Two
   Dynamics are equal when their type ids match and their payloads are equal at that type: `from 1 == from 1.0`
   is False. A Dynamic holding a `Json.Value` compares that Value by JSON equality, after the ids match. A
   Dynamic used *as* a `Json.Value` is the JSON plan's JSON view, a separate object with its own ctor.
3. Native only in v1; JS gets stubs.

## The design in one page

- Modules (eco/system): `Dynamic` (exposed; `Dynamic.Type` until 2026-12-07), over `Dynamic.Internal` (not exposed), which
  declares the types and wraps every kernel. One kernel home, `Eco.Kernel.Dynamic`.
- Runtime forms:
  - `Dynamic`: a heap Custom, ctor `CTOR_DYNAMIC` = 0xFFFA (reserved), 2 slots: slot 0 the type id (unboxed
    Int, kind 1), slot 1 the payload (boxed, kind 0, always). 32 B.
  - `Witness a`: declared `type Witness a = Witness Int`, kernel-owned so never erased: a plain Custom, ctor 0,
    one unboxed Int slot holding the id of `a`. Built by the kernel `witnessFor`.
  - `Type`: declared `type Type = Type Int`, an ordinary Elm type built by Elm code (erasable to an Int).
- Type ids: the compiler passes the id of the *pre-erasure* use type to two kernels, `from` and `witnessFor`,
  as a trailing `i64` constant on a `_typed` symbol, exactly as `Debug.toString` does
  (`Elm_Kernel_Debug_toString_typed`). It records the use type in `CallInfo.printType`, which every later pass
  already preserves and compares. Nothing else needs an id: `unsafeValue` returns the boxed payload and the call
  site unboxes it.
- Kernels return only primitives, `List Int`, `List String`, `List Dynamic`, a `Dynamic` or a `Witness`. Elm code
  builds `Shape`, `TypeDesc`, `Result`, `Maybe` and `Error`, so no kernel depends on the representation of a
  package-declared type (eco/system's rule, FORBID_IO_001).
- The compiler rejects, after monomorphization, a `witness` (and so `to`, `toAs`, `Json.Auto.decoder`) at a type
  containing a function, a function-bearing opaque type (`Cmd`, `Task`, `Decoder`, ...) or a leftover type
  variable. `from` accepts every type: a value only goes *into* a Dynamic there, and comes out only through a
  witness.

## API (v1)

One module (merged from `Dynamic` and `Dynamic.Type` on 2026-12-07, when `Dynamic.hash` was also removed: no
other eco/system module shows a hash value):

```elm
module Dynamic exposing
    ( Dynamic, Error(..), from, to, toAs, typeOf, isSupported
    , Shape(..), inspect, field, ctorName, elements
    , toString, equal
    , Type, Witness, witness, witnessType
    , TypeDesc(..), Field, Ctor, describe, typeName
    )

type alias Dynamic = Internal.Dynamic
type Error
    = TypeMismatch { expected : Type, actual : Type }
    | NotSupported                       -- JS builds

from : a -> Dynamic
to   : Dynamic -> Result Error a
toAs : Witness a -> Dynamic -> Result Error a
typeOf : Dynamic -> Type
isSupported : Bool

type Shape                               -- one level; children come back as Dynamics
    = SInt Int | SFloat Float | SChar Char | SString String | SBool Bool | SUnit
    | SList (List Dynamic) | SArray (Array Dynamic) | STuple (List Dynamic)
    | SRecord (List ( String, Dynamic ))
    | SCustom String (List Dynamic)      -- Maybe and Result included
    | SDict (List ( Dynamic, Dynamic )) | SSet (List Dynamic)
    | SOpaque                            -- functions, the opaque list, Json.Value, Dynamic, Witness, Type

inspect  : Dynamic -> Shape
field    : String -> Dynamic -> Maybe Dynamic
ctorName : Dynamic -> Maybe String
elements : Dynamic -> Maybe (List Dynamic)   -- List, Array, Set, tuple
toString : Dynamic -> String
equal    : Dynamic -> Dynamic -> Bool        -- the same as ==

type alias Type = Internal.Type          -- == compares the ids
type alias Witness a = Internal.Witness a
witness : Witness a                      -- typed per use, from a top-level/let annotation or inference
witnessType : Witness a -> Type

type TypeDesc
    = TInt | TFloat | TChar | TString | TBool | TUnit
    | TList Type | TArray Type | TDict Type Type | TSet Type
    | TTuple (List Type)
    | TRecord (List Field)               -- name order
    | TCustom { name : String, args : List Type, ctors : List Ctor }   -- Maybe and Result included
    | TFunction (List Type) Type
    | TOpaque { name : String, args : List Type }   -- the opaque list, and Json.Value, Dynamic, Witness, Type
    | TVar                               -- a leftover type variable

type alias Field = { name : String, type_ : Type }
type alias Ctor = { name : String, args : List Type }

describe : Type -> TypeDesc              -- one level
typeName : Type -> String                -- qualified: "Dict.Dict String (List Main.Shape)"; aliases expanded
```

Elm has no inline type annotations, so a witness is fixed by a top-level or `let` annotation
(`shape : Witness Shape`) or by inference from a signature.

Later versions: v2 `build : Type -> Shape -> Result Error Dynamic`, `fingerprint : Type -> String` (stable across
builds), `fold`, `transform`, `diff`, `defaultOf`, fuzzers from types, a `Bytes.Auto`, and decoded types keeping
their optimised representations; v3 functions (`apply`) and `build` for user opaque types.

## Kernels

All C++ exports are `extern "C"` in `system-kernel-cpp/src/eco-system/Dynamic/DynamicExports.cpp`, under
`ECO_KERNEL_GUARD`, with the ABI of REP_ABI_001 (Int `int64_t`, everything else a 64-bit word, Bool
`alloc::elmTrue()`/`elmFalse()` encoded, never a C `bool`, `check-kernel-abi-bool.sh`).

| Kernel (Elm type) | C++ symbol(s) | Does |
|---|---|---|
| `isSupported : Bool` | `Eco_Kernel_Dynamic_isSupported()` | True (arity 0, as `Terminal.getConfiguration`, TerminalExports.cpp:17) |
| `from : a -> Dynamic` | `..._from_typed(HPtr v, int64_t id)`; `..._from(HPtr)` aborts "typed call expected" | `dyn::makeDynamic(id, v)` |
| `witnessFor : () -> Witness a` | `..._witnessFor_typed(HPtr unit, int64_t id)`; `..._witnessFor(HPtr)` aborts | a ctor-0 Custom with one unboxed Int slot |
| `typeIdOf : Dynamic -> Int` | `..._typeIdOf(HPtr d)` | slot 0 |
| `unsafeValue : Dynamic -> a` | `..._unsafeValue(HPtr d)` | slot 1, as is (the call site unboxes) |
| `children : Dynamic -> List Dynamic` | `..._children(HPtr d)` | children per the walker: list/array/set elements, tuple slots, record fields in name order, ctor arguments, dict `k, v, k, v, ...`; `[]` otherwise |
| `childAt : Int -> Dynamic -> Dynamic` | `..._childAt(int64_t i, HPtr d)` | one child |
| `fieldIndex : String -> Dynamic -> Int` | `..._fieldIndex(HPtr name, HPtr d)` | name-order index of a record field, −1 if absent or not a record |
| `ctorNameOf : Dynamic -> String` | `..._ctorNameOf(HPtr d)` | the constructor's name, `""` if not a custom type |
| `toString : Dynamic -> String` | `..._toString(HPtr d)` | `eco_value_to_string_typed(payload, id)` |
| `typeKind : Int -> Int` | `..._typeKind(int64_t id)` | a kind code (below) |
| `typeName : Int -> String` | `..._typeName(int64_t id)` | the qualified name with arguments |
| `typeArgs : Int -> List Int` | `..._typeArgs(int64_t id)` | element/key/value/tuple/custom-argument type ids |
| `fieldNames : Int -> List String`, `fieldTypes : Int -> List Int` | `..._fieldNames`, `..._fieldTypes` | a record's fields in name order |
| `ctorNames : Int -> List String` | `..._ctorNames(int64_t id)` | a custom type's constructors |
| `ctorArgs : Int -> Int -> List Int` | `..._ctorArgs(int64_t id, int64_t ctor)` | a constructor's argument type ids |
| `functionArgs : Int -> List Int` | `..._functionArgs(int64_t id)` | a function type's arguments then result |

Kind codes (one table in `DynamicExports.cpp` and in `Dynamic/Internal.elm`, each with a comment pointing at the
other): 0 Int, 1 Float, 2 Char, 3 String, 4 Bool, 5 Unit, 6 List, 7 Array, 8 Dict, 9 Set, 10 Tuple, 11 Record,
12 Custom, 13 Function, 14 Opaque, 15 Var.

`equal` is `==` and `hash` is `Eco.Kernel.FNV.hash` (both Elm, no Dynamic kernel): the id slot makes the generic
equality and hashing type-aware.

## Order

Steps 0-1 are runtime and compiler groundwork with no visible behaviour change; 2-3 add the kernels and modules; 4
connects the compiler; 5 adds the E2E tests and documentation; 6 adds the builder Json.Auto needs. Targeted tests
at every step; after any compiler change wipe `~/.eco/0.2.0/packages/eco/system/1.0.0/*artifacts.dat` and
`test/eco-system/eco-stuff` before trusting E2E results (memory note: stale caches). The full gate at the end, on
the user's go.

### Step 0. Groundwork (no behaviour change)

1. Reserved ctor ids in one place. In `runtime/src/allocator/Heap.hpp` (the reserved-tag comment, :455-461) add
   `#define CTOR_DYNAMIC 0xFFFA` and move `CTOR_SEQDICT` there from `SeqDictLayout.hpp:37` (include Heap.hpp
   there). Replace the distinctness asserts at `HeapHelpers.hpp:2051-2053` with one `static_assert` that the array
   {0xFFF0 ... 0xFFF9 (the JSON plan's block), `CTOR_DYNAMIC`, `CTOR_SEQDICT`, `CTOR_Router`, `CONSTANT_TAG`,
   `CTOR_StackFrame`, `CTOR_DICT_RBNODE`} is pairwise distinct. Update the comment at `Utils.cpp:43-45`. Add the
   `maxCtorIndex = 0xFFEF` check to constructor canonicalisation (`Canonicalize/LocalEnvironment.elm:671-680`,
   next to the field and nullary caps) with a compile-error test; the JSON plan's step 0.1 lists this too: do it
   once.
2. `RootedSlots`/`RootedElems` (`runtime/src/allocator/RootedSlots.hpp:45`, :104): add `truncate(size_t n)`
   (`slots_.resize(n); rec_->count = n;`; for `RootedElems` keep a `std::vector<u32> boxedPrefix_` and truncate
   `boxed_` to it) and `set(size_t i, Unboxable v)` keeping the element's kind. Unit tests next to the existing
   tests for these classes, including a forced minor GC after `truncate`.
3. The type-graph accessor. New `runtime/src/allocator/TypeGraph.hpp`/`.cpp`, namespace `Elm::tg`: move
   `g_type_graph` from `RuntimeExports.cpp:3659` and the definition of `eco_register_type_graph` (:3661; keep its
   `extern "C"` declaration in RuntimeExports.h, RuntimeSymbols.cpp:528 uses it). Expose `graph()`,
   `valid(id)`, `info(id)`, `findCtor(id, ctorId)` (moved from `find_ctor`, :3767), `ctorName`,
   `ctorFieldCount` (masks bit 31), `ctorIsBare`, `fieldName(id, slot)`, `fieldType(id, slot)`. Point
   `print_typed_value` and its helpers at it. No output change.
4. Missing type ids fail loudly. `TypeTable.lookupTypeId` (TypeTable.elm:300-309) returns 0 on a miss, which is
   a real id. Make a miss a `System.Crash` naming the new CGEN row (step 1.6). Build the self-compile and the E2E
   corpus once to confirm no miss happens today; if one does, fix its registration first.
5. Record layout check. The type table lays out records from the pre-erasure print type, the heap from the
   post-erasure type; with an erased wrapper over a primitive in a record (`{ a : String, q : Q }`,
   `type Q = Q Float`) they may disagree (unboxed fields come first, `computeRecordLayout`). Add to
   `test/elm/src/EraseWrapperDebugTest.elm`: `-- CHECK: showRec2: { a = "x", q = Q 1.5 }` (and a two-field record
   with an erased wrapper over Int). If it fails, fix `TypeTable.processType`'s record arm to take slot order and
   kinds from the erased field types (`EraseWrappers.eraseType reg.erasable`) while keeping the pre-erasure field
   types for description; the Debug printer is then fixed too.
6. Exit: unit tests, `test/codegen` type-table tests, `test/elm` Debug tests and the elm-tests suite green;
   Debug.toString output unchanged.

### Step 1. Type-table metadata

The table today (TypeTable.elm:201-261; lowered by `TypeTableOpLowering`, EcoToLLVMGlobals.cpp:156-480; read
through `TypeInfo.hpp:120-215`) has field and constructor names but no type names, no type arguments, and no way
to tell Dict, Set, Array, Maybe or a kernel type apart except by guessing from constructor names
(`builtin_container_of`, RuntimeExports.cpp:3780-3792).

1. `TypeInfo.hpp`: add
   ```cpp
   enum class EcoBuiltin : uint8_t { None, Maybe, Dict, Set, Array, JsonValue, Dynamic, Witness, Type, Bytes, Hashed };
   enum : uint8_t { kTypeOpaque = 1, kTypeFunctionBearing = 2 };
   struct EcoTypeMeta {
       uint32_t name_index;   // into strings: "Module.Name" for custom types; 0xFFFFFFFF for structural types
       uint32_t first_item;   // into func_args: a custom type's argument ids; a record's slot indices in name order
       uint16_t item_count;
       uint8_t  builtin;      // EcoBuiltin
       uint8_t  flags;
   };
   static_assert(sizeof(EcoTypeMeta) == 12);
   ```
   and to `EcoTypeGraph`: `const EcoTypeMeta* meta; uint32_t meta_count; uint32_t padding;` with
   `static_assert(sizeof(EcoTypeGraph) == 96)`. `meta == nullptr` means "no metadata" (hand-written test tables).
2. `runtime/src/codegen/Ops.td:529-552`: add `OptionalAttr<ArrayAttr>:$type_meta` to `Eco_TypeTableOp`.
3. `TypeTable.elm`: a `typeMeta` accumulator next to the five existing ones; for each `processType` entry emit
   `[id, nameIdx or -1, firstItem, count, builtin, flags]`:
   - names: `MCustom (ModuleName.Canonical _ m) n args` gives `m ++ "." ++ n`, interned with
     `getOrCreateStringIndex`; items are `List.map (lookupTypeId typeIds) args`;
   - records: items are the slot indices sorted by field name (a name-order walk with no allocation; the printer
     stops sorting with a `std::vector`, :4237-4249);
   - builtin: from `(ModuleName.toComparableCanonical home, name)`: `elm/core:Maybe Maybe`, `elm/core:Dict Dict`,
     `elm/core:Set Set` (Custom or Wrapper), `elm/core:Array Array`, `elm/json:Json.Encode Value`,
     `eco/system:Dynamic.Internal Dynamic`/`Witness`/`Type`, `elm/bytes:Bytes Bytes`, `eco/system:Hash Hashed`;
   - flags from two new sets in `Compiler.IR.Kernel.Visibility`: `opaqueTypes` and its subset
     `functionBearingTypes` (marked *):
     elm/core `Platform.Cmd Cmd`*, `Platform.Sub Sub`*, `Platform Task`*, `Platform ProcessId`,
     `Platform Router`*, `Platform Program`*, `Elm.JsArray JsArray`; elm/json `Json.Decode Decoder`*; elm/bytes
     `Bytes.Decode Decoder`*, `Bytes.Encode Encoder`; elm/regex `Regex Regex`; elm/virtual-dom `VirtualDom Node`*,
     `VirtualDom Attribute`*; elm/browser `Browser.Navigation Key`; elm/file `File File`; elm/http `Http Body`,
     `Http Part`, `Http Header`, `Http Expect`*, `Http Resolver`*; eco/system `SeqDict SeqDict`, `SeqSet SeqSet`,
     `Kv Kv`, `JsArray JsArray`, `FileSystem.Handle Handle`; the elm-explorations linear-algebra and webgl types.
     Structural, not on the list although kernel-owned: `Time Posix`, `Time Zone`, `Browser.Dom Error`, the
     internal `MyCmd`/`MySub`. Verify each module path against the packages in `~/.eco/0.2.0/packages` while
     writing the sets; `scripts/check-kernel-opaque.py` gains the rule "every dummy kernel-owned type is in
     `opaqueTypes` or marked structural".
4. `EcoToLLVMGlobals.cpp`: pack `type_meta` as a 12-byte blob `__eco_type_meta_array` and fill the three new
   `EcoTypeGraph` fields, as the other arrays are (:156-480). Type names add strings: the nullable entry packs a
   string index into 20 bits (:376-395); keep the existing fatal error and note the limit in the CGEN row.
5. `Elm::tg` (step 0.3) gains `builtinOf(id)`, `isOpaque(id)`, `isFunctionBearing(id)`, `typeName(id)` (null for
   structural types), `typeArgCount/typeArg`, `recordSlotInNameOrder(id, k)`. The printer replaces
   `builtin_container_of` with `builtinOf` and `print_wrapper`'s `strcmp(..., "Set_elm_builtin")` with
   `builtinOf(t) == Set`. Output unchanged.
6. invariants.csv: a CGEN row: "One `eco.type_table` per program (CGEN_035). Every type-id constant (Debug and
   Dynamic) is less than the length of `types`, and names an entry registered in a context that reaches
   `generateTrailer` (Backend.elm:216-235); when `type_meta` is present its length equals `types`'; a nullable
   name index fits 20 bits." Fix `mlir-generation.md:159`, which says the table comes after `main` and the kernel
   declarations (it is built before them), and describe `type_meta`.
7. The one-level walker, in `TypeGraph.hpp`, non-allocating, valid until the next allocation:
   ```cpp
   struct Slot { uint64_t bits; uint32_t kind; uint32_t type; };     // kind 0 boxed, 1 Int, 2 Float, 3 Char
   enum class Form { Prim, List, Tuple, Record, Ctor, Dict, Set, Array, Opaque, Function, Var };
   struct View { Form form; Slot slot; uint32_t type; const EcoCtorInfo* ctor; const void* obj;
                 uint64_t inner; uint32_t innerKind; };
   View view(Slot s);   // peels Wrapper, Nullable, Tagged (HEAP_086) and Hashed views; names the ctor of
                        // null-cons words (nullConsTagBits) and of Empty (Maybe: Nothing; else the first nullary)
   uint32_t childCount(const View&); Slot child(const View&, uint32_t i);   // records in name order
   struct ListCursor  { /* wraps alloc::ListCursor, HeapHelpers.hpp:763 */ bool next(Slot&); };
   struct ArrayCursor { /* tree stack[8] + tail; JsArray kind = header.unboxed & 3 */ bool next(Slot&); };
   struct DictCursor  { /* in-order over RBNode 0xFFFF, stack[128] */ bool next(Slot& k, Slot& v); };
   ```
   Move into it the decoding now inside `print_typed_value` (:4002-4442): list cells (:4049-4119), tuples
   (`tupleFieldKind`), records, custom (`print_custom_heap` :3936), null-cons and Empty, tagged (:4377-4407),
   nullable, wrapper (`print_typed_slot` :3722), `array_elem_type_id` (:3872), `print_dict_entries` (:3797),
   `print_array_tree` (:3848), the Hashed case (:4330-4344). The printer keeps its recursion, depth cap and every
   output string, and calls the walker.
8. Tests: new `compiler/tests/Compiler/GenerateMlir/TypeTableTest.elm` (names with arguments, builtin kinds, the
   flags, record name order, `type_meta` length; test-layout rule: tests in the source's folder); new
   `test/allocator/TypeGraphTest.cpp` with a hand-built static `EcoTypeGraph` fixture registered and restored with
   RAII (no unit test builds a graph today), covering `view`/`child`/the cursors on every form including Wrapper,
   Nullable, Tagged and Hashed views, and asserting `eco_value_to_string_typed` strings; new
   `test/codegen/type_table_meta_llvm.mlir` for the packed layout. Must stay green: the six `test/codegen`
   type-table and `dbg_*` tests, `compiler/tests/.../TypeTableUniqueness`, `DbgTypeIds`, `TypedDebugValuesTest`,
   and the Debug E2E tests (`test/elm/src/DebugToStringTest`, `EraseWrapperDebugTest`,
   `EraseWrapperNullableDebugTest`, `TaggedUnionTest`, `NullableSpareWordTest`, `DebugLogRecordTupleFieldTest`,
   `DebugValueContextTest`, `MaybeMapToStringTest`, `DebugToStringAsValueTest`; eco-system `HashedTest`,
   `HashedViewTest`; `test/elm-core/src/DebugToStringTest.elm`; the conformance files that use Debug).
9. Exit: those green; the self-compile's table grows by the metadata only.

The MLIR split needs no work: the split runs after `eco.type_table` became LLVM globals, there is one
`__eco_type_graph` per program, and ids are integer constants (EcoSplit.cpp:231-243, EcoBackend.cpp:5197-5206).

### Step 2. The runtime C++ API

In the runtime library, not in the eco/system kernel: eco/system libraries never link each other or elm-kernel-cpp
(`system-kernel-cpp/CMakeLists.txt:27-30`), and Json.Auto's kernel must use this API.

1. New `runtime/src/allocator/DynamicHeap.hpp`, namespace `Elm::dyn`:
   ```cpp
   HPointer makeDynamic(uint32_t typeId, HPointer payload);   // ctor CTOR_DYNAMIC, unboxed = 0x1 (slot 0 Int, slot 1 boxed)
   bool     isDynamic(const void* obj);                       // Tag_Custom && ctor == CTOR_DYNAMIC && size == 2
   uint32_t typeIdOf(HPointer d);
   HPointer payloadOf(HPointer d);                            // every bit of the word, tags included
   HPointer makeWitness(uint32_t typeId);                     // ctor 0, one unboxed Int slot (HEAP_046)
   HPointer dynamicOfSlot(tg::Slot s);                        // a child: boxes a raw Int/Float/Char (alloc::boxElement,
                                                              // HeapHelpers.hpp:1942) so the payload stays kind 0
   ```
   `makeDynamic` copies `custom1` (HeapHelpers.hpp:1407-1418) for two slots through `eco_alloc_with_roots`
   (RuntimeExports.cpp:244). The payload is whatever word arrived (a boxed primitive, a HEAP_086 tagged word, a
   null/spare word, a Hashed view): legal in a kind-0 slot (the collector's `retarget` keeps `WORD_KEEP_MASK`,
   Heap.hpp:352-376). Never route it through `Export::toPtr`. Under `ECO_HEAP_VALIDATE`, assert that a payload at
   a primitive Int/Float/Char type (or a Wrapper of one) is the matching `Tag_*` box.
2. The readers behind `children`/`childAt`/`fieldIndex`/`ctorNameOf`: copy the children of `view(payload)` into an
   `alloc::RootedElems` during the walk (no allocation while walking), then allocate one Dynamic per child with
   `dynamicOfSlot` and the list with `listFromPointers` (HeapHelpers.hpp:1123). One root record per call
   (`check-root-bounded.py`).
3. `runtime/src/allocator/ElmCoreContainers.hpp` (namespace `Elm::alloc`), for the builder (step 6):
   - move `buildElmArrayFromElements` and its helpers `jsArrayFromValues`, `jsArrayFromSlice`, `makeArrayNode`
     from `elm-kernel-cpp/src/json/JsonExports.cpp:626-690` (now `static`) and point `JsonExports.cpp` at it;
   - `dictFromSorted(const RootedElems& kv, size_t base, size_t n, u8 keyKind, u8 valKind)`: a balanced
     red-black tree, recursing on index ranges (depth ≤ ⌈log2 n⌉ + 1), subtrees first, each result pushed on one
     `RootedSlots` scratch stack (not a `StackRootGuard` per level); a node is
     `alloc::custom(CTOR_DICT_RBNODE, {colour, k, v, l, r}, {0, kk, vk, 0, 0})`, colour the null-cons word for
     Red (0) or Black (1), the deepest level Red unless it is the root, the empty dict the null-cons word for
     index 1 (the pattern of `buildHeadersTree`, HttpExports.cpp:258-282; re-express it with this);
   - `compareComparable(Unboxable a, u8 ka, Unboxable b, u8 kb, uint32_t typeId)`: Elm `compare` for the
     comparable types (Int; Float with `compareFloat`'s rules, Utils.hpp:84-88; Char; String via
     `StringOps::compare`, StringOps.hpp:2179; List element by element with a cursor; tuples slot by slot). The
     runtime can't call elm-kernel-cpp's `Utils::cmp3` (Utils.cpp:503). A parity unit test against `cmp3`.
4. Tests: `test/allocator/DynamicHeapTest.cpp` (model on `TaggedWordGcTest.cpp`): a Dynamic with an `ElmInt`
   payload against one built from a raw child (`dynamicOfSlot`), `==` and `eco_hash_value` equal; a tagged payload
   and the same address with another tag, unequal; a spare word against Empty, unequal; different ids, unequal;
   the payload's tag bits survive a forced minor GC; `dictFromSorted` and `buildElmArray` at sizes 0, 1, 2, 31,
   32, 33, 1000, read back with the cursors and validated under `ECO_HEAP_VALIDATE`. Register in
   `test/CMakeLists.txt` (as `HashedValueTest`, :153) and `test/main.cpp` (:60, :1274).
5. Exit: unit tests green, also in the validate build.

### Step 3. The modules, kernels and JS stubs

Template: `system-kernel-cpp/src/Hash.elm` (annotated wrappers over `Eco.Kernel.FNV`), `FNVExports.cpp`,
`DomExports.cpp` (`ECO_KERNEL_GUARD`, `enc`/`dec`), `Eco/Kernel/Dom.js` (imports of package constructors).

1. `system-kernel-cpp/elm.json`: add `"Dynamic"` and `"Dynamic.Type"` to `exposed-modules`. `Dynamic.Internal`
   is not exposed.
2. `src/Dynamic/Internal.elm` declares `type Dynamic = Dynamic` (a dummy, as elm/json's `Decoder`),
   `type Witness a = Witness Int`, `type Type = Type Int`, and wraps every kernel in an annotated top-level
   function whose body is the *eta-expanded* call, never point-free (an inline kernel reference gets no type
   constraint, TYPE_KERNEL_001; a point-free alias stays one polymorphic specialization, AliasForward.elm:245, and
   loses the use type):
   ```elm
   -- Must stay eta-expanded: the compiler gives each specialization of this function its own type id.
   from : a -> Dynamic
   from v =
       Eco.Kernel.Dynamic.from v

   witnessFor : () -> Witness a
   witnessFor u =
       Eco.Kernel.Dynamic.witnessFor u

   unsafeValue : Dynamic -> a
   unsafeValue d =
       Eco.Kernel.Dynamic.unsafeValue d

   typeKind : Int -> Int
   typeKind id =
       Eco.Kernel.Dynamic.typeKind id

   -- ... one per kernel in the table, plus:
   fnvHash : a -> Int
   fnvHash v =
       Eco.Kernel.FNV.hash v

   witnessId : Witness a -> Int
   witnessId (Witness i) =
       i
   ```
   plus the kind-code constants.
3. `src/Dynamic/Type.elm`: `witness = Internal.witnessFor ()`; `typeOf w = Internal.Type (Internal.witnessId w)`;
   `describe (Internal.Type i)` cases on `Internal.typeKind i` and builds `TypeDesc` from `typeArgs`,
   `fieldNames`/`fieldTypes`, `ctorNames`/`ctorArgs`, `functionArgs`, `typeName`; `name` is `typeName`.
4. `src/Dynamic.elm`:
   ```elm
   to : Dynamic -> Result Error a
   to d =
       toAs Dynamic.Type.witness d

   toAs : Witness a -> Dynamic -> Result Error a
   toAs w d =
       if not isSupported then
           Err NotSupported

       else if Internal.witnessId w == Internal.typeIdOf d then
           Ok (Internal.unsafeValue d)

       else
           Err (TypeMismatch { expected = Dynamic.Type.typeOf w, actual = typeOf d })
   ```
   `inspect d` cases on `typeKind (typeIdOf d)`: primitives `SInt (unsafeValue d)` and so on; List `SList
   (children d)`; Array `SArray (Array.fromList (children d))`; Tuple `STuple`; Record `SRecord` zipping
   `fieldNames` with `children`; Custom `SCustom (ctorNameOf d) (children d)`; Dict pairs up `children`; Set
   `SSet`; Function, Opaque and Var `SOpaque`. `field n d` is `fieldIndex n d` then `childAt`; `ctorName` maps
   `""` to `Nothing`; `elements` for List, Array, Set, Tuple; `equal a b = a == b`; `hash = Internal.fnvHash`.
5. `src/Eco/Kernel/Dynamic.js` (header as `Dom.js:1-8`: `import Elm.Kernel.Debug exposing (toString)`,
   `import Elm.Kernel.List exposing (Nil)`, `import Dynamic.Internal as Internal exposing (Witness)`); `F2`/`F3`
   for multi-argument functions (`Stream.js:2459`): `isSupported = false`; `from = function(v) { return
   { $dyn: v }; }`; `witnessFor = function(u) { return __Internal_Witness(0); }` (never a literal `{ $: ... }`:
   dev and prod differ); `typeIdOf` 0; `unsafeValue = function(d) { return d.$dyn; }`; `children` `__List_Nil`;
   `childAt` returns its argument; `fieldIndex` −1; `ctorNameOf` `''`; `toString = function(d) { return
   __Debug_toString(d.$dyn); }`; `typeKind` 14 (Opaque); `typeName` `'<unknown>'`; the list readers
   `__List_Nil`. Under JS `to` returns `Err NotSupported`, `inspect` `SOpaque`, `describe` `TOpaque`, and `==`
   compares payloads (no ids exist).
6. `src/eco-system/Dynamic/DynamicExports.cpp`: the exports in the Kernels table over `Elm::dyn` and `Elm::tg`;
   helpers in an anonymous namespace (`check-kernel-c-symbols.sh`). `system-kernel-cpp/CMakeLists.txt`: add
   `eco_system_module(Dynamic POSIX src/eco-system/Dynamic/DynamicExports.cpp)` near :323.
   `runtime/src/codegen/CMakeLists.txt:842`: add `Dynamic` to `ECO_SYSTEM_MODS` (that one list drives the link
   into eco, the JIT and AOT test binaries, eco-boot-native and the bundle).
7. Visibility (`compiler/src/Compiler/IR/Kernel/Visibility.elm`):
   - `kernelOwned` (:72): `("eco/system:Dynamic.Internal", "Dynamic")` and `("eco/system:Dynamic.Internal",
     "Witness")` (C++ builds and reads them; `Witness` must not be erased). `Type` goes in `checkedSafe` (Elm
     builds it; kernels see only Ints).
   - `kernelUse`, following `FNV.hashed`/`value` (:341-343), which build or read an object and only move the `a`:
     `from`, `unsafeValue`, `typeIdOf`, `children`, `childAt`, `fieldIndex`, `ctorNameOf`, `toString` are
     `Inspects [ ( "eco/system:Dynamic.Internal", "Dynamic" ) ]`; the Int-only type readers need no entry (their
     signatures mention only builtins; confirm with `check-kernel-opaque.py`). `witnessFor` was unlisted
     at first, which closed deny-all and pinned every witnessed type to its plain heap form; since
     plans/json-value-native-representation.md step 7.2 it is listed (`Inspects` its `Witness`), and the builder
     builds the optimised forms.
   - Rows in `design_docs/elm_kernel_functions.csv` in the format of :21-23.
8. Facts (`compiler/src/Compiler/IR/Kernel/Facts.elm`, copy the FNV rows :536-566): `from` (`params =
   [POwned]`, `GcFixed 1`), `witnessFor` (`[PBorrowed]`, `GcFixed 1`), `unsafeValue` (`[PBorrowed]`,
   `resultAliases = [0]`, `GcNone`), `typeIdOf`/`typeKind`/`fieldIndex` (`GcNone`), the list and string readers
   (allocating, `GcUnbounded`), `isSupported` (`GcNone`). `Facts.splitSymbol` (:436-470) strips `_Int`, `_Float`,
   `_Char`: add `_typed`, so `from_typed` and `witnessFor_typed` find their rows (Debug's `_typed` symbol is
   emitted outside the Facts lookup; check that adding `_typed` changes nothing for it). No `KernelSetFacts` rows:
   rule 2 (`KernelSetFacts.elm:66-68`, erasure into a parameterless opaque type) refuses `from` a licence, and
   the rest take no functions; so no licence CSV rows either.
9. `system-kernel-cpp/README.md:11-17` says every module works under JS: change it to name Dynamic (and later
   Json.Auto) as native only; add `Dynamic` to the module list (:20-63). Regenerate the checked-in `docs.json`
   (`pnpm docs:check`). Doc comments on every exposed function say "native only" and describe the JS behaviour.
10. Exit: eco builds; `check-kernel-homes.sh`, `check-kernel-abi-bool.sh`, `check-kernel-c-symbols.sh` and
    `check-kernel-opaque.py` pass (build once first: the last reads the package cache); a C++ unit test
    (`test/allocator/DynamicKernelTest.cpp`, with the step 1 fixture graph) calls every export directly
    (declared `extern "C"` in the test, as `HashedValueTest.cpp:11-23` does).

### Step 4. The compiler: type ids, checks, codegen

The mechanism: the eta-expanded wrappers in `Dynamic.Internal` are ordinary Elm definitions, so both
monomorphization engines specialize them per use type (specs are keyed by the full type, IR/Mono.elm:55-66 and
869-945), and inside each specialization the kernel call has a concrete argument or result type. A post-mono pass
copies that type into `CallInfo.printType`, which every later pass already keeps: `Traverse.mapCallInfoTypes`
(IR/Mono/Traverse.elm:1730) doesn't erase it, `GlobalOptimize.elm:734` copies it, the AbiCloning fingerprint
includes it (:3864-3873), and CSE and `CafDedupe` compare it, so `from (A 1)` and `from (B 1)` are never merged
even when A and B both erase to Int. No new pre-mono pass, no `TypedKernelValues` or `alwaysPolymorphicModules`
change, no engine change.

1. New `compiler/src/Compiler/Monomorphize/DynamicTypes.elm`, `run : Mono.MonoGraph -> Result String
   Mono.MonoGraph`, structured as `ValidateLimits.check` (`Array.foldr` over nodes, `specName`), rewriting with
   `Traverse.mapExpr`. For every `MonoCall r (MonoVarKernel _ "Eco" "Dynamic" n _) args t ci`:
   - `n == "from"`: `ci.printType = Just (Mono.typeOf arg)`;
   - `n == "witnessFor"`: `t` is `MCustom _ "Witness" [u]`; `ci.printType = Just u`;
   - any `MonoVarKernel _ "Eco" "Dynamic" ("from" | "witnessFor")` outside a call's callee position is a crash
     ("Dynamic kernels must be called through Dynamic.Internal's eta-expanded wrappers").
   It runs on closed, pre-erasure types: immediately after `pruneUnreachableSpecs` (whose type closing,
   Prune.elm:273-277, doesn't reach `printType`) and before MonoOpt. Wire it as `Steps.checkDynamic` in
   `Pipeline/Steps.elm`, called in `Builder/Generate.elm` (next to `validateStageArityLimit`, :978; confirm that
   point is after pruning and before erasure, and move it if not), `tests/TestLogic/TestPipeline.elm` (:629) and
   `tests/Compiler/PackageCompilation.elm` (:631).
2. The checks, in the same walk, on the `printType` of each `witnessFor` call:
   - `hasFunction`: a worklist over the MonoType with a visited set keyed by `Mono.layoutKeyOf` (recursive types):
     `MFunction` → True; `MList`/`MTuple`/`MRecord` → their parts; `MCustom` → its arguments, plus the field types
     of every constructor in `Mono.layoutMapGet t graph.ctorShapes`, plus True if its `TypeRef` is in
     `Visibility.functionBearingTypes` (a dummy opaque type hides its closures from `ctorShapes`);
   - `hasLeftoverVar`: any `MVar _ CEcoValue` (`Mono.containsAnyMVar`; no `CNumber` remains after Prune).
   `from` has no check: it accepts every type. Report: `Err ("DYNAMIC TYPE\n" ++ messages)`. Each message names
   the use outside eco/system: find the specs reached from user code that lead to the offending `witnessFor` call
   (walk callers within eco/system) and report each `MonoVarGlobal` reference to one of them from a spec outside
   the eco/system package, with its region and `specName`; fall back to the kernel site. `Exit.elm:2758-2783`:
   add a `"DYNAMIC TYPE"` branch (`Help.report "DYNAMIC TYPE"`, advice: "Dynamic.witness, to, toAs and
   Json.Auto.decoder need a concrete type without functions; they are native only") so it isn't reported as a
   compiler bug (`isProgramCondition`, :2698).
3. `IR/Mono.elm:4543-4547`: `printType`'s comment adds "also the use type of the Dynamic kernels `from` and
   `witnessFor`, always set, by `Monomorphize.DynamicTypes`".
4. Codegen (`GenerateMlir/Expr.elm`, next to the `("Debug","toString")` arm, :4241-4297; match on
   `kernelPrefix == "Eco"` and home `"Dynamic"`): arms for `"from"` and `"witnessFor"`, copying the Debug arm:
   the type id is `Ctx.getOrCreateTypeIdForMonoType` (Context.elm:678) of `callInfo.printType`, crashing if it is
   `Nothing`; box the argument if it isn't `!eco.value` (`eco.box`, as the Debug arm does); emit
   `Ops.arithConstantInt` and `Ops.ecoCallNamed "Eco_Kernel_Dynamic_from_typed" [(v, ecoValue), (id, ecoInt)]`
   (or `..._witnessFor_typed`), result `!eco.value`. Thread the returned context (an id registered in a dropped
   context is reused for another type; step 1.6's row). `unsafeValue` stays on the generic path
   (`genericKernelCall`, :4042-4096): its ABI result is `!eco.value` and `coerceResultToType` (:1576) unboxes it at
   an Int, Float or Char use; the kernel never unboxes.
5. Constructor shapes for witnessed types. A type reached only through a `witness` (a type Json.Auto decodes but
   the program never constructs) must still be described with its constructors. `printShapes` is the pre-erasure
   `ctorShapes` snapshot (EraseWrappers.elm:1213-1218), computed from node types
   (`Monomorphize/Analysis.elm:552`, `computeCtorShapesForGraph`). Test it (step 5.2); if the type is missing,
   make `computeCtorShapesForGraph` also walk `CallInfo.printType`.
6. Tests (compiler unit, `compiler/tests/Compiler/Monomorphize/DynamicTypesTest.elm`): `printType` is set for
   `from` and `witnessFor` in each spec; a value use of `Dynamic.from` (`List.map Dynamic.from xs`) is covered; the
   checks fire for functions, nested functions, `Cmd`, `Decoder`, leftover variables, and not for `from`; the
   "outside eco/system" location.
7. invariants.csv: the CGEN row: "The last operand of every `Eco_Kernel_Dynamic_from_typed`/`witnessFor_typed`
   call is an i64 `arith.constant` naming an `eco.type_table` entry of the pre-erasure use type."
8. Exit: elm-tests green; self-compile unchanged (no Dynamic use).

### Step 5. End-to-end tests and documentation

Tests in `test/eco-system/src/Dynamic*Test.elm` (process-output mode: the `-- CHECK:` lines are the expected
output, `test/eco-system/EcoSystemTest.hpp`; JS run by `run-js-e2e.js --project eco-system`, which also records
the lines). Every printed line must be identical under both backends: compute each check as `if
Dynamic.isSupported then <native check> else <JS check>` and print `name: True`. Run with
`TEST_FILTER=Dynamic cmake --build build --target full` and `--target run-js-e2e`; AOT also runs eco-system, which
exercises the MLIR split.

1. Round trips: `from`/`to` at Int, Float, Char, Bool, String, unit, List, Array, tuples, records, custom types,
   Maybe, Result, Dict, Set, a recursive type, a Value; at erased wrappers over Int/Float/String (`to` at the
   wrapper type matches `from`'s id); at a nullable Maybe and a tagged union (optimised representations round
   trip); mismatches give `TypeMismatch` with the right `name`s.
2. Witnessed-only types: `toAs (witness : Witness Shape)` where `Shape` is never constructed in the program;
   `describe` of it lists its constructors (step 4.5).
3. Specialization: a polymorphic arity-0 CAF over `witness` (Json.Auto's `decoder` shape) used at two types, and
   two user CAFs `w1 : Witness A`, `w2 : Witness B`, give distinct ids; `from (A 1)` and `from (B 1)` with A and B
   wrappers over Int that erase keep distinct ids through CSE, CafDedupe and inlining.
4. `inspect`, `field`, `ctorName`, `elements` at every kind, including the optimised representations and records
   with erased-wrapper fields (step 0.5); `inspect` of a Dynamic of a Value, of a Dynamic and of a function is
   `SOpaque`; `toString` against `Debug.toString` (native branch only: under `--optimize` JS prints
   `<internals>`).
5. `describe` and `name` at every kind, including `TOpaque` for the opaque list and for Value/Dynamic/Witness/Type,
   `TFunction` (through `from` of a record with a function field), and `TVar` (`from []`).
6. Equality and hashing (native branch only; each True case also through a `SeqSet` holding both, which must keep
   one entry): `from 1 == from 1.0` False; `from (E.int 1) == from 1` False; `from ( 1, 2 ) == from [ 1, 2 ]`
   False; a value of an erased-wrapper type built at two sites, equal; two different Dynamics unequal (this also
   guards against `==` being folded for the dummy `type Dynamic = Dynamic`; if it fails, give the dummy a field);
   `from (E.int 1) == from (E.float 1.0)` True, `-- XFAIL-NATIVE:` until the JSON plan's step 3 gives `eqHelp` its
   JSON branch.
7. A codegen check: `-- CHECK-MLIR: Eco_Kernel_Dynamic_from_typed` with a constant operand (as
   `HashedViewTest.elm:32-33`).
8. Compile errors: `-- COMPILE-ERROR:` with `-- CHECK: -- DYNAMIC TYPE -` and the message, plus `-- SKIP-JS:`
   (the JS runner doesn't support COMPILE-ERROR; AOT skips them), for: `witness` at a function, at a record with a
   function field, at `Cmd msg`, at a leftover variable; and that `from` at a function type compiles (an E2E
   test). Template `test/eco-divergence/src/MonomorphizationErrorAShaderTest.elm`.
9. invariants.csv: a HEAP row: "`CTOR_DYNAMIC` (0xFFFA): a Custom with 2 slots (slot 0 the type id, unboxed Int;
   slot 1 the payload, boxed, any word a boxed slot may hold: boxed primitive, HEAP_086 tagged word, null/spare
   word, Hashed view). Kernel-internal: no compiled code reads its slots, so HEAP_046's typed-slot rule doesn't
   apply to slot 1." And `Witness`: kernel-owned, ctor 0, one unboxed Int.
10. Exit: all Dynamic tests pass natively (JIT and AOT) and under JS.

### Step 6. The builder (internal, for Json.Auto)

`runtime/src/allocator/DynamicBuilder.hpp`/`.cpp`, `Elm::dyn::Builder`: builds a value of a given type id from a
stream of parts, in the plain heap forms. Iterative, with an explicit frame vector on the C++ heap: depth costs no
native stack; the only native recursion is `dictFromSorted` (log n) and `compareComparable` on nested key types.

```cpp
class Builder {
public:
  explicit Builder(const EcoTypeGraph* g);
  void putInt(int64_t); void putFloat(double); void putChar(uint32_t); void putBool(bool); void putUnit();
  void putString(HPointer s);                 // any String form; Empty is ""
  void putValue(Unboxable v, uint8_t kind);   // a Json.Value or Dynamic field, stored as given
  bool beginList(uint32_t typeId); bool beginArray(uint32_t typeId); bool beginTuple(uint32_t typeId);
  bool beginRecord(uint32_t typeId);          // pushes one placeholder per field, of its static kind
  bool selectField(HPointer name);            // the next value fills that slot (RootedElems::set)
  bool beginCtor(uint32_t typeId, HPointer ctorName);  // nullary: pushes the constant and returns
  bool beginMaybe(uint32_t typeId, bool just);
  bool beginDict(uint32_t typeId); bool beginSet(uint32_t typeId);   // children k, v, k, v ... / k, k ...
  bool end();                                 // builds the top frame from stack[base, top), truncates, pushes it
  bool finish(HPointer* out);
  const char* error() const;                  // why a begin/end returned false (wrong kind, missing field, ...)
private:
  struct Frame { uint32_t typeId; EcoTypeKind kind; uint32_t ctor; uint32_t base; uint32_t expected; std::vector<bool> seen; };
  std::vector<Frame> frames_;
  alloc::RootedElems stack_;                  // the one root record
};
```

1. Forms, each with the helper to use:

   | Value | Built with |
   |---|---|
   | Int/Float/Char in a slot | raw `alloc::unboxedInt/Float/Char` (HeapHelpers.hpp:360-381), kind 1/2/3 |
   | Bool, unit, `{}`, `[]`, `""` | `alloc::elmTrue/elmFalse/unit/emptyRecord/listNil/emptyString` (:206-241) |
   | String | the given String |
   | Record | `alloc::record(values, kinds)` (:1450), values in the table's slot order, kinds from the field types |
   | Custom with fields | `alloc::custom(ctor_id, values, kinds)` (:1374) |
   | Nullary constructor | `alloc::custom(ctor_id, {}, {})`, which returns `nullConsWordFor(ctor_id)` (never a 0-field Custom, HEAP_044) |
   | Maybe | `Just`: `alloc::justKind(v, kind)` (:1420); `Nothing`: `alloc::nothing()`, the Empty constant (HEAP_010), recognised by `builtinOf == Maybe`, never by name |
   | Tuple | `alloc::tuple2/tuple3(..., mask)` (:1274, :1290), mask = k0 \| k1<<2 \| k2<<4 |
   | List | `alloc::cons(head, tail, headKind)` (:580) from the last element in one `end()`, or `listFromUnboxables` (:1212); head kind from the element type |
   | Array | `alloc::buildElmArray` (step 2.3) |
   | Dict | sort the key positions with `compareComparable` (`std::stable_sort` over indices; keep the last of equal keys, as `Dict.fromList`), then `alloc::dictFromSorted` |
   | Set | its Dict with unit values, then the plain wrapper `alloc::custom1(0, dict, 0)`, or the Dict itself when the table marks Set as a Wrapper (`builtinOf == Set` with kind Wrapper) |
   | `Json.Value` / `Dynamic` field | stored as given, kind 0 |

   Wrapper, Nullable and Tagged kinds were refused at first (`witnessFor` pinned every type the builder was used
   for); plans/json-value-native-representation.md step 7.2 added them: an erased Wrapper is its field (with the
   field's kind), a Nullable type's null word and bare value, a Tagged type's tagged words (HEAP_086).
2. GC: build bottom-up and never write into a published object; each helper roots its own arguments when they
   are read from the stack immediately before the call; one root record for the whole build
   (`check-root-bounded.py`; the root range stack holds 65,536 records, RootSet.hpp:110). Allocation failure aborts
   (HEAP_017), so type checks come before allocating.
3. Tests: `test/allocator/DynamicBuilderTest.cpp` with the fixture graph: every form, nested; deep lists (10^6
   elements) and deep nesting (10^4 levels) without native recursion; Dict with duplicate and unsorted keys of each
   comparable type; Set; Maybe at every level; records with unboxed fields; GC pressure (`requestMinor` between
   parts); results equal (`==`) to the same values built by compiled Elm code and read back with the walker;
   validate build.
4. Exit: green, including the validate build; the JSON plan's step 6 can start.

## Constraints

- Breaks parametricity for code that uses it, deliberately; monomorphization is unaffected.
- Type ids are per build: compare them in O(1) within a program; anything persisted needs v2's fingerprints.
  `hash` includes the id.
- Type aliases are expanded by monomorphization, so `name` shows `{ age : Int, name : String }`, not `Person`.
- Leftover type variables become `MVar CEcoValue` (MONO_021) and share one id, so `from []` has the id of
  `List <var>`: such a Dynamic can only be inspected (`witness` there is a compile error). Number variables close
  to Int, so `from [ 1, 2 ]` matches `List Int`.
- `from` accepts function types (the closure is moved, never called); `witness` rejects any type containing a
  function or a function-bearing opaque type, because lambda-set specialization may assume it knows every closure
  a call site receives, and type ids ignore lambda sets (`Mono.elm:63-66`). `inspect` of a function is `SOpaque`.
- Witnessed types (and so every type Json.Auto decodes) are pinned to their plain heap forms program-wide.

## Implementation notes (2026-12-07)

Implemented as above, with these differences from the text, each for a reason found while doing it:

- Type metadata items have their own array: `EcoTypeGraph` gained `meta`/`meta_count` and
  `meta_items`/`meta_item_count` (112 bytes), and `type_meta` entries are `[name_index, builtin, flags,
  item...]`; the items do not share `func_args`.
- `CTOR_SEQDICT` stays in `SeqDictLayout.hpp` (`check-ctor-tags.sh` reads it there); the one distinctness
  `static_assert` lives there too, where every reserved tag is visible. `Heap.hpp` defines `CTOR_DYNAMIC` and
  `CTOR_RESERVED_MIN` and lists the range. The comment in `elm-kernel-cpp/src/core/Utils.cpp` is unchanged:
  that file is pinned by the kernel licence manifest, and a comment edit would need re-audit rows for every
  kernel licensed against it.
- `buildElmArray` is a copy in `ElmCoreContainers.hpp`, not a move out of `JsonExports.cpp` (also pinned);
  the JSON plan's step 1, which rewrites that file, can switch it over.
- The Builder takes field and constructor names as `std::string_view`, and `putValue(HPointer)`.
- The printer keeps its own decoding and uses `TypeGraph.hpp` for the graph, `builtinOf` (Dict, Set, Array)
  and constructor lookup; the walker is separate code following the printer's decoding, tested against it
  (TypeGraphTest), rather than a port of the printer onto the walker.
- Tests: the type-table checks are a catalogue test, `compiler/tests/TestLogic/Generate/CodeGen/TypeTableMeta`,
  over every SourceIR program (metadata shape, record name order, and records in heap layout order), not a
  hand-built unit test; `DynamicTypes` is covered end to end (`DynamicCodegenTest`'s CHECK-MLIR, the three
  `DynamicWitness*ErrorTest` compile errors, the specialization and value-use lines of
  `DynamicRoundTripTest`) rather than by an Elm unit test over a hand-built graph. C++ unit tests:
  `test/allocator/RootedSlotsTest.cpp`, `TypeGraphTest.cpp` (walker, cursors, containers, comparator, Dynamic
  objects, builder, the kernel exports) over `TypeGraphFixture.hpp`.
- `scripts/check-kernel-opaque.py` also requires every dummy kernel declaration to be in
  `Visibility.opaqueTypes` (primitives, the two phantom FileSystem access tags and the builtins exempt).
- Step 0.5: the table now lays records out from their erased field types (`TypeTable.heapRecordLayout`),
  made together with the new `EraseWrapperDebugTest` lines rather than after watching them fail, so whether
  the old table printed those records wrongly was not checked.
- Invariant rows: CGEN_099 (type ids), CGEN_100 (Dynamic type ids), HEAP_092 (the Dynamic object).

## Review log (2026-12-07)

First review: `TypedDebugValues` makes no `VarKernel`s; a bare `witness` loses its type; `setPrintType` can't
recover `to`/`witness` types; `to` builds Elm structures; `Dynamic`/`Type` imported each other; a top-level `Type`
module clashes with application modules; `kernelOwned` entries; function types nested anywhere; `CTOR_DYNAMIC`
reserved; the builder's Set, nullary constructors and leaves; the printer doesn't guess Json.Value; leftover
variables share an id; `SKIP-NATIVE` dropped; `SFunction` removed.

Second and third reviews (equality and the Dynamic/Value split, with the JSON plan): JS `from` keeps its payload;
`describe`/`inspect` of Value, Dynamic, Witness and Type are opaque; one shared `static_assert` over the reserved
range; equality and hashing tests.

Lowering (four investigations of the code), changed:

- No pre-mono forwarding pass: the kernels are called from eta-expanded wrappers, which both engines specialize;
  a post-mono pass (`DynamicTypes`) records the use type in the existing `CallInfo.printType` after Prune (which
  would leave number variables in a field set during mono). No engine, `TypedKernelValues` or
  `alwaysPolymorphicModules` change.
- The id travels on `_typed` symbols, as `Debug.toString`'s (one ABI per symbol, CGEN_038/KERN_006);
  `Facts.splitSymbol` strips `_typed`.
- `unsafeValue` needs no id and doesn't unbox: the call site's `coerceResultToType` does. `from` receives its
  payload already boxed; the kernel stores the word as is.
- Runtime forms of `Witness` (kernel-owned Custom with an unboxed Int) and `Type` (`type Type = Type Int`, built in
  Elm) defined; the types and kernel wrappers live in a non-exposed `Dynamic.Internal`.
- Kernels return only primitives, lists and Dynamics; `Shape`, `TypeDesc`, `Result` and `Error` are built in Elm.
  `equal` and `hash` are Elm.
- The C++ API lives in the runtime library (eco/system libraries can't link each other or elm-kernel-cpp); Dict-key
  comparison is a runtime comparator; the Array builder moves to the runtime.
- Visibility: `Inspects [Dynamic]` (the `FNV.hashed` precedent), not `Transparent`; no `KernelSetFacts` rows (rule
  2 refuses `from`) and so no licence CSV rows.
- Type-table metadata as a parallel `type_meta` array (names, arguments, builtin kinds including Maybe, opaque and
  function-bearing flags, record name order); `lookupTypeId` misses crash; the MLIR split needs nothing.
- `Nothing` is Empty, not a null-cons word: the builder recognises Maybe by its builtin kind.
- Possible record-layout mismatch between the pre-erasure table and the post-erasure heap: checked first (0.5).
- Witnessed-only types need their constructor shapes (4.5).
- `from` accepts every type: the function ban applies at `witness`, where values come out; so Json.Auto can encode
  a record holding a `Cmd` (the JSON plan's O4 sentinel) while decoding into one stays a compile error.
- Error reporting: a `DYNAMIC TYPE` report title, located at the user's call outside eco/system.
- Tests print identical lines on both backends; COMPILE-ERROR tests need `SKIP-JS`.
