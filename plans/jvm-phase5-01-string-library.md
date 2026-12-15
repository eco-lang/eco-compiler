---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 01: string library

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H1–H5, H7). Research: RA (the
specification; its "what a faithful Java port must reproduce" list), RB (design and measurements).

## Work

New files only, under `jvm/runtime/src/eco/runtime/`: `EStr`, `ERope`, `EStrs`, `EStrBuilder`;
self-tests under `jvm/test/runtime/`. Nothing else in the tree changes.

1. `EStr` (final, implements `CharSequence`): byte form or char form, offset, length, cached
   hash. `ERope` (final): left, right, length, height (cap 63 as native, then flatten), cached
   flat, cached hash.
2. `EStrs` static API, all taking and returning `Object` Elm strings (`Empty.INSTANCE`, `EStr`,
   `ERope`), the equivalent of native's accessor list (RA §10):
   - construction: `lit(String)`, `fromJava(String)`, `fromAscii(byte[],off,len)`,
     `fromUtf8(byte[],off,len)` (lenient, as `allocStringFromUTF8`), strict UTF-8 for
     `Bytes.Decode.string`, `fromUnits(char[],off,len)` with narrowing, `fromCodePoint(int)`;
   - reading: `length`, `unitAt`, `codePointAt`, `isAscii`, `flat(Object) → EStr`, `toJava`,
     `utf8Length`, `writeUtf8` (lone surrogates as native), segment iteration without recursion;
   - operations: `slice` (H4), `append` (H4), `concat`/`join` of many, `unconsChar`, `unconsRest`,
     `charFrom(n, s)`, `restFrom(n, s)`, `equal`, `compare` (unsigned units, prefix first),
     `hashRaw`/`hash` (H5, bit-exact with `ValueHash`'s current string hash), `startsWith`,
     `endsWith`, `indexOf`;
   - `EStrBuilder`: append unit, code point, string; narrows to the byte form when all ASCII.
3. Self-tests: every operation against `java.lang.String` as the oracle on random inputs covering
   all forms (byte, char, slices of each, ropes mixing widths, deep ropes of 100,000 appends,
   lone surrogates, astral pairs cut by slices); hash equals `ValueHash` on the same text in every
   form; no `StackOverflowError` on a 1,000,000-leaf rope; `javap -c` sizes of the hot accessors
   recorded.
4. Micro-benchmark (kept under `jvm/tools/` or the research method dir): the RB table re-run on
   the real classes; T-LEX must hold in the mixed-profile case.

## Done when

Self-tests pass, the tree compiles warning-free with the new files in, and the benchmark table is
in the report.

## As built (2026-12-13)

Built as planned in `jvm/runtime/src/eco/runtime/`: `EStr`, `ERope`, `EStrs`, `EStrBuilder`, with
self-tests `jvm/test/runtime/EStrsTest.java` and `jvm/test/eco/runtime/EStrOracleTest.java` (every
operation against `java.lang.String` over all forms, a rope of 1,000,000 leaves). The benchmark is the RB
`EStrBench` re-run on the real classes (`design_docs/jvm-backend/strings-bytes-lists.md §1.1`);
T-LEX holds (report §4.1).

Differs from the plan:

- `EStrs` grew beyond the listed API during plans 02, 03 and the final round: `concat`/`join` with
  native's flatten limit and balanced ropes, `joinArray`/`concatArray`, `equalsJava`, `Segments`, a
  vectorisable `indexOf`, composed and cached rope hashes, hash-based inequality, and native's append hash
  rule (`design_docs/jvm-backend/strings-bytes-lists.md §1` §4).
- The hash is checked against the JDK's `java.util.zip.CRC32C` over the units' byte pairs, not only
  against `ValueHash`.

Not done or open:

- Readers that need indexed access to a rope (equality, ordering, `uncons`) flatten it once and cache the
  copy, as H4 decided; they do not walk two Strings' segments side by side.
- `fromUtf8Strict` always copies all-ASCII input (native may view the Bytes).
- The short compare fast path added in the final round (`SHORT_RUN`) was a regression; it is now
  narrowed to the JDK's own cut-offs (scalar loop under 8 bytes or 4 chars; `design_docs/jvm-backend/strings-bytes-lists.md §4` §11).
