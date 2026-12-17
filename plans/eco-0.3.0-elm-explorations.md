---
status: partial
updated: 2026-12-17
remaining: "01 and 02 done (2026-12-16); 03 implemented, partial (2026-12-16; its release-preset FMA run owed); 04 implemented, partial (2026-12-16; contracting-preset FMA canary run owed, TensorProps.elm waits for track C); 05 implemented, partial (2026-12-16; two compiler defects in Test.Html.Event with Int/Float and mixed message types pinned by tests, need a decision); 06 done (2026-12-16); 07 done (2026-12-16; runtime jar 2,805,510 -> 3,261,755 bytes); 08 done (2026-12-16; inventory 113/113 native and JVM, exit 0 without --allow-missing); 09 implemented, partial (2026-12-16; elm-tests and eco-test-unit green; running waits for 10 and 11, native/JVM runner builds for the bootstrap; Stage 1 cannot hand over to eco-test, Stage 2 can); 10 implemented, partial (2026-12-16; native/JVM/JS worker gates and E2E green; Windows, macOS watchdog and the release bundle unverified; native/JVM runners via 09's front end wait for the bootstrap); 11 implemented, partial (2026-12-16; eco-test-unit 65/65, real-worker supervisor tests native/JVM/JS 8/8 each, reports byte-identical to elm-test-rs on the golden project, 10^8 tests at 15 MB supervisor RSS; Windows/macOS unverified, 12's corpus gate owed); 12 implemented, partial (2026-12-17; corpus 18/18 native/JS/JVM, eco-test-unit 67/67, indexed 10^8 at 17.5 MB supervisor RSS; eco-elm-tests 22,635/22,665 natively in 11 chunks: 19 JS-host tests, 10 from a native-compiler SIGSEGV on infinite types (`f x = x x`; fix + re-bootstrap owed), 1 untriaged; plain 10^6 does not run); 13 done (2026-12-17; study and production plan in plans/tensor-max.md, not-started; spike kept in spikes/tensor-max/, outside every gate; acceptance run green with MAX 26.7 on the container); end-of-series gates run 2026-12-17: full, full-jvm, build-validate (check 3,572/0, pressure stress 115/0), inventory 113/113, eco-test-unit 67/67, corpus 18/18 native/JS/JVM, all green after three test-wiring fixes; eco-elm-tests 22,635/22,665 with exactly the 30 known failures ; open defects in Part 6, their fixes planned in plans/eco-0.3.0-elm-exp-issue-fixes.md"
---

# eco 0.3.0: the elm-explorations kernels, Tensor, and the eco-test runner

## Purpose

eco 0.3.0 completes the Elm kernel. Every `elm/*` kernel already has a native (C++) and a JVM
implementation. This series adds the five `elm-explorations/*` packages (linear-algebra, webgl,
test, markdown, benchmark), in a new `elm-explorations-kernel/` folder.

Two features grow out of that work:

- **Tensor.** A new tagged heap value, `Tag_Tensor`. `elm-explorations/linear-algebra` is
  re-implemented on it natively and on the JVM, with no change to its API. `eco/experimental`
  exposes it as a public `Tensor` module, and a study maps it onto Modular MAX.
- **eco-test.** A native test runner in a new `eco-test/` folder. It keeps elm-test-rs's model
  (front end, supervisor, N workers pulling test ids from a queue) and removes what makes
  elm-test-rs run out of memory: results are streamed to disk, and an `IndexedSuite` builds each
  test on demand, so a suite can hold 10^7 to 10^8 tests.

This file is the **index** of the series. It holds the facts the series starts from (Part 1), the
decisions and rulings (Part 2), the contracts the sub-plans share (Part 3), the sub-plans and their
order (Part 4), the gates (Part 5) and what is still open (Part 6). The implementation detail is in
thirteen sub-plans, `plans/eco-0.3.0-elm-explorations-NN-<name>.md`.

**How the series was written (2026-12-16).** An outline plan came first. Three authors turned it
into the sub-plans, checking each claim against the code. Three independent reviewers then tried
to break the sub-plans and corrected them in place; each sub-plan ends with a "Review (2026-12-16)"
section listing what changed and what is unverified. U-numbers are the user's decisions and
M-numbers are master rulings. Where a sub-plan and this index disagree, the sub-plan's detail wins
for names it owns (Part 3 says who owns what), and this index wins for decisions.

---

## Part 1: where we start

### The elm-explorations kernels

| Package | Kernel modules | Kernel functions | Native and JVM today |
|---|---|---|---|
| `linear-algebra` 1.0.3 | `MJS` | 86 | none: a program that uses it fails to link |
| `webgl` 1.1.3 | `WebGL`, `Texture` | 19 | none; and every `[glsl| |]` shader is rejected by the compiler |
| `test` 2.2.1 | `Test`, `HtmlAsJson` | 5 | none |
| `markdown` 1.0.0 | `Markdown` | 1 | none |
| `benchmark` 1.0.2 | `Benchmark` | 2 | none |

- That is 113 kernel functions, counted by the inventory rule of 01: references to
  `Elm.Kernel.X.y` in the packages' Elm sources, for modules whose `.js` kernel file is in the same
  package.
- On the JS target eco uses each package's own JS kernel files, so all five already work there.
- `Vec2`, `Vec3`, `Vec4` and `Mat4` are already `kernelOwned` in
  `compiler/src/Compiler/IR/Kernel/Visibility.elm`, so no representation pass touches them.
- `Terminal/Init.elm` leaves `elm-explorations/test` out of new projects.

### Facts that shaped the design

- **Heap tags.** `TAG_BITS` is 5, so there are 32 tags, and 28 are used. `Tag_Hashed` (2026-11-25)
  is the precedent for adding one; `plans/hashed-values-and-hash-consing.md` §H2 is its checklist.
- **A crash ends the process on native and on the JVM.**
  - Natively `Debug.todo` and `eco_crash` call `eco_terminate_process`.
  - On the JVM they call `EcoMain.terminate`, which halts.
  - Neither can be caught today.
- **Primitive boxes are forbidden at run time** (`ECO_FORBID_PRIMITIVE_BOXES` defaults to 1,
  REP_BOX_002). A kernel that returns or stores an Int or a Float uses the unboxed forms.
- **Bitwise is 64-bit on native and the JVM.** elm/random and elm-test's label hash rely on 32-bit
  truncation, so fuzz inputs there differ from JS.
- **elm-test-rs keeps three things that grow with the test count:**
  - the `Array` of every runner, in each worker;
  - the id array, in the supervisor;
  - every `TestResult` with its logs, in the reporter.
- **`Test.Internal` is not exposed** by elm-explorations/test, and `Test.Runner.fromTest` returns an
  eager list. A plain `Test` tree cannot be walked lazily through the public API.
- **The MAX spike tree (`spikes/max/`) is not in this checkout.** `runtime/src/max/` and `test/max/`
  are.

---

## Part 2: decisions and rulings

### The user's decisions

- **U1. Scope.** All five packages get native and JVM kernels in `elm-explorations-kernel/`.
- **U2. eco-test.** The whole tool lives in `eco-test/`: the C++ tool, the Elm package `eco/test`
  (with `Test.Indexed`), its kernels, templates and tests. It keeps elm-test-rs's model.
- **U3. Shaders.** The compiler change for `[glsl| |]` is part of the series (08): both
  monomorphization engines turn a shader into a call to a new kernel, `Elm.Kernel.WebGL.shader`.
- **U4. `eco/experimental` dependencies.** It gains `elm/bytes` and `elm-explorations/linear-algebra`.
  The conversions to and from `Vec2/3/4` and `Mat4` live in the module `Tensor.Math`; `toBytes` and
  `fromBytes` live in `Tensor`.
- **U5. The outline's recommended options,** accepted on 2026-12-16:
  - **WebGL:** values are built natively, `toHtml` renders an empty `<canvas>`, and `Texture.load`
    fails with `LoadError`; nothing ends the program.
  - **Markdown:** md4c natively and commonmark-java on the JVM.
  - **Tensor shape errors:** functions that take a shape from the caller return `Maybe` or `Result`.
    Arithmetic on shapes that do not broadcast, and `matmul` on mismatched sizes, crash with a
    message naming both shapes.
  - **Native test isolation:** by process.
  - **Tensor speed:** no BLAS in 0.3.0; SIMD only if 03's measurements call for it.
  - **MAX:** the library-level route is tried first.

- **U6. Fuzz inputs** match elm-test-rs on the JS target only (M2). The difference on native and
  the JVM is accepted; Bitwise stays 64-bit there.
- **U7. Third-party notices** ship in the bundle and in the runtime jar (M12).

### Master rulings

- **M1. Catching crashes on the JVM.** 05 adds `eco.runtime.ElmCrash extends Error`, thrown only
  while a `runThunk` is active; `runThunk` also catches `StackOverflowError`. After a caught stack
  overflow a JVM test worker exits and is replaced. Natively `runThunk` cannot catch; the runner
  isolates crashes by process.
- **M2. Fuzz parity with elm-test-rs holds on `--target js` only.** Native and JVM runs are
  deterministic for a seed, but their fuzz inputs differ from JS, because Bitwise is 64-bit there.
  Exit codes and the results of non-fuzz tests match on all targets. Changing Bitwise is out of
  scope.
- **M3. A plain `Test` value** is run as elm-test-rs runs it: each worker calls `fromTest` once and
  walks the list with a cursor, in ascending id order. A plain suite therefore costs memory in
  proportion to its size in each worker (about three times the tree at peak, 10). Scale to 10^7
  and beyond is for `IndexedSuite` only.
- **M4. `Test.Indexed` is one pure-Elm file,** so it can be copied into a stock-Elm project and the
  same suite still runs under elm-test-rs through `toTest`.
- **M5. The Tensor header.**
  - `header.size` is the number of 8-byte words after the 16-byte fixed part, not the element
    count.
  - `Tag_Tensor` = 26, `Tag_Free` = 27, `Tag_Forward` = 28.
  - A tensor of 8 KiB or more goes to the young large-object space and is never copied.
  - The element limit is 2,147,483,639 (`Integer.MAX_VALUE - 8`, the JVM's array limit).
- **M6. Agreement with JS.**
  - linear-algebra results are bit-for-bit equal to JS for the 83 kernels that use only `+ - * /`
    and `sqrt`.
  - The three that use sin, cos or tan may differ in the last bit.
  - Floating-point contraction is switched off in the source of that code, not only by a build
    flag.
- **M7. `TensorOps.hpp`** is header-only and owned by `eco/experimental`; linear-algebra adds only
  an include path.
- **M8. Markdown builds a real virtual-dom node tree** natively and on the JVM (an ordinary element
  with children). Differences from `marked` are `eco-divergence` tests.
- **M9. The MAX study** uses the in-tree `runtime/src/max/`. MAX is an optional capability. Tensor
  inputs are copied on the way to MAX, because MAX can write into a borrowed input buffer; zero-copy
  only if the spike proves otherwise.
- **M10. The compiler's own tests under eco-test (12).** A test that imports an unexposed module is
  rewritten against the public API, or excluded with a reason.
- **M11. Conversions between `Tensor` and the `Math.*` types** are eight kernels, one per function,
  because the compiler gives each kernel a single type.
- **M12. Third-party notices.** md4c (MIT) and commonmark-java (BSD-2) need their notices in what
  eco ships. 07 adds a `THIRD_PARTY_NOTICES.md` to the bundle and to the runtime jar's `META-INF/`,
  and lists SRELL there too. Confirmed by the user (U7).
- **M13. `eco-test --target js` builds in dev mode.** The compiler refuses `--optimize --debug` for
  `.js` output. This is the one exception to CLAUDE.md's "every test build is optimized".
- **M14. The `--exposed-types` query** writes a JSON file and runs in its own build directory, with
  no mode flags (09).
- **M15. `eco test` forwarding** is a dispatch that runs before `Terminal.app`. eco ignores SIGINT
  and SIGTERM while eco-test runs, so eco-test's exit code reaches the shell (09).
- **M16. The `Unsupported` monomorphization error** is removed by 08, since the shader was its only
  user.
- **M17. Filtered builds are not full gates.** `TEST_FILTER=<x> cmake --build build --target full` is
  the normal loop for a compiler change and is allowed inside a sub-plan. The unfiltered gates of
  Part 5 run once, at the end.

---

## Part 3: shared contracts

Each name is owned by one sub-plan, given in brackets. Other sub-plans use it as written there.

- **Kernel folder [01].**
  - C++ lives in `elm-explorations-kernel/src/<pkg>/`.
  - Java lives in `jvm/src/eco/kernel/explorations/<jpkg>/`.
  - There is one export header, `src/ExplorationsKernelExports.h`.
  - The CMake list is `ECO_EXPLORATIONS_KERNEL_MODS`; each kernel sub-plan appends its modules.
  - There is one library per module, `ElmExplorations_<Module>`, made by
    `elm_explorations_module()`.
  - Symbols are `Elm_Kernel_<Module>_<fn>`.
- **The kernel-wiring checklist [01].** It lists every place a new kernel must be registered:
  - the compiler tables;
  - the native link;
  - the JVM binding rows, placed before the catch-all `Elm_Kernel_` row;
  - the check scripts that hard-code kernel folders or tables;
  - `Visibility.elm` (a kernel that builds a Task or a kernel-owned type is `Inspects`);
  - `design_docs/elm_kernel_functions.csv`.

  Every later sub-plan follows it.
- **Test projects [01].**
  - `test/elm-explorations` holds plain programs. It runs on native JIT and AOT, the JVM, eco's JS
    target and stock Elm, with expected output recorded from stock Elm.
  - `test/eco-elm-explorations` holds eco-specific programs. It runs on native, the JVM and JS.
  - `test/eco-divergence` gains the five packages.
  - The inventory script is `scripts/explorations-kernel-inventory.py`.
- **Tensor [02, 04].**
  - **Heap object [02]:** `ElmTensor` in `Heap.hpp`:
    - the header;
    - `u8 dtype`;
    - `u8 rank` (at most 8);
    - `u16 flags`;
    - `u32 reserved`;
    - `i64 dims[rank]`;
    - then the elements, row-major.
  - **dtype codes:** F64 0, F32 1, I64 2, I32 3, U8 4, Bool 5.
  - **Invariant row:** HEAP_099.
  - **Hash:** definition v7.
  - **JVM value class:** `eco.runtime.ElmTensor`.
  - **Shared operations [04]:** `experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp`,
    namespace `Eco::TensorOps`.
  - **Elm modules [04]:** `Tensor` and `Tensor.Math` in `eco/experimental`.
  - **Native symbols [04]:** `Eco_Kernel_Tensor_<name>`.
  - **No `cseSafe` fact on an allocating Tensor or MJS kernel.** Merging two allocations would
    change `==` on a tensor that holds NaN.
- **linear-algebra storage [03].** `Vec2/3/4` and `Mat4` are F64 tensors of shape `[2]`, `[3]`,
  `[4]` and `[4,4]`. `Mat4` keeps MJS's column-major order.
- **eco-test [09, 10, 11].**
  - **Package [10]:** `eco/test`, in `eco-test/package/`. It exposes `Test.Indexed` and
    `Eco.Test.Worker`.
  - **Kernel [10]:** `Eco.Kernel.TestRunner`, in C++, Java and JS.
  - **Worker protocol [10]:** marked lines on stdin and stdout, a binary result file per worker, and
    a shared slot naming the test in flight and its phase.
  - **Results directory [11]:** `bitmap.bin`, `records.jsonl`, per-worker files and `summary.json`.
  - **CLI [09]:** elm-test-rs's options, plus `--target native|jvm|js`, `--record-all`, `--only-id`,
    `--timeout`, `--results-dir`, `--local-package` and `--keep-results`.
  - **Exit codes [09]:** 0 when all pass; 2 for a failure, a todo, `only`/`skip`, or no tests; 1 for a
    usage, compile or tool error.
  - **Compiler query [09]:** `eco make --exposed-types=<file.json>`.

---

## Part 4: the sub-plans

| # | Sub-plan | What it delivers | Needs |
|---|---|---|---|
| 01 | `-01-kernel-folder-and-wiring` | The folder, build wiring, wiring checklist, test projects, inventory script | nothing |
| 02 | `-02-tensor-heap-object` | `Tag_Tensor` in the runtime and GC; `ElmTensor` on the JVM | nothing |
| 03 | `-03-linear-algebra-on-tensor` | All 86 `MJS` kernels on Tensor, native and JVM | 01, 02 (it creates the core of `TensorOps.hpp`, which 04 owns and extends) |
| 04 | `-04-tensor-experimental-api` | The `Tensor` and `Tensor.Math` modules on native, JVM and JS | 02; 03 for `Tensor.Math` |
| 05 | `-05-test-kernels` | `Test.runThunk`, `HtmlAsJson`, `ElmCrash` on the JVM, test back in new projects | 01 |
| 06 | `-06-benchmark-kernel` | `Benchmark.operation` and `sample` | 01 |
| 07 | `-07-markdown-kernel` | `Markdown.toHtml`, md4c and commonmark-java, third-party notices | 01 |
| 08 | `-08-webgl-kernel` | The shader compiler change, the `WebGL` and `Texture` kernels | 01, 03 |
| 09 | `-09-eco-test-front-end` | `eco-test/`, the CLI, `--exposed-types`, the runner build, `eco test` | 05; built side by side with 10 |
| 10 | `-10-eco-test-package-and-worker` | `eco/test`, `Test.Indexed`, the worker and its kernel | 05; built side by side with 09 |
| 11 | `-11-eco-test-supervisor-and-reporters` | The supervisor, the result stream, the four reporters | 10 |
| 12 | `-12-eco-test-compat-scale-backends` | The compatibility corpus, scale runs, JVM and JS targets, the compiler's suite | 11; 04 for the Tensor property suite |
| 13 | `-13-tensor-max-study` | The design note `plans/tensor-max.md` and a spike | 04 |

**Order.** There are three tracks, which can run side by side after 01:

- **Tensor:** 02, 03, 04, then 13. 03 creates the core of `TensorOps.hpp` in 04's folder and
  namespace, and 04 extends it.
- **Kernels:** 05, 06 and 07 in any order; 08 after 03.
- **eco-test:** 09 and 10 together (both after 05, against the contract written in 09), then 11,
  then 12.

Done in one line, the order is: 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12, 13.

---

## Part 5: gates

- **Inside a sub-plan:** targeted builds and filtered test runs only (M17). Tests run once, with the
  output to a file (CLAUDE.md). 02 also runs the TLA+ canary and the allocator unit tests.
- **At the end of the series, once, on the user's explicit go:**
  - `cmake --build build --target full` (native, with the JS E2E inside it);
  - `full-jvm`;
  - `build-validate`, for 02's heap changes;
  - `bootstrap`, because the compiler changes in 08 and 09;
  - the inventory script, which must show no kernel missing on native or the JVM;
  - the eco-test compatibility corpus and the scale runs of 12.
- **Bookkeeping.** As each sub-plan lands:
  - update its front matter;
  - update this index's `status` (`partial`, with `remaining`);
  - update the rows of `design_docs/elm_kernel_functions.csv`.
- **Benchmark numbers** name the machine, are measured once against a recorded baseline, and stay
  out of `design_docs/`.

---

## Part 6: open and unverified

### For the user

1. ~~Un-batching the compiler's tests.~~ Settled 2026-12-16 (U9): the compiler's tests are NOT
   un-batched during this series. 12 runs the suite under eco-test as it is, with the `Expect.all`
   batching of `plans/bulk-test-checking.md` left in place. Whether to un-batch later is a separate
   decision.
2. ~~Program jar size.~~ Settled 2026-12-16 (U8): commonmark-java grew the runtime jar from
   2,805,510 to 3,261,755 bytes (07); the user accepts it, and markdown stays in the jar.

Settled by the user on 2026-12-16: the fuzz difference of M2 is accepted (U6), and third-party
notices ship as M12 says (U7).

### Unverified, checked first by the sub-plan named

- **03:** `Math.Vector3.i/j/k` pass integer literals to a Float kernel. Checked by 03 on
  2026-12-16: they pass doubles natively and on the JVM (default mono engine). 03 also found that a
  kernel-built record prints its fields sorted by name natively but in JS insertion order under Elm
  (`design_docs/elm-divergence.md` 4.10); 08 and 05 meet it if their kernels build records.
- **01, 08:** whether native and JVM `Debug.toString` print whole Floats as JS does (`0`, `1`).
- **01:** Windows whole-archive linking with private kernel links (Windows is low priority).
- **10:** duplicate test names hidden inside skipped or not-`only` tests are not detected.
- **10, 11:** a JS worker stuck in an endless test is not killed when its supervisor dies, only by
  `--timeout`.
- ~~**13:** whether MAX's CPU kernels accept f64.~~ Checked by 13 on 2026-12-17: F64, F32, I64, I32 and U8
  compile and run add, matmul and sum on MAX 26.7 CPU; Boolean does not compile (`plans/tensor-max.md` Q2).

### Found during implementation, to fix after the series

The fixes are planned in `plans/eco-0.3.0-elm-exp-issue-fixes.md` (the package-cache race is
deferred by the user).

- ~~**Large Float literals wrap natively** (found by 04, user: fix after the series). A Float literal
  of 2^63 or more written without a decimal point or exponent, such as `9223372036854775808` used
  at type `Float`, becomes -2^63 natively; JS keeps the value. Expose it as a failing test first
  (native, JVM and JS), then fix. Workaround used in 04's tests: write `9.223372036854775808e18`.~~
  Fixed by plans/eco-0.3.0-elm-exp-issue-fixes.md F3, 2026-12-17 (Stage 1; the shipped native
  `eco` carries it after the next bootstrap). Correction (checked 2026-12-17): JS did not keep the
  value. eco's JS output wrapped too (`var big = -9223372036854775808;`, with the native `eco` and
  with Stage 1), and so does stock Elm 0.19.1; the JavaScript-hosted compiler also rejected a
  literal needing more than 53 significant bits (`NumberInexactOnHost`). It wrapped on the JVM as
  well. Now the literal is its exact value at `Float` on all three; at `Int` it still wraps (D1).
  Semantics in `design_docs/elm-divergence.md` 1 and MONO_038.
- ~~**`Test.Html.Event` with an Int or Float message aborts natively** (found by 05; user: fix after the series). `HtmlAsJson.taggerFunction : Tagger -> (a -> msg)` is a polymorphic
  kernel with no Int/Float variants, so the message is boxed and the no-boxing check aborts. JVM and
  JS pass. Pinned by `TestHtmlEventPrimitiveMsgTest` (`-- XFAIL-NATIVE:`).~~
  Fixed by plans/eco-0.3.0-elm-exp-issue-fixes.md F5, 2026-12-17 (D2 option (c); Stage 1, the
  shipped native `eco` carries it after the next bootstrap): `taggerFunction` is a coercion kernel
  (MONO_037's exception), so `taggerFunction tagger` is the tagger itself and the Json kernel
  applies it at the message's own kind. `TestHtmlEventPrimitiveMsgTest` passes natively (its
  `-- XFAIL-NATIVE:` is removed), on the JVM and in JS; `TestHtmlEventMsgKindsTest` adds Float and
  Char messages and nested `Html.map` chains that change kind (it also failed on the JVM before F5,
  `ClassCastException` Double to Long).
- ~~**A program that uses a custom-type message and an Int message with `Test.Html.Event` gets the
  wrong tagger specialisation, natively and on the JVM** (found by 05; user: fix after the series).~~
  The custom-message site receives the Int-specialised lambda: an assertion in
  `spliceArgsForSaturatedCall` natively, a `ClassCastException` on the JVM. Each message type alone
  works. Not investigated. Pinned by `TestHtmlEventMixedMsgTest` (expected failure natively,
  skipped on the JVM).
  Cause found and fixed in the solver engine by plans/eco-0.3.0-elm-exp-issue-fixes.md F4,
  2026-12-17: the Int use's work item made `taggerFunction`'s and `eventDecoder`'s own type
  variables `number`, and the run-global super table kept that, so every later spec leaving them
  erased got `Int`. The test now passes on the JVM (its `-- SKIP-JVM:` is removed) and in JS;
  natively its custom-message test passes and the run then aborts on the Int message's box, which
  is the entry above (F5), so the test stays `-- XFAIL-NATIVE:` and this entry is not marked
  fixed until it passes natively.
  Fixed by plans/eco-0.3.0-elm-exp-issue-fixes.md F4 and F5, 2026-12-17 (Stage 1; the shipped native
  `eco` carries both after the next bootstrap): `TestHtmlEventMixedMsgTest` passes natively (its
  `-- XFAIL-NATIVE:` is removed), on the JVM and in JS.
- **`Html.map` of an Int, Float or Char message over a `stopPropagationOn`, `preventDefaultOn` or
  `custom` handler fails natively and on the JVM** (found by plans/eco-0.3.0-elm-exp-issue-fixes.md
  F5's D2 analysis as B4, 2026-12-17; open, recorded as a divergence by the user's decision D2).
  `Test.Html.Internal.Inert.mapHandler` maps such a handler at the erased message type the kernels
  make up (`Tuple.mapFirst` at `tuple2:v:v`, a record lambda at `record:3:v:v:v`), while the decoder
  built the tuple or record at its real type with the Int unboxed; compiled readers use the static
  layout only (HEAP_046, MONO_029). Natively a SIGSEGV (tuple) or an assertion in
  `spliceArgsForSaturatedCall` (record); on the JVM a `ClassCastException` (`Tuple2JO` to `Tuple2OO`,
  `RecordJO2` to `RecordO3`; the D2 analysis expected the JVM to be unaffected). JS passes. The real
  fix forwards `mapHandler` to HtmlAsJson's kind-aware mapping, which needs a
  package-definition-to-kernel override eco does not have (a design decision of its own). Recorded in
  `design_docs/elm-divergence.md` 4.15; pinned by
  `test/elm-explorations/src/TestHtmlEventMapPrimitiveHandlerTest.elm` (`-- XFAIL-NATIVE:` and
  `-- SKIP-JVM:`).
- **Concurrent compiles staging a new `--local-package` into a fresh `ECO_HOME` race** (found by 10;
  not fixed). Some fail with `ENOTEMPTY` or "file not found"; the cause looks like
  `Builder/Deps/Details.elm`. `run-jvm-e2e.js` hit it once (2 compile failures, gone on the second
  run).
- ~~**eco's JavaScript backend crashes on a kernel in an application's own source directory** (found by 13;
  not fixed). `eco make --kernel-package <pkg> --output=x.js` of an application whose `src/` holds
  `Eco/Kernel/<Name>.js` and a module importing `Eco.Kernel.<Name>` stops with
  `Eco crash: Map.!: given key is not an element in the map` (the native build of the same program works).
  The cause looks like `Builder/Build.elm` recording such kernels as `RKernel` without their chunks
  (`RKernelLocal` is never produced), so that JS generation finds no graph entry; not confirmed. Reproduce with `spikes/tensor-max/` (a program
  importing `Tensor.Graph`). Fix: link the local kernel's chunks, or report an error instead of crashing.~~ Fixed by plans/eco-0.3.0-elm-exp-issue-fixes.md F7, 2026-12-17: `Builder/Build.elm` keeps the
  local kernel's parsed chunks (`RKernelLocal`) and `Builder/Generate.elm` links them; pinned by
  `test/scripts/js-kernel-overrides.test.js` ("a kernel application's own kernel module is linked ..."), on Stage 1; the native `eco` carries the fix after the end-of-plan re-bootstrap.
- **The native compiler's infinite-type check never fires** (found by 12, reproduced 2026-12-17;
  cause found and fix in the tree 2026-12-17, native confirmation owed). `build/compiler/build-kernel/bin/eco make`
  on `f x = x x` or `f x = [x, [x]]` exits 139 (stack exhaustion in
  `Compiler.Type.Type.variableToCanType`); on `f x = let g y = y y in 1` it exits 0 with no error.
  Stage 1 reports INFINITE TYPE. Cause: the solver engine's lambda-set specialization (native and
  JVM alike) read a tail-recursive loop's parameter types before its tail calls, so
  `Compiler.Type.Solve.solveGo`'s continuation `cont` was devirtualized to `identity` and the occurs
  checks never ran (plans/eco-0.3.0-elm-exp-issue-fixes.md F1, invariant LSS_044). Tests:
  `test/elm/src/TailCallFunctionArgLambdaSetTest.elm` and a unit test pass on Stage 1; the native
  gate `cmake --build build --target native-compile-errors` (3 new `InfiniteType*` programs) and the
  10 `eco-elm-tests` failures need the re-bootstrap.
- **`HoleyAliasLocalRecTest` fails when the compiler's suite runs natively** (found by 12; cause
  found and fix in the tree 2026-12-17, native confirmation owed). It reports "GBox has a wrong field
  type". Not F1's cause: `List.map2 (<|) [ f, g ] xs` after an earlier `List.map f` filed `(<|)` at
  the lambda set `{ f }` because `(<|)` was translated before the list (plans/eco-0.3.0-elm-exp-issue-fixes.md
  F2, LSS_043 amended). `test/elm/src/KernelCallbackGlobalRefLambdaSetTest.elm` passes on Stage 1;
  the test itself needs the re-bootstrap (`eco-elm-tests`, chunk `Compiler`).
- ~~**19 compiler tests check JavaScript-host behaviour** (found by 12): 5 in `Data.Int64`, 1 in
  `Parse.Number`, the 13 of `GoldenConstraintTest`.~~ Deleted 2026-12-17 (user decision), with the 6
  host-dependent tests F3 added (2 in `Data.Int64`, 3 in `Parse.Number`, 1 in the erased path's
  `LargeIntLiteralTest`); `GoldenConstraintTest.elm` is removed whole.
- ~~**A top-level `Float` value is not memoized natively** (found by 03): it is recomputed at each use.~~
  Fixed by plans/eco-0.3.0-elm-exp-issue-fixes.md F6, 2026-12-17: scalar (`Int`, `Float`, `Char`) CAFs
  whose body makes a call are memoized natively and on the JVM (CGEN_068, HEAP_035, JVM_CGEN_006);
  `test/elm/src/TopLevel{Float,Int,Char}ComputedOnceTest.elm` pass on Stage 1 natively and on the JVM.
  The native `eco` and the JVM-built compiler carry it after the next bootstrap.
- **Build-system gaps** (found by 04 and the cleanup pass): `eco-jvm` and `check-jvm` race when built
  in one cmake invocation; the five `test/scripts/check-jvm-*.sh` scans are not part of `check-jvm`.
- **eco-test's known limits** are in the implementation notes of 11 (results of earlier sub-runners
  lost after a signal; the duration histogram omits crashed batches) and 12 (a plain `Test` of 10^6
  cases does not run); `eco test` under Stage 1 is in 09's.
