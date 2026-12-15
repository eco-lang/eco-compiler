---
status: partial
updated: 2026-12-13
remaining: "user decisions on the append hash rule's affix-benchmark cost and the Kv_getHelp typed-equality fallback"
---

# JVM phase 5 — master plan: strings, hashing, templates, equality

Phase 4 left the JVM-hosted compiler about 4.5x slower than native on a cold self-compile (285 s
against 63 s). The profile (`design_docs/jvm-backend/strings-bytes-lists.md §1.1`) puts about 70%
of that in the lexer copying strings, and the rest in generic hashing, structural equality and
closure calls inside kernel loops. This phase removes those causes.

Research: `design_docs/jvm-backend/README.md §7` — RA native strings, RB JVM string census and
measurements, RC hashing, RD spans, templates and equality.

## What the user asked for

1. UTF-8 byte-array strings with slices and ropes; the UTF-8 form only for ASCII text, as native.
2. `String.uncons (String.dropLeft i str)` in constant time.
3. Hash intrinsics on, hashes computed efficiently.
4. Array templates and string folds expanded at the call site into direct typed loops, as phase 3
   did for lists (not the native span sequences).
5. Structural equality and compare split into a small inlinable fast path.

## Targets

| Id | Target | Baseline |
|---|---|---|
| T-LEX | The lexer step `uncons (dropLeft i s)` costs under 10 ns and allocates at most one small object, whatever the string length | 13,600 ns and 200 KB at 200 KB of source |
| T-SELF | Cold JVM self-compile (J2 command) at most 110 s; stretch 80 s | 285 s |
| T-ALLOC | Self-compile allocation at most 200 GB | 2,756 GB |
| T-STR | No Elm value is a `java.lang.String`: the full E2E tier passes with the string check on | all are |
| T-GATES | Every phase-4 gate still passes: E2E 1,913 / 6 skip, stress 115, fixtures, self-tests, kernel ABI, box census inside the allow-list, forbid mode, jar driver, bootstrap fixed point, native `elm-tests` and `full` | phase-4 report §6 |
| T-BUDGET | `--version` at most 250 ms, hello-world at most 70 ms, compiler jar at most 36 MB | 210 ms, 50 ms, 33.2 MB |
| T-EXACT | Program output byte-identical to native for every E2E test (already the gate), including Debug output of strings, hash-order folds and lone surrogates | |

## Decisions

Phase 1–4 decisions (D, E, F, G) hold unless one is changed here.

- **H1 String classes.** `eco.runtime.EStr`: one final class holding either a `byte[]` (every byte
  below 0x80, one byte per UTF-16 unit) or a `char[]` (UTF-16), with offset, length and a cached
  hash. `eco.runtime.ERope`: left, right, length, height, cached flat copy, cached hash.
  `EStrs` holds the static operations and `EStrBuilder` the builder. No class hierarchy and no
  virtual dispatch on form (RB: a sealed hierarchy stops inlining at 17–25 ns a step). Every hot
  accessor tests `instanceof EStr` first and keeps the rope path out of line; hot methods stay
  under 325 bytecode bytes and accessors under 35. `byte[]`, not `ByteBuffer` or `MemorySegment`
  (RB: no faster, larger views). `char[]` for the wide form (RB: fastest, no VarHandle).
  This replaces D4's "Elm String is `java.lang.String`".
- **H2 Empty.** `""` stays `Empty.INSTANCE`; an `EStr` or `ERope` always has length at least 1.
- **H3 Semantics are native's** (RA): positions are UTF-16 units; a Char is a code point, a lone
  surrogate is a Char of its own value; ordering by unsigned units; the form is not canonical, so
  equality, ordering and hashing ignore it. ASCII results are narrowed to the byte form where
  native narrows them.
- **H4 Thresholds.** A slice of at most 128 units is copied, a longer one shares its parent's
  array; the rest of `uncons` always shares. `++` copies when the result has at most 1,024 units
  and otherwise makes a rope node (RB: copying is quadratic, leaf merging costs more than it
  saves). A slice of a slice points at the root array. A rope is flattened once, on first indexed
  read by a reader that needs a flat string, and the copy is cached in the node. No operation
  recurses in proportion to rope depth or length. Slices pin their parent, as native.
- **H5 Hash.** The string hash is native's: CRC32C over the units as little-endian byte pairs,
  finished as native finishes it, equal for every form. It is cached in the `EStr`/`ERope` (0 means
  not computed).
- **H6 Literals.** One `private static final` field per distinct literal per generated class, set
  in the class initialiser through `EStrs.lit(String)`; use sites are `getstatic`. Initialisers are
  split so no method passes 64 KB. `""` stays `Empty.INSTANCE`. No `invokedynamic`.
- **H7 Edges.** `Rt.str(Object) → java.lang.String` and `Rt.fromJavaString(String) → Object` stay
  as the conversion pair for kernels that hand text to JDK APIs (regex, number parsing, file
  paths, process, HTTP). Text entering from bytes (files, HTTP, ports, `Bytes.Decode.string`) is
  built straight from the bytes: ASCII to the byte form without a `java.lang.String` in between.
  `EStr` implements `CharSequence` with content `equals`/`hashCode` so kernels may keep Java maps.
- **H8 Migration order**, the tree compiling and the E2E tier passing after each step:
  1. the classes and their self-tests;
  2. every consumer accepts both representations (the 45 direct `instanceof`/cast/switch sites go
     through helpers; equality, compare, hash and printing agree across representations);
  3. the flip: `Rt.fromJavaString` and `eco-jvmc` literals produce `EStr`, and a check mode
     (`-Deco.strings.check=true`) fails on any `java.lang.String` used as an Elm value;
  4. the hot kernels work on `EStr` directly (no round trip), then acceptance of
     `java.lang.String` is removed and the tests are updated.
- **H9 Uncons fusion.** A pass of our own in `eco-jvmc`, run on eco ops before
  `convert-eco-to-jvm`. An `Elm_Kernel_String_uncons` call used only by tag tests and projections
  of the Char and the rest becomes `Elm_Kernel_String_unconsChar(s) → i32` (-1 when empty) and, if
  the rest is used, `Elm_Kernel_String_unconsRest(s)`. When the argument is a call to elm/core's
  `dropLeft` specialisation with no other use, the pair becomes
  `Elm_Kernel_String_charFrom(n, s) → i32` and `Elm_Kernel_String_restFrom(n, s)`. `dropLeft` is
  recognised by its body shape, not its name. Native's `EcoUnconsFusion` is not changed in
  behaviour. Environment switch `ECO_UNCONS_FUSION=0` turns the pass off, as native.
- **H10 Hash intrinsics.** `hashIntrinsic` and `hashedSpine` go on in the JVM profile. `eco.hash`,
  `eco.hash.mix`, `eco.hash.finish`, `eco.hash.walk`, `eco.hashed.value`, `eco.hashed.view` and
  `hash_slot` constructors lower to small typed static helpers (RC's list). The hash slot is an
  `int` field on a generated `<Layout>$H` subclass, made only for layouts built with `hash_slot`
  (RC option B); the layout classes lose `final` only where a subclass exists. Only a top-level
  hash may return a slot; the walker never trusts a nested slot (as native). Every path must equal
  `ValueHash`, which must equal native. `ValueHash`'s pattern switches (which compile to
  `invokedynamic`) are replaced by `instanceof` chains with split methods.
- **H11 Array templates.** `arrayTemplates` goes on. The five `eco.array.*` callback ops with a
  known callee become a loop at the call site over the typed array with `invokestatic` on the
  callee, following the phase-3 list recipe (RD §3). Without a callee the op is one call to the
  existing kernel or twin. The shared empty array never meets a typed cast. Callback order is
  native's (SPAN_014).
- **H12 String templates.** A new compiler switch `stringTemplates` emits the string callback ops
  (`eco.string.foldl/foldr/any/all/map/filter`, `eco.parser.is_sub_char`) without the native span
  sequences; on in the JVM profile, and implied by `spanIntrinsics` so the default configuration's
  output does not change by a byte. They lower as H11, walking code points of an `EStr`.
  `spanIntrinsics` stays off on the JVM: the span sequences encode native's heap forms and the
  kernels they replace are already small typed methods.
- **H13 String append.** With spans off the compiler emits `eco.string.append` for String `++`
  where it now falls back to `Elm_Kernel_Utils_append` (4,330 sites in the compiler).
- **H14 Equality.** Stage 1: `Structural.equal` gets an entry under 325 bytes that settles
  identity, strings, different classes and different tags without allocating, and separate loops
  for records and customs (RD: one generic slot loop goes megamorphic and is slower). The work
  list is allocated only when a nested structure needs it. `Structural.cmp` gets the same split.
  Stage 2, only if stage 1 leaves more than 2 s of the self-compile in `Structural`: the compiler
  records the type on `eco.value.eq` behind a profile switch and `eco-jvmc` generates one equality
  method per type.
- **H15 Native neutrality.** Every compiler change leaves the default configuration's MLIR and
  settings hash unchanged; native `elm-tests` and `full` run at the end.
- **H16 Profile flips are atomic.** `test/jvm/eco-jvm-profile.json`, `Config.jvmProfile`,
  `ConfigJvmProfileTest`, `jar-output.test.js`, `jvm_corpus.py` and JVM_PROFILE_001 change in one
  step, by the compiler owner, only after the lowering for that switch passes its fixtures.

## Sub-plans

| # | Plan | Lane |
|---|---|---|
| 01 | [String library](jvm-phase5-01-string-library.md) | Java |
| 02 | [Dual acceptance and the flip](jvm-phase5-02-string-flip.md) | Java + C++ |
| 03 | [Kernels on EStr](jvm-phase5-03-string-kernels.md) | Java ×3 |
| 04 | [Uncons fusion](jvm-phase5-04-uncons-fusion.md) | C++ |
| 05 | [Compiler switches](jvm-phase5-05-compiler-switches.md) | Elm |
| 06 | [Hash intrinsics](jvm-phase5-06-hash-intrinsics.md) | C++ + Java |
| 07 | [Array templates](jvm-phase5-07-array-templates.md) | C++ + Java |
| 08 | [String templates](jvm-phase5-08-string-templates.md) | C++ |
| 09 | [Equality and compare](jvm-phase5-09-equality.md) | Java (+ Elm, C++ for stage 2) |
| 10 | [Gates and measurement](jvm-phase5-10-gates-and-measure.md) | one agent |
| 11 | [Close-out](jvm-phase5-11-close-out.md) | one agent |

## Order

- **Wave 1 (parallel):** 01; 05 (switches added, profile untouched); 09 stage 1; C++ lane starts
  with 06 then 07.
- **Wave 2:** 02 (needs 01; its C++ part follows 07 in the C++ lane); then 03 in three parallel
  module groups; C++ lane continues 04, 08 (both need 02).
- **Wave 3:** 10, then 09 stage 2 if its criterion is met, then 11.

## Orchestration

Fable plans, reviews and decides; Opus agents implement. Shared rules: `/tmp/jvm5/COMMON.md`.

- One owner per file. `runtime/src/codegen/jvm/**` and the tools built from it have one owner at
  a time (the C++ lane is sequential).
- `compiler/src/**` and the profile files have one owner (plan 05), who also performs every
  profile flip (H16) on request from the lane whose lowering is ready.
- cmake under `flock /tmp/jvm/cmake.lock`; heavy jobs under `flock /tmp/jvm2/heavy.lock`, never
  beside native `full`.
- No shared binary is installed before the full E2E tier passes with it.
- Tests are never edited to pass. Test files that pass Java literals as Elm strings (42 files)
  change only their construction of inputs, through one test helper.

## As built (2026-12-13)

Results and numbers: `design_docs/jvm-backend/README.md §6.5` (the first run and the final re-gate run).
Contracts: `design_docs/jvm-backend/strings-bytes-lists.md §1`, `design_docs/jvm-backend/values-and-shapes.md §2` (phase 5 amendment), `design_docs/jvm-backend/strings-bytes-lists.md §4` §4d-§4g.
Invariants: JVM_STR_001 to JVM_STR_009, JVM_HASH_001, JVM_HASH_002, JVM_ARRAY_001, JVM_EQ_001, JVM_EQ_002,
JVM_PROFILE_002, and corrections to JVM_REP_002, JVM_REP_004, JVM_SHAPE_003, JVM_SHAPE_005, JVM_KERN_004 and
JVM_PROFILE_001.

**Targets.** All seven are met on the final run: T-LEX (the fused `charFrom` 0.29 ns and 0 bytes; the lexer
step allocates nothing in the self-compile), T-SELF (74.2 s cold, median of three, against 285 s; the 80 s
stretch is met too; native 63.5 s), T-ALLOC (about 106 GiB against 2,756), T-STR (0 String records on the
e2e and stress tiers), T-GATES, T-BUDGET (`--version` 220 ms, hello-world 53 ms, compiler jar 33.83 MB) and
T-EXACT.

**Where the result differs from the decisions.**

- H1, H2: as decided. `StrCheck` holds the check mode; `StringLoops` was added for the template loops.
- H4: as decided, plus a slice of a rope that descends into one child without flattening, and the
  `join`/`concat` limit of 131,072 units (native `string_flatten_limit`) beside `++`'s 1,024.
- H5: as decided, and extended in the final round: rope hashes are composed from their parts and cached,
  `EStrs.equal` decides two Strings with differing cached hashes as unequal, and `++`, `join` and `concat`
  give their result a hash at build under native's policy 4, hashing a long unhashed part where native
  would copy. That append hash rule costs about 0.8 s of the self-compile and makes the
  `string-search-affix-*` benchmarks 2 to 4 times slower (report §9.1).
- H6: the fields are `private static final` only when the class initialiser fits in 60,000 bytes;
  above that they are `private static`, set by `$lits<j>` helpers.
- H9: the pass also matches a tag test against 0xFFFD (`Empty`, which is `Nothing` under the profile).
- H10: only constructor layouts get `$H` subclasses (records never do). The runtime's fixed constructor
  classes `Custom<RLE>` lost `final` for every layout, not only where a subclass exists, because the
  runtime cannot know which layouts a program slots; generated constructor classes stay final unless
  slotted. A slot is filled from one walk of the top-level object, not by an explicit-stack fill of
  nested slots.
- H12: `spanIntrinsics` stays off in the profile, as decided; the template operations are what the JVM
  lowers instead.
- H14: stage 2 was built (`valueEqTypes` on), because stage 1 left about 6.7 s in `Structural`. Typed
  equality moved about a quarter of the structural-equality time into `Eq.eq$<id>` methods (9.33% to 7.13%
  of the self-compile, report §3.2).

**Not done or open.**

- The short String compare fast path (`EStrs.compare`, `SHORT_RUN` = 12) was a regression (about 60% slower
  on 8-unit keys, the cause of `dc-sortby-string`'s 1.21x). Repaired after the re-gate: the scalar loop
  now covers only runs under 8 bytes or 4 chars (`design_docs/jvm-backend/strings-bytes-lists.md §4` §11).
- The append hash rule's cost on the affix benchmarks awaits a decision (report §10.2).
- Typed equality does not cover recursive types, type variables, builtin Dict/Set/Array or reserved-tag
  types; the hottest remaining key type is `Hashed MonoType`, and one `Data.HashMap` `Kv_getHelp`
  specialisation (`P73.Kv_getHelp_$_38427`, about 1.8 s) still calls `Rt.valueEq` for a reason not
  investigated (report §9.3).
- Out of scope, from the benchmark report's gap list: bytes encoder fusion, an `Array.get` intrinsic, list
  span kernels, boxing in scalar loops, memory (peak RSS 10.3 GB against native 7.4 GB) and start-up (no
  AOT cache or CDS archive).
