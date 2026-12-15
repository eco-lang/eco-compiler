---
status: done
updated: 2026-12-14
---

# JVM phase 6 — 01: bytes encoder fusion on the JVM

Parent: [jvm-phase6-00-master.md](jvm-phase6-00-master.md) (K1, K2). Research:
`design_docs/jvm-backend/strings-bytes-lists.md §5` (§2 native fusion, §4 prototype A1/A2,
§5 op-by-op lowering, §9 ranking) and `R2-method/` (the A1 rewrite script, the `R2span` helpers, the
hand-written `Fused.java` lowering, MLIR excerpts).

Lane: C++ (`runtime/src/codegen/jvm/**`, one owner) plus a Java kernel class. The profile flip is
done by the profile owner (master K9).

## Why

`bytes-frame` and `bytes-frame-prefixed` are 15.7x and 12.6x native. The whole gap is encoder fusion:
native compiles `Encode.encode (Encode.sequence (List.map f xs))` (and the length-prefixed form) into
one width computation, one buffer allocation and direct little/big-endian stores, so no encoder tree
exists at run time. The JVM profile turns fusion off (`bytesFusion.enabled: false`, a scope decision
of D3, never revisited), so every record allocates about 10 objects that the kernel then walks.
Measured: with the fused MLIR lowered through helper calls, 1,690 → 165-175 ms and 1,724 → 205-211 ms
(1.6x / 1.5x native); a direct lowering written by hand reaches 1.3x / 1.4x.

## Work

### 1. Kernel: `eco.kernel.elm.bytes.SpanBytes`

Beside `ElmBytes` (it needs the package-private array access). Static helpers over `(byte[] a, int
pos, value)` returning the new position:

- `alloc(int n)`: `new byte[n]`; a size above the JVM array limit fails with the kernel's
  `Encoder.checkedSize` message (natively the `i32` width is read as `u32`).
- `putU8`, `putU16LE/BE`, `putI16LE/BE`, `putU32LE/BE`, `putI32LE/BE`, `putF32LE/BE`, `putF64LE/BE`:
  truncation as native's `trunc`; F32 is `(float) d` (native `fptrunc`) stored by
  `Float.floatToRawIntBits` (NaN payload kept, as native's bitcast).
- Implementation: byte shifts or byte-array-view `VarHandle`s. R2 measured them equal; choose by a
  micro-benchmark and keep each helper tiny (inlinable). `VarHandle` is allowed in kernels (the
  closure rule only forbids `MethodHandle` callbacks; `io/Posix.java` already uses a `VarHandle`).
- `Encoder.writeAt(Object enc, byte[] a, int pos)`: today's `Encoder.write` starting at an offset,
  returning the end position (for `eco.bytes.encoder_write`, partial fusion).
- Register the new entry points wherever the kernel ABI census needs them.

### 2. eco-jvmc: types and the cursor-class pre-pass

- `!eco.span.cursor<bytes, u8>` maps to `SsaKind::I32` in `JvmTypes.cpp` (the write/read position).
  No rebase, no builder bits: nothing moves under a JVM reference.
- New pre-pass (`EcoToJvmBytes.cpp`, beside `EcoToJvmUncons.cpp`): a union-find over each function's
  cursor-typed values, following op results and `scf.while`/`scf.if` block arguments, results and
  yields, to the root `eco.span.alloc` or `eco.span.cursor`. Each root gets a hidden local holding
  its `byte[]` (and base offset for a source cursor). `eco.string.utf8_encode` and
  `eco.bytes.encoder_write` carry only a cursor; they find their array through this map. A cursor
  whose class cannot be resolved is an error (JVM_CGEN_003), never a guess.

### 3. eco-jvmc: op lowerings (encoder side)

| op | lowering |
|---|---|
| `eco.span.alloc` (bytes) | `SpanBytes.alloc(n)` into the hidden array local; result value `ElmBytes.wrap(a)` (Empty for 0, HEAP_071's JVM twin); cursor `iconst_0` |
| `eco.span.write` (u8) | `SpanBytes.putU8(a, pos, v)` |
| `eco.span.write_scalar` | `SpanBytes.put<W><E>(a, pos, v)` by width, signedness and `endian` attribute |
| `eco.span.cursor` (bytes, copy source) | hidden array + base offset from the `ElmBytes` (Empty → shared empty array); cursor 0 |
| `eco.span.length` (bytes) | `ElmBytes.width` (String `eco.span.length` keeps its phase-5 lowering) |
| `eco.span.copy` (bytes) | `System.arraycopy`; both result cursors are `cursor + count` |
| `eco.span.finish` | nothing (publication marker, SPAN_003) |
| `eco.string.utf8_width` | `Utf8.width(s)` |
| `eco.string.utf8_encode` | `Utf8.encodeInto(s, a, pos)` |
| `eco.bytes.encoder_width` | `Encoder.size(enc)` |
| `eco.bytes.encoder_write` | `Encoder.writeAt(enc, a, pos)` |

Lower `alloc`, `write`, `write_scalar`, `finish`, `utf8_width`, `utf8_encode` first (all the suite
needs), then the rest; the step is complete only when every op the encoder emitter
(`BytesFusion/Emit.elm`) can produce is lowered. `profileHintFor` stops naming
`bytesFusion.enabled` for these ops; decoder-side ops keep naming `bytesFusion.decode` (K1: decode
fusion stays off — unfused decoding is already 0.4-0.6x native).

### 4. eco-jvmc: list tag peepholes (K2)

- `eco.get_tag x` whose only uses compare it with `0xFFFD` (the Empty tag) lowers to
  `x == Empty.INSTANCE` (`if_acmp`), not `Rt.getTag`'s `instanceof` chain. Verify first, by reading
  `Rt.getTag`, `Structural.CONSTANT_TAG` and the shape tag assignment, that only `Empty.INSTANCE`
  reports `0xFFFD`; record the proof in the invariant row. 2,997 of 6,479 `Rt.getTag` sites in
  `bench.jar` are such tests; measured 7-10% on the fused encoders, about 5% on an unfused list walk.
- A `get_tag` of a value proven to be a list (`eco.get_tag` carries no type, so the proof is local: the
  value comes from `eco.project.list_tail`, or the same value feeds `eco.project.list_head`/`list_tail`
  in the case's cons arm; without a proof keep `Rt.getTag`) used in a list case lowers to
  `instanceof Cons`
  (R4 §B.3: about 15% on hand-written list walks, 103 vs 117-122 ms). It must stay correct when plan 04
  adds chunk views (a view is a `Cons`).

### 5. Fixtures and tests

- Lowering + dialect fixtures per op: each width, both endians, F32 NaN payload, a 0-byte encode
  giving Empty, `copy` from an `ElmBytes` slice with a non-zero offset, `encoder_write` of an opaque
  subtree after fixed writes, cursors through `scf.while` and `scf.if`, a function with two
  independent allocations (two cursor classes); a negative fixture for an unresolved cursor.
- A fixture for the K2 peephole (list walk) and one proving a non-list `get_tag` compare is untouched.
- Java self-test for `SpanBytes` against the kernel's unfused `Encoder` on random encoders
  (byte-identical output).

### 6. Flip and gates

Ask the profile owner to set `bytesFusion.enabled: true` (file and embedded `Config.jvmProfile`;
`bf=1` is already in the settings hash, so JVM artifacts get new cache keys and native ones do not
change). Then: regenerate the JVM corpus, fixtures, full E2E tier (the elm/bytes tests that fuse
natively now fuse on the JVM too), stress, kernel ABI, box census (expect equal or fewer boxes), and
the bytes benchmark rows.

## Done when

- bytes-frame and bytes-frame-prefixed at most 2.0x native steady (expected about 1.3-1.6x), the six
  fused workloads' self-checks pass, no other bytes row slower by more than 10% in an A/B (re-check
  base64, which moved in R2's run).
- Invariants: JVM_PROFILE_001 updated (encoder fusion on, decode off); new JVM row for the int cursor,
  the cursor-class rule and the hidden array local; new row for the K2 peephole.
- Master gates (plan 05) pass.

## As built (2026-12-14, agent P6-01)

**Kernel.** `jvm/kernel/src/eco/kernel/elm/bytes/SpanBytes.java`: `alloc(I)[B` (the width read as u32,
refused past the JVM limit by `Encoder.checkedSize`), `arrayOf(Object)[B` / `offsetOf(Object)I` (Empty: an
empty array, 0), `encoderWidth(Object)I` (`Encoder.checkedSize(Encoder.size)`, as `elm_encoder_size`),
`putU8([BIJ)I`, `put{U16,I16,U32,I32}{LE,BE}([BIJ)I`, `put{F32,F64}{LE,BE}([BID)I` (byte-array view
VarHandles over short/int/long views; f32 = `floatToRawIntBits((float) d)`, f64 =
`doubleToRawLongBits`). `Encoder.writeAt(Object,[BI)I` (public; `write` is `writeAt(root, buf, 0)`).
The new methods are eco-jvmc call targets, not kernel symbols, so the kernel ABI census is unchanged.
Self-test `jvm/test/eco/kernel/elm/bytes/SpanBytesTest.java`: 4,000 random encoders (172,837 bytes,
1,735 opaque sub-encoders through `writeAt` at an offset) byte-identical to the unfused `Bytes.encode`,
plus fixed native values (the f32 NaN payload, u32 truncation, f64 -0.1 BE).

**eco-jvmc.** `runtime/src/codegen/jvm/EcoToJvmSpan.cpp` (named for the family layer rather than
`EcoToJvmBytes.cpp`; a per-function analysis, not a module rewrite like `EcoToJvmUncons.cpp`):
`analyseCursors` (union-find through advancing ops, `eco.span.copy` per side, and `scf.while` /
`scf.for` / `scf.if` / `eco.case` / `eco.joinpoint`+`eco.jump`; one root per class; errors for no root,
two roots, or another family), `SpanRoot` hidden locals (`[B` array, int base for an `eco.span.cursor`),
and the lowering of `alloc`, `cursor`, bytes `length`, `write`, `write_scalar` (all six scalars, both
orders), `copy`, `finish`, `utf8_width`, `utf8_encode`, `encoder_width`, `encoder_write` (every op
`Emit.elm`'s encoder side can produce). A write through an `eco.span.cursor` class is refused.
`JvmTypes.cpp`: the bytes u8 cursor is `SsaKind::I32`, any other cursor stays unsupported.
`profileHintFor`: the decoder ops name `bytesFusion.decode=false`, other span/String span ops
`spanIntrinsics=false`; encoder ops name nothing (they are lowered).

**K2 peepholes** (`EcoToJvmHeap.cpp` `analyseTagTests`/`lowerTagTest`, JVM_CGEN_011 with the proofs):
a `get_tag` whose every use is `cmpi eq|ne` with 0xFFFD emits nothing and the compares are
`if_acmp` with `Empty.INSTANCE`; with 1 and the operand proven a list (an `eco.project.list_tail`
result, or projected by `list_head`/`list_tail`), `instanceof Cons`. Mixed uses keep `Rt.getTag`.
A `jvm.sink` projection feeding an elided tag with several compares loses its mark.
`ECO_JVM_TAG_PEEPHOLE=0` disables both (A/B switch).

**Fixtures.** `test/jvm/lowering/bytes-spans.mlir` (every width/order, u8 truncation, f32/f64 NaN
payloads, 0-byte → Empty, utf8 of a non-ASCII String and of "", copy of a shared-array slice at offset
10 and of Empty, opaque Utf8/U8/Bytes encoders after a fixed write, cursors through `scf.while` and
`scf.if`, two cursor classes; output = native `ecoc -emit=jit`), `list-tag-tests.mlir` (native output),
negatives `span-error-unresolved.mlir`, `span-error-two-roots.mlir`, `span-error-decode.mlir`;
`test/jvm/dialect/bytes-spans.mlir`, `list-tag-tests.mlir` (conversion CHECKs, incl. that a non-list
`get_tag` keeps `Rt.getTag`). Seven rows added to `test/jvm/fixtures-manifest.tsv` (kind D, own runner).

**Gates (current profile, fusion off; private eco-jvmc `d3bae427…`, private runtime jar `7a7e98f3…`).**
JVM E2E tier `--strings-check`: 1,910 pass / 3 fail / 6 skip; the 3 (eco-system `LiveHttpUpgradeGone`,
`ProcessRunDuration`, `WebSocketHeartbeat`, timing tests, load average about 30 at the time) pass when
rerun alone (3/3); BOXES 33/33. Stress 115/115. Self-tests 63/63. Lowering fixtures 40/40, dialect
31/31, MLIR fixtures 243/243 (+ self-test 4,220/4,220 checks; the 97 `b3-span` out rows still need the
decoder ops). Kernel ABI 77/77, 21 twin rows. Shape and array access guards OK.
Installed: eco-jvmc `5a15dfdd2de0663122dcfa8969485a9a`, eco-runtime.jar `3f9db0bf6cca0c9e7a1b444ce70d09d7`.

**Fusion on (shadow repo root whose `test/jvm/eco-jvm-profile.json` has `bytesFusion.enabled: true`,
private build dir).** The 14 suites that use elm/bytes (1,812 tests, e2e and stress rows) recompiled:
218 programs fuse 359 encoders (`span.alloc` 359, `write` 108, `write_scalar` 89, `copy`/`cursor` 99,
`utf8_width`/`encode` 138, `encoder_width`/`write` 56); on the JVM 1,812 pass / 0 fail / 6 skip with
`--strings-check` (0 records), BOXES 29/29 with counts identical to fusion off.

**Flip (2026-12-14, after the user approved the one-value edit of the `ConfigJvmProfileTest` copy).**
One step: `"enabled": true` in `test/jvm/eco-jvm-profile.json` and in the copy in
`compiler/tests/Compiler/ConfigJvmProfileTest.elm`, `ProfileSetting "bytesFusion.enabled" True` in
`Config.jvmProfile`; JVM_PROFILE_001 and `design_docs/jvm-backend/strings-bytes-lists.md §4` (§2 table, §3, §4h) updated.

**Bootstrap with fusion on** (shadow profile, `jvm-bootstrap.sh stage1 jar1 stage2 verify`, installed
eco-jvmc, under the heavy lock): the compiler fuses 8 encoders (`span.alloc` 8, `encoder_width`/`write`
8, `copy` 6, `write` 11, `write_scalar` 1, `utf8_*` 2) and the fixed point holds: M1 == M2
(14,627,678 bytes), jar1 == jar2 (33,811,211 bytes); J1 10:01 wall / 11.2 GB, J2 1:14 / 10.5 GB.
`stage2jar` was not run: jar1 would force its embedded profile (fusion off), so jar3 cannot equal jar1
until the flip.

**Benchmarks** (run-rows.sh protocol, 3 processes, against
the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history); JVM steady medians).
Fused bench jar = Bench.elm compiled with the fusion-on profile through the baseline guida.js, lowered
by the new eco-jvmc (the six encoders of R2 fuse). Clean rerun (load.log max 1.55):

| row | baseline JVM | fused JVM | baseline native | fused / native |
|---|---:|---:|---:|---:|
| bytes-frame | 1,698 | 135 | 107 | 1.26x (1.31x vs this session's native 103) |
| bytes-frame-prefixed | 1,743 | 186 | 138 | 1.35x |
| base64 | 113 | 108 | 128 | 0.84x (0.96x of baseline: no regression) |
| sort | 143 | 146 | 121 | 1.21x (1.02x of baseline) |

First fused run (start load 1.65, 5-min load 4.6, so indicative): utf8-bytes 68 (1.00x of baseline),
adler32 50 (0.98x), bytes-dynamic 39 (0.67x), bytes-static 72 (1.00x), binary-format 75,
decoded-snapshot 61, bytes-f32-rows 61, bytes-u8-rows 62 (not in the baseline rows; within 3% of the
unfused new-tools run). K2 alone (unfused, new tools, load max 2.67): list-walk-map 144 → 109 (0.76x),
list-walk-take 135 → 104 (0.77x), nqueens 178 → 154 (0.87x), bytes-dynamic 58 → 37, bytes-frame
1,698 → 1,562 (0.92x); list-length, sudoku unchanged; sort 143 → 147 (1.03x, inside its spread).
VarHandle vs byte shifts (fused jar, shifted SpanBytes first on the classpath, 3 alternating pairs):
bytes-frame 136/136/136 vs 146/145/146 ms, prefixed 189/189/185 vs 190/189/191: VarHandles kept.

**Post-flip gates** (Stage 1 guida.js rebuilt `cf41e65e…` → `18bf29bc…`; installed eco-jvmc `e1e6d903…`,
then `a5ce31b4…` (plan 04 S1) from 15:23; runtime jar `d920827b…`; every E2E, stress, self-test, fixture
and bootstrap run under the heavy lock):
- Config elm tests (all `Config*Test`, incl. ConfigJvmProfileTest and ConfigCompilerSwitchesTest) 72/72;
  `jar-output.test.js` 9/9.
- Corpus regenerated (`jvm-compile-corpus.sh e2e`, `stress`): 1,684 ok + 229 COMPILE-ERROR, 115 stress.
- E2E tier `--strings-check --box-census`: 1,912 pass / 1 fail / 6 skip; the failure,
  `eco-system/LiveHttpUpgradeGoneTest` (the known timing flake, load about 13 while a bootstrap step ran
  outside the lock), passes alone. String check 0 records; BOXES 33/33; box census 8,232 boxes
  (Int 2,971 / Float 2,632 / Char 2,629), identical to the pre-flip census of the same tree (P6-04C S1 run).
- Stress 115/115 (`--strings-check`, 0 records). Self-tests 65/65. MLIR fixtures 243/243.
- jvm-bootstrap `all` (incl. stage2jar): M1 == M2, jar2 == jar3, but jar1 != jar2 in the first run. Cause:
  an input change, not non-determinism: the installed eco-jvmc was replaced (plan 04 S1, `e1e6d903` →
  `a5ce31b4`, 15:23) between J1b (15:14) and J2. Lowering M1 twice with each binary gives
  `7751dfe2…` (= the failed jar1) twice with `e1e6d903` and `b45fb675…` (= jar2 = jar3) twice with
  `a5ce31b4`; the class diff is exactly `getfield Cons.tail` → `invokevirtual Cons.tail()` (220 sites in
  P0). `jar1 verify` with a snapshot of `a5ce31b4`: jar1 == jar2 == jar3 (33,821,224 bytes), and the
  JVM-hosted `make --output=.jar` == jar1.
