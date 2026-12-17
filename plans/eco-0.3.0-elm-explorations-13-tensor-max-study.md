---
status: done
updated: 2026-12-17
---

# eco 0.3.0 explorations 13: Tensor to MAX, design study and spike

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline B5).

**Depends on:** 02 (`ElmTensor`), 04 (the `Tensor` API, its kernel home and `TensorOps.hpp`). Uses
the in-tree MAX dependency (`cmake/EcoMax.cmake`, `runtime/src/max/`), not a plan of this series.

**Depended on by:** nothing in 0.3.0. Production work, if the study recommends it, gets its own plan.

> **Ruling applied (M9, 2026-12-16).** B5's Route 1 "through `eco-lab/tensor`'s session host
> (`plans/tensor-max-session.md`)" cannot run from this checkout. That host (`spikes/max/tensor`,
> with `spikes/max/mnist/host/max_bridge.cpp` folded into it) is not here: `spikes/` does not exist.
> `plans/llvm-24-upgrade.md` records that the MAX spike's sources left for the separate elm-max
> repository.
>
> So the spike uses the in-tree `runtime/src/max/` (`MaxLoader`, `MaxVerify`) and the `mo` graph
> form of `test/max/graph.mlir`, which `max-smoke-test` already compiles and runs. MAX is an
> optional capability, never a requirement: nothing in `Tensor` depends on it, and every build
> without MAX behaves as today. `eco-lab/tensor`'s session host stays the reference design for a
> production plan; whether to re-import it from elm-max is Q10 of the design note.

## Current state (verified 2026-12-16)

### In the tree

- **MAX as a dependency:** `deps/max/pyproject.toml` pins `max==26.7.0`; `deps/versions.env` has
  `MAX_VERSION=26.7.0` and `LLVM_FOLLOWS=max` (eco and MAX share one LLVM). `cmake/EcoMax.cmake`:
  `ECO_MAX` = `AUTO` (on where MAX publishes wheels: Linux glibc x86_64/aarch64, macOS arm64, and uv is
  installed), `ON` or `OFF`; the `release`, and other presets in `CMakePresets.json`, set `OFF`
  ("release bundles: eco never ships MAX"). When on, configure installs the wheel into
  `${ECO_MAX_ENV}` (default `build/toolchain/max-env`) and sets `ECO_MAX_ENABLED`,
  `ECO_MAX_PACKAGE_ROOT`, `ECO_MAX_INCLUDE_DIR`.
- **Loader:** `runtime/src/max/MaxLoader.hpp`, namespace `eco::max`: libmax is `dlopen`ed on first use
  ("eco does not link libmax: the library is about 300 MB"); `ECO_MAX_FUNCTIONS` lists every C API
  function used (`M_newRuntimeContext`, `M_setModelPath`, `M_compileModelSync`, `M_initModel`,
  `M_newAsyncTensorMap`, `M_borrowTensorInto`, `M_executeModelSync`, `M_getTensorByNameFrom`,
  `M_getTensorData`, ...); `const Api *load(const LoadOptions &, std::string &error)`; telemetry off by
  default.
- **Verifier:** `runtime/src/max/MaxVerify.hpp` `std::string verifyModule(const std::filesystem::path &)`,
  because `M_compileModelSync` "crashes on input it cannot parse instead of reporting an error"; it
  refuses bytecode whose MAX ops carry MLIR properties.
- **Library and test:** `eco_max` (STATIC, built only when MAX is enabled; links MLIR parser and IR);
  `max-smoke-test` (`test/max/MaxSmokeTest.cpp`) compiles and runs `test/max/graph.mlir`
  (`out = in0 x in1 + in0`, 2x2 f32, `rmo.matmul` + `rmo.add` inside `mo.graph`, argument names
  `input0`, `input1`, result `output0`) from text and from bytecode, and checks the numbers; target
  `run-max-smoke`, run by `full` when the target exists. **No program-facing path to MAX exists:**
  neither `eco_max` nor `MaxLoader` is linked into the runtime or any kernel library.

### Not in the tree (described by done plans)

- `plans/nabla-api-in-elm.md` (done 2026-11-11), `plans/tensor-max-session.md` (done 2026-11-14),
  `plans/mlir-bytecode-to-max.md` (done 2026-11-11), `plans/tensor-eval-in-elm.md` (done 2026-11-12),
  `plans/tensor-api-round2.md` (partial), `plans/tensor-dsl.md` (superseded) describe
  `spikes/max/{tensor,mnist,opcheck,models,...}` and the `eco-lab/tensor` package: a typed graph DSL
  in Elm (`Tensor kind dtype shape`, shape tags, explicit broadcasting, autodiff), MLIR bytecode
  written by Elm, and a session host behind two Bytes ports (`maxOut`/`maxIn`) with compile on a worker
  thread.
- Facts those plans record that bear on this study:
  - MAX compiles each structurally new graph in a fixed 19-25 s, growing slowly with size ("One
    GPT-like block took 25 s and 96 inlined copies 34 s", `nabla-api-in-elm.md`); a graph with the same
    bytes hits MAX's cache.
  - "MAX's C API does not take rank-0 inputs" (`nabla-api-in-elm.md`).
  - MAX has no in-memory module entry point: the graph goes to a file, then `M_setModelPath` +
    `M_compileModelSync` (`mlir-bytecode-to-max.md`).

## Design

### The two routes (outline B5, decision 9: Route 1 first)

**Route 1, library-level.** A `Tensor.Graph` value records operations on symbolic tensors; `run`
turns it into one `mo` graph, hands it to MAX with eager `Tensor` values as inputs, and returns eager
`Tensor` results. No compiler change.
- Inputs: **copied by default** into a buffer the kernel owns (`malloc`, 64-byte aligned), then
  handed over with `M_borrowTensorInto`. A zero-copy hand-off of the `ElmTensor` data is **unsafe as
  far as is known**: `plans/tensor-api-round2.md` (step 3 of its host change) records that MAX can
  put an output *into a borrowed input's buffer* ("if its data pointer lies inside any borrowed
  input's range (MAX reused an input buffer)"). Writing into an Elm tensor would break immutability
  (an Elm value changes under every other reference to it), which no speed gain justifies.
  - Zero copy is allowed only if the spike proves that MAX never writes a borrowed input. Q4
    asks for that proof, by a test that compares the input bytes before and after a run of an
    in-place-friendly graph (`add` of an input to itself), on the pinned MAX version.
  - Even then the input must not move during the run: a large tensor is a YLOS object (02) and
    never moves, but a small one is a nursery object that a collection would copy. The kernel
    must not allocate between borrowing and the end of `M_executeModelSync`.
  - Alignment: `ElmTensor` data is only 8-byte aligned (02, Design 2). Whether MAX's CPU
    kernels require more is part of Q4.
- Outputs: copied from `M_getTensorData` into fresh tensors (MAX owns its buffers).
- Cost model: one compile per graph shape, so worthwhile only when a program runs the same graph
  many times or the graph is heavy.

**Route 2, compiler-level.** MonoOpt finds chains of `Eco.Kernel.Tensor` calls whose intermediates do
not escape, and outlines them into a region lowered to `mo`, compiled once (ahead of time or at first
run) and cached, with an eager fallback when MAX is absent. Same 19-25 s first-compile cost; needs a
new MLIR dialect boundary, a cache, and a fallback path in every build. Not prototyped in 0.3.0.

### Questions the design note must answer

1. **Route choice:** does Route 1 cover the use cases (batch numerics, training loops) at acceptable
   cost, making Route 2 unnecessary for now?
2. **Element types:** which of 04's dtypes MAX's CPU kernels accept (f32 surely, per
   `graph.mlir`; f64, i64, i32, u8 and bool to be probed). What `Tensor.Graph` does with an
   unsupported dtype (refuse at `run` with `Err`, or cast).
3. **Semantics gap:** 04 fixes reduction and matmul order for bit-identical results; MAX will not
   follow it. The note states the contract (results within a tolerance, documented per op) and
   whether `Tensor.Graph` results may differ from eager ones.
4. **Memory and GC:** whether MAX ever writes into a borrowed input (it can put outputs there,
   `tensor-api-round2.md`), so whether zero-copy input borrowing is safe at all; the alignment MAX
   needs against `ElmTensor`'s 8 bytes; the cost of the input copy against the compile and run
   times; output copies; large outputs (YLOS placement, 02).
5. **Rank 0 and broadcasting:** MAX refuses rank-0 inputs; 04 has numpy broadcasting; the recorder
   reshapes scalars to `[1]` and emits explicit broadcasts.
6. **Packaging:** MAX is never shipped (`EcoMax.cmake`); how a user program finds libmax at run time
   (an environment variable naming the package root, `LoadOptions.packageRoot`), and what
   `Tensor.Graph.run` returns when it cannot (`Err MaxUnavailable`, never a crash). Licence: MAX's own
   licence, fetched by the user, not redistributed.
7. **Compile latency:** 19-25 s per new graph. Where the cache lives (MAX's cache, keyed by graph
   bytes), whether eco adds its own, and how a program can compile ahead of time.
8. **Backends:** Route 1 is native-only; under JVM and JS `run` returns `Err MaxUnavailable` (or
   evaluates eagerly through 04's kernels; choose one).
9. **Text or bytecode:** the spike writes generic `mo` text, as `graph.mlir`; production would write
   bytecode (`mlir-bytecode-to-max.md`) through eco's MLIR in C++, with `verifyModule` before every
   compile.
10. **Relation to `eco-lab/tensor`:** rebase that package on `eco/experimental` Tensor (outline's
    alternative), re-import its host from elm-max, or keep the small recorder; and whether its typed
    shapes belong in eco/experimental.

### The spike (deliberately small)

```elm
module Tensor.Graph exposing (Graph, Node, input, matmul, add, sum, run, Error(..))
-- (lives in the spike's own project, not in eco/experimental)

type Error = MaxUnavailable String | Refused String | Failed String

input : Int -> Node                          -- the i-th input of run
matmul : Node -> Node -> Node
add : Node -> Node -> Node
sum : Node -> Node                           -- full reduction, result shape [1]
run : Node -> List Tensor -> Result Error Tensor
```

`Node` is an ordinary Elm tree; `run` serialises it to a small op list and calls one native-only
kernel `Eco.Kernel.TensorMax.run`, which writes `mo` text in the form of `test/max/graph.mlir`
(shapes and dtype from the input tensors), checks it with `eco::max::verifyModule`, compiles and runs it
through `eco::max::load` with **copies** of the inputs, and copies the output into a fresh F32 tensor.
`sum` needs a `mo` reduction op that `graph.mlir` does not show; step 1 obtains its text.

The spike project is an application, and an application cannot import `Eco.Kernel.*`:
`Pkg.isKernel` grants kernel imports only to the authors `elm`, `elm-explorations` and `eco`. It is
therefore built with `eco make --kernel-package eco/tensor-max-spike`, which makes it a
`KernelApplication` (`Builder/Build.elm`), as the compiler's own build does.

**Acceptance test.** One program, native, on a machine with MAX enabled:
- inputs `a : [64,32]` and `b : [32,16]`, F32, deterministic integer-valued data (for example
  `(i*7 + j*3) mod 11 - 5`), so that every product and partial sum is an exactly representable small
  integer and summation order cannot change the result;
- computes `Tensor.sum (Tensor.matmul a b)` eagerly (04) and `run (sum (matmul (input 0) (input 1)))
  [ a, b ]` on MAX;
- prints both and `-- CHECK:`s that they are **equal** (exact, thanks to the integer data), plus a
  second case with non-integer data compared within a relative tolerance of 1e-5;
- prints the compile time and the second (cached) run's time on stderr, recorded once with the
  machine named in the design note.

## Steps

1. **Probe dtypes and ops** (Q2, Q4).
   - Obtain the `mo` text of a full reduction (and of `add`/`matmul` at each dtype) from MAX's own
     Python graph API in `build/toolchain/max-env` (`max.graph`; build the graph, then print or
     save its MLIR). `graph.mlir` was made that way.
   - Extend copies of `test/max/graph.mlir` in `/tmp/` to f64, i64, i32, ui8 and i1, and run each
     through `max-smoke-test`'s code path: a throwaway driver under `/tmp/`, linked against
     `eco_max`. Record which compile and run.
   - With the same driver, run `out = in0 + in0` with `in0` borrowed, and compare `in0`'s bytes
     before and after the run (Q4). Also record whether MAX accepts an input that is only 8-byte
     aligned.
2. **Spike project** outside the shipped packages: `spikes/tensor-max/` (new; `spikes/` does not
   exist today). It contains:
   - an `elm.json` depending on `eco/experimental` (local package), which since U4 also means
     `elm/bytes` and `elm-explorations/linear-algebra`;
   - `src/Tensor/Graph.elm`;
   - `src/Eco/Kernel/TensorMax.js`, a stub where `run` returns
     `Err (MaxUnavailable "native only")`;
   - `src/MatmulSum.elm`, the acceptance program.

   It is built with `--kernel-package eco/tensor-max-spike` (Design) and is not added to any test
   suite or bundle.
3. **Native kernel:** `spikes/tensor-max/native/TensorMaxExports.cpp`, with
   `extern "C" uint64_t Eco_Kernel_TensorMax_run(uint64_t ops, uint64_t inputs)`.
   - `eco make` has no option for extra libraries (`EcoNativeDriver.cpp` links only the configured
     kernel archives). So: build the program with `--output=<file>.o` (object only), then link by
     hand against the eco runtime and kernel archives, the spike's object and `eco_max`.
   - `eco_max` links MLIR's parser and IR libraries (for `verifyModule`), so the hand link pulls in
     MLIR: a glibc build-tree link, never a bundle.
   - Record the exact link line in the design note.
   - The kernel follows 04's GC discipline: read the input shapes and **copy** the data (Design),
     run, then allocate the outputs.
4. **Kernel tables: none needed for the spike.** A kernel with no `kernelUse` entry "is treated as
   building and reading every type in its signature" (`Visibility.elm`), which is the safe
   default. The production plan would add a `TensorMax` entry like 04's.
5. **Run the acceptance test** once; record times and the machine.
6. **Write `plans/tensor-max.md`** (front matter `status: not-started` or `superseded`, per the
   outcome): the answers to Q1-Q10, the spike's results, the chosen route, and the outline of a
   production plan (or the reasons not to have one).
7. **Clean up:** keep or delete `spikes/tensor-max/` as the design note decides (it never enters a
   gate). No compiler file was changed.

## Tests

- The acceptance program of the spike (native, MAX enabled), run by hand; its `-- CHECK:` lines
  recorded from the eager run on the same machine. Not part of any suite: the spike needs MAX, which
  CI's `full` provides only as `run-max-smoke`.
- No JVM or JS test: Route 1 is native-only by design (Q8); the JS stub is compiled only.
- Nothing shipped changes, so no regression suite is needed beyond `run-max-smoke` staying green.

## Gates

- `cmake --build build --target run-max-smoke 2>&1 | tee /tmp/b13-smoke.txt` (MAX enabled, before
  and after; the spike must not touch it).
- The acceptance program once, output to `/tmp/b13-spike.txt`.
- No full gate for this plan; the series-end gates cover the rest of the tree.

## Corrections to the outline

1. Route 1 "through `eco-lab/tensor`'s session host": the host is not in the checkout (ruling M9);
   the spike uses `runtime/src/max/` instead.
2. "Natively that is a zero-copy hand-off of the inline data": **not safe as far as is known**.
   MAX can place outputs in a borrowed input's buffer (`tensor-api-round2.md`), which would mutate
   an Elm value. Inputs are copied unless Q4 proves otherwise. Outputs need one copy, since MAX owns
   its result buffers.
3. Route 1 "needs no compiler work": true for the spike (a kernel without a `kernelUse` entry is
   treated conservatively, and `--kernel-package` gives an application kernel imports). Production
   needs a new kernel home and wiring like 04's. No compiler *pass* changes.
4. The outline's equality acceptance ("output equal to the eager result") holds exactly only with
   integer-valued data; in general MAX's summation order differs from 04's fixed order, so the test
   uses exact data plus a tolerance case.
5. MAX is off in release bundles and absent on Windows and musl (`EcoMax.cmake`), so any production
   Route 1 must be an optional run-time capability, not a dependency of `Tensor`.

## Cross-plan contracts

- Consumes: 02's `ElmTensor` layout (dtype codes, dims, inline data), 04's `Tensor` Elm type and
  `TensorOps.hpp` (`Eco::TensorOps`), `eco::max::load` / `eco::max::verifyModule`.
- Produces for 0.3.0: only `plans/tensor-max.md`. Spike names (`Tensor.Graph`, kernel home
  `TensorMax`, `Eco_Kernel_TensorMax_run`) are provisional and not shipped.

## Unverified / risks

- **f64 on MAX CPU** is not known (step 1). If MAX lacks it, the bridge to F64 tensors needs a cast
  in the graph or a refusal, and Route 1 serves F32 only.
- **Linking a spike kernel into an eco program:** `eco make` takes no extra library, so the spike
  hand-links an object-only output (step 3). The exact runtime archive list and order must be
  copied from `EcoNativeDriver.cpp`'s Linux link (Utils last among the Elm kernels). A temporary
  local change to the kernel list is the fallback, and it is not kept.
- **JIT path:** `eco run`/the JIT find `Eco_Kernel_*` symbols in the process. The spike does not use
  the JIT.
- **Compile time** may dominate the spike's run (19-25 s); the acceptance test reports the cached run
  separately.
- **The elm-max repository's** current state (whether its host could be reused) was not examined; it
  is outside this checkout.

## Review (2026-12-16)

Adversarial review against `runtime/src/max/`, `test/max/`, `cmake/EcoMax.cmake`, the compiler's
kernel-import rules and the done MAX plans. Changes:

- **PROBLEM note.** Replaced by ruling M9 (in-tree `runtime/src/max/`; MAX optional).
- **Zero-copy inputs reversed.** `plans/tensor-api-round2.md` records that MAX can write outputs
  into a borrowed input's buffer, which would mutate an immutable Elm tensor. Inputs are now copied
  by default. Q4 and step 1 must prove whether a no-write guarantee exists, and check alignment
  (`ElmTensor` data is 8-byte aligned).
- **Kernel imports.** An application cannot import `Eco.Kernel.*` (`Pkg.isKernel`: authors elm,
  elm-explorations and eco only). The spike is now built with `--kernel-package`.
- **No `Visibility.elm` change needed.** A kernel without a `kernelUse` entry is treated
  conservatively. Steps 4 and 7 and the risks were corrected.
- **Link.** `eco make` has no extra-library option, so the spike hand-links an object-only output.
  `eco_max` drags in MLIR libraries.
- **Reduction op text.** Step 1 now obtains the `mo` text for `sum` (and per-dtype ops) from MAX's
  Python graph API in `build/toolchain/max-env`; `graph.mlir` shows only `matmul` and `add`.
- The spike's `elm.json` now carries U4's new dependencies of eco/experimental.

Verified and left as written:
- the `MaxLoader`/`MaxVerify` APIs and the `ECO_MAX_FUNCTIONS` names;
- `max-smoke-test` and `graph.mlir`;
- `run-max-smoke` in `full` (root `CMakeLists.txt`);
- `ECO_MAX` `AUTO` here, with `build/toolchain/max-env` present;
- the presets setting it `OFF`;
- rank-0 inputs refused (`nabla-api-in-elm.md`);
- the acceptance arithmetic: entries in [-5, 5], products at most 25, sums of 32 and then 1,024
  products far below 2^24, so the result is exact in f32.

Unverified:
- whether MAX writes into borrowed inputs on the pinned version;
- f64 and integer dtypes on MAX CPU;
- the hand-link line;
- the state of the elm-max repository.

## Implementation notes (2026-12-17)

**What of MAX is here.** `ECO_MAX=AUTO` is on in `build`: MAX 26.7.0 in `build/toolchain/max-env`
(Python 3.11, `max.graph` importable), `libeco_max.a` built, `run-max-smoke` 15/15 PASS before and
after. So everything was executed for real; nothing below is only designed except Part 2 of
`plans/tensor-max.md`.

**Built** (all new; no compiler, runtime, kernel or CMake file changed):
- `plans/tensor-max.md` (`status: not-started`): the design note (Q1-Q10 answered with the spike's
  evidence, measurements with the machine named, the worked example) and the production plan (Part 2,
  decisions D1-D4 for the user).
- `spikes/tensor-max/` (kept, as the note's evidence; it is in no CMake target, suite, checker or
  bundle): `elm.json`, `src/Tensor/Graph.elm`, `src/Eco/Kernel/TensorMax.js`, `src/MatmulSum.elm`,
  `native/MoGraph.hpp` (op list -> checked graph -> `mo` text), `native/MaxRun.{hpp,cpp}` (load, verify,
  compile with a process cache, run on copies, copy out), `native/TensorMaxExports.cpp`
  (`Eco_Kernel_TensorMax_run`), `native/MoGraphTest.cpp` (unit tests), `native/Probe.cpp` (step 1),
  `build.sh` (builds all of it into `/tmp/tensor-max-spike` or a given directory, hand link included).
- `plans/eco-0.3.0-elm-explorations.md`: status line, the Part 6 f64 item marked checked, and one new
  "Found during implementation" item (below).

**Results** (Intel Xeon 6521P, 24 CPUs, 15 GiB, Linux 6.12 container, MAX 26.7.0 CPU; each run once,
except the probe, run three times to see MAX's on-disk cache; details in `plans/tensor-max.md`):
- Step 1 probe: F64, F32, I64, I32, U8 compile and run `add` (broadcast), `matmul`, `sum` with exact
  results; Boolean does not compile ("could not elaborate the generated KGEN"). With inputs borrowed
  directly, MAX wrote into no input (three graphs, 4 / 4,096 / 1,048,576 elements), but for the identity
  graph the output **is** the input buffer; 8- and 4-byte aligned inputs work. Cold compiles 9.5-32 s;
  the same graph text 1-5 ms later (MAX's on-disk cache, also across processes).
- `tensor-max-unit`: 42/42 without MAX (including: the writer reproduces `test/max/graph.mlir` byte for
  byte; every written graph passes `eco::max::verifyModule` as text and as eco-written bytecode);
  47/47 with `--with-max`.
- Acceptance program, once, output in `/tmp/b13-spike.txt`: every `-- CHECK:` line met (exact case
  219 = 219; tolerance case 30.913207456469536 vs 30.913188934326172, relative 6.0e-7; broadcast add
  equal on the whole [64,32] result; cached run equal; mismatched matmul `Refused`). Compile 32.3 s and
  9.4 s cold (fresh `MODULAR_CACHE_DIR`), cached runs 0.12 ms execute, copies a few microseconds, wall
  41.8 s, peak RSS 2.28 GB. With `ECO_MAX_PACKAGE_ROOT=/nonexistent/modular` the same binary gives
  `MaxUnavailable "..."` and exit 0.
- `run-max-smoke` before and after: OK, 0 failures. `check-kernel-alias-arity.py`: 0 disagreements
  (it does not scan `spikes/`). No elm-tests run (no compiler source changed).

**Deviations.**
1. `run : Node -> List Tensor -> Task Error Tensor`, not `Result Error Tensor`: running MAX loads a
   300 MB library, writes a file, fills MAX's on-disk cache and depends on the machine; side effects
   only through Tasks. The kernel is a synchronous `makeBinding` Task (`failSErr` kinds 0/1/2 become
   `MaxUnavailable`/`Refused`/`Failed` in Elm). `Graph` is a type alias of `Node`.
2. The kernel's result dtype is the graph's (any of the five supported), not always F32; rank-0 inputs
   are sent as `[1]` and the logical shape is restored (Q5); empty tensors and Boolean are refused.
3. The acceptance program also depends on `eco/system` (prints through `Stream`), and adds a broadcast
   case, a cached-run case and a refused case to the plan's two.
4. The probe driver lives in `spikes/tensor-max/native/Probe.cpp`, not a throwaway under `/tmp/`.
5. The input copies are made before the compile (not just before execute), so no Elm-heap pointer is
   read after the compile starts.
6. **The JS stub is not compiled**, only syntax-checked (`node --check`): eco's JS backend crashes on
   any application-local kernel (`eco make --kernel-package eco/tensor-max-spike --output=x.js` gives
   `Eco crash: Map.!: given key is not an element in the map`; a stub with no imports crashes the same;
   the same project compiles to JS when the program does not import `Tensor.Graph`). A compiler defect
   outside this plan, logged in the index's "Found during implementation" list. A production kernel in
   eco/experimental (a package) is not affected. Fixed 2026-12-17 by plans/eco-0.3.0-elm-exp-issue-fixes.md F7:
   with Stage 1 the spike now compiles to JS (development mode; `--optimize --debug` is refused on JS
   output) and its stub runs, printing `MaxUnavailable "native only"`.
7. The hand link omits the native driver's temporary `-T` text-placement script (layout only).

**Unverified.** Integer overflow semantics on MAX (si32/ui8/si64); whether MAX's matmul uses FMA; MAX on
aarch64 and macOS; MAX's throughput against the eager kernels on large tensors (Part 2 step 9); the
elm-max repository. The JVM was not involved (Route 1 is native only; no JVM file was written).
