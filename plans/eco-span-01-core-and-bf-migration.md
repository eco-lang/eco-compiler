---
status: done
updated: 2026-12-02
---

# eco.span 01: the span ops, and moving BytesFusion off eco.bf

Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md`, whose §4 is the op
mapping this plan carries out; §2 below records why each decision was made.

| Plan | Subject |
|---|---|
| **01 (this)** | The `eco.span` core over u8 spans; BytesFusion moved onto it; `eco.bf` deleted |
| 02 | Canonical kinds: Int, Float and Char always unboxed in containers and callbacks (no span ops) |
| 03 | JsArray: 8-byte slot spans, the shared callback description, the first callback templates |
| 04 | String: u8/u16 spans over six forms, ropes through `eco.span.for_each`, String templates |
| 05 | List: chunk spans, the segmented foldr-order `List.map`, the list passes re-expressed on spans |

## 1. Outcome

When this plan is done:
- **The new ops exist and BytesFusion uses them.** They are defined in the eco dialect, and
  BytesFusion emits them instead of `eco.bf`:
  - 11 public `eco.span` ops;
  - 5 `eco.string.utf8_*` and `eco.bytes.encoder_*` ops;
  - 3 internal `eco.span` ops.
- **Lowering.** `Passes/SpanToLLVM.cpp` lowers the new ops. It carries over BFToLLVM's GC-safety
  analysis, which has been tested against this runtime.
- **Deleted.** `EcoBFOps.td`, `Passes/BFToLLVM.cpp` and `test/bf-codegen/` are gone.
- **Two corrections ride along:**
  - **The bounds check on a length read from the data.** `eco.span.require` compares as unsigned, and
    for a variable length it takes the untruncated `i64`. This fixes the latent bug pinned by the XFAIL
    fixture `bf_require_negative.mlir`. It also fixes the sibling bug where a length of 2^32 + 4
    truncated to 4 and passed (D4).
  - **Clearer op signatures.** Every operand that holds a heap value is declared `!eco.value`
    (`eco.bf` already does this), and `eco.span.read_scalar`/`write_scalar` replace 11 per-width ops.
- **Generated code is unchanged.** It is the same machine code apart from the `require` fix, so
  Bytes performance is unchanged; the benchmarks confirm it.

What it lays down for plans 03–05:
- the parameterized cursor type `!eco.span.cursor<elem>`;
- the family attribute;
- `finish` as the publication point;
- a lowering pass organized so that new element widths and families add patterns, not passes;
- the fixture suite `test/span-codegen/`.

## 2. Decisions

Each is settled here, and the reason is recorded, so the implementer has nothing to re-decide. D1–D3
came from an adversarial review of the earlier draft (§11).

**D1. Lowered cursors stay `{ptr, ptr}` raw pointers, re-derived after GC points by the carried-over
analysis.**

Rejected alternative: derived `addrspace(1)` pointers relocated by RS4GC. It is unworkable with this
runtime:
- The stack-map walker (`ThreadLocalHeap.cpp:1459-1483`) treats every stack-map slot as an object
  HPointer and ignores LLVM's base/derived pairing. An interior pointer would be resolved as an object
  and its payload read as a header.
- It works today only because RS4GC rematerializes GEPs, so stack maps hold bases. A cursor carried
  through an `scf.while` is a phi, which cannot be rematerialized.
- Large bodies are header-less and not objects (HEAP_081), so they cannot be `addrspace(1)` at all.

Rejected alternative: a GC-free `(i64 index, i64 end)` cursor with the base an operand of every op.
The address would be recomputed per access with `elm_bytebuffer_data`. Encoder stores through that
address may alias whatever the helper reads, so LLVM could not merge or hoist the call. That risks a
call per byte written, which no measurement has ruled out.

The carried-over analysis (`CursorGCSafety`) has been tested in practice: 93 fixtures plus the Bytes
E2E and GC-stress tests. In the eco.span IR no raw pointer appears. Raw pointers exist only after
lowering, between GC points, exactly as the design's §3.1 states.

**D2. The rebase and builder ops remain, as internal ops.**

`eco.span.cursor_offsets`, `cursor_rebase` and `builder_end` are inserted only by SpanToLLVM's
analysis. The emitter never emits them; their descriptions say so, and the docs call them internal.

There is no `builder_begin` op. The analysis sets the unit attribute `eco.builder` on the
`eco.span.alloc` instead, and the alloc's lowering calls the builder-begin helper. A begin op would
only ever sit directly after the alloc, so the attribute says the same with one op fewer.

Design §4.1 already records this: the behaviour of offsets, rebase and `builder.*` stays, but they are
not part of the emitted vocabulary.

**D3. `eco.span.finish %buf, %cursor` is a no-op in lowering.**
- The emitter emits it after the last write of every fused encoder.
- It takes the final cursor, so it is the last use of the encoder's cursor class. The analysis's
  existing "builder end after the last use in the alloc's block" rule then puts `builder_end` right
  after it.
- It marks where the buffer is published. Plans 03 and 04 give it real work (`ElmArray.length`, a
  String's hash slot).
- Hand-written fixtures may omit it.
- **It must not be `Pure` or `NoMemoryEffect`.** It has no results, and `EcoControlFlowToSCF` runs
  MLIR's greedy pattern driver (`applyPatternsGreedily`, `EcoControlFlowToSCF.cpp:1222-1226`) before
  SpanToLLVM. That driver erases effect-free ops whose results are unused, which would delete every
  `finish`, together with the builder-end placement and plan 03/04's publication point. It is declared
  `MemoryEffects<[MemWrite]>`.

**D4. Sizes, counts and lengths are `i32`, as today.**
- Every heap size is a `u32` (`Header.size`), and the runtime helpers take `u32`.
- The design's `i64` index is an LLVM-level detail of later families, not an operand type.
- So `alloc`, `extract`, `utf8_decode`, `length` and the width ops keep the emitter's existing `i32`
  arithmetic.
- **The exception is `require`'s count,** which accepts `i32` or `i64`. A length read from the data is
  an Elm Int, not a heap size. Today the emitter truncates it to `i32` before `require`
  (`Emit.elm:1466-1472`, and the same pattern at about 1576, 1686 and 1797). So a length of −1 becomes
  a huge unsigned value, but 2^32 + 4 becomes 4 and passes, where Elm under JS gives `Nothing`.
  - **The fix:** the four variable-length sites pass the untruncated `i64` to `require`, and keep the
    truncated `i32` for `extract`/`utf8_decode`. The `i32` value is used only inside the passing
    branch, where it fits.
  - **The other sites are unchanged.** Fixed-width reads pass a constant `i32`. The counted loop
    already checks that its product fits in 32 bits (`emitLoopDecodeListNested`).

**D5. One element type parameter, one family attribute.**
- `!eco.span.cursor<elem>`, where `elem` is the enum `SpanElem`: `u8`, `u16`, `boxed`, `int`,
  `float`, `char`.
- Ops creating spans take a `family` attribute, the enum `SpanFamily`: `bytes`, `string`, `array`,
  `chunk`.
- This plan's verifiers accept only `elem = u8` and `family = bytes`. Later plans relax them.

**D6. No compiler config flag for the switch.**
- Both lowering passes stay in the pipeline while the emitter is switched in one step.
- The A/B comparison is against a compiler built before the switch.
- A flag would need an `eco-config.json` subset entry and a `Config.hash` token, and both of its
  states would need wiping of the E2E caches, which are not keyed on the compiler build. It would buy
  nothing a two-build comparison doesn't.

**D7. The test driver is copied, not generalized.**
- `test/span-codegen/SpanCodegenTest.hpp` is a renamed copy of `test/bf-codegen/BFCodegenTest.hpp`.
- The bf copy is deleted in step 8, so the duplication lasts one plan.

**D8. The runtime helpers stay as they are.**
- `eco.span.*` lowers through the same `elm_bytebuffer_*`, `elm_utf8_*` and `elm_encoder_*` helpers.
  No inline tag switch, so BFOPS_030/032 (generated code reads no header) and HEAP_081 (compiled code
  never reads a large body) keep holding as stated.
- Stamping the non-allocating helpers gc-leaf is an optional, separately measured step 10.

## 3. Current state (verified 2026-12-02)

- **`runtime/src/codegen/EcoBFOps.td`:**
  - 30 ops, the type `Eco_BFCursorType` (`!eco.bf.cursor`), and the enum `Eco_BFEndianness` (`le` = 0,
    `be` = 1);
  - included at the end of `Ops.td`;
  - heap operands already `Eco_Value`.
- **`runtime/src/codegen/Passes/BFToLLVM.cpp`** (about 1,860 lines):
  - `BFTypeConverter`: a cursor becomes `{ptr, ptr}`, and `!eco.value` becomes `ptr addrspace(1)`;
  - `ensureRuntimeFunctions`;
  - the class `CursorGCSafety`: `mayCollect`, union-find classes, `insertRebases`, `insertBuilders`,
    `verify`;
  - one `OpConversionPattern` per op;
  - `BFToLLVMPass`.
- **Pipeline position.** `EcoPipeline.cpp:164` runs BFToLLVM after `EcoGCPrepare` and before
  `EcoToLLVM`. `EcoToLLVMRuntime.cpp:88-94` converts `eco::BFCursorType` for `scf.while` iter_args.
- **CMake.** `runtime/src/codegen/CMakeLists.txt` lists `Passes/BFToLLVM.cpp` twice: in the
  `OBJECT_DEPENDS` property list at line 295 and in the EcoPasses sources at line 352.
- **The emitter.** `compiler/src/Compiler/GenerateMlir/BytesFusion/Emit.elm` emits ops by name with
  `Ops.mlirOp`:

  | Emitter function | Ops it emits |
  |---|---|
  | `bfCursorType` | the type |
  | `emitInitCursor` | `alloc`, `cursor.init` |
  | `emitFusedDecoder` | `decoder.cursor.init` |
  | `emitWidthExpr` | `bytes_width`, `utf8_width`, `encoder.width` |
  | `emitWriteU8/U16/U32/F32/F64` | the writes |
  | `emitWriteBytes` | `write.bytes` |
  | `emitWriteUtf8` | `write.utf8` |
  | `emitWriteOpaque` | `write.encoder` |
  | `emitReadWithNestedScfIf`, `fixedReadOf` | the reads |
  | `emitReadBytesNested`, `emitReadBytesVarNested` | `read.bytes` |
  | `emitReadUtf8Nested`, `emitReadUtf8VarNested` | `read.utf8` |
  | several `emit*Nested` functions | `require` |

  `endianToAttr` emits the endianness as an `i32` IntegerAttr. `read.bytes`'s third result (`ok`) is
  bound to a fresh name and never used.
- **The emitter's other read functions.** `emitFixedRead` builds the `"endianness"` attribute for loop
  reads (about `Emit.elm:2125`). `fixedReadOf` returns the record `emitFixedRead` and
  `emitReadWithNestedScfIf` (about 1393) read the op name and width from.
- **The runtime.**
  - `read.bytes`'s `ok` is a constant `true`.
  - `elm_alloc_bytebuffer(0)` returns the Empty constant, and every helper accepts it.
  - The helpers are declared without `gc-leaf-function`.
- **Tests.**
  - `test/bf-codegen/`: 93 fixtures. 91 are `// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s`; 2 are
    `// RUN: not %ecoc %s -emit=mlir-llvm` (`bf_cursor_gc_unknown_buffer_rejected`,
    `bf_cursor_gc_loop_outer_cursor_rejected`). `bf_require_negative.mlir` is XFAIL.
  - The driver is `test/bf-codegen/BFCodegenTest.hpp`, registered in `test/main.cpp`: include at
    line 107, child dispatch at 802, suite build at 1426-1432, `suite.add` at 1519.
  - 14 Elm E2E files name `eco.bf` ops (§8 lists them; step 6 updates them).
  - Fixture comments: 67 comment lines in 55 fixtures name `eco.bf` or BFToLLVM.
- **Invariants.** 38 `BFOPS_*` rows and 5 `BFUSE_*` rows in `design_docs/invariants.csv`.

## 4. The op set

All ops are `Eco_Op<"span....">` (and so on) in the eco dialect. "GC point" means `mayCollect` treats
the op as one. Each lowering column names the `BFToLLVM.cpp` pattern the new pattern is copied from.

### 4.1 Types and enums (`EcoSpanOps.td`)

```tablegen
def Eco_SpanElem : I32EnumAttr<"SpanElem", "span element", [
  I32EnumAttrCase<"U8", 0, "u8">, I32EnumAttrCase<"U16", 1, "u16">,
  I32EnumAttrCase<"Boxed", 2, "boxed">, I32EnumAttrCase<"Int", 3, "int">,
  I32EnumAttrCase<"Float", 4, "float">, I32EnumAttrCase<"Char", 5, "char">]> {
  let cppNamespace = "::eco";
}
def Eco_SpanFamily : I32EnumAttr<"SpanFamily", "span family", [
  I32EnumAttrCase<"Bytes", 0, "bytes">, I32EnumAttrCase<"String", 1, "string">,
  I32EnumAttrCase<"Array", 2, "array">, I32EnumAttrCase<"Chunk", 3, "chunk">]> {
  let cppNamespace = "::eco";
}
def Eco_SpanScalar : I32EnumAttr<"SpanScalar", "scalar read or written on a byte span", [
  I32EnumAttrCase<"I8", 0, "i8">,  I32EnumAttrCase<"U16", 1, "u16">,
  I32EnumAttrCase<"I16", 2, "i16">, I32EnumAttrCase<"U32", 3, "u32">,
  I32EnumAttrCase<"I32", 4, "i32">, I32EnumAttrCase<"F32", 5, "f32">,
  I32EnumAttrCase<"F64", 6, "f64">]> {
  let cppNamespace = "::eco";
}
def Eco_SpanEndian : I32EnumAttr<"SpanEndian", "byte order", [
  I32EnumAttrCase<"LE", 0, "le">, I32EnumAttrCase<"BE", 1, "be">]> {
  let cppNamespace = "::eco";
}
def Eco_SpanCursorType : Eco_Type<"SpanCursor", "span.cursor"> {
  let parameters = (ins EnumParameter<Eco_SpanElem>:$elem);
  let assemblyFormat = "`<` $elem `>`";
}
def Eco_SpanCursor : Type<CPred<"llvm::isa<eco::SpanCursorType>($_self)">,
                          "!eco.span.cursor", "eco::SpanCursorType">;
```

`Eco_SpanCursor` is deliberately **not** a `BuildableType`. A parameterized type cannot be built
without a value for its parameter, and making it buildable as `u8` would hard-code u8 into the formats
plans 03–05 extend. Formats therefore either print the cursor's type or infer it (§4.2, "Assembly
formats"). `Eco_BFCursor` was buildable (`EcoBFOps.td:36-39`), which is why the BF formats could omit
it.

The numeric codes of `SpanEndian` equal `BFEndianness`'s, so the emitter's `endianToAttr` is reused
unchanged. The emitter passes every enum as an `i32` IntegerAttr, as it does `endianness` today.

### 4.2 Span ops (`EcoSpanOps.td`)

| Op | Operands → results | Attrs | GC point | Replaces / lowering copied from |
|---|---|---|---|---|
| `eco.span.alloc` | `n: i32` → `!eco.value`, `!eco.span.cursor<u8>` | `family` | yes | `alloc` + `cursor.init` (`AllocOpLowering` + `CursorInitOpLowering`). Calls `elm_bytebuffer_builder_begin` when the analysis set the unit attr `eco.builder` |
| `eco.span.cursor` | `v: !eco.value` → cursor | `family` | no | `decoder.cursor.init` (`DecoderCursorInitOpLowering`) |
| `eco.span.length` | `v: !eco.value` → `i32` | `family` | no | `bytes_width` (`BytesWidthOpLowering`) |
| `eco.span.require` | `c`, `n: i32` or `i64` → `i1` | — | no | `require` (`RequireOpLowering`), but **unsigned**: `n` (zero-extended if `i32`) `<= (end − ptr)` in `i64` (D4) |
| `eco.span.read` | `c` → `i64`, cursor | — | no | `read.u8` (zero-extend) |
| `eco.span.write` | `c`, `v: i64` → cursor | — | no | `write.u8` (truncate) |
| `eco.span.read_scalar` | `c` → `i64` or `f64`, cursor | `scalar`, optional `endian` | no | `read.i8`, `u16`, `i16`, `u32`, `i32`, `f32`, `f64` |
| `eco.span.write_scalar` | `c`, `v: i64` or `f64` → cursor | `scalar`, optional `endian` | no | `write.u16`, `u32`, `f32`, `f64` (`i16` and `i32` accepted, same bits) |
| `eco.span.copy` | `dst`, `src: !eco.value` → cursor | `family` | no | `write.bytes` (`WriteBytesOpLowering`) |
| `eco.span.extract` | `c`, `n: i32` → `!eco.value`, cursor | `family` | yes | `read.bytes` without `ok` (`ReadBytesOpLowering`) |
| `eco.span.finish` | `buf: !eco.value`, `c` → none | — | no | new; erased by the lowering (D3); `MemWrite`, never `Pure` |
| `eco.span.cursor_offsets` | `c`, `buf` → `i64`, `i64` | — | no | internal; `cursor.offsets` |
| `eco.span.cursor_rebase` | `buf`, `pos: i64`, `end: i64` → cursor | — | no | internal; `cursor.rebase` |
| `eco.span.builder_end` | `buf` → none | — | no | internal; `builder.end` |

**Verifiers (`hasVerifier = 1`, bodies in `EcoOps.cpp`):**
- Every cursor operand and result is `!eco.span.cursor<u8>`, and `family` is `bytes`. The message
  names the plan series as where other elements and families arrive.
- `read_scalar`/`write_scalar`:
  - `endian` is present exactly when `scalar` is wider than one byte;
  - the value type is `f64` for `f32`/`f64` and `i64` otherwise;
  - `read_scalar` rejects nothing else (`i8` is the only one-byte scalar it allows);
  - `write_scalar` rejects `i8` (use `eco.span.write`).

**Effects** match the `eco.bf` op each replaces, plus `finish`:
- `MemWrite` for `alloc`, the writes, `builder_end` and `finish` (D3);
- `MemRead` for `length`, `cursor_offsets` and `cursor_rebase`;
- `MemRead, MemWrite` for `copy` and `extract`;
- no effect traits for `require`, `read`, `read_scalar` and `cursor`, as in `eco.bf`. In MLIR an op
  with no effect traits has unknown effects; this does **not** mean `NoMemoryEffect`. Keep it that way,
  so that no pass treats them as removable or reorderable.

**Type constraints.** Every op that takes a cursor and returns the advanced cursor carries
`AllTypesMatch<["cursor", "result"]>`, with the operand and result names as declared:
- `read`, `write`, `read_scalar`, `write_scalar`, `copy` and `extract`;
- `utf8_encode`, `utf8_decode` and `encoder_write`.

The cursor operand's type is then inferred from the result's type, and the format need not print it.

**Assembly formats** follow `EcoBFOps.td`'s shape, with the enum attributes named in the format (LLVM
24 strict properties). They differ in one way: the cursor type is not buildable (§4.1), so an op whose
cursor operand has no matching cursor result prints `type($cursor)`. Those ops are `require`,
`cursor_offsets` and `finish`. For example:
```mlir
%buf, %c0 = eco.span.alloc bytes %n : i32 -> !eco.value, !eco.span.cursor<u8>
%ok       = eco.span.require %c0, %k : !eco.span.cursor<u8>, i32
%v, %c1   = eco.span.read_scalar %c0 u16 (be) : i64, !eco.span.cursor<u8>
%c2       = eco.span.write_scalar %c1, %f f64 (le) : f64 -> !eco.span.cursor<u8>
eco.span.finish %buf, %c2 : !eco.value, !eco.span.cursor<u8>
```
mlir-tblgen rejects a format that neither prints nor infers an operand's non-buildable type ("type of
operand … is not buildable"), so step 2's build is the check.

### 4.3 UTF-8 and Encoder ops

**`EcoStringOps.td`** (new; plan 04 moves the other `eco.string.*` ops here):

| Op | Operands → results | GC point | Replaces / lowering copied from |
|---|---|---|---|
| `eco.string.utf8_width` | `s: !eco.value` → `i32` | no | `utf8_width` |
| `eco.string.utf8_encode` | `c`, `s: !eco.value` → cursor | no | `write.utf8` |
| `eco.string.utf8_decode` | `c`, `n: i32` → `!eco.value`, cursor, `i1` | yes | `read.utf8` |

**`EcoBytesOps.td`** (new):

| Op | Operands → results | GC point | Replaces / lowering copied from |
|---|---|---|---|
| `eco.bytes.encoder_width` | `e: !eco.value` → `i32` | no | `encoder.width` |
| `eco.bytes.encoder_write` | `c`, `e: !eco.value` → cursor | no | `write.encoder` |

`Ops.td` includes `EcoSpanOps.td`, then `EcoStringOps.td` and `EcoBytesOps.td`, after `EcoBFOps.td`.
Step 8 removes that last include.

## 5. Steps

Each step ends with the checks named in it. Tests run once, piped through `tee` to
`/tmp/test_output.txt`, per `CLAUDE.md`.

### Step 0. Baseline

1. **Build.** `cmake --build build`.
2. **Bytes benchmarks:**
   ```sh
   cd examples/benchmarks
   ECO=/work/local-dev/bench-eco-wrap.sh node run.mjs bytes-static bytes-dynamic bytes-f32-rows \
     bytes-u8-rows bytes-frame bytes-frame-prefixed binary-format base64 utf8-bytes crc32 adler32 \
     sha256 --skip-elm --skip-js --warmup 1 --runs 5
   cp build/results.json /work/local-dev/bench-span01-base.json
   ```
3. **Keep the baseline front end.** `compiler/bin/index.js` is only a launcher: it loads
   `build/compiler/build-xhr/bin/guida.js` unless `GUIDA_JS_PATH` is set. Copy that `guida.js` to
   `local-dev/span01-base/guida.js`. In step 7, run the base front end as
   `GUIDA_JS_PATH=/work/local-dev/span01-base/guida.js node compiler/bin/index.js …`. Back end
   binaries need no copy. The step 7 diff lowers both front ends' `.mlir` with the current `ecoc`,
   which still contains BFToLLVM until step 8.

### Step 1. Types and enums

1. **Create `runtime/src/codegen/EcoSpanOps.td`** with §4.1's definitions and a header comment in the
   style of `EcoBFOps.td`. In `Ops.td`, after `include "EcoBFOps.td"`, add `include "EcoSpanOps.td"`.
2. **Enum order (the trap).** A type with an enum parameter needs the enum declared before the type
   classes. In `EcoDialect.h`, move `#include "eco/EcoEnums.h.inc"` from `EcoOps.h` to just before
   `#include "eco/EcoTypes.h.inc"`, and drop it from `EcoOps.h`. `EcoEnums.cpp.inc` stays in
   `EcoOps.cpp`, in the same library.
3. **CMake.** Add `EcoSpanOps.td`, `EcoStringOps.td` and `EcoBytesOps.td` to the TableGen dependencies
   if the build does not pick up includes from its depfile. Check: touch `EcoSpanOps.td` and confirm
   `EcoOps.h.inc` regenerates.
4. **Check:** `cmake --build build --target ecoc`. Then
   `build/runtime/src/codegen/ecoc <tiny.mlir> -emit=mlir` must round-trip a function with a
   `!eco.span.cursor<u8>` block argument, printed and parsed back.

### Step 2. Ops and verifiers

1. **Define** §4.2's ops in `EcoSpanOps.td` and §4.3's in the two new files, with assembly formats
   and verifiers as stated. Put the verifier bodies in `EcoOps.cpp`, grouped under a
   `// eco.span` banner.
2. **Check:** `ecoc -emit=mlir` round-trips one hand-written function per op, written in the scratch
   directory. Each verifier rejection in §4.2 needs a negative case, collected later as fixtures in
   step 4.

### Step 3. SpanToLLVM

1. **Copy `Passes/BFToLLVM.cpp` to `Passes/SpanToLLVM.cpp`.** Rename `BFToLLVMPass` to
   `SpanToLLVMPass` (argument `span-to-llvm`), `CursorGCSafety` to `SpanGCSafety` and
   `BFTypeConverter` to `SpanTypeConverter`, and add `createSpanToLLVMPass` to `Passes.h`.
2. **Op predicate.** Replace `isBFOp` with `isSpanFamilyOp`: the name starts with `eco.span.`, or the
   op is one of the five `eco.string.utf8_*` / `eco.bytes.encoder_*` ops (an `isa<...>` list).
3. **Type converter.** Convert `eco::SpanCursorType` with `elem == U8` to `{ptr, ptr}`. Assert on
   other elements.
4. **`SpanGCSafety`, changes from `CursorGCSafety`:**
   - **Class roots.** `eco::SpanAllocOp` result 1 (buffer: result 0) and `eco::SpanCursorOp` result
     (buffer: operand 0) replace `BFCursorInitOp` and `BFDecoderCursorInitOp`.
   - **Encoder classes.** In `insertBuilders`, an encoder class is one rooted at a `SpanAllocOp`. The
     `alloc` result check (`buffer.getDefiningOp<BFAllocOp>`) becomes "the class root is an alloc",
     which always holds.
   - **`mayCollect`.** For span-family ops, a GC point is `SpanAllocOp`, `SpanExtractOp` or
     `StringUtf8DecodeOp`; every other span-family op is not.
   - **`insertBuilders`.** Instead of creating `BFBuilderBeginOp` after the alloc, set the unit
     attribute `eco.builder` on the `SpanAllocOp`. Still create `SpanBuilderEndOp` after the last use,
     which, when the emitter emitted `finish`, is that `finish`.
   - **Internal ops.** `insertRebases` creates `SpanCursorOffsetsOp` and `SpanCursorRebaseOp`.
   - **Cursor recognition.** `isCursor` (`isa<eco::BFCursorType>`, BFToLLVM.cpp:315) becomes
     `isa<eco::SpanCursorType>`. If it is missed, the analysis finds no cursors and inserts no rebases
     or builders, and the code still compiles, because `EcoBFOps.td` exists until step 8.
   - **The final walk** `isa<eco::BFReadBytesOp, eco::BFReadUtf8Op>` (about line 571) becomes
     `isa<eco::SpanExtractOp, eco::StringUtf8DecodeOp>`.
   - **Error messages.** Keep their text, with `eco.bf.alloc` replaced by `eco.span.alloc` and the
     `bf:` prefix replaced by `span:`. Keep the invariant ids (BFOPS_039). Step 9 keeps the BFOPS ids
     and changes only the rows' text.
5. **Patterns.** Port each per §4.2 and §4.3, keeping the generated LLVM identical, except:
   - **`SpanAllocOp`** produces the buffer and the cursor: the alloc call, then the data and length
     calls of today's `CursorInitOpLowering`, plus `elm_bytebuffer_builder_begin(buf)` right after the
     alloc call when `eco.builder` is set.
   - **`SpanRequireOp`** compares unsigned, zero-extending an `i32` count and taking an `i64` count
     as it is (§4.2, D4).
   - **`SpanReadScalarOp`/`SpanWriteScalarOp`** switch on `scalar`, calling the body of the old
     per-width pattern for that case. The `endian` branch is unchanged.
   - **`SpanExtractOp`** returns two results: drop the constant `ok`.
   - **`SpanFinishOp`** is erased.
   - **The internal ops** lower exactly as their bf counterparts.
6. **Pipeline and conversions:**
   - In `EcoPipeline.cpp`, add `pm.addPass(eco::createSpanToLLVMPass());` directly after
     `createBFToLLVMPass()`.
   - In `EcoToLLVMRuntime.cpp`, add the `eco::SpanCursorType` conversion beside the `BFCursorType`
     one, to the same struct.
   - In `runtime/src/codegen/CMakeLists.txt`, add `Passes/SpanToLLVM.cpp` to both lists (lines 295
     and 352).
7. **Check:** `cmake --build build --target ecoc test` succeeds, and
   `grep -nE 'eco::BF|isBFOp|BFRuntimeFuncs|BFCursor' runtime/src/codegen/Passes/SpanToLLVM.cpp`
   finds nothing. While `EcoBFOps.td` still exists, a leftover BF identifier compiles silently, so the
   grep is the check.

### Step 4. Fixtures and their driver

1. **Driver.**
   - Copy `test/bf-codegen/BFCodegenTest.hpp` to `test/span-codegen/SpanCodegenTest.hpp`, renaming the
     namespace, directory candidates and test-name prefix (`codegen-span/`). Also rename the child
     kind string passed to `runTestsParallel` (`"bf-codegen"`, `BFCodegenTest.hpp:189`) to
     `"span-codegen"`. If it is missed, every span fixture runs as a `bf-codegen` child and fails once
     step 8 removes that dispatch.
   - In `test/main.cpp`: include it beside line 107, add a `span-codegen` child dispatch beside line
     802, a Windows-skip suite beside 1426, a suite build beside 1432 and `suite.add` beside 1519.
2. **Translate the 93 fixtures** into `test/span-codegen/span_*.mlir` with a script kept in the
   scratch directory. The script works op by op, with the rules in §6, and leaves each `CHECK` line
   unchanged, except in the hand-edited fixtures (§6, last table). It also rewrites comments: `eco.bf.*`
   op names become their span names, and `BFToLLVM` becomes `SpanToLLVM`, so step 8's grep finds
   nothing in the fixtures.
3. **New fixtures:**

   | Fixture | What it checks |
   |---|---|
   | `span_require_huge.mlir` | `require` with an `i64` count of 2^32 + 4 on a 16-byte buffer gives false. This is the truncation case of D4. |
   | `span_alloc_zero_finish.mlir` | `alloc 0` (the Empty constant) through `finish`, with no writes. |
   | `span_alloc_large_gc_reads.mlir` | A buffer above the large-object threshold, read across a forced minor GC. Large bodies take the pinned path. |
   | `span_verify_*.mlir` | One negative fixture per verifier rule in §4.2: a `<u16>` cursor; `read_scalar u16` without `endian`; `write_scalar i8`; `read_scalar f64` with an `i64` result. Each is `// RUN: not %ecoc %s -emit=mlir 2>&1 \| %FileCheck %s`. |
   | `span_finish_after_gc.mlir` | An encoder written across a GC point with `finish`. With `-emit=mlir-llvm`, `CHECK:` `elm_bytebuffer_builder_begin` after the alloc call and `elm_bytebuffer_builder_end` after the last write. |

   - **Coverage left to E2E.** `ByteBufferSlice` inputs and the Encoder fallback stay covered by
     `BytesFusedOpsOnSliceTest.elm` and `FusionPartialOpaqueTest.elm`. A slice can't be built in a JIT
     fixture without a runtime helper.
4. **Check:**
   ```sh
   TEST_FILTER=codegen-span cmake --build build --target check 2>&1 | tee /tmp/test_output.txt
   ```
   All pass. The count is 93 translated fixtures, `span_require_negative` among them with its `XFAIL`
   line removed (§6), plus the new fixtures above. `TEST_FILTER=codegen-span` excludes the bf suite,
   so run it separately once, to confirm the copied driver did not disturb it:
   ```sh
   TEST_FILTER=codegen-bf cmake --build build --target check 2>&1 | tee /tmp/test_output_bf.txt
   ```

### Step 5. Switch the emitter

1. **In `Emit.elm`, following §7:**
   - Change the op names, attributes and result lists.
   - Change `bfCursorType` to `spanCursorType = NamedStruct "eco.span.cursor<u8>"`, renamed at its
     uses.
   - In `emitFusedEncoderTagged`, after the `List.foldl emitOp`, append
     `eco.span.finish finalState.bufferVar finalState.cursor`.
   - In `emitInitCursor`, one `eco.span.alloc` with two results replaces the alloc and init pair.
2. **Remove `eco.bf` from comments.** Update every doc comment that names an `eco.bf` op, plus
   `compiler/tests/Compiler/GenerateMlir/BytesFusion/EmitReadUtf8OkTest.elm` (it filters on the op name
   `eco.bf.read.utf8`, which becomes `eco.string.utf8_decode`).
3. **Check:** `cmake --build build --target elm-tests 2>&1 | tee /tmp/test_output.txt`.

### Step 6. E2E with the switched emitter

1. **Update the 14 E2E files** as in §8.
2. **Wipe the stale caches** (`build/test/*/eco-stuff`, the `~/.eco/0.2.0` package artifacts and the
   copied `eco/kernel`, as in `local-dev/mono-hash-loop/gate.sh` `wipe`). Then run:
   ```sh
   cmake --build build --target full 2>&1 | tee /tmp/test_output.txt
   ```
3. **Check:** 0 failures. Then confirm the switch took effect. The E2E `.mlir` files are MLIR
   bytecode, which stores the dialect and the op name apart, so grepping the file for `eco.span.read`
   finds nothing even when the op is there. Print it as text first:
   ```sh
   build/runtime/src/codegen/ecoc --emit=mlir \
     build/test/eco-mlir/eco-stuff/mlir/BytesLoopDoneAccTest.mlir | grep -c 'eco.span.read '
   ```
   It must be non-zero. The `CHECK-MLIR` lines updated in §8 check the same thing on every run.

### Step 7. A/B benchmarks

1. **Run** the step 0 command with the switched build, and copy the result to
   `local-dev/bench-span01-new.json`.
2. **Diff the generated code first, then compare the numbers.**
   - **Diff.** For one Bytes workload and the 5 largest translated fixtures, produce the `.mlir` with
     the base front end (step 0.3) and with the new one. Lower both with the current
     `ecoc -emit=llvm`, and diff the two LLVM IR outputs. They are produced at the same optimization
     level, so SSA renumbering and the dead `ok` constant no longer show up. Expected differences:
     - the `require` compare: unsigned, and on `i64` at the four variable-length sites (D4);
     - nothing else.

     Explain any other difference before going on.
   - **Numbers.** Compare per workload against the baseline, accepting ±8 % per workload, the usual
     layout noise. Wins can only come from the `require` change, so they should be negligible.
   - **Thresholds.** A workload outside ±8 % is a failure to investigate. Within that band, a loss of
     5 % or more on every decoder workload together, all in the same direction, is investigated too:
     re-run both builds alternately, and use the diff above to rule out a code difference.

### Step 8. Delete eco.bf

1. **Delete:**
   - `EcoBFOps.td` and its include from `Ops.td`;
   - `Passes/BFToLLVM.cpp` and its two CMake entries;
   - `createBFToLLVMPass` from `Passes.h` and `EcoPipeline.cpp`;
   - the `BFCursorType` conversion from `EcoToLLVMRuntime.cpp`;
   - `test/bf-codegen/`, with its include, child dispatch, suites and `suite.add` in `test/main.cpp`.
2. **Check that nothing still names it:**
   ```sh
   grep -rnE 'eco\.bf\.|BFCursor|BFEndianness|BFToLLVM|bf-codegen|\bbf\b, func' \
     runtime compiler/src test docs design_docs/invariant-test-logic.md
   ```
   This must find nothing except history notes in comments, which should be reworded.
3. **Rebuild:** `cmake --build build`.

### Step 9. Invariants and docs

1. **`design_docs/invariants.csv`.** Rename the `BFOPS_*` and `BFUSE_*` rows' file columns and op
   names to the span ops. Then apply these per-row changes:

   | Row | Change |
   |---|---|
   | BFOPS_013 | Now says `eco.span.require` is unsigned and takes the untruncated `i64` length at variable-length sites; reference `span_require_negative.mlir` and `span_require_huge.mlir`. |
   | BFOPS_021 | Applies to `!eco.span.cursor`. |
   | BFOPS_025 | The u8 cursor lowers to `{ptr, ptr}`; other elements are defined by plans 03–05. |
   | BFOPS_028 | `cursor_rebase` recomputes the end pointer, and is internal. |
   | BFOPS_030–033 | Unchanged in substance: the span ops reach layouts only through the `elm_*` helpers (D8). |
   | BFOPS_039 | The internal ops (`cursor_offsets`, `cursor_rebase`, `builder_end`) and the `eco.builder` attribute replace `bf.offsets`/`rebase`/`builder.*`; `finish` is the encoder's last cursor use. |
   | BFUSE_001 | Moves to `eco.bytes.encoder_*`. |

   Add rows:
   - `SPAN_001`: the type and families, and the u8/bytes-only verifier of this plan.
   - `SPAN_002`: the internal ops and the `eco.builder` attribute are produced only by SpanToLLVM.
   - `SPAN_003`: `finish` is the publication point; nothing writes after it; it is never `Pure`.
2. **Docs:**
   - `design_docs/theory/compiler/bytes-fusion.md`: op names; the require fix; drop the XFAIL mention.
   - `theory/backend/eco-dialect.md`.
   - `theory/backend/lowering-passes.md`: BFToLLVM becomes SpanToLLVM.
   - `theory/verification/codegen-tests.md`: `codegen-span/`.
   - The `Passes.h` comment on the pass.
   - `EcoMarkGCLeafCalls.cpp`'s comment naming BFToLLVM.
   - `EcoPipeline.h:61`: the dialect list "eco, bf, func…".
   - `docs/options.md:572`: the child kind `bf-codegen`.
   - `design_docs/invariant-test-logic.md`, about lines 2443-2450: `test/bf-codegen/*` and BFToLLVM.
3. **Design doc, `design_docs/span-fusion.md`.** The corrections from §2 were applied on 2026-12-02,
   and those from the second review (§11) as well:
   - §3.1: positions and the carried-over analysis;
   - §3.2: the Bytes `view`;
   - §3.3 and §3.4: `i32` sizes, builder marking, `finish`;
   - §4: the mapping and the count of 93;
   - §7 and §8.

   In this step, only re-check them against what was built, and mark §4 as done.

### Step 10 (optional, measured). gc-leaf runtime helpers

- **The change.** In `ensureRuntimeFunctions`, set the passthrough `"gc-leaf-function"` on the
  declarations of the helpers that cannot allocate: `elm_bytebuffer_len`, `elm_bytebuffer_data`,
  `elm_bytebuffer_builder_begin`, `elm_bytebuffer_builder_end`, `elm_utf8_width`, `elm_utf8_copy`,
  `elm_encoder_size` and `elm_encoder_write_into`. Use the idiom at `EcoToLLVMGlobals.cpp:600`.
  `elm_alloc_bytebuffer` and `elm_utf8_decode` allocate and stay as they are.
- **Why.** This removes their statepoints.
- **Before keeping it:**
  - confirm each helper's body is allocation-free (`ElmBytesRuntime.cpp` and the Bytes kernel for the
    two encoder helpers);
  - run the GC-pressure E2E tests (`BytesLoopFusionGcStressTest`,
    `BytesFusedEncodeCursorSurvivesGCTest`) and the heap-validate gate;
  - keep it only if the step 7 benchmarks improve beyond noise.

## 6. Fixture translation rules

**Mechanical, in order:**

| bf form | span form |
|---|---|
| `!eco.bf.cursor` | `!eco.span.cursor<u8>` |
| `%b = eco.bf.alloc %n : T` + `%c = eco.bf.cursor.init %b : … -> …` | `%b, %c = eco.span.alloc bytes %n : i32 -> !eco.value, !eco.span.cursor<u8>` |
| `%b = eco.bf.alloc %n : T` **not** followed by `cursor.init` (14 fixtures, which then take a decoder cursor) | `%b, %unused = eco.span.alloc bytes %n : i32 -> !eco.value, !eco.span.cursor<u8>`, with a fresh `%unused` name per fixture |
| `eco.bf.decoder.cursor.init %x : …` | `eco.span.cursor bytes %x : !eco.value -> !eco.span.cursor<u8>` |
| `eco.bf.bytes_width %x` | `eco.span.length bytes %x` |
| `%v, %c, %ok = eco.bf.read.bytes` | `%v, %c = eco.span.extract bytes`; delete `%ok`'s uses (hand edits below) |
| `eco.bf.read.utf8` / `write.utf8` / `utf8_width` | `eco.string.utf8_decode` / `utf8_encode` / `utf8_width` |
| `eco.bf.read.u8` / `eco.bf.write.u8` | `eco.span.read` / `eco.span.write` |
| `eco.bf.read.<t> %c (e)`, for the remaining `<t>` | `eco.span.read_scalar %c <t> (e)` (no `(e)` for `i8`) |
| `eco.bf.write.<t> %c, %v (e)`, for the remaining `<t>` | `eco.span.write_scalar %c, %v <t> (e)` |
| `eco.bf.write.bytes` | `eco.span.copy bytes` |
| `eco.bf.encoder.width` / `write.encoder` | `eco.bytes.encoder_width` / `encoder_write` |
| `%ok = eco.bf.require %c, %n : i1` | `%ok = eco.span.require %c, %n : !eco.span.cursor<u8>, i32` (the cursor type is now printed, §4.2) |

The specific `read.bytes` and `read.utf8` rules come before the generic `read.<t>` rule, so that the
generic rule never sees them.

**Hand edits:**

| Fixture | Edit |
|---|---|
| `bf_cursor_init` | Drop the `cursor.ptr` line and its `CHECK`. Check the cursor through a write and a read instead. |
| `bf_read_bytes`, `bf_read_bytes_empty` | They print the removed `ok`. Delete the `arith.extui` of `%ok`, the `eco.dbg` that prints it, and its `CHECK` line. (`bf_roundtrip_bytes` and `bf_cursor_survives_minor_gc` bind `ok` but never use it, so the mechanical rule covers them.) |
| `bf_cursor_gc_unknown_buffer_rejected` | Keep as a negative fixture; update the message to the `span:` prefix. |
| `bf_cursor_gc_loop_outer_cursor_rejected` | Keep as a negative fixture; update the message to the `span:` prefix. |
| `bf_require_negative` | Becomes `span_require_negative` with the `XFAIL` line removed. It is one of the 93 translated fixtures, not a new one. |

## 7. Emitter changes (`Emit.elm`)

| Function | Change |
|---|---|
| `bfCursorType` | → `spanCursorType = NamedStruct "eco.span.cursor<u8>"`, and every use renamed |
| `emitInitCursor` | One `eco.span.alloc` op with attrs `family = 0 : i32` and `_operand_types [i32]`, and results `[(bufferVar, ecoValue), (cursorVar, spanCursorType)]`. The `cursor.init` op is removed. |
| `emitFusedEncoderTagged` | Append the `eco.span.finish` op (operands: bufferVar, final cursor; no results) after the fold. |
| `emitFusedDecoder` | `eco.span.cursor`, with `family = 0 : i32` |
| `emitWidthExpr` | `eco.span.length` (`family = 0`), `eco.string.utf8_width`, `eco.bytes.encoder_width` |
| `emitWriteU8` | `eco.span.write` |
| `emitWriteU16`, `U32`, `F32`, `F64` | `eco.span.write_scalar` with `scalar` = 1 / 3 / 5 / 6 plus `endianness` → rename the attr to `endian` |
| `emitWriteBytes` | `eco.span.copy` (`family = 0`) |
| `emitWriteUtf8` | `eco.string.utf8_encode` |
| `emitWriteOpaque` | `eco.bytes.encoder_write` |
| `fixedReadOf` | Its record gains a `scalar` field (`Maybe Int`: `Nothing` for `u8`, otherwise `i8` 0, `u16` 1, `i16` 2, `u32` 3, `i32` 4, `f32` 5, `f64` 6), and its op name becomes `eco.span.read` or `eco.span.read_scalar` |
| `emitReadWithNestedScfIf` | Takes the `scalar` from the record and emits it with `endian` (renamed from `endianness`) on `read_scalar`, nothing extra on `read` |
| `emitFixedRead` (loop reads, about line 2125) | The same as `emitReadWithNestedScfIf`: `scalar` and `endian` from the record, in place of `"endianness"` |
| `emitReadBytesNested`, `emitReadBytesVarNested` | `eco.span.extract` (`family = 0`), with the `readOkVar` result and its fresh-name step removed |
| `emitReadUtf8Nested`, `emitReadUtf8VarNested` | `eco.string.utf8_decode`; the `ok` result stays and is used as today |
| every `eco.bf.require` | `eco.span.require`. At the four variable-length sites (`emitReadBytesNested`, `emitReadBytesVarNested`, `emitReadUtf8Nested`, `emitReadUtf8VarNested`), pass the untruncated `i64` length and set `_operand_types` to `[cursor, i64]`; the truncated `i32` stays the operand of `extract`/`utf8_decode` (D4) |

The encoder's `/bf-enc` function-name suffix is an internal label. Leave it.

## 8. E2E files to update

Rename the op names in the `CHECK-MLIR` lines and the doc comments:
- `test/eco-mlir/src/`: `BytesEncodeRecordListFusionTest`, `BytesFusedEncodeCursorSurvivesGCTest`,
  `BytesLoopDoneAccTest`, `BytesLoopDoneLengthTest`, `BytesLoopDoneReverseTest`,
  `BytesLoopFusionGcStressTest`, `BytesLoopFusionRealOrderTest`, `BytesLoopFusionShapesTest`,
  `DecodeFailureInCombinatorTest`, `FusionGlobalMapFnTest`, `FusionPartialOpaqueTest`;
- `test/eco-divergence/src/`: `DecodeStringStrictFusedTest`, `DecodeStringStrictKernelTest`;
- `test/eco-elm-bytes/src/`: `BytesFusedOpsOnSliceTest`.

**Anchor the new patterns.** A bare new name is a prefix of other ops and types:
- `eco.span.read` also matches `eco.span.read_scalar`;
- `eco.span.write` also matches `write_scalar`;
- `eco.span.cursor` also matches every `!eco.span.cursor<u8>` type.

So the renamed `CHECK-MLIR` lines anchor on the printed form, as follows.

| bf pattern | span pattern |
|---|---|
| `eco.bf.read.u8` | `eco.span.read %` |
| `eco.bf.write.u8` | `eco.span.write %` |
| `eco.bf.read.<t>` / `eco.bf.write.<t>` (wider) | `eco.span.read_scalar` / `eco.span.write_scalar`, plus a check of the scalar on the same line (`{{.*}} f64 (`), so that `write.f64` does not lose its width |
| `eco.bf.decoder.cursor.init` | `eco.span.cursor bytes` |
| `eco.bf.alloc` / `cursor.init` | `eco.span.alloc bytes` |
| `eco.bf.read.bytes` | `eco.span.extract bytes` |
| `eco.bf.read.utf8` | `eco.string.utf8_decode` |

The affected files are `BytesLoopDone{Acc,Reverse}Test`, `BytesLoopFusion{Shapes,RealOrder,GcStress}Test`,
`FusionGlobalMapFnTest`, `BytesFusedEncodeCursorSurvivesGCTest` and `FusionPartialOpaqueTest`. In the
ordered checks of `RealOrder` and `GcStress`, an unanchored `eco.span.cursor` would match the first
cursor type and pass vacuously.

The `CHECK-MLIR-NOT` lines need care too: after the switch, an unchanged NOT line passes whether or not
the code is fused, so it must be rewritten to the new name.
- `CHECK-MLIR-NOT: eco.bf.read` (in `DecodeFailureInCombinatorTest`) becomes three lines:
  `eco.span.read`, `eco.span.extract`, `eco.string.utf8_decode`. Here the unanchored prefix is right,
  because it must also exclude `read_scalar`.
- `eco.bf.read.u8` becomes `eco.span.read %`.
- `eco.bf.read.utf8` becomes `eco.string.utf8_decode`.

**Elm semantics of the require fix.** Add `test/elm-conformance/src/DecodeBytesNegativeLengthTest.elm`
with two cases, both of which must give `Nothing`:
- `signedInt32 BE |> andThen bytes` over `FF FF FF FF` followed by data;
- `unsignedInt32 BE |> andThen (\n -> bytes (n + 4294967296))` over `00 00 00 04` followed by at least
  4 bytes: the truncation case of D4.

Add the same two cases with `string` in place of `bytes`. Record the expected output from node under
stock Elm first (`--record`), per the repo's rule. Check with `ecoc --emit=mlir | grep` that each case
is fused. A case that falls back to the kernel tests nothing here; if one does, restructure it until it
fuses.

## 9. Gate and done criteria

- **Full gate**, once, after step 9 (step 10 if taken):
  ```sh
  bash local-dev/mono-hash-loop/gate.sh span01 wipe full elmtests bootstrap aot js override stress \
    vbuild vunit vcheck vstress
  ```
  - `bootstrap` matters here: the compiler itself uses Bytes fusion, so the stage 8c fixed point
    exercises the new ops on the compiler's own code.
  - Compare the counts with gate `str-rf` (JIT 3215, elm-tests 22249 + 918, AOT 280, JS 270 + 39,
    overrides 31, stress 115, validate 3216/3216/115). JIT and elm-conformance gain the new tests.
- **Done when:**
  - nothing in `runtime`, `compiler/src` or `test` names `eco.bf` (step 8's grep);
  - all gates are green;
  - step 7 is within noise;
  - invariants, theory docs and the design doc are updated (step 9);
  - this plan's `status` is set to `done`.

## 10. Risks

- **Translated fixtures with a wrong mapping still pass.** They check runtime output, so a mapping
  that is wrong but still runs would go unnoticed. The step 7 check that `-emit=mlir-llvm` output is
  identical is the stronger test; run it on the 5 largest fixtures as well as on one benchmark.
- **The enum-include move (step 1.2)** can break other generated-code users. Build every target
  (`cmake --build build`) right after it.
- **Parsing the dotted, parameterized type** (`!eco.span.cursor<u8>`) has not been tried.
  - **Text:** step 1's round-trip covers it.
  - **Bytecode:** step 1 never reaches the bytecode route. It first carries the type at step 5, when
    elm-tests run the emitter, and in E2E at step 6. Parameterized custom types already pass through
    the compiler's bytecode as text (`eco.custom<…>`), so it is expected to work. If it fails, it fails
    at step 6 with a parse error at the `!eco.span.cursor` type, not silently.

## 11. Results (2026-12-02)

- **Built as planned**, with two format details: cursor types print qualified (`qualified(type(...))`,
  else MLIR prints the stripped `<u8>`), and an `endian` prints without a space (`u16(be)`).
- **Fixtures:** 92 translated by script plus hand-written `span_cursor_init`; with the 8 new ones, 101 in
  `test/span-codegen/`, all passing. The bf suite passed (93) before its deletion.
- **elm-tests:** 22249 + 918 passed. **JIT E2E (`full`, caches wiped):** 3316/3317 before the fix below;
  the remainder of `full` (js-e2e, overrides, compiler-io, node-addon, driver-cli, max-smoke) did not run
  after that failure, so it is part of the owed gate.
- **§8 correction.** Elm on node gives `Just ""` for `string` with a length of -1 (its read loop runs no
  iteration), not `Nothing`; `bytes` gives `Nothing`. eco's C++ kernel gives `Nothing`. Decided (user, 2026-12-02):
  eco keeps `Nothing`; the case is the divergence test
  `test/eco-divergence/src/DecodeStringNegativeLengthTest.elm`. None of the §8 decoders fuses, in any shape tried (point-free and lambda
  `andThen`, top-level and function-local, `ECO_INLINE_THRESHOLD=0`): the inliner expands `andThen` before
  the reifier sees it. So `DecodeBytesNegativeLengthTest` checks the kernel path; `span_require_negative`
  and `span_require_huge` check the require.
- **Step 7 diff.** `ecoc -emit=llvm` is unoptimized, so SSA and label numbers were normalized before
  diffing. Benchmark program: the only change is the `require` compare at the two counted-loop sites.
  Five largest fixtures: four identical; `read_utf8_strict` differs in the `require` and in the
  `data`/`len` calls a span `alloc` always makes (the bf fixture allocated without `cursor.init`; the
  emitter never does).
- **Step 7 numbers** (`local-dev/bench-span01-{base,new}.json`): all 12 workloads within ±4.2 % (largest
  adler32 +4.2 %, utf8-bytes +3.7 %), all `ok`. `local-dev/bench-eco-wrap.sh` was re-created (Stage 1
  front end + `eco-boot-native`).

- **Full gate, 2026-12-02** (caches wiped; logs in /tmp/gate-span01/): JIT E2E 3225/3225 (the bf
  fixtures gone, one conformance test added); js-e2e eco-system 270 and elm-conformance 41 passed, and the
  rest of `full` green; bootstrap 4b/8c/9b fixed points held; AOT 1541/1541; stress 115/115; elm-tests
  22249 + 918; build-validate check 3226/3226 (its six `[heap-validate]` lines come from the negative-control
  unit tests that break the heap on purpose); build-validate stress 115/115 with no `[heap-validate]` line.
  Under `benchmarks/heap-config-gc-pressure.json`, validate stress was 113/115: `EcoSystemSocket` and
  `EcoSystemWebSocket` time out at 60 s with that config in the normal tree too, and pass in 7-8 s
  without it. Neither program contains a span op, so this plan is not the cause; it is a config/test
  interaction, not investigated further.
- **Step 10** (gc-leaf helpers, optional) was not taken.

### 11.1 Follow-up: inlined decoders fuse (2026-12-02)

Decoders that arrive inlined (`Decoder (Elm.Kernel.Bytes.read_* ...)`, inlined `andThen`/`map`/`succeed`)
are now recognised by Reify, so `unsignedInt16 BE`, `float32 LE`, `andThen bytes/string n`, `map` and
`succeed` fuse. `elm_utf8_decode` and the kernel's `read_string` share `Elm::decodeUtf8Bytes`, so fused
strings keep the kernel's UTF-8 view/leaf forms (the first benchmark run had UTF-16 strings, +54 to +178 %
on `string-search-*-utf8`/`string-eq-mixed`). Full gate + heap-validate green (`/tmp/gate-span01d`).
Benchmarks `20261202-213633-span01-fusion2` (suite, median 0.0 % vs `20261202-162627-native-sizes`,
outliers re-run at 15 runs all within noise) and self-build `20261202-213839-span01-fusion2`
(median 60.37 s vs 61.21 s).

## 12. Review log

The earlier draft of this plan was reviewed adversarially against the code on 2026-12-02, and these
changes came from it:
- P0's option (b) was dropped (D1): stack-map walker, phis, large bodies.
- The "`CursorGCSafety` is no longer needed" claim was dropped (D1, D2).
- "`alloc` always sets the builder bit" was replaced by the analysis-driven `eco.builder` attr, and
  `finish` takes the cursor (D2, D3).
- "Reuse helpers" and "switch on three tags inline" were contradictory; the helpers are kept (D8).
- The fixture count was corrected from 47 to 93, with the untranslatable fixtures listed (§6).
- The operand types are pinned to `i32` (D4).
- The config flag was dropped (D6), and the vacuous `CHECK-MLIR-NOT` lines are rewritten (§8).
- The helpers are not gc-leaf, so the design's "no recomputation follows `encoder_write`" holds only
  at the MLIR analysis level; stamping them is the optional step 10.
- The `CMakeLists.txt` double listing, the `test/main.cpp` registration points and the enum-include
  ordering were added.

A second adversarial review on 2026-12-02 (6 P1 and 12 P2 findings, none P0) led to these changes:
- **Cursor types in formats (§4.1, §4.2).** The cursor type is not buildable, so threading ops carry
  `AllTypesMatch`, and `require`, `cursor_offsets` and `finish` print `type($cursor)`. The §6 rule for
  `require` was changed to match.
- **A lone `alloc` (§6).** 14 fixtures allocate without `cursor.init`, and a rule was added for them.
  The `ok` hand edits were narrowed to the two fixtures that print it.
- **The baseline (step 0.3).** `compiler/bin/` is a launcher, so `guida.js` is kept instead.
  `eco-boot-native` has no `mlir-llvm` mode, so the step 7 diff lowers with the current `ecoc
  -emit=llvm`, and its expected differences are listed.
- **The step 6 check.** E2E `.mlir` is bytecode, so it is printed with `ecoc --emit=mlir` before the
  grep. The path is `eco-stuff/mlir/`.
- **`finish` is `MemWrite`, never `Pure` (D3).** The greedy driver in `EcoControlFlowToSCF` would
  erase it. The "none (`[]`)" effects wording was corrected to "unknown".
- **Anchored `CHECK-MLIR` patterns (§8).** New names are prefixes of other ops and types.
- **Stale BF identifiers in SpanToLLVM (step 3.4, 3.7).** `isCursor` and the final walk were named,
  and a grep check added.
- **The child kind string (step 4.1).**
- **No `builder_begin` op (D2, §4.2).** The counts were corrected: 11 + 5 public, 3 internal.
- **`emitFixedRead` and the `scalar` field (§7).**
- **Fixture comments (step 4.2).**
- **The truncation hole in `require` (D4, §7, §8, step 4.3).** A length of 2^32 + 4 truncated to 4 and
  passed; `require` now takes the untruncated `i64` at variable-length sites.
- **Line numbers and cross-references** (§3, step 3.4).
- **The bf suite run in step 4.4.**
- **The bytecode claim (§10).**
- **The docs list (step 9).**
- **The double-counted `span_require_negative` (step 4.3, §6).**
- **The step 7 thresholds.**
