# R2: bytes-frame and bytes-frame-prefixed on the JVM

Research agent R2, 2026-12-14. Research only: no product code, test, plan or invariant was changed.
Harnesses, prototypes, MLIR excerpts and raw timings are in `R2-method/` beside this file; scratch work
was under `/tmp/jvm6/R2/`.

## Summary

The two workloads encode the same 2,000-record scene 15,000 times with `elm/bytes`. On the final tree
the JVM takes about 1,690 ms and 1,720 ms for them, against about 107 ms and 137 ms natively (15.7x and
12.6x; the earlier run gave 15.6x and 12.7x: nothing in the final tree touched this path, so the
ratios are unchanged within noise).

The whole gap is **encoder fusion**. Natively the compiler recognises
`Encode.encode (Encode.sequence (List.map encodeTriangle xs))` and its length-prefixed twin, and
emits a list walk that counts the records, one buffer allocation, and a second walk with four
unaligned little-endian stores per record, with no encoder value built at all. The JVM profile switches that fusion off
(`bytesFusion.enabled: false`), so each frame builds 2,000 encoder trees (about 210 bytes of heap per
record, 3.8 GB/s of allocation), adds their widths up in Elm, and then walks them in the kernel.

The compiler already produces fused MLIR under the JVM profile when the switch is turned on, and for
this benchmark that MLIR contains only three ops that `eco-jvmc` cannot lower yet: `eco.span.alloc`,
`eco.span.write_scalar` and `eco.span.finish`. I lowered them by hand, as calls to a small Java helper
class, compiled the whole benchmark program through the real `eco-jvmc`, and measured it: **bytes-frame
goes from about 1,690 ms to 165-175 ms (1.6x native), bytes-frame-prefixed from about 1,720 ms to
205-211 ms (1.5x native)**; a direct lowering written by hand (a `byte[]` local, an Empty compare for
the list end) reaches 137-143 ms and 187-206 ms (1.3x and 1.4x). Making the unfused path cheaper,
without fusion, buys at most about 25% (1,270 ms). No other workload in the suite shares the cause:
the other fused encoders are not hot, and the hot unfused ones are unfused natively too.

Medians in ms of the benchmark's own timed runs (`eco.program.Main <workload>=15000 --warmup 15
--runs 10`, one JVM process per row, G1 defaults, JDK 27, under `flock /tmp/jvm2/heavy.lock`; native
the same binary as the final tree, `--warmup 15 --runs 10`). Where a variant was run in two or three
processes, the range of medians is given. "x native" is against the final tree's native medians
(107 / 137 ms); this session's native medians were 100-109 / 133-153 ms.

| variant | bytes-frame ms | x native | bytes-frame-prefixed ms | x native |
|---|---:|---:|---:|---:|
| native (final-tree binary) | 100-109 | 1.0 | 133-153 | 1.0 |
| JVM today (`bench.jar`, fusion off) | 1,688-1,692 | 15.8 | 1,723-1,725 | 12.6 |
| B1: shape-aware kernel `Encoder.write` | 1,321-1,384 | 12.6 | 1,380-1,445 | 10.3 |
| B2: `getWidths` with direct tag reads | 1,601 | 15.0 | 1,684 | 12.3 |
| B1 + B2 | 1,270 | 11.9 | 1,330 | 9.7 |
| **A1: fused MLIR through the real `eco-jvmc`, ops as helper calls** | **165-175** | **1.6** | **205-211** | **1.5** |
| A2 literal: hand-written fused lowering, `Rt.getTag` loop test | 154 | 1.44 | 201 | 1.47 |
| A2 tuned: same, `== Empty.INSTANCE` loop test | 137-143 | 1.3 | 187-206 | 1.4 |
| A2 shift: tuned, byte shifts instead of VarHandles | 161 | 1.5 | 210 | 1.5 |

Raw lines: `R2-method/variants-1.txt`, `run2.txt`, `run3.txt`.

## 1. What the benchmark does

`examples/benchmarks/src/BytesFrame.elm`. The scene is a `List Triangle` of 2,000 records, built once
(a CAF), where `type Triangle = Triangle { id : Int, x : Float, y : Float, z : Float }`. One frame is

```elm
encodeTriangle (Triangle t) =
    Encode.sequence
        [ Encode.unsignedInt32 LE t.id, Encode.float32 LE t.x, Encode.float32 LE t.y, Encode.float32 LE t.z ]

encodeFrame triangles = Encode.encode (Encode.sequence (List.map encodeTriangle triangles))
encodeFramePrefixed triangles =
    Encode.encode (Encode.sequence (Encode.unsignedInt32 LE (List.length triangles) :: List.map encodeTriangle triangles))
```

so 32,000 bytes (32,004 prefixed) per frame. `run` encodes `n` = 15,000 frames, checks each frame's
`Bytes.width`, and decodes the last frame once with `Bytes.Decode` (a `Decode.loop` of `map4`) to
compare it with the scene. The decode runs once per 15,000 encodes; it is unfused on both backends
(the decoder is a parameter of `run`, so the native front end emits an `Elm_Kernel_Bytes_decode` call
too) and is negligible. **The hot loop is the encoder alone**: 30 million records per timed run.

## 2. Native: what bytes encoder fusion is

### The switch and the code

`compiler/src/Compiler/Config.elm`, `BytesFusionConfig = { enabled : Bool, decode : Bool }`, file key
`bytesFusion`, default `{ enabled = True, decode = True }`. `enabled` gates encoder fusion (hash token
`bf=1`/`bf=0` always present); `decode` gates decoder fusion (added for the JVM in phase 2, token
`bfd=0` only when off, SPAN_021).

- `compiler/src/Compiler/GenerateMlir/Expr.elm`, `tryEncoderFusionWithBindings` (about line 3385): at a
  saturated `Bytes.Encode.encode` call, if `ctx.ecoConfig.bytesFusion.enabled`, it reifies the
  encoder expression; on success the call is replaced by the fused code, otherwise the ordinary
  `Elm_Kernel_Bytes_encode` call remains.
- `compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm` recognises the encoder's static shape
  (BFUSE_001-005): fixed-width writes (`EU8`..`EF64`), `EBytes`, `EUtf8`, `ELoop` for
  `sequence (List.map f xs)` and for `sequence (unsignedInt32 e (List.length xs) :: List.map f xs)`
  (`reifyMapBody`: `f` must be a lambda or a named one-parameter function whose body reifies to
  fixed-width numeric writes only), and `EOpaque` for an unrecognised subtree (partial fusion).
- `BytesFusion/LoopIR.elm` is the intermediate vocabulary: `EncoderProgram { cursor, width : WidthExpr,
  writes : List Op }`, with `WidthExpr` = `WConst | WAdd | WStringUtf8Width | WBytesWidth |
  WListLengthMul | WListWalkMul | WOpaqueWidth` (the width is **precomputed** from the shape, so no
  encoder value and no `getWidths` walk exists at run time) and `Op` = `WriteU8 | WriteU16 | WriteU32 |
  WriteF32 | WriteF64 | WriteBytesCopy | WriteUtf8 | WriteEachItem | WriteOpaque`.
- `BytesFusion/Emit.elm`, `emitFusedEncoder`: the width as an `i32`, **one** `eco.span.alloc`, one write
  op per write, `scf.while` over the list's cons cells for a loop, `eco.span.finish` last. Values are
  compiled before the alloc so nothing allocates while the cursor is live.

The ops the encoder side can emit (`Emit.elm` before line 1160): `eco.span.alloc`, `eco.span.write`
(one byte), `eco.span.write_scalar` (u16/i16/u32/i32/f32/f64 with an `endian` attribute),
`eco.span.copy` and `eco.span.cursor` (copying a `Bytes` value), `eco.span.length` (bytes family, its
width), `eco.span.finish`, `eco.string.utf8_width` and `eco.string.utf8_encode`, and
`eco.bytes.encoder_width` / `eco.bytes.encoder_write` (an opaque subtree, written by the run-time
walker). Definitions: `runtime/src/codegen/EcoSpanOps.td`, `EcoBytesOps.td`, `EcoStringOps.td`. The
cursor type is `!eco.span.cursor<bytes, u8>`, which natively lowers to a `{ptr, ptr}` pair of raw
pointers into the buffer (BFOPS_025, made GC-safe by SpanGCSafety's rebase, BFOPS_039).
`SpanToLLVM.cpp` lowers `write_scalar` (line 1772) to a trunc or fptrunc, a `bswap` for big-endian,
and one `store` with alignment 1; `alloc` calls `elm_alloc_bytebuffer(u32)`; `finish` lowers to
nothing (it marks publication, SPAN_003).

Decoder fusion (`bytesFusion.decode`) is the mirror image (`eco.span.cursor/require/read/read_scalar/
advance/extract`, `eco.string.utf8_decode`, nested `scf.if` per guarded read). This benchmark does not
use it: its one decode per run is an unfused kernel call on both backends.

### What it produces for this benchmark

Native MLIR of `encodeFrame` (from `eco make --text-mlir` with the native `eco` the benchmark used;
`R2-method/mlir/native-encodeFrame.mlir`), abridged:

```
%n:2 = scf.while (%i = 0, %l = %triangles)            // count the list: get_tag != Empty, list_tail
%size = arith.muli %n#0, 16 : i32                      // WListWalkMul xs 16
%buf, %cur0 = eco.span.alloc %size                     // one ByteBuffer
scf.while (%cur = %cur0, %l = %triangles) {            // WriteEachItem
  %h  = eco.project.list_head %l                       // the record itself: Triangle is erased natively
  %c1 = eco.span.write_scalar %buf, %cur, (eco.project.record %h[0] : i64) u32(le)
  %c2 = eco.span.write_scalar %buf, %c1,  (eco.project.record %h[1] : f64) f32(le)
  ...                                                  // y, z
}
eco.span.finish %buf, %end
```

The prefixed function is the same after two `List.length` calls (the reifier's `countExpr`, compiled
twice: once for the u32 written first and once for the size), an `alloc` of `4 + 16 n` and one
`write_scalar u32` of the count. So the prefixed encoder walks the list three times (two
`List.length` calls, then the writes) where the plain one walks it twice (count, then writes), which
fits native bytes-frame-prefixed (137 ms) being slower than bytes-frame (107 ms), even though the
prefixed shape is the one "fusion has long recognised". (Not profiled: `perf` is unavailable here.)

Per record natively: about 3.6 ns (107 ms / 30 M records), for two cons-cell visits and four
unaligned stores; there is no allocation besides one 32 KB buffer per frame.

## 3. JVM today: the unfused path

### Why fusion is off in the JVM profile

`test/jvm/eco-jvm-profile.json` (and the embedded `Config.jvmProfile`, `Config.elm` line 862) sets
`"bytesFusion": { "enabled": false, "decode": false }`. The reasons on record:

- Master plan D3 (`plans/jvm-backend-00-master.md`): the JVM compiles under a profile that turns off
  every option whose ops expose native memory or the native value word ("span/bytes fusion" is in the
  list), and the lowering rejects any op outside its supported set (JVM_CGEN_003). Phase 2's E2
  (`plans/jvm-phase2-00-master.md`) restates it: "where the default configuration emits ops that
  describe native memory (bytes decode fusion's `eco.span.*`), a native-neutral config switch turns
  them into kernel calls for the JVM profile". That is why `bytesFusion.decode` was added
  (`plans/jvm-phase2-01-lowering-and-compiler.md` item 2, SPAN_021).
- `design_docs/jvm-backend/profile.md` §3 measured what `enabled: false` removes from the corpus:
  "encoder fusion: nothing in core-only programs". It cost nothing measurable at the time, so it was
  never revisited.
- Phase 5 listed "bytes encoder fusion" as explicitly out of scope (`plans/jvm-phase5-00-master.md`,
  close to line 209).
- `eco-jvmc`'s `profileHintFor` (`runtime/src/codegen/jvm/EcoToJvmFunction.cpp` line 166) still
  names `bytesFusion.enabled=false` as the fix for any `eco.span.*` (other than String
  `eco.span.length`) and `eco.bytes.*` op.

So it is a scope decision, not a semantic obstacle: nothing in the fused encoder depends on raw
pointers once its cursor is given a JVM representation (section 5).

### What runs instead

The final-tree `bench.jar` (md5 `c2421cb1…`; I rebuilt it byte-identically from today's sources, see
section 8) compiles the Elm source literally. Per frame (`R2-method/mlir/current-jvm-unfused.javap.txt`):

- `BytesFrame_encodeFrame` calls `List_map(encodeTriangle, triangles)` (a `ListBuilder` loop), then the
  Elm `Bytes.Encode.getWidths 0` over the 2,000 results, builds `CustomJO(8 = Seq, width, list)` and
  calls `Elm_Kernel_Bytes_encode`.
- `encodeTriangle` allocates, per record, three `CustomOD` (F32 nodes: endianness `NullCons`, `double`),
  one `CustomOJ` (U32: endianness, `long`), four `ConsO` cells, runs `getWidths` over them (four
  `Rt.getTag` calls on the cells and four on the nodes) and allocates the `CustomJO` Seq node. The
  encoder nodes are already unboxed shape classes; there is no `Long`/`Double` boxing to remove.
- `eco.kernel.elm.bytes.Encoder.encode` reads the root Seq's cached width, allocates the `byte[]` once,
  and `write` walks the tree with an `ArrayDeque` of list tails, reading fields through the virtual
  `Custom.getLong/getDouble/get` and `Cons.head()` over three or four concrete classes.

Allocation: G1 logs one young collection every 140 ms, each 528 MB → 2 MB
(`-Xlog:gc`, 83 collections, 101 ms of pauses in a 10 s process), so about **3.8 GB/s, 420 KB per
frame, about 210 bytes per record**. Pauses are about 1% of the time; the cost is the mutator
allocating, initialising and then re-reading 10 short-lived objects per record.

The first-pass JFR profile (`/tmp/jvm5/bench/prof/bytes-frame.*`, 1,125 samples) put 49% in
`Encoder.write`, 20% in `getWidths`, 15% in `Bytes.width` and 5% in `Rt.getTag`. The `Bytes.width`
share is a JFR attribution artefact: in this benchmark `getWidth` never reaches its `Bytes` case (the
default branch of its `tableswitch`, the only caller of `Bytes.width`), so those samples belong to the
inlined `getWidths`/`getWidth` code around it. Read as "a third of the time in Elm-side tree building
and width summing, half in the kernel walk".

To get real numbers I split one frame into its phases with a harness that calls the generated methods
of `bench.jar` directly and times each with `System.nanoTime` (`R2-method/proto/src/r2/Decomp.java`):

| phase (per frame, steady rounds 3-7 of 2,000 frames each) | stock kernel µs | B1 kernel µs |
|---|---:|---:|
| `List.map encodeTriangle` (builds 2,000 trees, with each record's own `getWidths`) | 50-52 | 51-53 |
| outer `getWidths 0` over the 2,000 Seq nodes | 5.1-5.5 | 5.1-5.6 |
| `Bytes.encode` (size, `new byte[32000]`, `Encoder.write`) | 52-56 | 32-36 |
| **unfused total** | **107-113** | **89-94** |
| fused (A2 tuned) on the same scene | 9.7-10.3 | 9.7-10.3 |

(`R2-method/decomp.txt`; `r2.Decomp 2000 8`.) The unfused total matches the benchmark (1,690 ms /
15,000 frames = 113 µs). Building the trees and walking them cost about the same; the outer width sum
is 5%. The fused encoder needs about 10 µs a frame, 5 ns a record.

## 4. Prototype A: encoder fusion on the JVM

### What the compiler emits under the JVM profile with fusion on

I compiled the benchmark with the Stage 1 compiler the benchmark used (`guida.js` `cf41e65e…`) and an
`eco-config.json` equal to `test/jvm/eco-jvm-profile.json` except `bytesFusion.enabled: true`
(`R2-method/eco-config-jvm-plus-encoder-fusion.json`). Over the whole benchmark program (`Bench.elm`,
229 workloads) this adds exactly 6 fused encoders, the same 6 functions the native build fuses:
`BytesFrame_encodeFrame`, `BytesFrame_encodeFramePrefixed`, `Utf8Bytes_bench`, `Adler32_bench`,
`Base64_ascii` and `StringSearch_decodeAscii`. They contain only five ops `eco-jvmc` rejects today:

| op | count | in |
|---|---:|---|
| `eco.span.alloc` (bytes) | 6 | all six |
| `eco.span.finish` | 6 | all six |
| `eco.span.write_scalar` | 9 | the two BytesFrame encoders (u32 le, f32 le) |
| `eco.string.utf8_width` | 4 | the four `Encode.encode (Encode.string s)` sites |
| `eco.string.utf8_encode` | 4 | the same |

Everything else in them (`scf.while`, `eco.get_tag`, `eco.project.list_head/tail`,
`eco.project.custom`, `eco.project.record` with layouts, `arith.*`) is lowered today. The JVM-profile
fused `encodeFrame` differs from the native one only in keeping the `Triangle` wrapper (the profile
has `repr.eraseWrappers` off), so each field read is `project.custom [0]` then `project.record [k]`
(`R2-method/mlir/jvm-profile-fused-encodeFrame.mlir`). Without `eco-jvmc` support, `eco-jvmc` stops with
`unsupported op 'eco.span.alloc' in @BytesFrame_encodeFrame_$_78 (JVM profile: …bytesFusion.enabled=false…)`.

Other `elm/bytes` encoders in the suite (`Encode.sequence (List.map Encode.unsignedInt8 xs)` in
BytesCodec, Base64, Adler32's generator, BytesRows, BinaryFormat's record, DecodedSnapshot) are **not
fused natively either**: `reifyMapBody` accepts only a lambda or a named one-parameter function with a
known body as the mapped function, not `Encode.unsignedInt8` itself or a function parameter. So
turning fusion on for the JVM changes exactly the code the native build already fuses.

### A1: the real eco-jvmc with helper calls (end to end)

To measure what a proper lowering would give without building a new `eco-jvmc`, I compiled the fused
program to MLIR bytecode, printed it as text with `ecoc --emit=mlir`, and rewrote the five ops into
`eco.call`s of kernel functions declared in the module (`R2-method/proto/tools/rewrite_spans.py`).
A bytes cursor becomes an `i64` write position and the buffer stays the `!eco.value` the allocation
returns:

| op | rewritten to (Java: `eco.kernel.eco.R2span`, `R2-method/proto/span/`) |
|---|---|
| `%b, %c = eco.span.alloc %n` | `%b = R2span.alloc(int n)` → `ElmBytes.wrap(new byte[n])` (Empty for 0); `%c = 0` |
| `eco.span.write_scalar %b, %c, %v u32(le)` (and u16/f32/f64, le/be) | `R2span.putU32LE(Object b, long pos, long v) → pos + 4`, a `byteArrayViewVarHandle(int[], LITTLE_ENDIAN).set` on the buffer's array |
| `eco.string.utf8_encode %c, %s` | `R2span.utf8Encode(b, pos, s)`, `b` = the buffer of the cursor's allocation |
| `eco.string.utf8_width %s` | `R2span.utf8Width(s)` (the kernel's `Utf8.width`) |
| `eco.span.finish` | nothing |

Then the unmodified final-tree `eco-jvmc` (`00347f9b…`) lowered the whole program with the final-tree
runtime bundled. As a check of the route, the same steps on the unfused profile reproduce the
benchmark's `bench.jar` byte for byte (md5 `c2421cb12390a030d888dee8b3e0ef2c`). The generated
`encodeFrame` is in `R2-method/mlir/eco-jvmc-encodeFrame-with-helpers.javap.txt`: two loops over the
cons cells, `checkcast`/`getfield` projections and four `invokestatic` helper calls per record. Every
affected workload passes its self-check under `-Xverify:all`.

### A2: hand-written Java of the same lowering

`R2-method/proto/src/r2/Fused.java` is what a direct lowering would emit (a hidden `byte[]` local per
allocation, an `int` cursor, `SpanBytes.putU32LE/putF32LE(byte[], int, …)` helpers on
byte-array-view VarHandles), in three variants: `literal` (the loop test as `eco-jvmc` lowers
`eco.get_tag == 0xFFFD` today, through `Rt.getTag`), `tuned` (`l != Empty.INSTANCE`) and `shift` (four
byte stores instead of a VarHandle). It replaces the two `BytesFrame` methods of `bench.jar` through a
class rewritten with the JDK ClassFile API (`R2-method/proto/tools/Patch.java`: the method body becomes
`return r2.Fused.encodeFrame(arg0)`), so the benchmark harness, scene and checks are the real ones.

## 5. What eco-jvmc needs to lower fused encoders

### Representation

- **Bytes on the JVM today**: `eco.kernel.elm.bytes.ElmBytes` (`jvm/kernel/src/eco/kernel/elm/bytes/ElmBytes.java`),
  an immutable `(byte[] data, int offset, int length)` view; the empty Bytes is `Empty.INSTANCE`, never
  a zero-length `ElmBytes` (HEAP_071's JVM twin). Producers go through `wrap`/`of`/`slice`; slices of
  32 bytes or more share the parent array (native's `ByteBufferSlice`).
- **Cursor**: `!eco.span.cursor<bytes, u8>` becomes an `int`, the write (or read) position. Natively
  the cursor holds raw pointers and needs the GC rebase machinery (BFOPS_025/039, SPAN_002); on the JVM
  nothing moves under a reference, so there are no `cursor_offsets`/`rebase`/builder bits at all.
  `JvmTypes.cpp` `ssaKind` maps the cursor type to `SsaKind::I32`, so `scf.while`/`scf.if` carry it as
  any other `int` and the frame discipline (JVM_CGEN_002) is untouched.
- **Buffer**: `eco.span.alloc` gives two things: the `byte[]` being filled and the Bytes value
  returned at the end. The simplest correct lowering is `byte[] a = new byte[n]; Object b =
  ElmBytes.wrap(a)` with `a` kept in a hidden local (or re-read from `b` by the helper; A1 does the
  latter and costs about 10% more, section 6b). Filling the array after `wrap` is safe: nothing reads
  the Bytes before `eco.span.finish` (SPAN_003), exactly as natively the ByteBuffer object exists while
  it is written.
- **Which buffer a cursor belongs to.** `write`, `write_scalar` and `copy` carry their buffer operand,
  but `eco.string.utf8_encode` and `eco.bytes.encoder_write` carry only the cursor. `eco-jvmc` needs the
  same "cursor class" fact SpanToLLVM computes: follow each cursor value back through write results and
  `scf.while`/`scf.if` block arguments, results and yields to its root `eco.span.alloc` or
  `eco.span.cursor`, whose buffer then dominates every use. A union-find over the function's
  cursor-typed values, about 100 lines in a pre-pass beside `EcoToJvmUncons.cpp`.

### Op by op

| op (encoder side) | JVM lowering |
|---|---|
| `eco.span.alloc` (bytes) | `invokestatic SpanBytes.alloc(I)[B` (refuse a size above the JVM's array limit with the kernel's `Encoder.checkedSize` message, E8, since natively the `i32` is read as `u32`), then `ElmBytes.wrap`; cursor `iconst_0` |
| `eco.span.write` (u8) | `bastore` through `SpanBytes.putU8([B I J)I` |
| `eco.span.write_scalar` u16/i16/u32/i32/f32/f64, le/be | `SpanBytes.put<W><E>([B I J)I` / `([B I D)I`: a static-final `MethodHandles.byteArrayViewVarHandle(short[]/int[]/float[]/double[], order)`.`set`; `(float) d` is native's `fptrunc`, the float view stores `floatToRawIntBits` (NaN payload kept, as the native bitcast) |
| `eco.span.cursor` (bytes, source of a copy) | a hidden `byte[]` + base offset from the `ElmBytes` (`Empty` → empty array); cursor 0 |
| `eco.span.length` (bytes) | `ElmBytes.width` |
| `eco.span.copy` (bytes) | `System.arraycopy`; both result cursors are `cursor + count` |
| `eco.span.finish` | nothing |
| `eco.string.utf8_width` | `(int) Utf8.width(s)` |
| `eco.string.utf8_encode` | `Utf8.encodeInto(s, a, pos)` (already returns the new offset) |
| `eco.bytes.encoder_width` | `(int) Encoder.size(enc)` (reads the cached width of the root, as `elm_encoder_size`) |
| `eco.bytes.encoder_write` | a `Encoder.writeAt(enc, a, pos)` variant of today's `write`, which always starts at offset 0 |

`ByteBuffer` (heap or direct) adds a bounds-checked object per encode and an indirection per store;
an FFM `MemorySegment` over a heap array (`MemorySegment.ofArray`) works with `ValueLayout.JAVA_INT_UNALIGNED.withOrder(...)`
but is a second object and session per buffer, and its accessors are VarHandles anyway. Plain `byte[]`
with byte-array-view VarHandles is the cheapest of the three and matches how `ElmBytes` already
stores Bytes. Hand-written byte shifts are about as fast here (variant `shift`), so a helper may use
either; C2 merges the four byte stores or the VarHandle compiles to one unaligned `mov`.

The decoder side (`bytesFusion.decode`: `require/read/read_scalar/advance/extract`,
`eco.string.utf8_decode`) maps the same way (`getInt` on the view VarHandles, `ElmBytes.slice` for
`extract`), but is not needed for this benchmark, and unfused decoding is already at or below native
on the JVM (bytes-f32-rows 0.43x, bytes-u8-rows 0.44x, decoded-snapshot 0.58x).

### The rest of the change

- Profile: `bytesFusion.enabled: true` in `test/jvm/eco-jvm-profile.json` and the embedded
  `Config.jvmProfile`. This changes no compiler code, so it is **native-neutral by construction**; the
  `bf=1` token is already in the settings hash, so JVM artifacts get new cache keys and native ones do
  not change.
- `eco-jvmc`: the cursor type, the cursor-class pre-pass, the ops above, and `profileHintFor` no longer
  naming `bytesFusion.enabled` for them (JVM_CGEN_003 stays: anything else is still an error).
- Kernel: a `SpanBytes` class beside `ElmBytes` (it needs the package-private `array()`), and
  `Encoder.writeAt`; registered in the kernel ABI check.
- Tests: hand-written MLIR fixtures for each op (le/be, every width, a 0-byte encode giving Empty,
  `encoder_write` of an opaque subtree, `copy` from a slice with a non-zero offset); regenerate the
  JVM corpus (the `elm-bytes`/`eco-elm-bytes` tests that fuse natively will now fuse on the JVM too)
  and run G1/G2.
- Invariants and docs: JVM_PROFILE_001 (remove `bytesFusion.enabled` from the off list; the corpus
  then has bytes-family encoder span ops besides String `eco.span.length`), a new JVM_* invariant for
  the int cursor and the cursor-class rule, `design_docs/jvm-backend/profile.md` §3 row,
  `docs/jvm-backend.md`, `design_docs/theory/backend/jvm-backend.md`. Invariants touched natively: none.

## 6. Prototype B: a cheaper unfused path

Without fusion every frame still builds its encoder trees; only their consumers can be made cheaper.
I tried the two consumers the profile named:

- **B1, a shape-aware `Encoder.write`** (`R2-method/proto/kernel/eco/kernel/elm/bytes/Encoder.java`,
  put ahead of `bench.jar` on the class path). elm/bytes' constructors always get the same shape
  classes under the JVM profile (`CustomJ` for I8/U8, `CustomOJ` for I16/I32/U16/U32, `CustomOD` for
  F32/F64, `CustomJO` for Seq/Utf8, `CustomO` for Bytes), so the walk tests those classes and reads
  fields by `getfield` instead of the virtual `getLong`/`getDouble`/`get`, walks each list in place
  (`ConsO.head`/`tail`) and pushes only a nested Seq's remaining tail on an `Object[]` stack instead of
  two `ArrayDeque` operations per element. Any other shape falls back to the old code for that node.
- **B2, `getWidths`/`getWidth` with direct tag reads** (`R2-method/proto/src/r2/Widths.java`, patched
  into the program class): what `eco-jvmc` would emit if `eco.get_tag` compared with `0xFFFD` became
  `v == Empty.INSTANCE` and `eco.get_tag` of a value of a custom type without nullary constructors
  became `((Custom) v).tag`, instead of the `Rt.getTag` chain of up to six `instanceof` tests. (In
  `bench.jar`, 2,997 of the 6,479 `Rt.getTag` calls are immediately compared with 65533, the Empty
  tag, i.e. they are list-end tests.)

Both pass `kernel.BytesTest` (143 checks, `jvm/test/kernel/BytesTest.java` compiled against the final
runtime jar, B1 first on the class path) and every bytes workload's self-check.

**Result (table in the Summary).** B1 saves 20-25% of bytes-frame (1,690 → 1,320-1,380 ms); the
kernel phase drops from 54 to 34 µs per frame, but the 51 µs of tree building in Elm is untouched. B2
saves 5% (1,690 → 1,600). Together 25% (1,270 ms, still 12x native). No unfused variant can approach
native, because more than half of the remaining time is allocating and initialising 10 objects per
record, which only removing the tree removes. B1 is still worth having as a small, contained kernel
change for the encoders that fuse on neither backend (section 7), and B2's peephole is a general
`eco-jvmc` question (section 9, item 3).

## 6b. Fusion results, and what is left of the gap

A1, the honest end-to-end figure, takes bytes-frame from about 1,690 to 165-175 ms (**10x faster,
1.6x native**) and bytes-frame-prefixed from about 1,720 to 205-211 ms (**8.3x faster, 1.5x
native**). A2 shows what a direct lowering would add: keeping the `byte[]` in a local rather than
re-reading it from the `ElmBytes` in each helper is worth about 10% (A2 literal 154 against A1 165-175,
with the same loop test), and lowering the `get_tag == 0xFFFD` loop test as an Empty comparison
another 7-10% (A2 tuned 137-143). The best variant is 1.3x native on bytes-frame and 1.4x on the
prefixed one.

The rest of the gap was not measured separately (perf is not usable here: `perf_event_paranoid` is
3). From the code, it is: (1) the `Triangle` wrapper, which the JVM profile keeps
(`repr.eraseWrappers` off), so each record costs one more dependent load (`CustomO.f0` before the
`RecordJD3` fields); (2) `new byte[32000]` is zeroed, then overwritten; (3) the per-store bounds checks
of the view VarHandles, which C2 cannot remove because the cursor is threaded through calls rather
than a plain induction variable; (4) prefixed only: the two `List.length` calls of the fused code
(the same on both backends) go through `ListOps.length`, whose `instanceof Cons` loop is slower than
an Empty compare. None of these needs work to get the benchmark out of the worst-ten list.

## 7. Other benchmarks that share the cause

Only the 6 encoders listed in section 4 fuse, natively and (with the switch on) on the JVM. The other
encoders in the suite are unfused on **both** backends, so fusion does not move them; only B1 could.
Ratios are JVM steady / native on the final tree (`benchmarks-native-vs-jvm.md`, "bytes (11), final
tree"), and the movement is this session's medians, same protocol for both columns.

| workload | final-tree ratio (earlier run) | encoder on native | JVM today → A1 fused | JVM today → B1+B2 |
|---|---:|---|---|---|
| bytes-frame | 15.74 (15.64) | fused loop | 1,690 → 165-175 | 1,690 → 1,270 |
| bytes-frame-prefixed | 12.59 (12.74) | fused loop | 1,724 → 205-211 | 1,724 → 1,330 |
| utf8-bytes | 0.81 (0.79) | fused `Encode.string` | 82 → 68 (the doc's steady JVM figure was already 67: within noise) | - |
| adler32 | 0.40 (0.43) | generator fused | 66 → 67.5 (no change) | - |
| base64 | 0.89 (0.94) | `ascii` fused, data unfused | median 111-118 → 130-138, fastest 108-110 both (see below) | 112 → 113 |
| bytes-static | 1.22 (1.20) | unfused | not affected | 49.5 → 47 |
| bytes-dynamic | 0.70 (0.62) | unfused | not affected | 47.5 → 35.5 |
| binary-format | 0.80 (0.83) | unfused | not affected | 97.5 → 94 |
| decoded-snapshot | 0.58 (0.57) | unfused | not affected | 65 → 61 |
| bytes-f32-rows | 0.43 (0.44) | unfused | not affected | 57 → 54 |
| bytes-u8-rows | 0.44 (0.44) | unfused | not affected | 59 → 79.5 (fastest 57: one slow process) |

So **no other workload in the suite shares the 13-16x cause**: bytes-frame and bytes-frame-prefixed are
the only ones whose time is an encoder that native fuses. The rest are at or near parity already and
move by at most a few percent either way. bytes-dynamic's 25% under B1+B2 is the largest; it encodes
1 byte per `U8` node, so the kernel walk is a large share of its encode.

Base64 under A1: its fused `ascii` runs only on the eight RFC vectors per round, so the extra 15-20 ms
on the median (with the same fastest run, in three alternating pairs of processes) is not the encoder's
own cost; most likely different JIT decisions in the check code once the class layout changed. It
was not investigated further and should be re-checked on a real implementation.

## 8. Method and reproduction

- Machine and tools as in `benchmarks-native-vs-jvm.md` (a): JDK 27 (`build/toolchain/jdk`), the
  final-tree native `bench` (`c4300dc6…`) and `bench.jar` (`c2421cb1…`), Stage 1 `guida.js`
  `cf41e65e…`, `eco-jvmc` `00347f9b…`, runtime jar `8bb2582d…` (all copied from `/tmp/jvm5/bench/`).
  Timed runs held `/tmp/jvm2/heavy.lock`; other agents were active between runs, so one-off medians
  can carry 5-10% noise (bytes-u8-rows above); the bytes-frame figures repeat within 5% across three
  sessions of processes.
- Fused MLIR: a shadow project with the suite's `elm.json`, `src` → `examples/benchmarks/src`, and
  `R2-method/eco-config-jvm-plus-encoder-fusion.json` as `eco-config.json`; `eco-js.sh make
  src/Bench.elm --output=bench-f.mlir` (bytecode MLIR); `ecoc --emit=mlir` to text;
  `rewrite_spans.py`; `eco-jvmc bench-f-rw.mlir --bundle-runtime=eco-runtime.jar -o bench-f.jar`; run
  with `R2-method/proto/span` compiled ahead of the jar on the class path. The same pipeline on the
  unmodified profile reproduces `bench.jar` byte for byte. (`--text-mlir` output does not re-parse:
  it reuses SSA names, so go through bytecode and `ecoc`.)
- Patched program classes (A2, B2): `Patch.java` (JDK ClassFile API) replaces a method body with a call
  to a static method of the same descriptor; the patched `P6.class`/`P4.class` go ahead of `bench.jar`.
- Scripts: `run-variants.sh`, `run2.sh`, `run3.sh`, `run-decomp.sh` in `R2-method/`.

## 9. Recommendations, ranked

1. **Lower fused bytes encoders in `eco-jvmc` and turn `bytesFusion.enabled` on in the JVM profile.**
   Expected gain: bytes-frame 15.7x → about 1.3-1.6x native, bytes-frame-prefixed 12.6x → about
   1.4-1.5x (measured, A1/A2); no other suite workload moves measurably. Effort: moderate, about
   300-400 lines of C++ in `eco-jvmc` (int cursor type, a cursor-class pre-pass, about 12 op
   lowerings, the profile-hint table), a ~150-line `SpanBytes` kernel class and `Encoder.writeAt`,
   MLIR fixtures, corpus regeneration and G1/G2. Lower `alloc`, `write`, `write_scalar`, `finish`,
   `utf8_width` and `utf8_encode` first (all this suite needs); `copy`/`span.cursor`/`length`
   (Bytes inside an encoder) and `encoder_width`/`encoder_write` (partial fusion) complete the set the
   front end can emit. Risk: low; the compiler side already exists and is exercised natively, the
   profile flip is native-neutral by construction (no compiler code changes, the `bf` hash token is
   already there), and the new ops are plain array stores. Invariants: JVM_PROFILE_001 and a new JVM
   cursor invariant; no native invariant. Keep `bytesFusion.decode` off for now: unfused decoding is
   already 0.4-0.6x native on the JVM.
2. **In that lowering, keep the `byte[]` in a hidden local per cursor class** rather than reading it
   back from the `ElmBytes` in every helper: about 10% on these two workloads (A1 → A2). Free once the
   cursor-class pass exists.
3. **Peephole `eco.get_tag x` compared with `0xFFFD` into `x == Empty.INSTANCE`** in `eco-jvmc`. Every
   list-end test in generated code goes through `Rt.getTag`'s chain of `instanceof` tests (2,997 such
   sites in `bench.jar`). Measured here: 7-10% on the fused encoders, about 5% (with the tag read
   below) on the unfused `getWidths`. Effort: small; risk: low (only Empty has that tag: Customs and
   NullCons carry declaration indices, and Structural.CONSTANT_TAG is reserved). It may matter more
   for list-heavy workloads (list-take-drop 10.8x, list-append 5.5x); not measured here. A second,
   smaller step is reading `Custom.tag` by `getfield` where the scrutinee's type has no nullary
   constructor, but `eco.get_tag` carries no type today, so that needs an attribute from the compiler.
4. **Shape-aware `Encoder.write` in the kernel (B1).** 20-25% on the unfused bytes-frame, 25% on
   bytes-dynamic, a few percent on the other unfused encoders; it does not matter for bytes-frame once
   item 1 lands. Effort: small (one kernel file, keep the generic path as the fallback); risk: low,
   `BytesTest` passes unchanged. Worth doing only if item 1 is deferred, or for bytes-dynamic.
5. Not recommended: `ByteBuffer` or FFM `MemorySegment` as the encoder's buffer (an extra object and
   indirection over a plain `byte[]`, no gain over view VarHandles, and `ElmBytes` is a `byte[]`
   already); a CSE of the duplicate `List.length` in the prefixed encoder would help both backends
   equally and is a front-end question, not a JVM one.
