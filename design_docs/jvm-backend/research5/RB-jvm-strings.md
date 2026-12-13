# RB: JVM Strings: census of `java.lang.String` uses, and measurements for the replacement

Research report, phase 5 (2026-12-13). Read-only for the tree: nothing under `/work` changed except this
file and `RB-method/`. Paths are relative to `/work`. "Our class" means the planned byte-array String.

Inputs: `build/jvm/eco-runtime.jar` (built 2026-12-13 06:01), the M1 compiler MLIR
`build/compiler/build-jvm/bin/eco-compiler-jvm.mlir` (text dump via `ecoc --emit=mlir`) and its jar
`eco-compiler.jar` (06:11). JDK 27.0.1.1 (Temurin), 12 cores, otherwise idle machine. **Compact object
headers are on by default in this JDK** (`UseCompactObjectHeaders=true`, 8-byte headers), which matters
for every object size below.

## Summary

- **No kernel descriptor changes.** Elm Strings already cross every kernel and runtime boundary as
  `Object` (D4). Of 606 kernel entry methods, none has `java.lang.String` in its descriptor (`Str.*` are
  helpers, not bindings), so the ABI checker, the twin table and `eco-jvmc`'s call lowering are unaffected.
- **Generated code never looks inside a String.** The compiler jar's 146 `P*` classes have 0
  `checkcast`/`instanceof java/lang/String` and 0 calls on `java/lang/String`. They `ldc` 17,487 literals
  and call `Rt.stringEq` (1,220 sites), `stringFromInt` (915), `stringCmpOrder` (289), `stringCmp3`
  (276), `stringLength` (92) and `stringFromFloat` (6). In `eco-jvmc`, String knowledge sits at 7 sites.
- **Java side.** 50 source files hold the 252 direct sites (casts, `instanceof`, conversion helpers).
  Bytecode closure: 123 kernel entries touch Elm Strings directly or through same-class helpers. Counting
  helpers in other kernel classes, it is 153 entries, and 393 helper methods plus 55 runtime methods.
- **Measured.** A slice-sharing byte-array String turns the lexer pattern `uncons (dropLeft i s)` over
  200 KB from **13,600 ns/op to 2.2-5.7 ns/op**. The design that stays fast when profiles are polluted
  is one final flat class, a separate final rope class, and kernels whose fast path is
  `if (s instanceof EStr a)` with an out-of-line slow path. A sealed hierarchy (design b) collapses to
  **16-18 ns** once a call site sees three subclasses. Small-key equality and compare are about 1-2 ns
  slower than `java.lang.String` (an intrinsic). The two hashes are faster than today.
- **Recommendation.** Use `eco.runtime.EStr`: final, `byte[] a` (ASCII) **or** `char[] w` (wide), plus
  `off` and `len`, 24 bytes. Add `eco.runtime.ERope` and keep `Empty.INSTANCE` for `""`. Give each
  class one `static final` field per literal, initialised eagerly in `<clinit>`. Migrate in four stages
  behind `Rt.str`/`Rt.fromJavaString`, and flip the producers and `eco-jvmc` together.

---

## A. Census

### A1. Java (`jvm/runtime/src`, `jvm/kernel/src`: 490 files)

Method: `javap -c -p` over every class in `eco-runtime.jar`, parsed by `RB-method/census_bc.py`. A method
**touches Elm Strings** when its body has one of these:

- `checkcast java/lang/String`;
- `instanceof java/lang/String`;
- a call to a boundary helper (`Rt.str`, `Rt.fromJavaString`, `Rt.string*`, `Str.in`/`Str.out`,
  `HttpText.*`);
- a `java.lang.String` (an `ldc` or a String-returning call) that flows straight into `areturn` from an
  `Object`-returning method, or into `aastore`. This last test is a heuristic.

Touching propagates through calls inside the same class (intra), or through any `eco.kernel.*` method
(transitive). Pattern `switch` cases (`case String s`) compile to `invokedynamic typeSwitch`, so the
source was grepped for them as well. Outputs:

- `RB-method/bc-methods.tsv`: 715 methods with their seed counts.
- `RB-method/bc-modules.tsv`: per class.
- `RB-method/src-sites.tsv`: 252 source lines in 50 files, one row each.

**Direct source sites** (`src-sites.tsv`):

| pattern | lines |
|---|---|
| `Rt.str(` (Object → Java text) | 91 |
| `Rt.fromJavaString(` (Java text → value) | 56 |
| `Str.in(` / `Str.out(` (elm kernels' aliases) | 58 |
| `instanceof String` | 24 |
| `(String)` cast | 16 |
| `case String s ->` (pattern switch) | 4 (Printer 519, Structural 80/194, ValueHash 271) |
| `Rt.string*` calls | 3 |

There are also 222 `Empty.INSTANCE` lines in 66 files. They cannot be told apart from list, unit or
`Nothing` uses mechanically. The `""` cases are the ones next to a conversion (`Rt.java:299,304`,
`Str.java:33`, `JsonParser.java:58,264`, `HttpText.java:31,103`, `Flags.java:393`, `HttpServer.java:310`,
`SocketKernels.java:445`), plus `Structural.java:188,393,396`, which handle the "Empty equals a
zero-length String" rule.

The 14 bytecode string `switch`es (Signals, H2Session, TypeTable, TlsTransport, TlsConfig, Terminal,
System, Pem, Http2Protocol, FsOps, CurlUrl, ContentDecoder) all switch on Java-side text (option names,
method names, header names) after conversion, so they stay as they are.

**Kernel entries per module** (public static methods of `eco.kernel.elm.*` / `eco.kernel.eco.*`; the
columns count entries that touch Strings directly or intra-class, and transitively through kernel helpers):

| module | entries | touch | transitive | | module | entries | touch | transitive |
|---|---|---|---|---|---|---|---|---|
| elm String | 37 | **37** | 37 | | eco FileSystem | 37 | **23** | 23 |
| elm Parser | 7 | **7** | 7 | | eco Managers | 9 | 8 | 8 |
| elm Debug | 10 | 8 | 8 | | eco Socket | 17 | 0 | 8 |
| elm VirtualDom | 19 | 5 | 6 | | eco Dynamic | 30 | 6 | 6 |
| elm Regex | 7 | 5 | 5 | | eco WebSocket | 11 | 0 | 5 |
| elm Json | 44 | 1 | 5 | | eco Crash | 4 | 4 | 4 |
| elm Bytes | 26 | 0 | 3 (Utf8) | | eco HttpServer | 6 | 3 | 3 |
| elm Platform | 13 | 2 | 3 | | eco Hash | 2 | 2 | 2 |
| elm Url | 2 | 2 | 2 | | eco FNV, Stream, Tls | 12, 28, 3 | 0 | 2 each |
| elm Utils | 30 | 1 | 1 | | eco Dom, NativeDriver, System, Terminal, ValueHash | 3-6 | 1 each | 1 each |
| elm Char, Basics, List, JsArray, Bitwise, Browser, Time, File, Http, Scheduler, Debugger, Process | 6-52 | 0 | 0 | | eco ChildProcess, JsonAuto | 1, 3 | 0 | 1 each |

Totals: **606 entries, 123 touching, 153 transitively.**

Char kernels take and return `int` (a code point) and never see a String.

**Helper and I/O packages** (methods that touch Elm Strings, and the `java.lang.String` or
`StringBuilder` calls inside those packages):

| package | methods | JDK String calls | nature |
|---|---|---|---|
| `eco.kernel.elm.json` | 20 | 133 | JSON parse/print; **JSON Values hold Elm Strings directly** (`JsonValue.java:143`, `JsonParser.java:58,264`) |
| `eco.kernel.elm.html` | 25 | 117 | `HtmlWriter`/`JsonRead`: 17 casts, 3 instanceof |
| `eco.kernel.elm.http`, `io.http`, `io.httpclient` | 14+15+15 | 34+287+503 | I/O edge (header/URL text) |
| `eco.kernel.elm.regex` | 10 | 26 | own engine (`Engine.search(Program, java.lang.String)`); convert at the edge or port to unit reads |
| `eco.kernel.elm.bytes` | 2 | 7 | `Utf8.java:29,65` encode/decode Strings |
| `eco.kernel.io.*` (fs, net, ws, stream, proc, Errno, Signals) | 26+5+46+50+30+6 | ~570 | I/O edges: paths, addresses, messages; convert at the edge |
| `eco.kernel.platform` (Ports, PortJson, Flags, Effects) | 44 | 244 | ports/flags JSON (`PortJson.java:873,994-999,1071,1169`, `Flags.java:303,392-398,566`) |
| `eco.kernel.eco.dynamic` | 24 | 65 | Dynamic/Json.Auto mapping |

**Runtime internals** (`eco.runtime`, 55 methods flagged; the real ones):

- `Rt.str`, `fromJavaString`, `stringAppend`, `stringLength`, `stringEq`, `stringCmp3`,
  `stringCmpOrder`, `stringFromInt`, `stringFromFloat` (`Rt.java:298-349`), and `Rt.crash`
  (`msg instanceof String`, `Rt.java:383`).
- `Structural.heapTag`, `shallowEqual` and `cmp` (`Structural.java:80, 188-195, 393-398`): String cases
  and the Empty/zero-length rule.
- `Printer.untyped` and `printLabel` (`Printer.java:447,519`). Printer *returns* `java.lang.String`
  (`dbgText`, `toStringTyped*`), which the Debug kernels wrap.
- `ValueHash` (`kernel/eco/ValueHash.java:165-185,229,271`): a String hashes as **CRC32C over its
  UTF-16LE bytes** (`stringRaw`), with `nonZero(fmix32(raw ^ len))`.
- `Hash.string64`/`stringWithSeed` (`kernel/eco/Hash.java:21-47`): **FNV-1a 64 over the UTF-16 units**
  from `0xcbf29ce484222325 ^ seed`, and the 2^26 narrow hash. Both are bit-exact contracts that the
  compiler keys on.
- `Shapes`, `TypeTable` and `Closure.hashCode` are flagged only because they handle shape keys and
  type-table text. They do not handle Elm values.
- `ListOps`, `JsArrays` and `DebugOutput` do not touch Strings.

**Heavy string modules**:

- `elm/core String`: 37 entries, 51 conversions, 675 lines, every entry.
- `Parser`: 7 entries, all of them; `text()` + `charAt`.
- Json, Regex and Url.
- `eco FileSystem`: 23 entries, but only to convert paths.
- Bytes: only `Utf8` encode/decode.

Char does no String work.

Not caught by any grep: kernels that pass an Elm String through untouched (`Json.wrap`'s
`case null, default -> value`) are correct with any class. **Producers** that return a fresh
`java.lang.String` as an Elm value without `Str.out`/`Rt.fromJavaString` (e.g. `String.cons` returns
`sb.toString()`, `Rt.stringFromInt` returns `Long.toString(v)`) are flagged only heuristically (the
`jsret` column, 727 hits, many of them exception text). The migration below therefore relies on a
runtime guard, not on the census, to find the last ones.

### A2. C++ lowering (`runtime/src/codegen/jvm`)

`grep java/lang/String` gives 19 lines. With the other String-aware sites:

| site | what |
|---|---|
| `JvmTypes.h:55` | `rt::String = "java/lang/String"` |
| `EcoToJvmHeap.cpp:150-162` | `eco.string_literal`: `""` → `getstatic Empty.INSTANCE` (D4); else `ldc` (`CodeBuilder::ldcString`), a literal over 65,535 bytes is split and joined with `invokevirtual java/lang/String.concat` |
| `EcoToJvmFunction.cpp:206-209` | `isRemat`: every representable string literal is `jvm.remat` (re-emitted at each use, so no local holds it) |
| `EcoToJvmFunction.h:222` | `stringLiteralText`: UTF-8 text of a literal |
| `EcoToJvmFunction.cpp:665-680` | **case on String**: per pattern `push scrut; ldc pat; invokestatic Rt.stringEq; ifne` (a linear chain) |
| `EcoToJvmHeap.cpp:446-455` | `eco.span.length` (string family only) → `Rt.stringLength(Object)J` |
| `EcoToJvmHeap.cpp:473-478` | `eco.string.{append,from_int,from_float,cmp_order,cmp3,eq}` → `Rt.string*`, all `Object`-typed |
| `EcoToJvmScalar.cpp:260` | `eco.hash` kind `string` → `ValueHash.hash(Object)J` |
| `EcoToJvmFunction.cpp:169-185` | rejects `eco.string.shape/width/rest_view/flat/utf8*` and span ops (profile `spanIntrinsics=false`). This is where a JVM `EcoUnconsFusion` would come in |
| `JvmSsaBuilder.cpp:160-162`, `dialect/JvmDialect.td:114-115`, `JvmOps.cpp:300`, `JvmEmitter.cpp:157`, `JvmStackify.cpp:39` | the `jvm.ldc_string` op and its `!jvm.ref<"java/lang/String">` result type (generic; stays) |
| `EcoToJvmShapes.cpp:443-447`, `EcoToJvmModule.cpp:178-200`, `JvmDialect.cpp:102`, `JvmTypeTable.cpp:83` | shape-registry keys, type-table chunks (`String[]`), `main(String[])`: not Elm values, unaffected |

The kernel-twin table (`META-INF/eco/kernel-twins.tsv`) has 6 String rows (`foldl`/`foldr`
`$OCO_C/$ODO_D/$OJO_J`), all `Object`-typed and unaffected. The Printer type ids come from the type table
and do not depend on the class. The peephole pass has no String rule.

### A3. Tests and tools

- `jvm/test` (100 files): 42 kernel-importing test files pass Java literals directly as Elm Strings,
  about 3,300 lines with a literal argument. This is an upper bound; it includes check names (e.g.
  `StringTest`: `length("hello")`). `kernel/support/StrCheck.java` and `KT.java` compare with
  `Objects.equals` and render with `show`. They need `EStr.equals` and a `show` branch, and the tests
  need an `s("...")` wrapper. The files with the most String-specific code are `RegexTest` (19),
  `DynamicTest` (16), `WebSocketTest`, `HttpTest`, `JsonTest` and `CallbackKindsTest` (11-12 each), and
  `PrinterTest` (8).
- `jvm/tools/boxcensus/.../Rules.java:214`: `javaInternal` exempts `java/lang/String.format/valueOf`. It
  needs nothing for Elm Strings: the census counts Long/Double/ElmChar boxes only.
- `test/scripts/jvm-check-kernel-abi.sh`, `jvm-e2e/report.js` and `selftest.js` use `Object`
  descriptors only and are unaffected. `check-jvm-array-access.sh` would need `[C` added if a `char[]`
  form gets a checkcast.
- Fixtures: 23 `test/jvm/lowering/*.mlir` use `eco.string_literal` (they run end to end and keep
  passing if the lowering is right). 13 `test/jvm/dialect/*.mlir` use `jvm.ldc_string` generically and
  are unaffected. `test/jvm/classfile/ClassFileTest.cpp` is generic.

### A4. Literals

M1 compiler MLIR (`RB-method/m1-literals.txt`):

- 17,019 `eco.string_literal` ops, **6,629 distinct**, 268 KB total (UTF-8) and 185 KB distinct. There
  is no empty literal: `""` is already an `eco.constant`.
- 44 distinct literals are non-ASCII (2.3 KB). Distinct lengths: median 12, p90 74, maximum 2,571.
- 104 case-on-String ops with 579 patterns.

Compiler jar (`RB-method/compiler-jar-ldc.txt`): 17,487 `ldc String` instructions in 135 of 146 `P`
classes. Summed per class there are **10,396 (class, literal) pairs**: median 33 distinct per class,
maximum 605. 1,378 literals occur in more than one class.

Options (condy, indy and MethodHandles are excluded):

| option | use site | `<clinit>` | startup | notes |
|---|---|---|---|---|
| **per-class `static final` field, eager** | `getstatic` (3 B, same as `ldc_w`) | `ldc; invokestatic EStr.lit; putstatic` (9 B) per literal | measured +3.3 ms for all 6,629 | C2 folds a static final of an initialised class to a constant; inlining budgets unchanged; ≈35 B of class file per (class, literal) → ≈0.36 MB on a 33 MB jar |
| per-class field, lazy | `getstatic; ifnonnull; ldc; invokestatic; putstatic` (≈15 B) | none | none | +≈210 KB of code at 17.5k uses; eats the 35/325-byte inline budgets; a branch per use |
| one constant-holder class | `getstatic Lits.S123` | one giant `<clinit>` | all literals at first use | 6,629 × 9 B = 60 KB, too close to the 64 KB method limit: must be split; creates everything up front |
| holder class per `P` class (`P12$L`) | `getstatic` | lazy by JVM class-init | per holder | free laziness, but +146 classes; `P`'s own `<clinit>` is already per-class lazy |
| `ldc` + convert at each use | `ldc; invokestatic` | none | none | allocates per evaluation, or needs a lookup: rejected |

Startup was measured with `RB-method/lits/` (`gen_lits.py`). It generates 12 holder classes with all
6,629 distinct literals as `static final Object S<i> = Lit.of("...")` and times their initialisation in
a fresh JVM, 5 runs each. Holding `java.lang.String` takes 9.6-10.3 ms, mostly class loading and `ldc`
resolution. Holding byte-array Strings takes 13.0-14.0 ms. The cost is about 0.5 µs per literal,
interpreted.

---

## B. Measurements

Harness: `RB-method/bench/src/H.java`. Each benchmark runs 10-20 warm-up runs, then 7-15 timed runs; the
tables show the **median** in ns/op. Allocation is per op, from
`ThreadMXBean.getCurrentThreadAllocatedBytes`. Each candidate runs in its own JVM with
`-Xms2g -Xmx2g` and default G1. A **mono** run sees only ASCII flat strings. A **mixed** run first
pollutes every profile with UTF-16, rope and ASCII inputs, then measures on ASCII. The mixed run is the
realistic case for the compiler: some sources have non-ASCII text, and appends make ropes.

The candidates (all kernels take `Object` and check the Empty stand-in, as real kernels must; slices of
128 units or fewer are copied, as with native `string_tiny_slice_limit`):

- **(a)** `SA`: final class with `byte[] v`, `int off`, `int len` and `byte coder` (0 ASCII, 1 UTF-16LE).
  The rope is a separate final class `RA`. Kernels call `flat(s)` first.
- **(a′)** (`CandD`): (a) with **EA-friendly kernels**: `if (s instanceof SA a) { fast path } return
  slow(s)`, where the slow path flattens and re-enters, out of line.
- **(b)** sealed abstract `SB` with subclasses `BA` (ASCII), `BU` (UTF-16) and `BR` (rope); virtual
  `unit`/`slice`/`length`.
- **(c)** one final class whose kind tag covers ASCII, UTF-16 and rope. A rope is flattened in place, so
  the fields are mutable (32 bytes).
- **J**: today's `java.lang.String` code (`KJ`, copied from Rt/String/Hash/ValueHash).

Every candidate gives identical checksums (`Bench* check`).

### B1. Candidate representations (ns/op, median; allocated bytes/op in brackets)

| operation | (a) mono / mixed | (a′) mono / mixed | (b) mono / mixed | (c) mono / mixed | java.lang.String |
|---|---|---|---|---|---|
| unit at index (200 KB, per unit) | 0.24 / 1.59 | **0.22 / 0.76** | 0.25 / 1.90 | 0.27 / 0.89 | 0.30 |
| `uncons (dropLeft i s)`, 200 KB, EA on | 2.18 [24] / 13.2 [80] | **2.17 [24] / 5.7 [24]** | 2.18 [24] / **17.3** [48] | 5.30 [32] / 5.44 [32] | **13,600** [200,059] |
| same, rest forced to escape | 9.7 [48] / 14.8 [80] | 8.6 [48] / 5.5 [48] | 8.4 [48] / 13.1 [48] | 5.3 [64] / 5.3 [64] | 14,470 |
| same, `-XX:-DoEscapeAnalysis` | 15.6 / 6.6 [80] | 15.9 / 8.6 [80] | 14.7 / **25.4** [80] | 16.4 / 8.2 [96] | (not run) |
| equality, equal 20-char keys | 5.7 / 6.4 | = (a) | 5.8 / 8.0 | 6.1 / 7.0 | **2.9** / 3.3 |
| … whole-array fast path (`Arrays.equals(byte[],byte[])` when neither is a slice) | 4.0 | | | | |
| compare, 20 chars, differ at the last | 6.0 / 7.6 | = (a) | 6.7 / 9.6 | 5.9 / 6.4 | **4.5** / 4.9 |
| … `Arrays.compareUnsigned` whole arrays | 5.3 | | | | |
| `Hash.string64` (FNV-1a over units), 20 chars | **10.1** / 10.9 | = (a) | 10.9 / 10.2 | 10.6 / 9.9 | 14.7 / 13.4 |
| `ValueHash.stringRaw` (CRC32C of UTF-16LE), 20 ASCII chars, widened into a thread-local buffer | **14.9** / 19.6 | = (a) | 16.5 / 17.5 | 14.7 / 16.9 | 34.4 [56] / 19.9 |
| append 10 + 10 ASCII (copy) | 11.0 [56] / 12.2 | = (a) | 10.6 / 18.5 | 11.5 [64] / 22.0 | 11.7 [56] / 12.2 |

The uncons rows are the median of 3 JVM runs; single runs varied by up to 3×, especially in mixed mode.
Raw rows are in `RB-method/bench-results-raw.tsv`.

Readings:

- **The representation change itself is the big win: 13,600 ns → 2-6 ns** per lexer step (×2,500-6,000)
  and 200 KB → 24-80 B allocated. Every candidate gets it.
- **Profile pollution decides between the designs.**
  - (b) is as fast as (a) while monomorphic. With three subclasses at one site, `-XX:+PrintInlining`
    shows `SB::unit/slice/length/flat … failed to inline: no static binding` (47×) and `virtual call`
    (43×), and the lexer step goes to 16-18 ns, or 25 ns without escape analysis
    (`RB-method/inlining-summary.txt`).
  - Plain (a) keeps its accessors inlined, but `flat(s)` merges a flattened rope with the flat input at a
    phi. That defeats escape analysis (80 B/op), and the mixed run varies from 4.7 to 15 ns.
  - (a′) splits the slow path out and stays at 2.2 / 5.7 ns with 24 B/op in both modes. It is the most
    robust shape.
  - (c) is robust under pollution, but its mutable in-place rope flattening costs escape analysis even
    when monomorphic (5.3 ns, 32 B), and the object grows to 32 bytes.
- **Accessor size**: `SA::unit` (56 bytecode bytes, both widths) exceeds `MaxInlineSize` 35, so it is
  inlined only when hot. Keep the narrow path in a ≤35-byte accessor and the wide path out of line.
- Equality and compare of short keys are 1-2 ns behind `String.equals`/`compareTo`, which are
  intrinsics with no Empty, type or range checks. The whole-array fast path closes half the gap (4.0 vs
  2.9). In hash maps, equality runs only after a hash match, so this costs little.
- Both eco hashes get faster: no `charAt` per unit for FNV, and for CRC no `byte[]` allocation per call.
  A wide form stored as UTF-16LE bytes could feed CRC32C directly. With a `char[]` wide form it is
  widened like ASCII, which is rare.

### B2. Backing storage: `byte[]` vs `ByteBuffer` vs `MemorySegment`

| (ns/unit) | byte[] | heap ByteBuffer | direct ByteBuffer | heap MemorySegment | native MemorySegment |
|---|---|---|---|---|---|
| sequential sum, 256 KB | **0.22** | 0.50 (0.22 best) | 0.31 | 0.46 | 0.47 |
| data-dependent walk (no vectorisation) | **1.71** | 2.31 | 1.85 | 1.92 | 1.96 |
| bytes per slice view object | **24** (our 4-field wrapper) | 48 (`slice(off,len)`) | 48 | 40 (`asSlice`) | 40 |

`ByteBuffer` is **not** better. Reads are the same or slower; it carries mutable position, limit and
mark state we do not need. A slice view is twice the size, and we would still need a wrapper for
length and width. `MemorySegment` reads are 2× slower in vectorisable loops, its views are 40 B, and
its first use bootstraps VarHandle machinery. A plain `byte[]` (32 B for 20 chars: 8 header, 4 length,
20 data) plus a 24 B wrapper is the smallest and fastest.

### B3. UTF-16 units

| (ns/unit) | manual 2-byte from byte[] | `byteArrayViewVarHandle(char[], LE)` | `char[]` |
|---|---|---|---|
| sequential sum, 128K units | 0.59 | **0.31** | 0.44 |
| data-dependent walk | 2.56 | 1.82 | **1.61** |
| walk alternating an ASCII and a wide string, through the String object | `byte[]+coder`: 2.33 | | `byte[] a` / `char[] w` fields: **1.80** |

`char[]` for the wide form is the fastest for random access and the simplest: no shifts, no VarHandle.
It also converts to `java.lang.String` 4.5× faster (B4). The two-array layout (`byte[] a; char[] w;`,
one of them null) costs nothing in object size. With compact headers, 8 + 4 + 4 + 4 + 4 = 24 bytes,
the same as `byte[] + coder`.

A VarHandle in `eco.runtime` would work: it is a static final, and C2 inlines it fully (0.31 ns/unit).
But it is MethodHandle machinery, which D10 bans from generated code and kernels. The runtime already
uses MethodHandles for the shape registry, so it is not strictly forbidden there, but `char[]` avoids
the question.

### B4. Conversions at edges (ns per conversion)

| length | ours→Java ASCII `new String(b,off,len,ISO_8859_1)` | ours→Java wide from UTF-16LE bytes | ours→Java wide from `char[]` | Java→ours ASCII: `getBytes(US_ASCII)` + `'?'` scan | Java→ours: `charAt` scan + `getBytes(ISO)` | Java→ours wide `getBytes(UTF_16LE)` | today's `substring` (reference) |
|---|---|---|---|---|---|---|---|
| 20 | 8.1 | 75 | **16.5** | **12.8** | 15.7 | 57 | 9.5 |
| 1,000 | 159 | 1,889 | **594** | **205** | 532 | 647 | 55 |
| 200,000 | 12,800 | 473,900 | **126,000** | **49,500** | 106,500 | 136,800 | 13,050 |

- ASCII → Java costs one copy (≈`substring`), because the JDK keeps Latin-1 text compact.
- Java → ours: fastest is `getBytes(US_ASCII)`, then a scan for `'?'`; only if a `'?'` appears, do a
  full check (the JDK's ASCII encoder is vectorised). The deprecated `getBytes(int,int,byte[],int)` is
  no faster.
- UTF-16LE charset decode/encode is slow (6-9× the `char[]` route). That is another point for `char[]`.

Kernels that keep JDK calls (`Long.parseLong`, `Double.parseDouble`, regex engine input, file paths,
HTTP) pay about one `substring` per call. That is acceptable at the edges, but not inside per-character
loops: `String.toInt`/`toFloat` on short text is fine, Parser's `charAt` loops are not.

### B5. Building 1 MB by 10-byte appends (ns per append)

| strategy | build | build + flatten | allocated B/append |
|---|---|---|---|
| copy every append (today's `concat`) | — | 2,864 (64 KB), 8,707 (256 KB); quadratic, ≈35,000 at 1 MB (≈3.6 s) | 32,800-131,000 |
| mutable builder (reference, not legal for Elm values) | 9.9 | — | 30 |
| rope, copy when total ≤ T, T ∈ {0, 64, 256, 1024} | 2.2-2.7 | 13-25 | 24 |
| rope, T = 4096 | 3.0 | 14-25 | 32 |
| rope + right-leaf merge M = 256 / 1024 / 4096 / 16384 (native `kRopeLeafMergeMax` = 1024) | 17 / 40 / 145 / 530 | 23 / 43 / 146 / 542 | 183 / 570 / 2,100 / 8,250 |
| native policy: copy while total ≤ 16 K | 10.8 | 19.9 | 152 |
| native policy: copy while total ≤ 128 K | 544 | 543 | 8,217 |

- A rope node is 24 B. The flatten is iterative, with an explicit stack: a left-deep rope of 100K nodes
  must not recurse.
- Leaf merging costs O(M) per append. It saves rope nodes but is 8-240× slower to build on this
  pattern.
- Thresholds: **copy when `a.len + b.len ≤ 1024` units** (small strings stay flat, so later operations
  stay on the flat fast path); otherwise make a rope node; **no leaf merge**. Flatten on the first
  indexed access and keep the result in the rope.
- If native parity in shape matters more than speed (it does not affect results: forms are invisible),
  use T = 16 K, at 10.8 ns per append.

---

## C. Recommendation

### Classes (`eco.runtime`)

```java
public final class EStr implements CharSequence, Comparable<EStr> {
    final byte[] a;   // ASCII units (every byte < 0x80), or null
    final char[] w;   // UTF-16 units, or null; exactly one of a/w is non-null
    final int off;    // first unit
    final int len;    // length in units, always >= 1 (the empty String is Empty.INSTANCE)
    // 24 bytes with compact headers. No cached hash: a 4-byte int field rounds the object up to 32 B.
}
public final class ERope {          // a ++ b above the copy threshold
    Object l, r;                    // EStr or ERope, nulled once flattened
    final int len;
    EStr flat;                      // memo, written once (EStr is immutable with final fields: safe to race)
}
public final class EStrs { ... }    // static kernels-of-kernels: length, unitAt, slice, uncons, eq, cmp,
                                    // hash64, crc, append, builder, toJava/fromJava, lit
public final class EStrBuilder { }  // replaces StringBuilder in kernels: byte[] until a non-ASCII unit, then char[]
```

**Hot-path rules:**

- Every `EStrs` operation is `static`.
- Its fast path is `if (s instanceof EStr x) { … }`, with an out-of-line `…Slow(Object)` that handles
  Empty and `ERope` (flatten, then re-enter). This is (a′), the only shape that stayed at
  2.2 / 5.7 ns in both profiles.
- Keep `unitAt` and `length` accessors at 35 bytecode bytes or less (`MaxInlineSize`), and every hot
  kernel at 325 bytes or less.
- No virtual dispatch on forms.

**Invariants:**

- Slices over 128 units share their parent's array; 128 or fewer are copied, and narrowed to ASCII while
  copying when possible.
- Builders narrow to ASCII when every unit is below 0x80.
- The form is **not canonical**: a slice of a wide String may be all ASCII. Equality and compare
  therefore fall back to a unit loop when the widths differ. This avoids the JDK's
  `StringUTF16.compress` scan, which is 13% of today's lexer profile.

**Equality and hashing:**

- `equals`/`hashCode` are by content, so `HashMap` keys inside kernels keep working. `hashCode` may
  equal `toString().hashCode()`; no contract needs that.
- Eco's hashes stay defined over UTF-16 units: FNV-1a over units, and CRC32C over UTF-16LE bytes.

**`CharSequence`: yes, on `EStr` only.**

- It gives `toString()` (exception messages and `"…" + s` keep working),
  `Character.codePointAt(CharSequence, int)`, `StringBuilder.append(CharSequence)` and
  `Long.parseLong(CharSequence, b, e, radix)` with no copy.
- `ERope` must never escape to JDK APIs: kernels flatten first.
- `toString()` is a conversion (one copy for ASCII), not free. Don't use it in loops.

**`Empty.INSTANCE`: keep it** for `""`.

- Native has the same single kEmpty, and ValueHash hashes it as Empty (0x6). Generated code and
  `eco-jvmc` already emit it, and the D4 invariant "no zero-length String" becomes simpler: no
  zero-length `EStr` exists.
- `Structural`'s "Empty equals a zero-length String" special case (`Structural.java:188,393,396`) can
  then be deleted.

### Literals

- `eco-jvmc` emits one `private static final Object $s<N>` per distinct literal per class.
- They are initialised eagerly in that class's `<clinit>` with `ldc "<text>"` (chunked and joined there
  if over 65,535 bytes) and `invokestatic eco/runtime/EStrs.lit(Ljava/lang/String;)Ljava/lang/Object;`.
- Use sites become `getstatic`, which can still be rematerialised.
- `""` stays `Empty.INSTANCE`.
- Case-on-String keeps its chain, with `getstatic` patterns. Optionally it can dispatch on `len` first:
  104 ops, 579 patterns.
- Measured cost: +3.3 ms startup for all 6,629 literals, and ≈0.36 MB of class file.

### Migration (the tree compiles and E2E stays green after each step)

1. **Introduce, change nothing.** Add `EStr`, `ERope`, `EStrs`, `EStrBuilder`, `EStrs.lit`, the
   conversions, and self-tests (byte-exact against today's results for every `Rt.string*`, both hashes,
   and Printer escaping).
2. **Make consumers representation-agnostic.**
   - `Rt.str(Object)` accepts `java.lang.String` **or** `EStr`/`ERope` (returning Java text), and a new
     `EStrs.of(Object)` gives an `EStr` from either.
   - Replace the 40 direct casts and `instanceof`s, and the 4 `case String` patterns, by these helpers.
     Update Structural equal/cmp, ValueHash, Hash, Printer and `Rt.string*` so a `java.lang.String` and
     an `EStr` with the same units are equal and hash the same.
   - Behaviour is unchanged; everything is still produced as `java.lang.String`.
3. **Flip producers and codegen together.**
   - `Rt.fromJavaString`/`Str.out` return `EStr`; `Rt.stringFromInt`/`FromFloat`/`stringAppend` and
     `String.cons`-style producers route through them.
   - `eco-jvmc` emits literal fields.
   - Add a check mode (a system property) in which `Rt.str`, Printer and Structural fail on a
     `java.lang.String` value. Run the E2E tier with it to find the remaining implicit producers. The
     census's heuristic column flags the candidates.
4. **Port the hot kernels to `EStrs` natively.**
   - Mechanical, module by module, in this order:
     1. `String.slice`, `uncons`, `dropLeft`, `left`, `length`, `append`, `startsWith`, `cons` and
        `fromList` (the compiler's top uses: `slice` 88 sites, `startsWith` 67, `cons` 53, `fromList` 32);
     2. Parser (unit reads, no `text()` copy);
     3. `Hash.string64`;
     4. `ValueHash.stringRaw`;
     5. Json;
     6. Regex (unit reads, or convert at entry);
     7. Url, Bytes `Utf8`, VirtualDom/html.
   - The I/O packages keep converting at the edge (`EStrs.toJava`/`fromJava`).
   - Then drop `java.lang.String` acceptance, and switch the 42 test files to an `s("…")` helper.

   Later, and separately: a JVM `EcoUnconsFusion` in `eco-jvmc`, reading the unit at `i` without making
   the rest, removes even the 24 B/step.

### Risks

- **Mixed representations during steps 2-3.** Equality and hash between `java.lang.String` and `EStr`
  must agree, including inside Java `HashMap`s, where `"a".equals(estr)` is false. Keep step 3 short.
  Kernels that key Java maps by Elm values (`UnixPeers` `Map<Object,…>`) need `EStr`-only keys.
- **Implicit producers** (a `java.lang.String` returned as an Elm value without a helper) are invisible
  to `javac` because the type is `Object`. The check mode of step 3 is the remedy.
- **Debug output byte-exactness.** Printer must escape and replace lone surrogates (U+FFFD) the same way
  from `byte[]` and `char[]` forms. Add a self-test that compares with today's Printer on the existing
  `PrinterTest` and `StringTest` corpora.
- **Retention.** A long-lived slice over 128 units pins its parent array (the whole source file). The
  native runtime has the same rule. Watch the compiler's memory after the flip.
- **Rope depth.** Never recurse on rope structure: flatten, equality and hashing use explicit stacks.
- **Threading.** The `ERope.flat` memo is a benign race (immutable target with final fields). Never
  flatten in place, as design (c) does.
- **String switches** in kernels (14) are on Java-side text and stay. Exception messages work through
  `toString()`.
- **JSON Values hold Elm Strings directly**, so the json package is on the critical path of step 3.
- **Not measured:** the whole compiler after the change. These are microbenchmarks; the 2,500× lexer
  factor bounds the gain from above, and the self-compile profile says the lexer is about 198 s of
  308 s wall.

## Method files (`RB-method/`)

| file | what |
|---|---|
| `census_bc.py` | bytecode census of eco-runtime.jar (javap -c -p) → `bc-methods.tsv`, `bc-modules.tsv` |
| `src-sites.tsv` | 252 direct source sites (file, line, pattern, text) |
| `lits.py`, `m1-literals.txt` | literal statistics of the M1 MLIR text dump |
| `compiler-jar-ldc.txt` | `ldc String` statistics of the compiler jar's P classes |
| `lits/` | literal-holder startup test (`gen_lits.py`, `Lit.java`, `Main.java`) |
| `bench/` | benchmarks: `src/H.java` harness, `CandA/B/C/D.java`, `KJ.java` (today), `BenchX.java.tmpl` (→ BenchA..D,J via `gen.sh`), `Storage.java` (B2, B3), `Conv.java` (B4), `Rope.java` (B5), `EqVar.java`, `run.sh` |
| `bench-results-raw.tsv` | every measured row: name, median, min, max ns/op, allocated B/op |
| `inlining-summary.txt` | `-XX:+PrintInlining` extract for (b) and (a′), mono and mixed |

To reproduce: `bench/gen.sh`, then `java -Xms2g -Xmx2g -cp classes Bench{A,B,C,D,J} {mono|mixed}
[idx|unc|small]`, `java -cp classes Storage|Conv|EqVar <variant>|Rope [T M]`. (`gen.sh` expects the
sources in `src/` next to it, and a `classes/` output directory.)
