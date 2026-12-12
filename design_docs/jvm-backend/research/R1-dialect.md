# R1 — The eco dialect as a JVM-lowering input

Research for a backend that lowers eco-dialect MLIR straight to JVM bytecode. Everything below is read-only analysis of `/work`. Line citations are to the working tree as of 2026-12-12.

## 0. Read this first: three generations of "what the compiler emits"

- **Corpus (Nov 30).** The 654 files under `/work/build/test/elm/eco-stuff/mlir/*.mlir` are MLIR bytecode, not text. Each starts with `ML\xEFR`. They were written on 2026-11-30 at 14:52 and match the `ecoc` build of 14:46.
  - I dumped them to text twice, in scratch:
    - `ecoc --emit=mlir`, which writes the parsed module to stderr (`ecoc.cpp:537-539`), into `/tmp/jvm-plan/text/`.
    - `mlir-opt --allow-unregistered-dialect --mlir-print-op-generic` into `/tmp/jvm-plan/gen/`. In this form every op shows its stored attributes.
  - All the statistics come from the generic dump.
- **Self-compile (Dec 6).** `/tmp/x7k/repo/build/compiler/build-kernel/bin/eco-compiler-boot.mlir` is the Stage-7a MLIR of the whole compiler: 57,137 functions and 954,964 ops. It comes from another checkout at commit 7d2b5e8 (`/tmp/x7k/BOOTSTRAP.md`), and I used it as a supplementary sample of a large program built by a newer compiler.
  - The Nov-30 `ecoc` **cannot parse it**: `unknown type span.cursor`. So the dialect grew between the two builds.
  - I dumped it with `mlir-opt --allow-unregistered-dialect` to `/tmp/jvm-plan/self-gen.mlir` and `/tmp/jvm-plan/self.mlir`.
- **Source (Dec 12).** `runtime/src/codegen/*.td` and `compiler/src/Compiler/GenerateMlir/*.elm` were edited after the corpus was built. Among the files newer than `ecoc` are `Ops.td`, `EcoSpanOps.td`, `EcoArrayOps.td`, `EcoStringOps.td`, `EcoOps.cpp`, `Expr.elm`, `Intrinsics.elm`, `ArraySpan.elm` and `StringSpan.elm`. The current TableGen defines **214 eco ops**. I dumped them with `llvm-tblgen --dump-json` to `/tmp/jvm-plan/ops.json` and `/tmp/jvm-plan/opsdump.txt`.
  - The eco-dialect.md doc says "about 140", which is stale.

Consequences for the plan:

1. **The corpus is stale.** It contains 8 ops that **no longer exist**: `eco.array.get/set/length/push/slice/singleton/append_n` and `eco.string.length`, together 253 occurrences.
   - Today these are emitted as `eco.span.*` sequences, by `ArraySpan.elm` and `StringSpan.elm` called from `GenerateMlir/Intrinsics.elm:545-604`.
   - The corpus also lacks the whole template and span family (`eco.list.*`, `eco.array.map/...`, `eco.span.*`, `eco.string.shape/width/...`, `eco.hash*`, `eco.project.closure`). The current compiler emits that family by default, and it is in the self-compile.
2. **Before any JVM work, regenerate the corpus with the current compiler and `ecoc`** (`cmake --build build --target full`). Re-run `/tmp/jvm-plan/scripts/census.py` on the result. Every count below says which sample it comes from.
3. Converting bytecode to text needs no build: `/opt/llvm-mlir/bin/mlir-opt --allow-unregistered-dialect --mlir-print-op-generic f.mlir` works for any eco version. A JVM backend written outside MLIR's C++ could consume this generic text, or the bytecode, without linking the eco dialect.

---

## 1. Types

Defined in `Ops.td:56-201`, `EcoSpanOps.td:38-88` and `EcoDialect.h`. Textual syntax and widths are as they appear in the dumps.

| Type | Syntax | Meaning / exact width | Evidence |
|---|---|---|---|
| Boxed value | `!eco.value` | One 64-bit word: a heap pointer, or an embedded constant when bit 2 (`ptr_ind`) is set. Lowered to `ptr addrspace(1)`. | `Ops.td:61-77`; value-representation.md §"The value word" |
| Int | `i64` | Signed 64-bit, wrapping. | `Ops.td:219` (`Eco_Int : I<64>`) |
| Float | `f64` | IEEE double. | `Ops.td:220` |
| Char | **`i32`**: one Unicode code point 0..0x10FFFF (never i16) | Corpus: every `eco.char.*` signature uses i32, for example `eco.char.toInt : (i32) -> i64` (102×) and `eco.char.fromInt : (i64) -> i32` (524×). The `"chr"` case scrutinee is i32. In a heap or closure slot (kind 3) it is zero-extended to 64 bits. | `Ops.td:221-226`; `EcoOps.cpp:651-655` uses `isEcoCharType`. eco-dialect.md quotes `fieldKind` with `isInteger(16)`, which is **stale**. |
| Bool | `i1`, in SSA only | Must be boxed to `!eco.value` (True `0x5`, False `0x4`) in every heap slot, closure slot, call argument, return and capture. The verifier rejects `i1` in slots (`EcoOps.cpp:664-690, 834-866`). | `Ops.td:227`; value-representation.md table |
| Tag | `i32` | Result of `eco.get_tag`. Not a Char, although both are i32 (`Ops.td:223-225`). | |
| 2-tuple aggregate | `!eco.tuple2<T0, T1>` | SSA-only struct, never a heap pointer. | `Ops.td:93-102` |
| 3-tuple aggregate | `!eco.tuple3<T0, T1, T2>` | as above | `Ops.td:104-110` |
| Record aggregate | `!eco.record<T...>` | as above | `Ops.td:112-121` |
| Custom aggregate | `!eco.custom<T...>` | The tag is on the op (`eco.make.custom`, `eco.to_heap`), not in the type. | `Ops.td:123-132` |
| Cons aggregate | `!eco.cons<H, !eco.value>` | as above | `Ops.td:134-143` |
| Closure env | `!eco.closure_env<T...>` | Captures only. | `Ops.td:145-154` |
| Span cursor | `!eco.span.cursor<family, elem>` | `family` ∈ {`bytes`, `string`, `array`, `chunk`}; `elem` ∈ {`u8`, `u16`, `boxed`, `int`, `float`, `char`}. A bytes cursor is `{ptr, ptr}` and any other is `{i64 pos, i64 end}`. | `EcoSpanOps.td:38-88`. eco-dialect.md says `!eco.span.cursor<elem>` with one parameter and "u8/bytes only", which is **stale**. |

Supporting enums: `ConstantKind` {False 0, True 1, Empty 2} (`Ops.td:210-216`), `SpanScalar` {i8, u16, i16, u32, i32, f32, f64}, `SpanEndian` {le, be}.

Slot kinds, used everywhere: 0 = boxed `!eco.value`, 1 = Int (i64), 2 = Float (f64), 3 = Char (i32). Nothing else may sit in a heap or closure slot (`EcoOps.cpp:651-655`, `EcoPAPSimplify.cpp:56-66`).

**Use in the samples:**

| Type | Corpus | Self-compile |
|---|---|---|
| `!eco.value` | 148,401 mentions | |
| `!eco.tuple2<...>` | 179 | 10,830 |
| `!eco.tuple3<...>` | 26 | 3,731 |
| `!eco.custom<...>` | 54 | 632 |
| `!eco.span.cursor<...>` | — | `array,boxed` 7,609; `string,u8` 3,079; `string,u16` 2,146; `bytes,u8` 138; `array,int` 63; `array,char` 4 |

`!eco.record`, `!eco.cons` and `!eco.closure_env` never appear in either sample.

No aggregate type appears in a `func.func` signature in either sample. Aggregates cross a call only as the several results of a `$sret` function.

**The value word matters for a JVM backend.** These ops expose the bit encoding of `!eco.value` directly: `eco.constant` (`0x4`/`0x5`/`0x6`), `eco.constant.null_cons` (`(idx<<43)|0b111`), `eco.constant.spare` (`(lvl<<43)|0b110`), `eco.is_word`, `eco.tag_word`, `eco.untag` and `eco.word_tag` (bits 43-52 of a heap pointer!), and `eco.hashed.view` (bit 53).
- A JVM object reference cannot carry tag bits. A JVM backend must either:
  - model `!eco.value` as something that can carry them (for example a wrapper, or `long` plus a side table), or
  - switch off the compiler options that produce tagged words: `Config.elm:750-760`, `repr.taggedUnions`, `nullableMaybe`, `nullableUser`, `eraseWrappers`, and `hashedSpine` / `hashIntrinsic`.
- These options are defaults today. The self-compile has 3,829 `tag_word`, 4,508 `untag`, 2,063 `word_tag` and 3,667 `is_word`.

---

## 2. Operations

Classification column:
- **a**: emitted by the Elm compiler. It is named in `compiler/src/Compiler/GenerateMlir/*.elm` or `compiler/src/Compiler/IR/Kernel/Intrinsics.elm`, or it was observed in a sample.
- **b**: introduced only by C++ passes or lowering. It is never in compiler output, and is created in `runtime/src/codegen/Passes/*.cpp`.
- **c**: hand-written MLIR only (`test/codegen/*.mlir`). Neither the compiler nor any pass creates it.
- **removed**: present in the corpus but no longer in the dialect.

Columns:
- "operands", "attributes" and "results" come from `llvm-tblgen --dump-json` of `Ops.td`. Notation: `Any` = `Eco_AnyValue` (value|i64|f64|i32|i1); `AnyOrAgg` adds the aggregates; `Opt<>` = OptionalAttr; `Dflt<X=v>` = DefaultValuedAttr.
- "corpus n (files)" counts the 654-file corpus; "self n" counts the Dec-6 self-compile.
- Definition locations: see Appendix B.

Discardable attributes that are not declared in TableGen but are emitted and read:

| Op | Discardable attributes |
|---|---|
| `eco.papExtend` | `_capture_abi`, `_pap_prefix`, `_stage_hint` |
| `eco.papCreate` | `self_capture_indices` |
| `eco.call` | `eco.cse_safe` |
| `eco.span.alloc` | `eco.small_u8` |
| `func.func` | `eco.caf_memo`, `eco.shadow_roots`, `eco.list_chunks`, `eco.gc_leaf`, `is_kernel`, `eco.flags_schema` / `eco.flags_type`, `eco.logical_param_types`, `eco.logical_result_types` |

`_operand_types` is something else. The Elm op builder attaches it to almost every op, for the text printer (`GenerateMlir/Ops.elm:22-24`), but it survives in neither sample (0 occurrences). A backend never sees it.

### A. Control flow & debug

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.case` | a | scrutinee:Any | tags:DenseI64ArrayAttr, case_kind:StrAttr, string_patterns:Opt<ArrayAttr> | results:Variadic<AnyOrAgg> | alternatives | 4064 (340) | 42080 | Value-producing multiway branch. N regions (one per `tags` entry), each a single block ending in `eco.yield`; **last region is the default** (taken when no earlier tag matches). `case_kind`: `ctor` (scrutinee `!eco.value` → compare `get_tag` semantics, incl. constants: Empty→0xFFFD, True/False→1/0, null-cons→its index; or `i1`), `bool` (`i1`, tags ⊆{0,1}; emitted as `[1,0]` = then/else), `int` (i64 literal or `eco.word_tag` index), `chr` (i32 code point), `str` (`!eco.value`, `string_patterns` has N-1 literals, chain of string equality, last region default). ≥1 result required. Regions take no block args. EcoOps.cpp:412-551. |
| `eco.crash` | c | message:Value |  |  | **terminator** | 0 (0) | 0 | Terminator; panic with message. Never emitted (Debug.todo/crash is a call to kernel `Eco_Kernel_Crash_crash[_Int\|...]`). |
| `eco.dbg` | a | args:Variadic<Any> | arg_type_ids:Opt<DenseI64ArrayAttr> |  |  | 2044 (654) | 0 | `Debug.log label value`: prints via runtime `eco_dbg_print*`; `arg_type_ids` index `eco.type_table` for typed pretty-printing. Emitted as (label, value) pair, both `!eco.value` in the corpus. |
| `eco.expect` | c | condition:Bool, message:Value, passthrough:Any |  | result:Any |  | 0 (0) | 0 | Assert `condition`, else crash with `message`; returns `passthrough`. Never emitted. |
| `eco.joinpoint` | c |  | id:I64Attr, jpResultTypes:Opt<ArrayAttr> |  | body, continuation | 0 (0) | 0 | Local label: `body` region (entry block args = params) + `continuation` region; `eco.jump id(...)` re-enters body. **Never emitted by the compiler** (Expr.elm:4729-4740, 6023). |
| `eco.jump` | c | args:Variadic<Any> | target:I64Attr |  | **terminator** | 0 (0) | 0 | Terminator; jump to enclosing joinpoint `target` with args. Never emitted by the compiler. |
| `eco.return` | a | results:Variadic<AnyOrAgg> |  |  | **terminator** Pure | 7941 (654) | 57137 | Function terminator (exactly one per function in both samples). Multiple operands = multi-result (`$sret`) function. |
| `eco.type_table` | a |  | types:Opt<ArrayAttr>, fields:Opt<ArrayAttr>, ctors:Opt<ArrayAttr>, func_args:Opt<ArrayAttr>, strings:Opt<ArrayAttr>, type_meta:Opt<ArrayAttr> |  |  | 654 (654) | 1 | Module-level type graph (types, fields, ctors, func_args, strings, type_meta) for Debug.log / Debug.toString / ports / flags; lowered to `__eco_type_graph`. Exactly one per module. |
| `eco.yield` | a | values:Variadic<AnyOrAgg> |  |  | **terminator** Pure | 8332 (340) | 96126 | Terminator of an `eco.case` alternative; operand types must equal the parent case's result types (EcoOps.cpp:553). |

### B. Heap objects: construct / project / tags / constants / box / globals

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.box` | a | value:Any |  | result:Value | Pure | 1983 (479) | 4890 | Primitive → `!eco.value`: i64→ElmInt, f64→ElmFloat, i32→ElmChar (heap boxes); i1→True/False constant word (no allocation). 98-100% of boxes in samples are i1. |
| `eco.constant` | a |  | kind:ConstantKind | result:Value | Pure | 5479 (654) | 30274 | Embedded constant word: False 0x4, True 0x5, Empty 0x6 (Empty = Unit, {}, [], Nothing, "", empty Bytes). Only `kind = 2` (Empty) appears in samples (Bools are `arith.constant i1` + `eco.box`). |
| `eco.constant.null_cons` | a |  | tag:I64Attr | result:Value | Pure | 631 (38) | 14696 | Nullary-constructor word `(tag << 43) \| 0b111`, tag = declaration index 0..1023. |
| `eco.constant.spare` | a |  | level:I64Attr | result:Value | Pure | 126 (21) | 437 | Spare null word `(level << 43) \| 0b110` (level 1..1023): null word for nested nullable types. |
| `eco.construct.custom` | a | fields:Variadic<AnyOrAgg> | tag:I64Attr, size:I64Attr, constructor:Opt<StrAttr>, slot_kinds:DenseI8ArrayAttr, hash_slot:UnitAttr | result:Value | Pure | 1597 (136) | 45334 | Allocate Custom with ctor `tag`, `size` fields (= #operands, ≥1: zero-field ctors must be constants), `slot_kinds` per field, `constructor` name (debug only), `hash_slot` = extra trailing hash word written by a following `eco.hashed.view`. |
| `eco.construct.list` | a | head:AnyOrAgg, tail:Value | head_unboxed:Dflt<BoolAttr=false>, head_kind:Dflt<I64Attr=0> | result:Value | Pure | 2396 (237) | 23387 | Allocate Cons(head, tail). `head_kind` 0..3 = boxed/Int/Float/Char of the head slot; `head_unboxed` = head_kind≠0. Both read by lowering AND verified against the head type (EcoOps.cpp:803-818). |
| `eco.construct.record` | a | fields:Variadic<AnyOrAgg> | field_count:I64Attr, slot_kinds:DenseI8ArrayAttr | result:Value | Pure | 374 (118) | 4163 | Allocate Record with `field_count` fields in canonical order (unboxed fields first, each group sorted by name); `slot_kinds` one per field (verified = operand kinds, never read by lowering). ≤2047 fields. |
| `eco.construct.tuple2` | a | a:AnyOrAgg, b:AnyOrAgg | unboxed_bitmap:Dflt<I64Attr=0> | result:Value | Pure | 902 (127) | 12809 | Allocate Tuple2; `unboxed_bitmap` = kinds packed 2 bits/slot (slot i at bits 2i..2i+1). Read by lowering; verified against operand types (EcoOps.cpp:772-799). |
| `eco.construct.tuple3` | a | a:AnyOrAgg, b:AnyOrAgg, c:AnyOrAgg | unboxed_bitmap:Dflt<I64Attr=0> | result:Value | Pure | 77 (18) | 2116 | Allocate Tuple3; `unboxed_bitmap` 6 bits as for tuple2. |
| `eco.get_tag` | a | value:Value |  | tag:I32 | Pure | 2458 (225) | 22686 | Constructor tag (i32) of a boxed value: heap Custom → 16-bit ctor field; embedded constant → False 0, True 1, null-cons word → its index, Empty (and other constants) → `CONSTANT_TAG` 0xFFFD (EcoToLLVMControlFlow.cpp:21-30, Heap.hpp:461). Compared with `arith.cmpi eq` + bool case in 98% of uses. |
| `eco.global` | a |  | sym_name:SymbolNameAttr, initializer:Opt<FlatSymbolRefAttr> |  |  | 210 (68) | 1202 | Module-level GC-rooted mutable slot (`sym_name`, optional `initializer`). In compiler output **only** as the CAF memo slot `__eco_caf$<thunk>` (no initializer), paired with a `func.func` carrying `eco.caf_memo`. |
| `eco.is_constant` | c | value:Value |  | result:I1 | Pure | 0 (0) | 0 | `(word & 4) != 0` (ptr_ind bit). Defined/lowered but **not emitted** by the current compiler (superseded by `eco.is_word`), contrary to Ops.td:592-594. |
| `eco.is_word` | a | value:Value | constant:I64Attr, index:I64Attr | result:I1 | Pure | 701 (36) | 3667 | `value == ((index << 43) \| 0b100 \| constant)`: constant=2 → Empty (index 0) or spare word of level `index`; constant=3 → null-cons word `index`. Tests the null constructor of a nullable type (e.g. `Nothing` = Empty). |
| `eco.load_global` | c |  | global:FlatSymbolRefAttr | result:Value |  | 0 (0) | 0 | Read a global. Never emitted (CAF slots are accessed implicitly by the lowering). |
| `eco.project.custom` | a | container:CustomOrValue | field_index:I64Attr | result:AnyOrAgg | Pure | 2746 (119) | 75859 | Field `field_index` of a heap Custom or `!eco.custom` aggregate; result type = slot type. |
| `eco.project.list_head` | a | list:ConsOrValue |  | head:AnyOrAgg | Pure | 1578 (180) | 10856 | Head of a Cons (heap `!eco.value` or `!eco.cons` aggregate); result type = slot kind. Undefined on Nil (compiler guards). |
| `eco.project.list_tail` | a | list:ConsOrValue |  | tail:Value | Pure | 1589 (180) | 10963 | Tail of a Cons (always `!eco.value`). |
| `eco.project.record` | a | record:RecordOrValue | field_index:I64Attr | result:AnyOrAgg | Pure | 4116 (104) | 39543 | Field at slot `field_index` (canonical index, not source order) of a heap record or `!eco.record`. |
| `eco.project.tuple2` | a | tuple:Tuple2OrValue | field:I64Attr | result:AnyOrAgg | Pure | 2177 (107) | 32773 | Field `field` (0/1) of a heap Tuple2 or `!eco.tuple2` aggregate; result type = slot type. |
| `eco.project.tuple3` | a | tuple:Tuple3OrValue | field:I64Attr | result:AnyOrAgg | Pure | 43 (11) | 8409 | Field 0/1/2 of heap Tuple3 or `!eco.tuple3`. |
| `eco.store_global` | c | value:Value | global:FlatSymbolRefAttr |  |  | 0 (0) | 0 | Write a global. Never emitted. |
| `eco.string_literal` | a |  | value:StrAttr | result:Value | Pure | 4351 (654) | 16643 | String constant (`value` StrAttr, UTF-8 in the attribute). Empty string is never a literal object: `""` is `eco.constant Empty`. Lowered to a permanent-space string (cached slot `__eco_strlit$`). |
| `eco.tag_word` | a | value:Value | index:I64Attr | result:Value | Pure | 137 (23) | 3829 | Word `v \| (index << 43)` (index 0..1023; 0 = identity). Tags a heap pointer or constant word with a ctor index (repr.taggedUnions). |
| `eco.unbox` | a | value:Value |  | result:Any | Pure | 166 (58) | 3336 | `!eco.value` → primitive (inverse of box; i1 = word==True). |
| `eco.untag` | a | value:Value |  | result:Value | Pure | 70 (21) | 4508 | Word with bits 43-52 cleared (inverse of tag_word), before projecting a tagged heap object. |
| `eco.word_tag` | a | value:Value |  | tag:I64 | Pure | 37 (21) | 2063 | Tagged-union constructor index from bits 43-52 of the word, `(w >> 43) & 1023`, as i64 (for an `int` case). Works for heap and constant words. |

### C. Closures & calls

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.call` | a | operands:Variadic<AnyOrAgg> | callee:Opt<FlatSymbolRefAttr>, musttail:Opt<BoolAttr>, remaining_arity:Opt<I64Attr> | results:Variadic<Any> |  | 5536 (654) | 70811 | Direct call (`callee` = func.func symbol, incl. kernel stubs) — the only form in samples. Indirect form (no callee, closure first operand, `remaining_arity` = #args) is defined but never emitted; `musttail` never emitted. Multi-result calls target `$sret` workers. `eco.cse_safe` (discardable unit) = call may be merged/erased. |
| `eco.make.closure` | b | env:ClosureEnv | function:FlatSymbolRefAttr, arity:I64Attr | result:Value |  | 0 (0) | 0 | Heap closure from a `!eco.closure_env` + `function`/`arity`. Only created by C++ lowering. |
| `eco.papCreate` | a | captured:Variadic<Any> | function:FlatSymbolRefAttr, arity:I64Attr, num_captured:I64Attr, slot_kinds:Dflt<DenseI8ArrayAttr={}>, _fast_evaluator:Opt<FlatSymbolRefAttr>, _closure_kind:Opt<AnyAttr>, _result_kind:Dflt<I8Attr=0> | result:Value | Pure | 1516 (260) | 26488 | Allocate a closure for `function` (evaluator taking captures then params; `$cap` clone when capturing) with `arity` total params, `num_captured` captured operands of kinds `slot_kinds`. Pure. |
| `eco.papCreateGroup` | a | operands:Variadic<Any> | functions:ArrayAttr, fast_evaluators:ArrayAttr, arities:I64ArrayAttr, num_captured:I64ArrayAttr, slot_kinds:ArrayAttr, capture_counts:I64ArrayAttr, cross_edges:I64ArrayAttr, _result_kinds:Opt<I64ArrayAttr> | closures:Variadic<Value> | Pure | 6 (5) | 5 | Allocate N mutually-recursive closures at once; operands = concatenated non-sibling captures; `cross_edges` triples (producer, consumer, slot) wire sibling pointers into boxed capture slots after allocation. |
| `eco.papExtend` | a | closure:Value, newargs:Variadic<Any> | remaining_arity:Opt<I64Attr>, slot_kinds:Dflt<DenseI8ArrayAttr={}>, _fast_evaluator:Opt<FlatSymbolRefAttr>, _call_kind:Opt<StrAttr>, _result_kind:Dflt<I8Attr=0> | result:Any |  | 3602 (213) | 41824 | Apply a closure to `newargs`. Typed mode (`remaining_arity` present): compile-time saturation (=#newargs → call evaluator and return result, possibly primitive; < → new PAP). Generic mode (absent): runtime decides under/exact/over-saturation (`eco_apply_closure_eval`). Not pure (may run code). |
| `eco.project.closure` | a | closure:ClosureOrEnv | index:I64Attr, is_unboxed:Dflt<BoolAttr=false> | result:Any | Pure | 0 (0) | 4292 | Load capture `index` from a closure (or `!eco.closure_env`); `is_unboxed` = capture stored raw. Emitted in generic-clone bodies (self sample only). |

### D1. Int arithmetic

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.int.abs` | a | value:Int |  | result:Int | Pure | 4 (2) | 2 | x<0 ? -x : x (abs MIN = MIN). |
| `eco.int.add` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 3206 (245) | 4479 | i64 wrapping add. |
| `eco.int.and` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 43 (12) | 1867 | bitwise and. |
| `eco.int.bitmap_index` | a | bitmap:Int, index:Int |  | result:Int | Pure | 0 (0) | 128 | popcount(bitmap & ((1 << (index & 31)) - 1)) over low 32 bits. |
| `eco.int.cmp_order` | a | lhs:Int, rhs:Int |  | result:Value | Pure | 30 (17) | 153 | `compare` on Ints → boxed `Order` (ctor tags LT 0, EQ 1, GT 2; supplied by runtime `eco_order_from_sign`). |
| `eco.int.complement` | a | value:Int |  | result:Int | Pure | 2 (1) | 3 | bitwise not. |
| `eco.int.div` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 17 (10) | 109 | `//`: truncating division; **x // 0 = 0**; MIN // -1 = MIN (wrap) (EcoToLLVMArith.cpp:93-123, CGEN_084). |
| `eco.int.eq` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 648 (64) | 1500 | == |
| `eco.int.ge` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 39 (14) | 325 | signed >= |
| `eco.int.gt` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 299 (115) | 2106 | signed > |
| `eco.int.le` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 90 (52) | 451 | signed <= |
| `eco.int.lt` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 53 (24) | 1181 | signed < |
| `eco.int.max` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 0 (0) | 0 | signed max. |
| `eco.int.min` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 0 (0) | 0 | signed min. |
| `eco.int.modby` | a | modulus:Int, x:Int |  | result:Int | Pure | 518 (21) | 36 | `modBy modulus x` (note operand order: modulus first): floored remainder, sign of modulus; **modBy 0 x = 0**; modBy -1 x = 0 (EcoToLLVMArith.cpp:127-168). |
| `eco.int.mul` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 243 (87) | 207 | i64 wrapping mul. |
| `eco.int.ne` | a | lhs:Int, rhs:Int |  | result:Bool | Pure | 3 (2) | 73 | /= |
| `eco.int.negate` | a | value:Int |  | result:Int | Pure | 189 (62) | 135 | 0 - x (MIN → MIN). |
| `eco.int.or` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 4 (2) | 621 | bitwise or. |
| `eco.int.popcount32` | a | value:Int |  | result:Int | Pure | 0 (0) | 0 | popcount(value & 0xFFFFFFFF). |
| `eco.int.pow` | a | base:Int, exp:Int |  | result:Int | Pure | 10 (2) | 8 | `^` via runtime `eco_int_pow`, wrapping; negative exponent → 1 for base 1, ±1 for base -1 by parity, else 0. |
| `eco.int.remainderby` | a | divisor:Int, x:Int |  | result:Int | Pure | 5 (2) | 49 | `remainderBy divisor x`: truncated remainder (sign of x); divisor 0 or -1 → 0. |
| `eco.int.shl` | a | amount:Int, value:Int |  | result:Int | Pure | 24 (5) | 964 | `shiftLeftBy amount value` (operand 0 = amount): `value << (amount & 63)` (CGEN_085). |
| `eco.int.shr` | a | amount:Int, value:Int |  | result:Int | Pure | 9 (7) | 9 | `shiftRightBy`: arithmetic `value >> (amount & 63)`. |
| `eco.int.shru` | a | amount:Int, value:Int |  | result:Int | Pure | 75 (5) | 1554 | `shiftRightZfBy`: logical `value >>> (amount & 63)`. NB: Elm/JS semantics are 32-bit; Eco is 64-bit (count mod 64). |
| `eco.int.sub` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 236 (78) | 1292 | i64 wrapping sub. |
| `eco.int.toFloat` | a | value:Int |  | result:Float | Pure | 688 (23) | 1337 | sitofp i64 → f64. |
| `eco.int.xor` | a | lhs:Int, rhs:Int |  | result:Int | Pure | 4 (2) | 40 | bitwise xor. |

### D2. Float arithmetic

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.float.abs` | a | value:Float |  | result:Float | Pure | 3 (1) | 0 | fabs. |
| `eco.float.acos` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | libm acos. |
| `eco.float.add` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 575 (45) | 0 | IEEE add. |
| `eco.float.asin` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | libm asin. |
| `eco.float.atan` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | libm atan. |
| `eco.float.atan2` | a | y:Float, x:Float |  | result:Float | Pure | 2 (1) | 0 | libm atan2(y, x). |
| `eco.float.ceiling` | a | value:Float |  | result:Int | Pure | 135 (10) | 596 | ceil then saturating f64→i64. |
| `eco.float.cmp_order` | a | lhs:Float, rhs:Float |  | result:Value | Pure | 9 (5) | 0 | `compare` on Floats → Order word, **total order**: NaN == NaN, NaN above every number, -0 == +0 (EcoToLLVMArith; Ops.td's 'NaN → EQ' text is stale). |
| `eco.float.cos` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | cos. |
| `eco.float.div` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 168 (19) | 645 | IEEE div (x/0 = ±Inf, 0/0 = NaN). |
| `eco.float.eq` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 3 (3) | 2 | ordered == (false with NaN). |
| `eco.float.floor` | a | value:Float |  | result:Int | Pure | 21 (10) | 49 | floor then saturating f64→i64. |
| `eco.float.ge` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 2 (2) | 0 | ordered >=. |
| `eco.float.gt` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 7 (6) | 2 | ordered >. |
| `eco.float.isInfinite` | a | value:Float |  | result:Bool | Pure | 3 (1) | 2 | \|x\| == +Inf. |
| `eco.float.isNaN` | a | value:Float |  | result:Bool | Pure | 4 (2) | 2 | x != x. |
| `eco.float.le` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 1 (1) | 0 | ordered <=. |
| `eco.float.log` | a | value:Float |  | result:Float | Pure | 266 (9) | 1194 | natural log (`logBase b x` = two logs + div). |
| `eco.float.lt` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 6 (5) | 1 | ordered <. |
| `eco.float.max` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 6 (3) | 0 | IEEE-754-2019 maximum: NaN if either NaN; +0 > -0. |
| `eco.float.min` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 4 (2) | 0 | IEEE-754-2019 minimum: NaN if either is NaN; -0 < +0. |
| `eco.float.mul` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 158 (63) | 1 | IEEE mul. |
| `eco.float.ne` | a | lhs:Float, rhs:Float |  | result:Bool | Pure | 1 (1) | 0 | unordered != (true with NaN). |
| `eco.float.negate` | a | value:Float |  | result:Float | Pure | 94 (28) | 0 | fneg (sign flip). |
| `eco.float.pow` | a | base:Float, exp:Float |  | result:Float | Pure | 6 (2) | 0 | llvm.pow (C pow semantics). |
| `eco.float.round` | a | value:Float |  | result:Int | Pure | 155 (62) | 2 | **JS Math.round**: floor(x) + (x - floor(x) >= 0.5 ? 1 : 0) (ties toward +∞) — not 'half away from zero' as Ops.td says — then saturating f64→i64. |
| `eco.float.sin` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | sin. |
| `eco.float.sqrt` | a | value:Float |  | result:Float | Pure | 6 (3) | 0 | sqrt (NaN for <0). |
| `eco.float.sub` | a | lhs:Float, rhs:Float |  | result:Float | Pure | 508 (12) | 0 | IEEE sub. |
| `eco.float.tan` | a | value:Float |  | result:Float | Pure | 2 (1) | 0 | **sin(x)/cos(x)** (not libm tan; EcoToLLVMArith). |
| `eco.float.truncate` | a | value:Float |  | result:Int | Pure | 7 (3) | 0 | saturating f64→i64 toward zero: NaN→0, ≥2^63→MAX, <-2^63→MIN (CGEN_086; EcoToLLVMArith.cpp:588-610). |

### D3. Char

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.char.cmp_order` | a | lhs:Char, rhs:Char |  | result:Value | Pure | 8 (4) | 0 | `compare` on Chars (unsigned) → Order word. |
| `eco.char.eq` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 2 (2) | 285 | == |
| `eco.char.fromInt` | a | value:Int |  | result:Char | Pure | 524 (22) | 26 | trunc to i32 if 0 ≤ x ≤ 0x10FFFF (surrogates pass), else U+FFFD. |
| `eco.char.ge` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 1 (1) | 0 | unsigned >= |
| `eco.char.gt` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 1 (1) | 0 | unsigned > |
| `eco.char.le` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 0 (0) | 10 | unsigned <= |
| `eco.char.lt` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 2 (2) | 0 | **unsigned** < |
| `eco.char.ne` | a | lhs:Char, rhs:Char |  | result:Bool | Pure | 1 (1) | 10 | /= |
| `eco.char.toInt` | a | value:Char |  | result:Int | Pure | 102 (24) | 66 | zext i32 → i64. |

### D4. Bool

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.bool.and` | a | lhs:Bool, rhs:Bool |  | result:Bool | Pure | 0 (0) | 0 | and (both evaluated; not short-circuit). |
| `eco.bool.not` | a | value:Bool |  | result:Bool | Pure | 72 (25) | 636 | xor 1. |
| `eco.bool.or` | a | lhs:Bool, rhs:Bool |  | result:Bool | Pure | 0 (0) | 0 | or (both evaluated). |
| `eco.bool.xor` | a | lhs:Bool, rhs:Bool |  | result:Bool | Pure | 61 (14) | 9 | xor; also `/=` on Bools (`==` = not(xor)). |

### E1. Typed intrinsics: equality, String

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.string.all` | a | callback:Value, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Value |  | 0 (0) | 6 | String.all template (stop at first False). |
| `eco.string.any` | a | callback:Value, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Value |  | 0 (0) | 0 | String.any template (stop at first True). |
| `eco.string.append` | a | lhs:Value, rhs:Value |  | result:Value |  | 552 (53) | 4206 | String `++` (result may be a rope/flat leaf; variable allocation). |
| `eco.string.cmp3` | a | lhs:Value, rhs:Value |  | result:Int | Pure | 22 (5) | 266 | Unclamped sign i64 of string comparison (<0/0/>0 only meaningful); used with int.lt/le/gt/ge vs 0 for `<` etc. |
| `eco.string.cmp_order` | a | lhs:Value, rhs:Value |  | result:Value | Pure | 24 (10) | 289 | `compare` on Strings → Order word (UTF-16 unit order; Empty below everything). |
| `eco.string.eq` | a | lhs:Value, rhs:Value |  | result:Bool | Pure | 0 (0) | 0 | String `==` → i1 (same word; Empty vs length-0 string equal; else content). |
| `eco.string.filter` | a | callback:Value, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Value |  | 0 (0) | 3 | String.filter template. |
| `eco.string.flat` | a | string:Value |  | flat:Value |  | 0 (0) | 0 | the string if not a rope, else a flattened UTF-16 copy. |
| `eco.string.foldl` | a | callback:Value, acc:Any, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 4 | String.foldl template: callback over code points first→last. |
| `eco.string.foldr` | a | callback:Value, acc:Any, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 2 | String.foldr template: last→first. |
| `eco.string.from_float` | a | value:Float |  | result:Value |  | 7 (3) | 6 | String.fromFloat (JS number formatting rules). |
| `eco.string.from_int` | a | value:Int |  | result:Value |  | 477 (29) | 905 | String.fromInt. |
| `eco.string.length` | removed | (see corpus) |  |  |  | 94 (18) | 0 | REMOVED from current dialect (corpus only, 94×): String.length in UTF-16 units. Now emitted as span sequence (`string.shape`/`span.length`). |
| `eco.string.map` | a | callback:Value, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Value |  | 0 (0) | 4 | String.map template. |
| `eco.string.rest_view` | a | string:Value, used:I64, length:I64 |  | rest:Value |  | 0 (0) | 0 | shared view of a flat string's units after its first code point (`used` units) of `length` units. |
| `eco.string.reverse` | a | string:Value |  | result:Value |  | 0 (0) | 1 | String.reverse by code point (surrogate pair kept). Expanded by EcoSpanTemplate. |
| `eco.string.shape` | a | string:Value |  | shape:I32 |  | 0 (0) | 231 | 0 Empty, 1 UTF-8 flat, 2 UTF-16 flat (leaf/large/slice), 3 rope (runtime-representation query). |
| `eco.string.utf8_decode` | a | cursor:SpanCursor, count:I32 |  | value:Value, result:SpanCursor, ok:I1 |  | 0 (0) | 1 | decode `count` bytes at cursor as UTF-8 → (string, cursor', ok). |
| `eco.string.utf8_enabled` | a |  |  | enabled:I1 | Pure | 0 (0) | 0 | runtime flag: UTF-8 string forms enabled. |
| `eco.string.utf8_encode` | a | cursor:SpanCursor, string:Value |  | result:SpanCursor |  | 0 (0) | 2 | write string as UTF-8 at a bytes cursor, advance. |
| `eco.string.utf8_width` | a | string:Value |  | width:I32 |  | 0 (0) | 2 | UTF-8 byte length of a string (i32). |
| `eco.string.width` | a | string:Value |  | isU16:I1 |  | 0 (0) | 314 | flat string is UTF-16 (true) vs UTF-8/Empty (false). |
| `eco.value.eq` | a | lhs:Value, rhs:Value |  | result:Bool | Pure | 250 (49) | 1862 | Structural `==` on two boxed values → i1. Fast path: identical words → **true** (even for NaN-containing values); either word a constant (bit 2) → false; else `Elm_Kernel_Utils_equal` (Ops.td:1938-1967). |

### E2. Typed intrinsics: List templates

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.list.all` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 81 | List.all (boxed Bool result). |
| `eco.list.any` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 95 | List.any (boxed Bool result). |
| `eco.list.append` | a | lhs:Value, rhs:Value | kind:Opt<I64Attr> | result:Value |  | 14 (6) | 919 | List `++` (shares rhs). With `kind` expanded as template. |
| `eco.list.chunk` | b | node:Value |  | backing:Value, offset:I64, len:I64, next:Value |  | 0 (0) | 0 | fields of a ConsChunk (C++-introduced). |
| `eco.list.concat` | a | lists:Value | kind:I64Attr | result:Value |  | 0 (0) | 24 | List.concat. |
| `eco.list.cons_head` | b | node:Value |  | head:Any |  | 0 (0) | 0 | head of cons cell (C++-introduced). |
| `eco.list.cons_tail` | b | node:Value |  | tail:Value |  | 0 (0) | 0 | tail of cons cell (C++-introduced). |
| `eco.list.drop` | a | n:I64, list:Value | kind:I64Attr | result:Value |  | 0 (0) | 21 | List.drop (shared suffix). |
| `eco.list.filter` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 123 | List.filter (callback returns boxed Bool). |
| `eco.list.filter_map` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Value | is_just, payload | 0 (0) | 97 | List.filterMap; regions `is_just` (yields i1) and `payload` (yields the Just payload) each take the callback result as block arg and end in `eco.list.unwrap_yield`. |
| `eco.list.foldl` | a | callback:Value, acc:Any, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 2333 | List.foldl template. |
| `eco.list.foldr` | a | callback:Value, acc:Any, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 1595 | List.foldr template. |
| `eco.list.indexed_map` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 54 | List.indexedMap (i from 0). |
| `eco.list.length` | a | list:Value |  | length:I64 |  | 0 (0) | 196 | List.length (i64). |
| `eco.list.make_chunk` | b | backing:Value, offset:I64, len:I64, next:Value | kind:I64Attr | chunk:Value |  | 0 (0) | 0 | allocate ConsChunk view (C++-introduced). |
| `eco.list.map` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 1164 | List.map template (callback first→last). |
| `eco.list.map2` | a | callback:Value, xs:Value, ys:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 195 | List.map2 (to shorter). |
| `eco.list.map3` | a | callback:Value, xs:Value, ys:Value, zs:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 10 | List.map3. |
| `eco.list.map4` | a | callback:Value, ws:Value, xs:Value, ys:Value, zs:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 0 | List.map4. |
| `eco.list.map5` | a | callback:Value, vs:Value, ws:Value, xs:Value, ys:Value, zs:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 0 | List.map5. |
| `eco.list.node_kind` | b | node:Value |  | kind:I32 |  | 0 (0) | 0 | 0 Nil, 1 Cons, 2 chunk (C++-introduced). |
| `eco.list.reverse` | a | list:Value | kind:I64Attr | result:Value |  | 0 (0) | 593 | List.reverse. |
| `eco.list.sort_with` | a | callback:Value, list:Value, captures:Variadic<AnyOrAgg> | in_kinds:DenseI64ArrayAttr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 11 | List.sortWith: stable merge sort with (a→a→Order) comparator. |
| `eco.list.take` | a | n:I64, list:Value | kind:I64Attr | result:Value |  | 0 (0) | 22 | List.take (shares input when n ≥ length). |
| `eco.list.unwrap_yield` | a | value:Any |  |  | **terminator** | 0 (0) | 194 | Terminator of `eco.list.filter_map` regions. |

### E3. Typed intrinsics: JsArray (templates + removed ops)

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.array.append_n` | removed | (see corpus) |  |  |  | 6 (2) | 0 | REMOVED: JsArray.appendN. |
| `eco.array.foldl` | a | callback:Value, acc:Any, array:Value, captures:Variadic<AnyOrAgg> | elem_kind:I64Attr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 542 | JsArray.foldl. |
| `eco.array.foldr` | a | callback:Value, acc:Any, array:Value, captures:Variadic<AnyOrAgg> | elem_kind:I64Attr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 54 | JsArray.foldr. |
| `eco.array.get` | removed | (see corpus) |  |  |  | 26 (4) | 0 | REMOVED (corpus only): JsArray.unsafeGet. |
| `eco.array.indexed_map` | a | callback:Value, offset:I64, array:Value, captures:Variadic<AnyOrAgg> | elem_kind:I64Attr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 22 | JsArray.indexedMap (offset + i). |
| `eco.array.initialize` | a | callback:Value, size:I64, offset:I64, captures:Variadic<AnyOrAgg> | elem_kind:I64Attr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 82 | JsArray.initialize size offset f. |
| `eco.array.length` | removed | (see corpus) |  |  |  | 68 (8) | 0 | REMOVED: JsArray.length. |
| `eco.array.map` | a | callback:Value, array:Value, captures:Variadic<AnyOrAgg> | elem_kind:I64Attr, result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:Any |  | 0 (0) | 45 | JsArray.map template. |
| `eco.array.push` | removed | (see corpus) |  |  |  | 9 (3) | 0 | REMOVED: JsArray.push. |
| `eco.array.set` | removed | (see corpus) |  |  |  | 17 (3) | 0 | REMOVED: JsArray.unsafeSet. |
| `eco.array.singleton` | removed | (see corpus) |  |  |  | 6 (3) | 0 | REMOVED: JsArray.singleton. |
| `eco.array.slice` | removed | (see corpus) |  |  |  | 27 (2) | 0 | REMOVED: JsArray.slice. |

### E4. Typed intrinsics: hash, parser, bytes

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.bytes.encoder_width` | a | encoder:Value |  | width:I32 |  | 0 (0) | 8 | byte width of a Bytes.Encode.Encoder tree (runtime walk). |
| `eco.bytes.encoder_write` | a | cursor:SpanCursor, encoder:Value |  | result:SpanCursor |  | 0 (0) | 8 | write an Encoder tree at a u8 cursor; advance. |
| `eco.hash` | a | value:AnyType | kind:StrAttr, type_id:Opt<I64Attr> | result:Int | Pure | 0 (0) | 180 | eco value hash of a value of known kind (`int/float/char/bool/string/value/hashed`), result in [1, 2^32). |
| `eco.hash.finish` | a | state:Int |  | result:Int | Pure | 0 (0) | 10 | fmix32 finaliser, 0→1. |
| `eco.hash.mix` | a | state:Int, value:AnyType | kind:StrAttr, marker:Opt<I64Attr> | result:Int | Pure | 0 (0) | 22 | one FNV mixing step for a field of given kind. |
| `eco.hash.walk` | a | state:Int, items:Int, value:Value | depth:I64Attr | newState:Int, newItems:Int | Pure | 0 (0) | 12 | runtime walker over one boxed field → (state, items). |
| `eco.hashed.value` | a | hashed:Value |  | result:Any | Pure | 0 (0) | 801 | value of a `Hash.Hashed` (view: word without bit 53; wrapper: its value slot). |
| `eco.hashed.view` | a | object:Value, hash:Int |  | result:Value |  | 0 (0) | 5 | store hash in a fresh hash-slotted Custom and return the word with bit 53 set. |
| `eco.parser.is_sub_char` | a | callback:Value, offset:I64, string:Value, captures:Variadic<AnyOrAgg> | result_kind:I64Attr, callee:Opt<FlatSymbolRefAttr> | result:I64 |  | 0 (0) | 0 | elm/parser isSubChar template: offset after the char at `offset` if callback accepts it (else -1/-2 per kernel). |

### F. Value-level aggregates

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.from_heap` | a | value:Value |  | result:DataAggregate | Pure | 1 (1) | 5 | Read a heap tuple/record/custom/cons into the matching SSA aggregate (Pure). |
| `eco.make.closure_env` | c | captures:Variadic<AnyOrAgg> |  | result:ClosureEnv | Pure | 0 (0) | 0 | SSA aggregate `!eco.closure_env<...>`. Never emitted. |
| `eco.make.cons` | c | head:AnyOrAgg, tail:Value |  | result:Cons | Pure | 0 (0) | 0 | SSA aggregate `!eco.cons<H, !eco.value>`. Never emitted. |
| `eco.make.custom` | a | fields:Variadic<AnyOrAgg> | tag:I64Attr, constructor:Opt<StrAttr> | result:Custom | Pure | 23 (15) | 289 | SSA aggregate `!eco.custom<...>` with structural `tag` (not in type) and optional `constructor` name. |
| `eco.make.record` | c | fields:Variadic<AnyOrAgg> |  | result:Record | Pure | 0 (0) | 0 | SSA aggregate `!eco.record<...>`. Never emitted. |
| `eco.make.tuple2` | a | a:AnyOrAgg, b:AnyOrAgg |  | result:Tuple2 | Pure | 65 (37) | 3417 | SSA aggregate `!eco.tuple2<A,B>` (no allocation). |
| `eco.make.tuple3` | a | a:AnyOrAgg, b:AnyOrAgg, c:AnyOrAgg |  | result:Tuple3 | Pure | 6 (3) | 925 | SSA aggregate `!eco.tuple3<A,B,C>`. |
| `eco.to_heap` | a | value:DataAggregate | tag:Dflt<I64Attr=0>, head_kind:Dflt<I64Attr=0>, head_unboxed:Dflt<BoolAttr=false>, slot_kinds:Opt<DenseI8ArrayAttr> | result:Value |  | 2 (1) | 18 | Box an SSA data aggregate into the heap object `eco.construct.*` would build (custom `tag`, cons `head_kind/head_unboxed`; kinds derived from element types). |

### G. Span (byte/string/array sequence) ops

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.span.advance` | a | cursor:SpanCursor, count:32-bit signless integer or 64-bit signless integer |  | result:SpanCursor | Pure | 0 (0) | 826 | cursor + count. |
| `eco.span.alloc` | a | size:I32 |  | buffer:Value, cursor:SpanCursor |  | 0 (0) | 1049 | allocate a span object (bytes/string/array/chunk) of `size` elems + cursor at its start (a 'builder'). |
| `eco.span.builder_end` | b | buffer:Value |  |  |  | 0 (0) | 0 | clear builder bit (SpanToLLVM only). |
| `eco.span.copy` | a | dst:Value, dstCursor:SpanCursor, src:Value, srcCursor:SpanCursor, count:32-bit signless integer or 64-bit signless integer |  | dstResult:SpanCursor, srcResult:SpanCursor |  | 0 (0) | 780 | memcpy `count` elements src→dst, advance both. |
| `eco.span.cursor` | a | buffer:Value | published:UnitAttr | cursor:SpanCursor |  | 0 (0) | 1956 | cursor over an existing object's whole span. |
| `eco.span.cursor_offsets` | b | cursor:SpanCursor, buffer:Value |  | pos:I64, end:I64 |  | 0 (0) | 0 | cursor→offsets across GC (SpanToLLVM only). |
| `eco.span.cursor_rebase` | b | buffer:Value, pos:I64, end:I64 |  | cursor:SpanCursor |  | 0 (0) | 0 | offsets→cursor after GC (SpanToLLVM only). |
| `eco.span.extract` | a | buffer:Value, cursor:SpanCursor, count:32-bit signless integer or 64-bit signless integer |  | value:Value, result:SpanCursor |  | 0 (0) | 211 | copy next `count` elements into a new object, advance. |
| `eco.span.fill` | c | buffer:Value, cursor:SpanCursor, value:Any, count:I64 |  | result:SpanCursor |  | 0 (0) | 0 | write value `count` times. Not emitted. |
| `eco.span.finish` | a | buffer:Value, cursor:SpanCursor |  |  |  | 0 (0) | 1049 | publish a builder (sets array length / clears builder bit). |
| `eco.span.length` | a | buffer:Value | family:SpanFamily, published:UnitAttr | length:32-bit signless integer or 64-bit signless integer |  | 0 (0) | 1424 | element count of a span object (`family` attr since no cursor). |
| `eco.span.load` | a | buffer:Value, cursor:SpanCursor, index:I64 | resolved:UnitAttr, published:UnitAttr | value:Any |  | 0 (0) | 344 | read element `pos + index` (no bounds check). |
| `eco.span.read` | a | buffer:Value, cursor:SpanCursor |  | value:Any, result:SpanCursor |  | 0 (0) | 640 | read element at cursor, advance. |
| `eco.span.read_char` | b | buffer:Value, cursor:SpanCursor |  | codePoint:I32, result:SpanCursor |  | 0 (0) | 0 | read one code point (UTF-16 pair-aware) and advance (C++-introduced). |
| `eco.span.read_char_back` | b | buffer:Value, cursor:SpanCursor, pos:I64 |  | codePoint:I32, start:I64 |  | 0 (0) | 0 | code point ending at `pos` (C++-introduced). |
| `eco.span.read_scalar` | a | buffer:Value, cursor:SpanCursor | scalar:SpanScalar, endian:Opt<SpanEndian> | value:64-bit signless integer or 64-bit float, result:SpanCursor |  | 0 (0) | 0 | read i8/u16/i16/u32/i32/f32/f64 with `endian` from a bytes cursor. |
| `eco.span.require` | a | cursor:SpanCursor, count:32-bit signless integer or 64-bit signless integer |  | ok:I1 |  | 0 (0) | 2 | at least `count` elements remain (unsigned 64-bit compare). |
| `eco.span.resolve` | b | buffer:Value, prev:eco.value | family:SpanFamily | base:Value |  | 0 (0) | 0 | forwarding-pointer resolve (C++-introduced, GC-specific). |
| `eco.span.store` | a | buffer:Value, cursor:SpanCursor, index:I64, value:Any | resolved:UnitAttr |  |  | 0 (0) | 509 | write element `pos + index` into a builder (in index order). |
| `eco.span.view` | a | buffer:Value, cursor:SpanCursor, count:32-bit signless integer or 64-bit signless integer |  | value:Value, result:SpanCursor |  | 0 (0) | 176 | new object sharing next `count` elements (string slices), advance. |
| `eco.span.write` | a | buffer:Value, cursor:SpanCursor, value:Any |  | result:SpanCursor |  | 0 (0) | 496 | write element at cursor, advance. |
| `eco.span.write_char` | b | buffer:Value, cursor:SpanCursor, codePoint:I32 |  | result:SpanCursor |  | 0 (0) | 0 | write one code point (C++-introduced). |
| `eco.span.write_scalar` | a | buffer:Value, cursor:SpanCursor, value:64-bit signless integer or 64-bit float | scalar:SpanScalar, endian:Opt<SpanEndian> | result:SpanCursor |  | 0 (0) | 1 | write scalar with endian. |

### H. Allocation (never written by the compiler)

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.allocate` | c | size:Int | type:FlatSymbolRefAttr, needs_root:BoolAttr | result:Value |  | 0 (0) | 0 | Raw heap allocation (size, type symbol, needs_root). Never emitted; no C++ pass creates it either. |
| `eco.allocate_closure` | b |  | function:FlatSymbolRefAttr, arity:I64Attr | result:Value |  | 0 (0) | 0 | Raw closure allocation. Created only inside C++ lowering. |
| `eco.allocate_string` | b |  | length:I64Attr | result:Value |  | 0 (0) | 0 | Raw string allocation. Created only inside C++ lowering. |

### I. Reference-counting placeholders

| op | cls | operands | attributes | results | regions / term | corpus n (files) | self n | semantics |
|---|---|---|---|---|---|---|---|---|
| `eco.decref` | c (rejected) | value:Value |  |  |  | 0 (0) | 0 | RC placeholder; rejected. |
| `eco.decref_shallow` | c (rejected) | value:Value |  |  |  | 0 (0) | 0 | RC placeholder; rejected. |
| `eco.free` | c (rejected) | value:Value |  |  |  | 0 (0) | 0 | RC placeholder; rejected. |
| `eco.incref` | c (rejected) | value:Value | amount:I64Attr |  |  | 0 (0) | 0 | Reference-counting placeholder; rejected by `RCElimination` (error). Never emitted. |
| `eco.reset` | c (rejected) | value:Value |  | result:Any |  | 0 (0) | 0 | RC placeholder; rejected. |
| `eco.reset_ref` | c (rejected) | ref:Value |  | result:Any |  | 0 (0) | 0 | RC placeholder; rejected. |


### 2.1 Elm-specific semantics a JVM lowering must reproduce bit for bit

Each item gives the code that defines the behaviour, then the matching JVM idiom. **Trust the code**: where Ops.td text and the C++ lowering differ, the lowering is what the tests check.

| Op | Elm/eco semantics (source) | JVM idiom |
|---|---|---|
| `eco.int.div` | Truncating; `x // 0 = 0`; `MIN // -1 = MIN` (`EcoToLLVMArith.cpp:93-123`) | `d==0 ? 0 : x/d`. Java long `/` already wraps MIN/-1. |
| `eco.int.modby m x` | Operand 0 is the **modulus**. Floored; result takes m's sign; m=0 → 0; m=-1 → 0 (`:127-168`) | `m==0 ? 0 : Math.floorMod(x,m)` (`floorMod(MIN,-1)` = 0) |
| `eco.int.remainderby d x` | Truncated; d=0 → 0 (`:171-190`) | `d==0 ? 0 : x % d` (`MIN % -1` = 0 in Java) |
| `eco.int.shl/shr/shru amount value` | Operand 0 is the **amount**. Count is `& 63`; 64-bit, not JS 32-bit (CGEN_085) | Java `<< >> >>>` on long mask by 63 natively |
| `eco.int.pow` | Runtime `eco_int_pow`. Wrapping. Negative exponent: 1 for base 1, ±1 for base -1 by parity, else 0 (EcoArithOps desc; ruling A43) | Small helper |
| `eco.int.negate/abs` | Wrapping; abs(MIN) = MIN | `-x`; `Math.abs` (same) |
| `eco.float.round` | **JS Math.round**: `floor(x) + (x-floor(x) >= 0.5 ? 1 : 0)`, then a saturating conversion (`EcoToLLVMArith.cpp:612-637`). Ops.td says "half away from zero", which is **wrong**. | Not `Math.round` (Java's differs at 0.49999999999999994 and at large magnitudes); open-code it |
| `eco.float.floor/ceiling/truncate` | Saturating f64→i64: NaN→0, ≥2^63→MAX, <-2^63→MIN (`:588-610`, CGEN_086) | Java `(long)d` has **exactly** these semantics |
| `eco.float.min/max` | IEEE 754-2019: NaN propagates; -0 < +0 (`llvm.minimum/maximum`) | `Math.min/max` match |
| `eco.float.eq/lt/le/gt/ge` | Ordered: false if either operand is NaN | Java `== < <= > >=` |
| `eco.float.ne` | Unordered `une`: true if either operand is NaN | Java `!=` |
| `eco.float.cmp_order` | **Total order**: NaN==NaN, NaN > everything, -0 == +0. LT is `a<b` or (b NaN and a not), GT is `a>b` or (a NaN and b not). Code `EcoToLLVMArith`; Ops.td's "NaN → EQ" is stale. | Not `Double.compare`, which orders -0.0 < 0.0; open-code it |
| `eco.float.tan` | Lowered as **sin(x)/cos(x)**, not libm tan | `Math.sin(x)/Math.cos(x)` for identical bits |
| `eco.float.pow`, `sqrt`, `log` | `llvm.pow` (C `pow`), `llvm.sqrt`, `llvm.log` | `Math.pow` differs from C `pow` on a few special operands, e.g. `pow(1, NaN)` (C gives 1, Java NaN); check `pow(-1,±Inf)` too |
| `eco.float.asin/acos/atan/atan2` | libm | `Math.*` (StrictMath if bit-reproducibility vs. the C++ backend matters) |
| `eco.char.fromInt` | Value in 0..0x10FFFF → that i32 (surrogates included); else U+FFFD | |
| `eco.char.lt/le/gt/ge` | **Unsigned** i32 compare | Code points are non-negative, so a signed int compare is equivalent |
| `eco.char.toInt` | zext | |
| `eco.bool.and/or` | Both operands already evaluated (no short-circuit inside the op; the compiler builds short-circuits with `eco.case`) | |
| `eco.value.eq` | Fast path: identical word → **true**, even for values that hold NaN; either side an embedded constant → false; else the `Utils.equal` kernel (`Ops.td:1938-1967`, `EcoToLLVMArith`) | Reference identity first. This makes object identity observable, so **CSE of allocations is unsound** (`EcoPipeline.cpp:115-126`), and so is any JVM-side value interning or dedup. |
| `eco.string.*` | Strings are UTF-16 code-unit sequences. Length, slice and index count units; foldl/map/... walk code points that combine a *valid* surrogate pair, and a lone surrogate is a Char of its own (value-representation.md §1) | `java.lang.String` matches the UTF-16 model |
| `eco.string.cmp3` | Unclamped sign: test only `<0`, `==0`, `>0` | `String.compareTo` returns exactly that kind of value |
| `eco.get_tag` on constants | True 1, False 0, null-cons word → its index, Empty → **0xFFFD** (`CONSTANT_TAG`, `Heap.hpp:461`) | |

---

## 3. Corpus statistics

The method is in Appendix C. Counts are for the generic-form dump: corpus = 654 files, 109,015 ops (78,710 eco). The self-compile is one module with 954,964 ops (767,113 eco). Columns: op, corpus occurrences, corpus files containing it, self-compile occurrences. Ops at 0 in the corpus appear only in the newer self-compile.

| op | corpus n | corpus files | self n |
|---|---|---|---|
| `arith.constant` | 16236 | 616 | 79453 |
| `eco.yield` | 8332 | 340 | 96126 |
| `func.func` | 7941 | 654 | 57137 |
| `eco.return` | 7941 | 654 | 57137 |
| `eco.call` | 5536 | 654 | 70811 |
| `eco.constant` | 5479 | 654 | 30274 |
| `eco.string_literal` | 4351 | 654 | 16643 |
| `eco.project.record` | 4116 | 104 | 39543 |
| `eco.case` | 4064 | 340 | 42080 |
| `eco.papExtend` | 3602 | 213 | 41824 |
| `eco.int.add` | 3206 | 245 | 4479 |
| `eco.project.custom` | 2746 | 119 | 75859 |
| `arith.cmpi` | 2478 | 232 | 26720 |
| `eco.get_tag` | 2458 | 225 | 22686 |
| `eco.construct.list` | 2396 | 237 | 23387 |
| `eco.project.tuple2` | 2177 | 107 | 32773 |
| `eco.dbg` | 2044 | 654 | 0 |
| `eco.box` | 1983 | 479 | 4890 |
| `eco.construct.custom` | 1597 | 136 | 45334 |
| `eco.project.list_tail` | 1589 | 180 | 10963 |
| `eco.project.list_head` | 1578 | 180 | 10856 |
| `eco.papCreate` | 1516 | 260 | 26488 |
| `eco.construct.tuple2` | 902 | 127 | 12809 |
| `scf.yield` | 749 | 187 | 6585 |
| `scf.condition` | 749 | 187 | 4287 |
| `scf.while` | 749 | 187 | 4287 |
| `arith.xori` | 749 | 187 | 4052 |
| `eco.is_word` | 701 | 36 | 3667 |
| `eco.int.toFloat` | 688 | 23 | 1337 |
| `eco.type_table` | 654 | 654 | 1 |
| `builtin.module` | 654 | 654 | 1 |
| `eco.int.eq` | 648 | 64 | 1500 |
| `eco.constant.null_cons` | 631 | 38 | 14696 |
| `eco.float.add` | 575 | 45 | 0 |
| `eco.string.append` | 552 | 53 | 4206 |
| `eco.char.fromInt` | 524 | 22 | 26 |
| `eco.int.modby` | 518 | 21 | 36 |
| `eco.float.sub` | 508 | 12 | 0 |
| `eco.string.from_int` | 477 | 29 | 905 |
| `eco.construct.record` | 374 | 118 | 4163 |
| `eco.int.gt` | 299 | 115 | 2106 |
| `eco.float.log` | 266 | 9 | 1194 |
| `eco.value.eq` | 250 | 49 | 1862 |
| `eco.int.mul` | 243 | 87 | 207 |
| `eco.int.sub` | 236 | 78 | 1292 |
| `eco.global` | 210 | 68 | 1202 |
| `eco.int.negate` | 189 | 62 | 135 |
| `eco.float.div` | 168 | 19 | 645 |
| `eco.unbox` | 166 | 58 | 3336 |
| `eco.float.mul` | 158 | 63 | 1 |
| `eco.float.round` | 155 | 62 | 2 |
| `eco.tag_word` | 137 | 23 | 3829 |
| `eco.float.ceiling` | 135 | 10 | 596 |
| `eco.constant.spare` | 126 | 21 | 437 |
| `eco.char.toInt` | 102 | 24 | 66 |
| `eco.string.length` | 94 | 18 | 0 |
| `eco.float.negate` | 94 | 28 | 0 |
| `eco.int.le` | 90 | 52 | 451 |
| `eco.construct.tuple3` | 77 | 18 | 2116 |
| `eco.int.shru` | 75 | 5 | 1554 |
| `eco.bool.not` | 72 | 25 | 636 |
| `eco.untag` | 70 | 21 | 4508 |
| `eco.array.length` | 68 | 8 | 0 |
| `eco.make.tuple2` | 65 | 37 | 3417 |
| `eco.bool.xor` | 61 | 14 | 9 |
| `eco.int.lt` | 53 | 24 | 1181 |
| `eco.project.tuple3` | 43 | 11 | 8409 |
| `eco.int.and` | 43 | 12 | 1867 |
| `eco.int.ge` | 39 | 14 | 325 |
| `eco.word_tag` | 37 | 21 | 2063 |
| `eco.int.cmp_order` | 30 | 17 | 153 |
| `eco.array.slice` | 27 | 2 | 0 |
| `eco.array.get` | 26 | 4 | 0 |
| `eco.int.shl` | 24 | 5 | 964 |
| `eco.string.cmp_order` | 24 | 10 | 289 |
| `eco.make.custom` | 23 | 15 | 289 |
| `eco.string.cmp3` | 22 | 5 | 266 |
| `eco.float.floor` | 21 | 10 | 49 |
| `eco.int.div` | 17 | 10 | 109 |
| `eco.array.set` | 17 | 3 | 0 |
| `eco.list.append` | 14 | 6 | 919 |
| `eco.int.pow` | 10 | 2 | 8 |
| `eco.int.shr` | 9 | 7 | 9 |
| `eco.float.cmp_order` | 9 | 5 | 0 |
| `eco.array.push` | 9 | 3 | 0 |
| `eco.char.cmp_order` | 8 | 4 | 0 |
| `eco.string.from_float` | 7 | 3 | 6 |
| `eco.float.gt` | 7 | 6 | 2 |
| `eco.float.truncate` | 7 | 3 | 0 |
| `eco.make.tuple3` | 6 | 3 | 925 |
| `eco.papCreateGroup` | 6 | 5 | 5 |
| `eco.float.lt` | 6 | 5 | 1 |
| `eco.array.singleton` | 6 | 3 | 0 |
| `eco.array.append_n` | 6 | 2 | 0 |
| `eco.float.sqrt` | 6 | 3 | 0 |
| `eco.float.max` | 6 | 3 | 0 |
| `eco.float.pow` | 6 | 2 | 0 |
| `eco.int.remainderby` | 5 | 2 | 49 |
| `eco.int.or` | 4 | 2 | 621 |
| `eco.int.xor` | 4 | 2 | 40 |
| `eco.float.isNaN` | 4 | 2 | 2 |
| `eco.int.abs` | 4 | 2 | 2 |
| `eco.float.min` | 4 | 2 | 0 |
| `eco.int.ne` | 3 | 2 | 73 |
| `eco.float.eq` | 3 | 3 | 2 |
| `eco.float.isInfinite` | 3 | 1 | 2 |
| `eco.float.abs` | 3 | 1 | 0 |
| `eco.char.eq` | 2 | 2 | 285 |
| `eco.to_heap` | 2 | 1 | 18 |
| `eco.int.complement` | 2 | 1 | 3 |
| `eco.float.cos` | 2 | 1 | 0 |
| `eco.float.tan` | 2 | 1 | 0 |
| `eco.float.atan2` | 2 | 1 | 0 |
| `eco.float.ge` | 2 | 2 | 0 |
| `eco.float.asin` | 2 | 1 | 0 |
| `eco.char.lt` | 2 | 2 | 0 |
| `eco.float.sin` | 2 | 1 | 0 |
| `eco.float.acos` | 2 | 1 | 0 |
| `eco.float.atan` | 2 | 1 | 0 |
| `eco.char.ne` | 1 | 1 | 10 |
| `eco.from_heap` | 1 | 1 | 5 |
| `eco.float.ne` | 1 | 1 | 0 |
| `eco.char.ge` | 1 | 1 | 0 |
| `eco.char.gt` | 1 | 1 | 0 |
| `eco.float.le` | 1 | 1 | 0 |
| `eco.project.closure` | 0 | 0 | 4292 |
| `eco.list.foldl` | 0 | 0 | 2333 |
| `eco.span.cursor` | 0 | 0 | 1956 |
| `eco.list.foldr` | 0 | 0 | 1595 |
| `eco.span.length` | 0 | 0 | 1424 |
| `eco.list.map` | 0 | 0 | 1164 |
| `arith.addi` | 0 | 0 | 1162 |
| `scf.if` | 0 | 0 | 1149 |
| `eco.span.alloc` | 0 | 0 | 1049 |
| `eco.span.finish` | 0 | 0 | 1049 |
| `eco.span.advance` | 0 | 0 | 826 |
| `eco.hashed.value` | 0 | 0 | 801 |
| `eco.span.copy` | 0 | 0 | 780 |
| `arith.trunci` | 0 | 0 | 773 |
| `eco.span.read` | 0 | 0 | 640 |
| `arith.andi` | 0 | 0 | 595 |
| `eco.list.reverse` | 0 | 0 | 593 |
| `eco.array.foldl` | 0 | 0 | 542 |
| `eco.span.store` | 0 | 0 | 509 |
| `eco.span.write` | 0 | 0 | 496 |
| `arith.maxsi` | 0 | 0 | 447 |
| `eco.span.load` | 0 | 0 | 344 |
| `arith.select` | 0 | 0 | 340 |
| `eco.string.width` | 0 | 0 | 314 |
| `arith.subi` | 0 | 0 | 287 |
| `arith.minsi` | 0 | 0 | 271 |
| `eco.string.shape` | 0 | 0 | 231 |
| `eco.span.extract` | 0 | 0 | 211 |
| `eco.list.length` | 0 | 0 | 196 |
| `eco.list.map2` | 0 | 0 | 195 |
| `eco.list.unwrap_yield` | 0 | 0 | 194 |
| `eco.hash` | 0 | 0 | 180 |
| `eco.span.view` | 0 | 0 | 176 |
| `arith.ori` | 0 | 0 | 164 |
| `eco.int.bitmap_index` | 0 | 0 | 128 |
| `eco.list.filter` | 0 | 0 | 123 |
| `arith.extui` | 0 | 0 | 121 |
| `eco.list.filter_map` | 0 | 0 | 97 |
| `eco.list.any` | 0 | 0 | 95 |
| `eco.array.initialize` | 0 | 0 | 82 |
| `eco.list.all` | 0 | 0 | 81 |
| `eco.array.foldr` | 0 | 0 | 54 |
| `eco.list.indexed_map` | 0 | 0 | 54 |
| `eco.array.map` | 0 | 0 | 45 |
| `eco.list.concat` | 0 | 0 | 24 |
| `eco.array.indexed_map` | 0 | 0 | 22 |
| `eco.hash.mix` | 0 | 0 | 22 |
| `eco.list.take` | 0 | 0 | 22 |
| `eco.list.drop` | 0 | 0 | 21 |
| `arith.muli` | 0 | 0 | 20 |
| `eco.hash.walk` | 0 | 0 | 12 |
| `eco.list.sort_with` | 0 | 0 | 11 |
| `eco.char.le` | 0 | 0 | 10 |
| `eco.hash.finish` | 0 | 0 | 10 |
| `eco.list.map3` | 0 | 0 | 10 |
| `eco.bytes.encoder_width` | 0 | 0 | 8 |
| `eco.bytes.encoder_write` | 0 | 0 | 8 |
| `eco.string.all` | 0 | 0 | 6 |
| `eco.hashed.view` | 0 | 0 | 5 |
| `eco.string.map` | 0 | 0 | 4 |
| `eco.string.foldl` | 0 | 0 | 4 |
| `eco.string.filter` | 0 | 0 | 3 |
| `eco.string.utf8_width` | 0 | 0 | 2 |
| `eco.string.utf8_encode` | 0 | 0 | 2 |
| `eco.span.require` | 0 | 0 | 2 |
| `eco.string.foldr` | 0 | 0 | 2 |
| `eco.span.write_scalar` | 0 | 0 | 1 |
| `eco.string.utf8_decode` | 0 | 0 | 1 |
| `eco.string.reverse` | 0 | 0 | 1 |

### 3.1 Defined ops that never appear in the corpus

- The corpus has 117 distinct eco op names. 109 of them are in the current dialect; the other 8 are the removed ops.
- **Defined (214) but in neither sample (47):** `eco.allocate`, `eco.allocate_closure`, `eco.allocate_string`, `eco.bool.and`, `eco.bool.or`, `eco.crash`, `eco.decref`, `eco.decref_shallow`, `eco.expect`, `eco.free`, `eco.incref`, `eco.int.max`, `eco.int.min`, `eco.int.popcount32`, `eco.is_constant`, `eco.joinpoint`, `eco.jump`, `eco.list.chunk`, `eco.list.cons_head`, `eco.list.cons_tail`, `eco.list.make_chunk`, `eco.list.map4`, `eco.list.map5`, `eco.list.node_kind`, `eco.load_global`, `eco.make.closure`, `eco.make.closure_env`, `eco.make.cons`, `eco.make.record`, `eco.parser.is_sub_char`, `eco.reset`, `eco.reset_ref`, `eco.span.builder_end`, `eco.span.cursor_offsets`, `eco.span.cursor_rebase`, `eco.span.fill`, `eco.span.read_char`, `eco.span.read_char_back`, `eco.span.read_scalar`, `eco.span.resolve`, `eco.span.write_char`, `eco.store_global`, `eco.string.any`, `eco.string.eq`, `eco.string.flat`, `eco.string.rest_view`, `eco.string.utf8_enabled`.
  - Of these, the compiler source *can* emit: `bool.and`, `bool.or`, `int.max`, `int.min`, `int.popcount32` (`IR/Kernel/Intrinsics.elm`); `list.map4/5`, `parser.is_sub_char`, `span.read_scalar`, `string.any/eq/flat/rest_view/utf8_enabled` (GenerateMlir). The rest are class b or c.
- **Not in the corpus, but in the Dec-6 self-compile (58):** all `eco.list.*` templates except map4/5 and the internal ones; `eco.array.map/indexed_map/initialize/foldl/foldr`; all `eco.span.*` emitted by the front end; `eco.string.shape/width/reverse/foldl/foldr/map/filter/all/utf8_*`; `eco.hash`, `eco.hash.mix/walk/finish`; `eco.hashed.value/view`; `eco.bytes.encoder_width/write`; `eco.int.bitmap_index`; `eco.char.le`; `eco.project.closure`.
- **In the corpus but removed from the dialect (8):** `eco.array.get` 26, `eco.array.set` 17, `eco.array.length` 68, `eco.array.push` 9, `eco.array.slice` 27, `eco.array.singleton` 6, `eco.array.append_n` 6, `eco.string.length` 94.
  - Evidence: `EcoSpanOps.td:256` ("as eco.array.get did") and `EcoOps.cpp:2005`.

### 3.2 Attribute names seen per op

The census reads the generic form, so it shows every attribute stored in the bytecode, inherent and discardable alike. Default-valued properties that equal their default are not stored: `_result_kind = 0` and an empty `slot_kinds` are absent rather than present as 0. The full value histograms are in `/tmp/jvm-plan/corpus.json` and `self.json` (key `attrvals`).

| op | attribute names seen in corpus (count) | additional / differing in self-compile (count) |
|---|---|---|
| `arith.addi` | (op absent) | `overflowFlags` (1162) |
| `arith.cmpi` | `predicate` (2478) | same |
| `arith.constant` | `value` (16236) | same |
| `arith.muli` | (op absent) | `overflowFlags` (20) |
| `arith.subi` | (op absent) | `overflowFlags` (287) |
| `arith.trunci` | (op absent) | `overflowFlags` (773) |
| `eco.array.foldl` | (op absent) | `callee` (383), `elem_kind` (542), `result_kind` (542) |
| `eco.array.foldr` | (op absent) | `callee` (40), `elem_kind` (54), `result_kind` (54) |
| `eco.array.indexed_map` | (op absent) | `callee` (18), `elem_kind` (22), `result_kind` (22) |
| `eco.array.initialize` | (op absent) | `callee` (80), `elem_kind` (82), `result_kind` (82) |
| `eco.array.map` | (op absent) | `callee` (31), `elem_kind` (45), `result_kind` (45) |
| `eco.call` | `callee` (5536), `eco.cse_safe` (1059) | same |
| `eco.case` | `case_kind` (4064), `string_patterns` (30), `tags` (4064) | same |
| `eco.constant` | `kind` (5479) | same |
| `eco.constant.null_cons` | `tag` (631) | same |
| `eco.constant.spare` | `level` (126) | same |
| `eco.construct.custom` | `constructor` (1597), `size` (1597), `slot_kinds` (1597), `tag` (1597) | `hash_slot` (5) |
| `eco.construct.list` | `head_kind` (2396), `head_unboxed` (2396) | same |
| `eco.construct.record` | `field_count` (374), `slot_kinds` (374) | same |
| `eco.construct.tuple2` | `unboxed_bitmap` (902) | same |
| `eco.construct.tuple3` | `unboxed_bitmap` (77) | same |
| `eco.dbg` | `arg_type_ids` (2044) | — |
| `eco.global` | `sym_name` (210) | same |
| `eco.hash` | (op absent) | `kind` (180) |
| `eco.hash.mix` | (op absent) | `kind` (22), `marker` (10) |
| `eco.hash.walk` | (op absent) | `depth` (12) |
| `eco.is_word` | `constant` (701), `index` (701) | same |
| `eco.list.all` | (op absent) | `callee` (78), `in_kinds` (81), `result_kind` (81) |
| `eco.list.any` | (op absent) | `callee` (75), `in_kinds` (95), `result_kind` (95) |
| `eco.list.append` | — | `kind` (24) |
| `eco.list.concat` | (op absent) | `kind` (24) |
| `eco.list.drop` | (op absent) | `kind` (21) |
| `eco.list.filter` | (op absent) | `callee` (121), `in_kinds` (123), `result_kind` (123) |
| `eco.list.filter_map` | (op absent) | `callee` (96), `in_kinds` (97), `result_kind` (97) |
| `eco.list.foldl` | (op absent) | `callee` (2236), `in_kinds` (2333), `result_kind` (2333) |
| `eco.list.foldr` | (op absent) | `callee` (1531), `in_kinds` (1595), `result_kind` (1595) |
| `eco.list.indexed_map` | (op absent) | `callee` (51), `in_kinds` (54), `result_kind` (54) |
| `eco.list.map` | (op absent) | `callee` (1139), `in_kinds` (1164), `result_kind` (1164) |
| `eco.list.map2` | (op absent) | `callee` (195), `in_kinds` (195), `result_kind` (195) |
| `eco.list.map3` | (op absent) | `callee` (10), `in_kinds` (10), `result_kind` (10) |
| `eco.list.reverse` | (op absent) | `kind` (593) |
| `eco.list.sort_with` | (op absent) | `callee` (11), `in_kinds` (11), `result_kind` (11) |
| `eco.list.take` | (op absent) | `kind` (22) |
| `eco.make.custom` | `constructor` (23), `tag` (23) | same |
| `eco.papCreate` | `_fast_evaluator` (243), `_result_kind` (532), `arity` (1516), `function` (1516), `num_captured` (1516), `self_capture_indices` (26), `slot_kinds` (243) | same |
| `eco.papCreateGroup` | `_result_kinds` (3), `arities` (6), `capture_counts` (6), `cross_edges` (6), `fast_evaluators` (6), `functions` (6), `num_captured` (6), `slot_kinds` (6) | same |
| `eco.papExtend` | `_call_kind` (3592), `_capture_abi` (2409), `_fast_evaluator` (2409), `_pap_prefix` (138), `_result_kind` (274), `_stage_hint` (170), `remaining_arity` (2803), `slot_kinds` (3602) | same |
| `eco.project.closure` | (op absent) | `index` (4292), `is_unboxed` (4292) |
| `eco.project.custom` | `field_index` (2746) | same |
| `eco.project.record` | `field_index` (4116) | same |
| `eco.project.tuple2` | `field` (2177) | same |
| `eco.project.tuple3` | `field` (43) | same |
| `eco.span.cursor` | (op absent) | `published` (1948) |
| `eco.span.length` | (op absent) | `family` (1424), `published` (1412) |
| `eco.span.load` | (op absent) | `published` (344) |
| `eco.span.write_scalar` | (op absent) | `endian` (1), `scalar` (1) |
| `eco.string.all` | (op absent) | `callee` (6), `result_kind` (6) |
| `eco.string.filter` | (op absent) | `callee` (3), `result_kind` (3) |
| `eco.string.foldl` | (op absent) | `callee` (4), `result_kind` (4) |
| `eco.string.foldr` | (op absent) | `callee` (2), `result_kind` (2) |
| `eco.string.map` | (op absent) | `callee` (4), `result_kind` (4) |
| `eco.string_literal` | `value` (4351) | same |
| `eco.tag_word` | `index` (137) | same |
| `eco.type_table` | `ctors` (654), `fields` (654), `func_args` (654), `strings` (654), `types` (654) | same |
| `func.func` | `function_type` (7941), `sym_name` (7941), `sym_visibility` (7941) | same |

Notable value distributions:

| Op / attribute | Corpus | Self-compile |
|---|---|---|
| `eco.case case_kind` | bool 3945, ctor 40, int 34, str 30, chr 15 | bool 38,297, ctor 3,309, int 364, str 98, chr 12 |
| `eco.papExtend _call_kind` | singleton_fast 2409, segmentation_unknown 731, direct_known_segmentation 384, generic_apply 68 | singleton_fast 24,245, segmentation_unknown 11,109, direct_known_segmentation 4,928, generic_apply 104 |
| `eco.constant kind` | always 2 (Empty) | always 2 (Empty) |

- Every `bool` case has `tags = [1, 0]`.
- A ctor dispatch usually appears as `eco.get_tag` → `arith.cmpi eq` with an i32 constant → a bool case:
  - corpus: 2,458 get_tag vs 40 ctor cases;
  - self-compile: 22,686 vs 3,309.
- `_call_kind = "direct_flat"` and `_closure_kind` never appear.
- `eco.call` **never** carries `remaining_arity` or `musttail` in either sample: every eco.call is direct.

---

## 4. Module-level structure

### 4.1 Shape

- `builtin.module` has no attributes and no name in either sample. Its body holds only top-level ops, in this order:
  - `func.func`, interleaved with `eco.global`. Each CAF slot precedes its thunk.
  - `@main`.
  - The kernel stubs.
  - **exactly one `eco.type_table`**, last.
- There is no `func.call`, no `func.return`, and no `llvm.*` or `cf.*` op.
- Functions are **`func.func`, always `sym_visibility = "private"`**: 7,941 of 7,941 in the corpus and 57,137 of 57,137 in the self-compile, including `@main`.
- Each body is **one region with one block (`^bb0`)**. It is terminated by **exactly one `eco.return`**: the corpus has 7,941 returns for 7,941 functions, the self-compile 57,137 for 57,137.
- Parameters are typed `!eco.value | i64 | f64 | i32`. An `i1` parameter is impossible because Bool crosses the ABI boxed. Results are one type, or several for `$sret` workers: 16 in the corpus, 1,021 in the self-compile. For example:
  - `func.func private @Table_fetch_$_171$sret(...) -> (!eco.value, i64)`.
  - A multi-result `eco.call` shows up as `%r:2 = "eco.call"...`: 3,727 two-result and 623 three-result calls in the self-compile.

### 4.2 Symbol naming (`Functions.elm:8-20`; counts from both samples)

| Kind | Pattern | Example |
|---|---|---|
| Specialization of a top-level def or ctor | `<Module_path>_<name>_$_<specId>` (dots → `_`) | `List_foldl_$_7`, `Maybe_Just_$_N`, `Dict_RBNode_elm_builtin_$_N` |
| Lambda, no captures | `<Module>_lambda_<n>` | `AccessorFunctionFieldInListTest_lambda_0` |
| Lambda with captures | `<Module>_lambda_<n>$cap`: captures first, then params. It is both `function` and `_fast_evaluator` of its `papCreate`. | `..._lambda_2$cap` |
| Local tail-recursive def | `_tail_<name>_<n>` | `_tail_sumUpTo_0` |
| Record accessor | `accessor_<field>_$_<n>` | |
| Workers | `<spec>$sret` (multi-result), `<spec>$psplit` (split params), `<spec>$hashed` | corpus: 16 `$sret`, 20 `$psplit`; self-compile: 1,021 `$sret`, 56 `$psplit` |
| Entry | `main` | |
| Registration preamble | `__eco_register_ports` | self-compile; 23 corpus files |
| CAF slot | `__eco_caf$<thunk symbol>` (an `eco.global`) | |
| Kernels | `Elm_Kernel_<Mod>_<fn>[_Int\|_Float\|_Char\|_typed...]`, `Eco_Kernel_<Mod>_<fn>` | `Elm_Kernel_Json_wrap_Int`, `Elm_Kernel_Debug_toString_typed`, `Eco_Kernel_Crash_crash` |

### 4.3 Kernel declarations

- Kernels are not external declarations. Each is a `func.func private` **with a placeholder body**, carrying `is_kernel = true`:
  - body `eco.constant Empty; eco.return`, or `arith.constant 0 : i64|i32; eco.return` for primitive results;
  - optional `eco.gc_leaf`.
- The C++ lowering ignores the body and makes an external symbol (`Functions.elm:2058-2066`; `EcoToLLVMFunc.cpp:6-12, 59`). **A JVM backend must likewise drop the stub body and bind the symbol to a Java implementation.**
- Counts:
  - corpus: 1,150 kernel stubs, 80 distinct symbols across 11 kernel modules (Json 24, List 13, String 12, JsArray 10, Utils 6, Platform 6, Scheduler 4, Char 2, VirtualDom, Process, Debug);
  - self-compile: 109 stubs across 22 modules, including 16 `Eco_Kernel_FileSystem_*`, Stream, MVar and Bytes.
- Kernel signatures are per instance (typed variants), as set by `KernelAbi.elm`. The full list for a program is `grep is_kernel`.

### 4.4 Globals and CAFs

- In compiler output **`eco.global` is used only as a CAF memo slot**: 210/210 in the corpus and 1,202/1,202 in the self-compile are named `__eco_caf$...`, and none has an `initializer`.
- `eco.load_global` and `eco.store_global` are never emitted.
- The paired thunk is a nullary `func.func` returning `!eco.value` with attribute `eco.caf_memo`.
- Callers simply `eco.call @thunk()`. The memoisation is entirely in the lowering (`EcoToLLVMGlobals.cpp:660-810`, CGEN_068):
  - The thunk checks its slot: 0 means unset.
  - On a miss it computes, stores `eco_caf_promote(result)` and returns.
  - Call sites also read the slot inline.
- A JVM backend should implement the same thing as a lazily initialised static field.
  - Plain memoisation is observable: object identity through `eco.value.eq`, and repeated `Debug.log`.
  - CAFs that are not memoised (primitive-typed, literal or closure bodies) are plain calls every time (mlir-generation.md §"Top-level constants").

### 4.5 Entry point

- `@main() -> !eco.value` calls `@__eco_register_ports` first when there are ports, flags or managers to register. It then calls the main specialization and returns its value (`Functions.elm:125-200`).
- Attributes on `@main`:
  - `eco.list_chunks` (unit): the program uses chunked lists, so the lowering inserts `eco_enable_list_chunks()` (`EcoToLLVM.cpp:301-331`).
  - Host-flags type: `eco.flags_schema = "v"` (string) in both samples, but **current source writes `eco.flags_type`** (i64 type id, `Functions.elm:120-130`, read at `EcoToLLVM.cpp:337-345`). This is drift.
- The specialization of the Elm `main` itself carries `eco.shadow_roots` (654/654 corpus files). That is a GC frame hint and irrelevant on the JVM.
- At run time the AOT build renames `main` to `eco_main`. `eco_entry.cpp:144-160` then:
  1. initialises the allocator;
  2. registers kernel roots;
  3. calls `__eco_init_globals`;
  4. calls `eco_register_all_effect_managers()`;
  5. calls `eco_main()` and **ignores its return value**.

  The process exit code comes from `eco_set_exit_code`. The JIT path (`EcoRunner.cpp:262-293`) looks up `__eco_init_globals` and `main`.
- In the E2E tests the Elm `main` is `Html.text "done"` (`eco.call @Elm_Kernel_VirtualDom_text`), and the observable output is the `Debug.log` lines (`eco.dbg`) that the `-- CHECK:` comments in `test/elm/src/*.elm` match. A JVM backend therefore needs `eco.dbg` and the type table to print exactly as `eco_dbg_print` does.

### 4.6 Other function attributes

- `eco.logical_param_types` and `eco.logical_result_types` (string arrays such as `"cons:i:v"`, `"record:2:v:v"`, `"i64"`) are on every non-kernel function. They are informational: no C++ pass reads them, and only passes that create declarations write them. They could feed typed Java signatures.
- `eco.list_chunks` also appears per function.

### 4.7 Excerpts (corpus, `ecoc --emit=mlir` text)

**(a) Simple functions, plus a closure with a capture and a typed fast call** (`AccessorFunctionFieldInListTest`):
```mlir
func.func private @AccessorFunctionFieldInListTest_lambda_0(%arg0: i64) -> i64 attributes {eco.logical_param_types = ["i64"], eco.logical_result_types = ["i64"]} {
  %c1_i64 = arith.constant 1 : i64
  %0 = eco.int.add %arg0, %c1_i64 : i64
  eco.return %0 : i64
}
// in main: closure capturing a record, then a closure capturing that closure
%9  = "eco.papCreate"(%2) <{_fast_evaluator = @AccessorFunctionFieldInListTest_lambda_2$cap, _result_kind = 1 : i8, arity = 2 : i64, function = @AccessorFunctionFieldInListTest_lambda_2$cap, num_captured = 1 : i64, slot_kinds = array<i8: 0>}> : (!eco.value) -> !eco.value
%10 = "eco.papCreate"(%9) <{_fast_evaluator = @AccessorFunctionFieldInListTest_lambda_12$cap, _result_kind = 0 : i8, arity = 3 : i64, function = @AccessorFunctionFieldInListTest_lambda_12$cap, num_captured = 1 : i64, slot_kinds = array<i8: 0>}> : (!eco.value) -> !eco.value
%12 = "eco.call"(%10, %11, %c0_i64, %7) <{callee = @List_foldrHelper_$_5}> : (!eco.value, !eco.value, i64, !eco.value) -> !eco.value
eco.dbg %8, %12 : !eco.value, !eco.value <arg_type_ids = [6, 5]>

func.func private @AccessorFunctionFieldInListTest_lambda_12$cap(%arg0: !eco.value, %arg1: !eco.value, %arg2: !eco.value) -> !eco.value ... {
  // singleton_fast: call lambda_2$cap directly, loading 1 capture (_capture_abi) from closure %arg0
  %0 = "eco.papExtend"(%arg0, %arg1) <{_call_kind = "singleton_fast", _fast_evaluator = @AccessorFunctionFieldInListTest_lambda_2$cap, _result_kind = 0 : i8, remaining_arity = 1 : i64, slot_kinds = array<i8: 0>}> {_capture_abi = [!eco.value]} : (!eco.value, !eco.value) -> i64
  %1 = eco.construct.list %0, %arg2 <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
  eco.return %1 : !eco.value
}
func.func private @AccessorFunctionFieldInListTest_lambda_2$cap(%arg0: !eco.value, %arg1: !eco.value) -> i64 ... {
  %c10_i64 = arith.constant 10 : i64
  // generic application of an unknown closure, primitive result promised
  %0 = "eco.papExtend"(%arg1, %arg0, %c10_i64) <{_call_kind = "segmentation_unknown", _result_kind = 1 : i8, slot_kinds = array<i8: 0, 1>}> : (!eco.value, !eco.value, i64) -> i64
  eco.return %0 : i64
}
```

**(b) Case expressions.** A constructor test is get_tag, cmpi and a bool case. Note get_tag on Empty, because `Nothing` is the Empty word (`EmbeddedNothingInRecordTest`):
```mlir
%3 = eco.project.record %2[1] : !eco.value -> !eco.value
%4 = eco.get_tag %3 : !eco.value -> i32
%c0_i32 = arith.constant 0 : i32
%5 = arith.cmpi eq, %4, %c0_i32 : i32
%6 = eco.case %5 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
  %10 = eco.string_literal "just" : !eco.value
  eco.yield %10 : !eco.value
}, {
  %10 = eco.string_literal "nothing" : !eco.value
  eco.yield %10 : !eco.value
}
```
String case (`CaseStringTest`); the last region is the default:
```mlir
%2 = eco.case %1 : !eco.value [0, 1, 2] -> (i64) {case_kind = "str", string_patterns = ["one", "two"]} {
  %c1_i64 = arith.constant 1 : i64
  eco.yield %c1_i64 : i64
}, {
  %c2_i64 = arith.constant 2 : i64
  eco.yield %c2_i64 : i64
}, {
  %c0_i64 = arith.constant 0 : i64
  eco.yield %c0_i64 : i64
}
```

**(c) A tail-recursive loop: `scf.while` with a done flag. There is no joinpoint or jump anywhere** (`LocalTailRecSimpleTest`):
```mlir
func.func private @_tail_sumUpTo_0(%arg0: i64, %arg1: i64) -> i64 ... {
  %0 = "eco.papCreate"() <{_result_kind = 1 : i8, arity = 2 : i64, function = @_tail_sumUpTo_0, num_captured = 0 : i64, slot_kinds = array<i8>}> : () -> !eco.value   // dead self-closure
  %false = arith.constant false
  %c0_i64 = arith.constant 0 : i64
  %1:4 = scf.while (%arg2 = %arg0, %arg3 = %arg1, %arg4 = %false, %arg5 = %c0_i64) : (i64, i64, i1, i64) -> (i64, i64, i1, i64) {
    %true = arith.constant true
    %2 = arith.xori %arg4, %true : i1                 // continue while !done
    scf.condition(%2) %arg2, %arg3, %arg4, %arg5 : i64, i64, i1, i64
  } do {
  ^bb0(%arg2: i64, %arg3: i64, %arg4: i1, %arg5: i64):
    %c0_i64_0 = arith.constant 0 : i64
    %2 = eco.int.le %arg2, %c0_i64_0 : i64
    %3:4 = eco.case %2 : i1 [1, 0] -> (i64, i64, i1, i64) {case_kind = "bool"} {
      %true = arith.constant true
      eco.yield %arg2, %arg3, %true, %arg3 : i64, i64, i1, i64        // return s
    }, {
      %c1_i64 = arith.constant 1 : i64
      %4 = eco.int.sub %arg2, %c1_i64 : i64
      %5 = eco.int.add %arg3, %arg2 : i64
      %false_1 = arith.constant false
      %c0_i64_2 = arith.constant 0 : i64
      eco.yield %4, %5, %false_1, %c0_i64_2 : i64, i64, i1, i64     // tail call
    }
    scf.yield %3#0, %3#1, %3#2, %3#3 : i64, i64, i1, i64
  }
  eco.return %1#3 : i64
}
// caller: %1 = "eco.papExtend"(%0, %c10_i64, %c0_i64) <{_call_kind = "direct_known_segmentation", _result_kind = 1 : i8, remaining_arity = 2 : i64, slot_kinds = array<i8: 1, 1>}> : (!eco.value, i64, i64) -> i64
```

**(d) A CAF global** (`HigherOrderFunctionFactoryTest`):
```mlir
eco.global @__eco_caf$HigherOrderFunctionFactoryTest_testValue_$_1
func.func private @HigherOrderFunctionFactoryTest_testValue_$_1() -> !eco.value attributes {eco.caf_memo} {
  %c2_i64 = arith.constant 2 : i64
  %c5_i64 = arith.constant 5 : i64
  %0 = eco.construct.tuple2 %c5_i64, %c2_i64 <unboxed_bitmap = 5> : i64, i64 -> !eco.value
  eco.return %0 : !eco.value
}
// use site: %1 = "eco.call"() <{callee = @HigherOrderFunctionFactoryTest_testValue_$_1}> : () -> !eco.value
```

**(e) Mutually recursive local closures** (`LetMutualRecursionBetweenLocalsTest`), plus a self-capturing closure:
```mlir
%0:2 = "eco.papCreateGroup"() <{_result_kinds = [1, 1], arities = [2, 3], capture_counts = [0, 0], cross_edges = [0, 1, 0, 1, 1, 1, 1, 0, 0], fast_evaluators = [@..._lambda_2$cap, @..._lambda_1$cap], functions = [@..._lambda_2$cap, @..._lambda_1$cap], num_captured = [1, 2], slot_kinds = [array<i8: 0>, array<i8: 0, 0>]}> : () -> (!eco.value, !eco.value)
%3 = "eco.papCreate"(%arg0, %2) <{_fast_evaluator = @CharAstralArrayTest_lambda_4$cap, _result_kind = 0 : i8, arity = 4 : i64, function = @CharAstralArrayTest_lambda_4$cap, num_captured = 2 : i64, slot_kinds = array<i8: 0, 0>}> {self_capture_indices = array<i64: 1>} : (!eco.value, !eco.value) -> !eco.value
```

**(f) A template op with regions** (self-compile, generic form). Nullable Maybe: `Just x` is `x`, `Nothing` is Empty:
```mlir
%0 = "eco.list.filter_map"(%arg0, %arg1) ({
^bb0(%arg2: !eco.value):
  %1 = "eco.is_word"(%arg2) {constant = 2 : i64, index = 0 : i64} : (!eco.value) -> i1
  %true = arith.constant true
  %2 = arith.xori %1, %true : i1
  "eco.list.unwrap_yield"(%2) : (i1) -> ()
}, {
^bb0(%arg2: !eco.value):
  "eco.list.unwrap_yield"(%arg2) : (!eco.value) -> ()
}) {callee = @Basics_identity_$_41, in_kinds = array<i64: 0>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
```

---

## 5. Control-flow shape

**Function bodies are always exactly one basic block.** In both samples the only block label is `^bb0`, which is the entry block of a function or a region. No op has successors, and no `cf.*` op occurs. All control flow is structured, through region ops:

| Region op | Where it comes from | Regions / terminators |
|---|---|---|
| `eco.case` | Every `if` and `case` (`Expr.elm`, `Patterns.elm`) | N single-block regions without block args, each ending in `eco.yield` |
| `scf.while` | Self-tail-recursive functions and local tail-recursive defs (`TailRec.elm`); span loops in the self-compile (`SpanEmit.elm:217+`) | "before" region ends in `scf.condition`; "after" region (block args = state) ends in `scf.yield` |
| `scf.if` | Span and string sequences only (`SpanEmit.elm:161-200`, `StringSpan`/`ParserSpan`): self-compile 1,149, corpus 0 | then/else, each ending in `scf.yield` |
| `eco.list.filter_map` | `List.filterMap` template | 2 single-block regions with one block arg (the callback result), each ending in `eco.list.unwrap_yield` |

**Terminators that occur:** `eco.return` (function end only), `eco.yield`, `scf.condition`, `scf.yield`, `eco.list.unwrap_yield`. **Never:** `eco.jump`, `eco.crash`, `cf.br`/`cf.cond_br`, `func.return`.

### 5.1 How `eco.case` works

The verifier (`EcoOps.cpp:412-551`) requires:
- one `tags` entry per region;
- `case_kind` ∈ {ctor, int, chr, str, bool}, consistent with the scrutinee type (`!eco.value` → ctor|str; i1 → bool|ctor with tags ⊆ {0,1}; i64 → int; i32 → chr);
- for `str`, `string_patterns` with exactly N-1 strings;
- **at least one result** (no void cases);
- every region one block whose terminator **must be `eco.yield`**, with operand types equal to the case result types.

So **no `eco.return`, `eco.jump` or `eco.crash` can appear inside an alternative** (`Ops.td:298-300`). Every `eco.return` is at function top level: returns equal functions in both samples.

Semantics:
- The **last region is the default.** For ctor, int and chr cases the earlier regions match their tag. For str cases the earlier regions match `string_patterns[i]` by string equality, done with `eco.value.eq` (`EcoControlFlowToSCF.cpp` header).
- A ctor case on `!eco.value` compares the `eco.get_tag` value, which includes the constant cases (Empty → 0xFFFD).
- The case's results are the yielded values of the taken region.
- In the corpus, 3,296 cases have one result and 768 have 2-7 results. The multi-result ones are tail-loop state (`(params..., done, result)`), as in excerpt (c). The self-compile has up to 12+ results.
- Cases nest freely. In the self-compile the maximum case nesting depth is about 19. Cases also sit inside `scf.while` after-regions and inside `scf.if`.

Results may be aggregate-typed (`Ops.td:233-240`), but I saw none in either sample. Scrutinees are never aggregates.

### 5.2 Loops (`scf.while`)

- Emitted by `TailRec.compileTailFuncToWhile` (`TailRec.elm:3-46, 160-200`).
- The loop state is `params..., done : i1, result slots...`. The before-region is `%c = arith.xori %done, true; scf.condition(%c) state...`. The after-region computes the step, usually one `eco.case` whose alternatives yield the next state:
  - a tail call yields new params and `done = false`;
  - a leaf yields `done = true` and its result.
- After the loop, the function does `eco.return` of the result slot(s).
- Self-compile before-regions: 3,948 are `{constant, xori}` (TailRec); 308 `{cmpi, andi}` and 24 `{cmpi}` (span loops). So a backend must handle general before-region code, not only the TailRec pattern.
- Corpus loops are all at function top level (indent 4). In the self-compile, 337 of 4,287 are nested, inside `scf.if` (332) or `eco.case` (6).
- **Tail calls are never real calls.** A self tail call is a loop iteration. Mutual or non-self tail calls are ordinary `eco.call` or `eco.papExtend`; there is no `musttail`. So the JVM backend has no tail-call requirement beyond `scf.while`, but deep non-tail recursion needs a JVM stack sized accordingly. The C++ entry uses `ECO_DEFAULT_STACK_SIZE` (`eco_entry.cpp:8-10`).

### 5.3 Joinpoints and jumps

- **Never emitted.** `Expr.elm:4729-4740` crashes on a stray tail call: "there is no eco.joinpoint for an eco.jump to target (CGEN_030)". `Expr.elm:6020-6025`: shared decision-tree branches are copied into each arm "so no eco.joinpoint is emitted and every alternative is a single block".
- For completeness, in hand-written MLIR:
  - `eco.joinpoint id(%params) result_types [...] { body } continuation { ... }`;
  - the body's entry-block args are the params; the body may have several blocks with `cf` branches (`Ops.td:412-425`);
  - jumps may be nested anywhere in the body (`JoinpointNormalization.cpp`: `isLoopingJoinpoint` walks the whole body);
  - **but a jump can never terminate an `eco.case` alternative**, because the verifier demands `eco.yield`;
  - `eco.return` is allowed in a joinpoint body;
  - ids are unique per function (CGEN_031);
  - the C++ pipeline turns loop-shaped joinpoints into `scf.while` (`EcoControlFlowToSCF`) and lowers the rest to `cf` in `EcoToLLVMControlFlow`.
- A JVM backend for compiler output can reject these ops.

### 5.4 Crash

- `eco.crash` and `eco.expect` are never emitted. `Debug.todo` and the compiler's own impossible-case crashes are calls to the kernel `Eco_Kernel_Crash_crash` (a typed variant per result type). The corpus and self-compile mention it 231 times.
- The call returns a value of the expected type that is used as normal, so the kernel must not return. On the JVM it should throw.

---

## 6. Non-eco ops in the emitted MLIR

| Op | Corpus n (files) | Self n | Notes |
|---|---|---|---|
| `builtin.module` | 654 (654) | 1 | No attributes |
| `func.func` | 7,941 (654) | 57,137 | All `private`; attributes as in §4.6 |
| `arith.constant` | 16,236 (616) | 79,453 | Types: i64 7,969 / i1 3,489 / i32 2,760 / f64 2,018 in the corpus. f64 printed as decimal (`5.000000e-01`). Bools are `arith.constant true/false`. |
| `arith.cmpi` | 2,478 (232) | 26,720 | Corpus: predicate `eq` only; i32 2,458 (tag tests), i64 20. Self-compile adds ne 108, slt 667, sle 248, sgt 189, ult 174 (span code). |
| `arith.xori` | 749 (187) | 4,052 | i1 only: `not done` in loop conditions |
| `scf.while` | 749 (187) | 4,287 | §5.2 |
| `scf.condition` | 749 (187) | 4,287 | |
| `scf.yield` | 749 (187) | 6,585 | loop bodies and `scf.if` branches |
| `scf.if` | 0 | 1,149 | span/string sequences |
| `arith.addi` / `subi` / `muli` | 0 | 1,162 / 287 / 20 | i64, plus some i32; `overflowFlags = none` |
| `arith.andi` / `ori` | 0 | 595 / 164 | mostly i1 |
| `arith.select` | 0 | 340 | i64, 2× i32 |
| `arith.trunci` | 0 | 773 | i64 → i32 (span sizes) |
| `arith.extui` | 0 | 121 | i1 → i64, i32 → i64 |
| `arith.maxsi` / `minsi` | 0 | 447 / 271 | clamping slice bounds |

- Absent from both samples: `func.call`, `func.return`, `cf.*`, `math.*`, `scf.index_switch`, `scf.for`, `arith.*f`. All float math is `eco.float.*`.
- The producer can also emit `arith.cmpf` (`elm_opnames.txt`), but neither sample has one.

---

## 7. eco→eco C++ passes before LLVM lowering, and whether a JVM backend needs them

The order is from `EcoPipeline.cpp:80-206`. "JVM need" assumes the JVM backend implements every op that the compiler emits, directly.

| # | Pass | What it does | Semantic or optimisation | Evidence | JVM need |
|---|---|---|---|---|---|
| 1 | `RCElimination` | Errors if any RC placeholder appears; changes nothing | Check | `RCElimination.cpp:1-55` | Reject unknown ops instead |
| 2 | `CheckEcoClosureCaptures` | Capture check | Check, `ECO_LOWERING_VALIDATION` builds only | `EcoPipeline.cpp:83-87` | No |
| 3 | `EcoPAPSimplify` (+ optional verify) | papCreate+saturated extend → `eco.call`; fuses extend chains; fuses create+partial extend; drops dead extends; skips `self_capture_indices` closures; respects `_stage_hint` | **Optimisation.** It rewrites to equivalent forms that the lowering also handles unrewritten. It only *declines* to fuse past the arity limit; the verifier enforces the limit. | `EcoPAPSimplify.cpp:1-27, 246, 293, 385` | No (worth porting later for speed) |
| 4 | `EcoCompareCaseRewrite` | `cmp_order`/`Utils.compare` + 3-way ctor case → two bool cases on `<`/`>` tests; may declare `Elm_Kernel_Utils_cmp3` | **Optimisation.** `ECO_CMPCASE=0` disables it. It duplicates Float total-order semantics. | `EcoCompareCaseRewrite.cpp:1-60` | No |
| 5 | `EcoUnconsFusion` | `String.uncons` + tag test + projections → code point + rest view (adds `eco.span.read_char`, `eco.string.rest_view`, `eco_string_uncons_*`) | **Optimisation.** `ECO_UNCONS_FUSION=0` disables it. | `EcoUnconsFusion.cpp:1-40` | No |
| 6 | `UndefinedFunction` | Every direct callee is a top-level `func.func` (CGEN_011) | Check | `UndefinedFunction.cpp:1-75` | Do the same symbol check at JVM link time |
| 7 | `JoinpointNormalization` | Labels loop-shaped joinpoints | Structural; joinpoints are never emitted | `JoinpointNormalization.cpp:1-20` | No |
| 8 | `EcoControlFlowToSCF` | `eco.case` → `scf.if`/`index_switch`/if-chains; joinpoint → `scf.while` | Structural lowering for later C++ passes. Its semantic content (last region = default; string case = `eco.value.eq` chain) must be reproduced when lowering `eco.case` directly. | `EcoControlFlowToSCF.cpp:1-40` | No (lower `eco.case` directly) |
| 9 | `EcoListTemplate` | Cons-accumulating loops → runtime scratch stack + chunk build (only with `eco.list_chunks`) | **Optimisation**, tied to the chunked-list runtime | `EcoListTemplate.cpp:1-50` | No |
| 10 | `EcoEarlyGcFreeCensus` | Measurement | none | `EcoPipeline.cpp:132-135` | No |
| 11 | `EcoSpanTemplate` | **Expands the template ops** (`eco.list.map/map2..5/filter/filter_map/foldl/foldr/indexed_map/any/all/reverse/length/concat/take/drop/sort_with`, `eco.list.append` with `kind`, `eco.array.map/indexed_map/initialize/foldl/foldr`, `eco.string.foldl/foldr/map/filter/any/all/reverse`, `eco.parser.is_sub_char`) into span/chunk loops | **Semantically required in the C++ pipeline.** It is the only lowering of these ops; `grep` finds their Op classes only in `EcoSpanTemplate.cpp`, plus `ListAppendOp` in `EcoToLLVMHeap.cpp:1292` for the kind-less form. Its *output* is tied to the heap (chunks, forwarding resolve, builder bits). | `EcoSpanTemplate.cpp:1-45`; `mlir-generation.md` §"Span sequences" | **Re-implement each op's semantics directly** (Java loops or runtime methods). Do not reuse the pass. |
| 12 | `EcoFoldProject` | projection-of-construct and tag-of-construct folding | **Optimisation.** `ECO_MLIR_FOLD=0` disables it. | `EcoFoldProject.cpp:1-40` | No |
| 13 | CSE | off by default; **unsound** (NaN identity) | n/a | `EcoPipeline.cpp:115-126` | Must **not** be done on allocations |
| 14+ | `EcoMarkGCLeafCalls`, `EcoGCPrepare` (allocation groups; strips `eco.cse_safe`), `EcoGCLivenessAudit`, `SpanToLLVM`, `EcoToLLVM`, `EcoListCursor`, `EcoTailConversions`, `EcoReachability`, `EcoCapHoistPlan`, `EcoGcFreePropagation`, census report | LLVM, GC and statepoint specific | — | `EcoPipeline.cpp:150-205` | No |

Semantics that the C++ backend implements *inside* `EcoToLLVM` rather than as eco→eco passes. The JVM backend must reproduce each of them:

1. **CAF memoisation** of `eco.caf_memo` thunks through their `__eco_caf$` slots (`EcoToLLVMGlobals.cpp:660-810`).
2. **`self_capture_indices`**: the closure's own reference is written into those capture slots after allocation (`EcoToLLVMClosures.cpp:826-835`).
3. **`papCreateGroup` cross-edge wiring** after co-allocation.
4. **Generic apply**: `eco_apply_closure_eval`, `eco_pap_extend_l` and `eco_closure_call_saturated`, with under-, exact- and over-saturation and conversion of argument kinds to the closure's parameter kinds (`EcoToLLVMClosures.cpp:37-50`).
5. **Kernel stubs → external symbols** (`EcoToLLVMFunc.cpp:30-60`).
6. **Multi-result functions**: `$sret` returns several values; the C++ backend uses an out-pointer (`EcoToLLVMFunc.cpp:9-12`). On the JVM use a small result object or a thread-local buffer.
7. **The chunked-list runtime switch** `eco_enable_list_chunks` under `eco.list_chunks`. On the JVM this decides whether list nodes can be chunks at all, which matters only if the JVM runtime copies that representation.

---

## 8. Call and closure attributes, and what each means for a backend

Sources: `Ops.td:1036-1336` and `Expr.elm` at the cited lines. "Read by lowering" means the C++ lowering uses the attribute to produce behaviour.

### 8.1 `eco.call` (`Ops.td:1036-1089`, `EcoOps.cpp:1137-1185`)

| Attribute | Meaning | Backend action |
|---|---|---|
| `callee` (FlatSymbolRef) | Direct call target: a compiled function, a `$cap` clone, a `$sret`/`$psplit` worker or a kernel stub. **Always present in compiler output**: 5,536 of 5,536 in the corpus and 70,811 of 70,811 in the self-compile. | `invokestatic`. The argument types are exactly the callee's `func.func` types, but the verifier does **not** check this (eco-dialect.md §"What the verifier leaves"). |
| `remaining_arity` | Indirect call through a closure; must equal #args (`EcoOps.cpp:1160-1183`) | Never emitted |
| `musttail` | Forced tail call | Never emitted |
| `eco.cse_safe` (discardable unit) | The kernel's Facts row is droppable. Licenses MERGE of identical calls and ERASE when unused; never motion. Only on direct, non-musttail calls. Stripped by `EcoGCPrepare`. Corpus 1,059; self-compile 3,568. | Optional DCE hint. Merging is safe only for values whose identity is unobservable (see value.eq). |
| (callee decl) `is_kernel`, `eco.gc_leaf` | Kernel; cannot GC | Bind to the Java kernel; ignore gc_leaf |

### 8.2 `eco.papCreate` (`Ops.td:1091-1146`, `Expr.elm:1215-1275`)

| Attribute | Meaning | Read by lowering? | Backend action |
|---|---|---|---|
| `function` | Evaluator. Params = captures ++ remaining params, `arity` in all. For a capturing lambda it is `<lambda>$cap`. With 0 captures it is the target itself, which may be a kernel: e.g. `Elm_Kernel_Json_addEntry` 10× in the corpus, and 441 kernel-function closures in the self-compile. | yes | Closure class/handle pointing at that static method |
| `arity` | Total parameter count (closure `max_values`); ≤ 2047 | yes | |
| `num_captured` | Number of capture operands; < arity | yes | |
| `slot_kinds` | Kind of each captured operand; verified equal to the operand types | **no.** The lowering derives every kind from operand and callee types (`EcoToLLVMClosures.cpp:13-18`; eco-dialect.md) | Ignore, or assert |
| `_fast_evaluator` | Equals `function` when there are captures (verified) | informational on create | — |
| `_closure_kind` | Lambda-set id | never emitted | — |
| `_result_kind` (i8, default 0) | Slot kind of the final stage's **body result** (Int 1, Float 2, Char 3; 0 if boxed or if the body returns another stage) (`Expr.elm:1255-1268`). Stored in the closure header and selects a `_ri`/`_rf`/`_rc` wrapper, so a generic apply gets a raw primitive back (`EcoToLLVMClosures.cpp:20-35, 664-701`) | yes | The generic-apply path needs it to know whether the evaluator returns `long`/`double`/`int` |
| `self_capture_indices` (discardable) | These capture slots must hold **the closure itself**. The operand there is a placeholder (Unit) (`Expr.elm:280-305`) | **yes, semantically required** (`EcoToLLVMClosures.cpp:826-835`) | Allocate, then patch the slot with `this` |

### 8.3 `eco.papCreateGroup` (`Ops.td:1148-1206`, `EcoOps.cpp:982-1104`)

| Attribute | Meaning |
|---|---|
| `functions` | Per-sibling `$cap` evaluators |
| `fast_evaluators` | Equals `functions` |
| `arities` | Per sibling |
| `capture_counts` | Number of non-sibling capture operands per sibling; partitions the operand list |
| `num_captured` | `capture_counts[i]` plus the incoming cross edges |
| `slot_kinds` | Per sibling: kinds of the non-sibling captures, then 0 for each sibling slot |
| `cross_edges` | Flat triples `(producer, consumer, slot)`: sibling `consumer`'s capture `slot` holds sibling `producer` (always boxed) |
| `_result_kinds` | Per-sibling `_result_kind` |

Backend action: allocate all siblings, then wire the cross edges. JVM closures need mutable capture fields, or a two-phase constructor.

### 8.4 `eco.papExtend` (`Ops.td:1208-1292`, `EcoOps.cpp:919-980`, `Expr.elm:1925-2030, 2296-2440, 2440-2700`)

| Attribute | Meaning | Backend action |
|---|---|---|
| `remaining_arity` present | **Typed mode.** The value is what the closure's *current stage* still takes *before* this op (`Expr.elm:2507-2508`). If #newargs == remaining_arity the op is saturated: call the evaluator with (captures ++ newargs) and return its result, which may be `i64`/`f64`/`i32`, typed by the op result. Otherwise it is partial: result is a new closure, `!eco.value`, with the args appended (`EcoOps.cpp:957-976`). Corpus: 2,803 of 3,602. | Saturated: load captures from the closure, invoke. Partial: build a PAP. |
| `remaining_arity` absent | **Generic mode.** Saturation is decided at run time: under → PAP; exact → call; over → call, then apply the result to the remaining args (`Ops.td:1223-1243`). The result is `!eco.value`, or a primitive when the compiler promises run-time saturation (`EcoOps.cpp:930-941`). | Runtime `apply(closure, args[], kinds)`. Converts each arg from its kind to the closure's param kind (box/unbox), and returns raw when `_result_kind ≠ 0`. |
| `slot_kinds` | Kind of each new arg (verified). Generic calls pass primitives **raw**; the runtime boxes them only if the callee slot is boxed (value-representation.md seam table; mlir-generation.md "Fully generic calls pass Ints, Floats and Chars unboxed") | Tells the generic apply which args are raw |
| `_fast_evaluator` + `_capture_abi` (typed only) | "singleton_fast": the callee is known to be exactly one lambda. Load `len(_capture_abi)` leading values from the closure at those types (verified against the clone's leading params, `EcoOps.cpp:251-280`), then call `_fast_evaluator(captures..., newargs...)` directly (`EcoToLLVMClosures.cpp:39-40, 2398-2420, 2677-2690`). The symbol is `$cap` when the lambda has its own captures, else the plain name (`Expr.elm:2370-2381`). Corpus: 2,409. | Direct `invokestatic` after reading the closure's fields |
| `_pap_prefix` (discardable) | Number of leading `_capture_abi` entries that are args a PAP already holds, not lambda captures (`Expr.elm:2333-2338`). Corpus 138; self-compile 3,259. | **Not read by any C++** (grep). Informational; the capture load treats them alike. |
| `_call_kind` | `singleton_fast` (typed, as above); `direct_known_segmentation` / `direct_flat` (typed; first batch of `applyByStages` when the callee's staging is known); `segmentation_unknown` (generic; the lowering uses the typed-args buffer + `EvalParamLayout` → `eco_apply_closure_eval`); `generic_apply` (generic; any other value selects the generic-apply lowering) (`Ops.td:1241-1255`, `Expr.elm:1905-1925`). **Only generic-mode lowering reads it.** | Can be ignored if the JVM generic apply is uniform |
| `_result_kind` (i8) | Slot kind of a primitive result. Omitted when boxed. In generic mode the runtime writes the primitive directly as the result (`EcoToLLVMClosures.cpp:2197, 2291, 2414-2421`). | Return the raw primitive from generic apply |
| `_stage_hint` (discardable i64) | Generic mode: the closure's lambda set takes h args in its first stage (CGEN_094). Read only by `EcoPAPSimplify` (to avoid over-fusing); no lowering reads it. | Ignore, or use for a speculative fast path |

**Staging.** An Elm function value may be multi-stage: a lambda returning a lambda. `applyByStages` (`Expr.elm:2440-2600`) emits one `papExtend` per stage. Only the first carries `remaining_arity` and the static call kind. Later batches are `segmentation_unknown` generic extends of whatever closure the previous stage returned. Only the op that completes the last stage carries the primitive result type and `_result_kind`.

### 8.5 Other closure-related attributes

| Op | Attributes and meaning |
|---|---|
| `eco.project.closure` | `index` (capture slot) and `is_unboxed` (stored raw; the result type says which primitive). Used in generic clone bodies to unpack captures. |
| `eco.list.*`, `eco.string.*`, `eco.array.*` templates, `eco.parser.is_sub_char` | Operands are `callback` (the closure), the data operands, then `captures...`. With `callee` present, call `callee(captures..., args...)` directly (AbiCloning's callbackStamp). Without it, apply `callback` generically (`segmentation_unknown`). |
| (template ops, continued) | `in_kinds` (list ops) or `elem_kind` (array ops): kinds of the element args. `result_kind`: kind of the callback result. `kind`: element kind for `list.append/reverse/take/drop/concat`. |

---

## Appendix A: where docs and code disagree (trust the code)

1. eco-dialect.md quotes `fieldKind` with `t.isInteger(16)` for Char. The code uses `isEcoCharType` = **i32** (`EcoOps.cpp:651-655`), and the corpus is all i32.
2. eco-dialect.md describes `!eco.span.cursor<elem>`, u8/bytes only. The code has `<family, elem>`, with 4 families and 6 element types (`EcoSpanOps.td:38-88`); the self-compile uses `array,boxed`, `string,u16` and others.
3. eco-dialect.md says "about 140 operations". The TableGen defines **214**.
4. eco-dialect.md ("only tests of the Elm compiler check them") and value-representation.md ("the verifier does not check them") both say tuple `unboxed_bitmap` and list `head_kind` are unverified. They **are verified** (`EcoOps.cpp:772-818`).
5. `Ops.td` says `eco.float.round` is "half away from zero". The lowering is JS `Math.round`, ties toward +∞ (`EcoToLLVMArith.cpp:612-637`).
6. `Ops.td` says `eco.float.cmp_order` "NaN routes to EQ". The lowering is a total order with NaN above every number (`EcoToLLVMArith.cpp`; `EcoCompareCaseRewrite.cpp` header).
7. `Ops.td:592-594` says the compiler uses `eco.is_constant`. Neither `compiler/src` nor the samples contain it; `eco.is_word` replaced it.
8. `Ops.td:714-715` and the case example talk of `eco.constant Nil`. There is no Nil kind: the constant is Empty (`Ops.td:210-216`).
9. `Ops.td` presents joinpoint/jump (tail recursion), `musttail` and indirect `eco.call` (closure calls) as live mechanisms. None is emitted: tail recursion is `scf.while` and closure calls are `eco.papExtend`.
10. lowering-passes.md:48 says "the tail-recursive loops that the front end writes as join points". The front end writes `scf.while` (`TailRec.elm`, `Expr.elm:4729-4740`).
11. lowering-passes.md says closure simplification "enforces the limit on a closure's arity". It only refuses to fuse past it (`EcoPAPSimplify.cpp:246, 293, 385`); the verifier enforces the limit.
12. The `Ops.td` papExtend example comment says "Generic mode … result always !eco.value". The text and verifier allow a primitive result (`EcoOps.cpp:930-941`), and the corpus has `(!eco.value, ..., i64) -> i64` generic extends.
13. `@main` carries `eco.flags_schema = "v"` in both samples, but `Functions.elm` and `EcoToLLVM.cpp:337-345` now use `eco.flags_type` (i64). This is drift between builds.
14. `Expr.elm` says `eco.dbg`'s value "keeps its immediate SSA type". In the corpus, all 2,044 `eco.dbg` are `(!eco.value, !eco.value)`, preceded by `eco.box`. This is probably drift since Nov 30; re-check on a fresh corpus.

## Appendix B: op definition index (file:line under `runtime/src/codegen/`)

`eco.allocate_closure` Ops.td:1392; `eco.allocate` Ops.td:1342; `eco.allocate_string` Ops.td:1368; `eco.array.foldl` EcoArrayOps.td:46; `eco.array.foldr` EcoArrayOps.td:49; `eco.array.indexed_map` EcoArrayOps.td:40; `eco.array.initialize` EcoArrayOps.td:43; `eco.array.map` EcoArrayOps.td:38; `eco.bool.and` EcoBoolOps.td:21; `eco.bool.not` EcoBoolOps.td:7; `eco.bool.or` EcoBoolOps.td:35; `eco.bool.xor` EcoBoolOps.td:49; `eco.box` Ops.td:1501; `eco.bytes.encoder_width` EcoBytesOps.td:13; `eco.bytes.encoder_write` EcoBytesOps.td:27; `eco.call` Ops.td:1036; `eco.case` Ops.td:253; `eco.char.cmp_order` EcoCharOps.td:89; `eco.char.eq` EcoCharOps.td:70; `eco.char.fromInt` EcoCharOps.td:22; `eco.char.ge` EcoCharOps.td:63; `eco.char.gt` EcoCharOps.td:56; `eco.char.le` EcoCharOps.td:49; `eco.char.lt` EcoCharOps.td:42; `eco.char.ne` EcoCharOps.td:77; `eco.char.toInt` EcoCharOps.td:7; `eco.constant.null_cons` Ops.td:1572; `eco.constant` Ops.td:1544; `eco.constant.spare` Ops.td:1594; `eco.construct.custom` Ops.td:960; `eco.construct.list` Ops.td:708; `eco.construct.record` Ops.td:902; `eco.construct.tuple2` Ops.td:793; `eco.construct.tuple3` Ops.td:823; `eco.crash` Ops.td:463; `eco.dbg` Ops.td:504; `eco.decref` Ops.td:1643; `eco.decref_shallow` Ops.td:1656; `eco.expect` Ops.td:481; `eco.float.abs` EcoArithOps.td:260; `eco.float.acos` EcoArithOps.td:364; `eco.float.add` EcoArithOps.td:188; `eco.float.asin` EcoArithOps.td:349; `eco.float.atan2` EcoArithOps.td:394; `eco.float.atan` EcoArithOps.td:379; `eco.float.ceiling` EcoArithOps.td:503; `eco.float.cmp_order` EcoArithOps.td:1035; `eco.float.cos` EcoArithOps.td:321; `eco.float.div` EcoArithOps.td:230; `eco.float.eq` EcoArithOps.td:684; `eco.float.floor` EcoArithOps.td:489; `eco.float.ge` EcoArithOps.td:669; `eco.float.gt` EcoArithOps.td:654; `eco.float.isInfinite` EcoArithOps.td:442; `eco.float.isNaN` EcoArithOps.td:428; `eco.float.le` EcoArithOps.td:639; `eco.float.log` EcoArithOps.td:409; `eco.float.lt` EcoArithOps.td:624; `eco.float.max` EcoArithOps.td:759; `eco.float.min` EcoArithOps.td:744; `eco.float.mul` EcoArithOps.td:216; `eco.float.ne` EcoArithOps.td:700; `eco.float.negate` EcoArithOps.td:246; `eco.float.pow` EcoArithOps.td:274; `eco.float.round` EcoArithOps.td:475; `eco.float.sin` EcoArithOps.td:307; `eco.float.sqrt` EcoArithOps.td:289; `eco.float.sub` EcoArithOps.td:202; `eco.float.tan` EcoArithOps.td:335; `eco.float.truncate` EcoArithOps.td:517; `eco.free` Ops.td:1669; `eco.from_heap` Ops.td:1869; `eco.get_tag` Ops.td:567; `eco.global` Ops.td:1419; `eco.hash` EcoArithOps.td:834; `eco.hashed.value` EcoArithOps.td:888; `eco.hashed.view` EcoArithOps.td:909; `eco.hash.finish` EcoArithOps.td:929; `eco.hash.mix` EcoArithOps.td:856; `eco.hash.walk` EcoArithOps.td:874; `eco.incref` Ops.td:1627; `eco.int.abs` EcoArithOps.td:146; `eco.int.add` EcoArithOps.td:23; `eco.int.and` EcoArithOps.td:778; `eco.int.bitmap_index` EcoArithOps.td:939; `eco.int.cmp_order` EcoArithOps.td:1021; `eco.int.complement` EcoArithOps.td:820; `eco.int.div` EcoArithOps.td:68; `eco.int.eq` EcoArithOps.td:593; `eco.int.ge` EcoArithOps.td:579; `eco.int.gt` EcoArithOps.td:565; `eco.int.le` EcoArithOps.td:551; `eco.int.lt` EcoArithOps.td:537; `eco.int.max` EcoArithOps.td:730; `eco.int.min` EcoArithOps.td:716; `eco.int.modby` EcoArithOps.td:89; `eco.int.mul` EcoArithOps.td:53; `eco.int.ne` EcoArithOps.td:607; `eco.int.negate` EcoArithOps.td:132; `eco.int.or` EcoArithOps.td:792; `eco.int.popcount32` EcoArithOps.td:955; `eco.int.pow` EcoArithOps.td:160; `eco.int.remainderby` EcoArithOps.td:111; `eco.int.shl` EcoArithOps.td:970; `eco.int.shr` EcoArithOps.td:986; `eco.int.shru` EcoArithOps.td:1002; `eco.int.sub` EcoArithOps.td:38; `eco.int.toFloat` EcoArithOps.td:460; `eco.int.xor` EcoArithOps.td:806; `eco.is_constant` Ops.td:588; `eco.is_word` Ops.td:672; `eco.joinpoint` Ops.td:393; `eco.jump` Ops.td:442; `eco.list.all` EcoListOps.td:54; `eco.list.any` EcoListOps.td:52; `eco.list.append` EcoListOps.td:123; `eco.list.chunk` EcoListOps.td:165; `eco.list.concat` EcoListOps.td:110; `eco.list.cons_head` EcoListOps.td:151; `eco.list.cons_tail` EcoListOps.td:158; `eco.list.drop` EcoListOps.td:118; `eco.list.filter` EcoListOps.td:46; `eco.list.filter_map` EcoListOps.td:60; `eco.list.foldl` EcoListOps.td:48; `eco.list.foldr` EcoListOps.td:50; `eco.list.indexed_map` EcoListOps.td:44; `eco.list.length` EcoListOps.td:88; `eco.list.make_chunk` EcoListOps.td:176; `eco.list.map2` EcoListOps.td:34; `eco.list.map3` EcoListOps.td:36; `eco.list.map4` EcoListOps.td:38; `eco.list.map5` EcoListOps.td:41; `eco.list.map` EcoListOps.td:32; `eco.list.node_kind` EcoListOps.td:144; `eco.list.reverse` EcoListOps.td:106; `eco.list.sort_with` EcoListOps.td:57; `eco.list.take` EcoListOps.td:114; `eco.list.unwrap_yield` EcoListOps.td:78; `eco.load_global` Ops.td:1456; `eco.make.closure_env` Ops.td:1807; `eco.make.closure` Ops.td:1899; `eco.make.cons` Ops.td:1789; `eco.make.custom` Ops.td:1770; `eco.make.record` Ops.td:1756; `eco.make.tuple2` Ops.td:1728; `eco.make.tuple3` Ops.td:1745; `eco.papCreateGroup` Ops.td:1148; `eco.papCreate` Ops.td:1091; `eco.papExtend` Ops.td:1208; `eco.parser.is_sub_char` EcoStringOps.td:295; `eco.project.closure` Ops.td:1294; `eco.project.custom` Ops.td:1009; `eco.project.list_head` Ops.td:742; `eco.project.list_tail` Ops.td:765; `eco.project.record` Ops.td:933; `eco.project.tuple2` Ops.td:853; `eco.project.tuple3` Ops.td:877; `eco.reset` Ops.td:1682; `eco.reset_ref` Ops.td:1696; `eco.return` Ops.td:318; `eco.span.advance` EcoSpanOps.td:188; `eco.span.alloc` EcoSpanOps.td:94; `eco.span.builder_end` EcoSpanOps.td:584; `eco.span.copy` EcoSpanOps.td:336; `eco.span.cursor` EcoSpanOps.td:126; `eco.span.cursor_offsets` EcoSpanOps.td:528; `eco.span.cursor_rebase` EcoSpanOps.td:543; `eco.span.extract` EcoSpanOps.td:362; `eco.span.fill` EcoSpanOps.td:382; `eco.span.finish` EcoSpanOps.td:492; `eco.span.length` EcoSpanOps.td:147; `eco.span.load` EcoSpanOps.td:242; `eco.span.read_char_back` EcoSpanOps.td:452; `eco.span.read_char` EcoSpanOps.td:435; `eco.span.read` EcoSpanOps.td:207; `eco.span.read_scalar` EcoSpanOps.td:289; `eco.span.require` EcoSpanOps.td:169; `eco.span.resolve` EcoSpanOps.td:560; `eco.span.store` EcoSpanOps.td:268; `eco.span.view` EcoSpanOps.td:399; `eco.span.write_char` EcoSpanOps.td:470; `eco.span.write` EcoSpanOps.td:224; `eco.span.write_scalar` EcoSpanOps.td:311; `eco.store_global` Ops.td:1475; `eco.string.all` EcoStringOps.td:289; `eco.string.any` EcoStringOps.td:287; `eco.string.append` EcoStringOps.td:70; `eco.string.cmp3` EcoStringOps.td:116; `eco.string.cmp_order` EcoStringOps.td:100; `eco.string.eq` EcoStringOps.td:136; `eco.string.filter` EcoStringOps.td:293; `eco.string.flat` EcoStringOps.td:222; `eco.string.foldl` EcoStringOps.td:283; `eco.string.foldr` EcoStringOps.td:285; `eco.string.from_float` EcoStringOps.td:51; `eco.string.from_int` EcoStringOps.td:39; `eco.string_literal` EcoStringOps.td:13; `eco.string.map` EcoStringOps.td:291; `eco.string.rest_view` EcoStringOps.td:190; `eco.string.reverse` EcoStringOps.td:237; `eco.string.shape` EcoStringOps.td:174; `eco.string.utf8_decode` EcoStringOps.td:333; `eco.string.utf8_enabled` EcoStringOps.td:209; `eco.string.utf8_encode` EcoStringOps.td:315; `eco.string.utf8_width` EcoStringOps.td:302; `eco.string.width` EcoStringOps.td:159; `eco.tag_word` Ops.td:630; `eco.to_heap` Ops.td:1825; `eco.type_table` Ops.td:529; `eco.unbox` Ops.td:1521; `eco.untag` Ops.td:653; `eco.value.eq` Ops.td:1938; `eco.word_tag` Ops.td:608; `eco.yield` Ops.td:357; 

## Appendix C: method and reproducible artifacts (all in `/tmp/jvm-plan/`)

- `text/*.mlir` comes from `ecoc --emit=mlir` of each corpus file. It writes the module to **stderr** and runs only parse and verify (`ecoc.cpp:526-539`). `gen/*.mlir` comes from `mlir-opt --allow-unregistered-dialect --mlir-print-op-generic`.
- `self.mlir` and `self-gen.mlir` are the same two forms of `/tmp/x7k/repo/build/compiler/build-kernel/bin/eco-compiler-boot.mlir` (Dec 6). The Nov-30 `ecoc` cannot read that file.
- `scripts/census.py` parses generic-form ops. It counts occurrences and files, attribute names, attribute-value histograms, region counts and signatures. Its output is `corpus.json` and `self.json`.
- `table.txt` is the stats table. `attrcensus.txt` and `attrcensus.md` hold the attribute census.
- `ops.json` comes from `llvm-tblgen --dump-json -I /opt/llvm-mlir/include -I runtime/src/codegen runtime/src/codegen/Ops.td`. `opsdump.txt` and `rows.json` are the per-op operands, attributes, results, regions and traits; `scripts/table.py`, `scripts/sem.py` and `scripts/render.py` build the §2 tables.
- `elm_opnames.txt` and `elmops_q.txt` list every quoted op name in `compiler/src/Compiler/GenerateMlir/**` and `IR/Kernel/Intrinsics.elm`; they back the "class a" column. Class b was found by grepping `Passes/*.cpp` for `<Op>::create`.
- `kernels.txt` lists the corpus kernel symbols with use counts.
- Line-based counting (`ops.sh` / `opstats.txt`) agrees with the generic parser to within 1%. The difference comes from custom-form multi-op lines.
