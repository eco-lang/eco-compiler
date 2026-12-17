---
status: not-started
updated: 2026-12-17
---

# Tensor on Modular MAX: design note and production plan

The study of sub-plan 13 of the eco 0.3.0 explorations
(`plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md`, outline B5): how eco/experimental's
`Tensor` (sub-plans 02 and 04) can run on Modular MAX, what a spike showed, and the production plan the
study recommends. Part 1 is the design note (the answers to Q1-Q10, with the spike's evidence). Part 2
is the plan. Nothing of Part 2 is implemented; the spike lives in `spikes/tensor-max/` and never enters a
gate.

**Recommendation.** Route 1 (a library-level graph recorder run by MAX), as an optional, native-only
capability of eco/experimental, with inputs copied into MAX. Not Route 2 (compiler-level outlining) for
now. Whether to do Part 2 at all, and decisions D1-D4 below, are the user's.

---

## Part 1: design note

### What was built and run (2026-12-17)

`spikes/tensor-max/` (built by `spikes/tensor-max/build.sh [OUT_DIR]`; needs a glibc build tree with
MAX enabled, as `cmake --preset build` gives where uv is installed):

| file | what |
|---|---|
| `src/Tensor/Graph.elm` | `Node` (`input`, `matmul`, `add`, `sum`), `Error(..)` (`MaxUnavailable`, `Refused`, `Failed`), `run : Node -> List Tensor -> Task Error Tensor`; serialises the tree to an op list and calls `Eco.Kernel.TensorMax.run` |
| `src/Eco/Kernel/TensorMax.js` | the JS stub: a Task failing with `MaxUnavailable "native only"` |
| `src/MatmulSum.elm` | the acceptance program (worked example below) |
| `native/MoGraph.hpp` | op list parser, shape and dtype inference with the eager API's rules, generic-form `mo` writer (header-only, no eco heap, no MAX) |
| `native/MaxRun.{hpp,cpp}` | load MAX (`eco::max::load`), verify (`eco::max::verifyModule`), compile with a per-process model cache, run on 64-byte aligned **copies** of the inputs, copy the output out |
| `native/TensorMaxExports.cpp` | `uint64_t Eco_Kernel_TensorMax_run(uint64_t ops, uint64_t inputs)`: the Elm-heap side (reads the tensors, builds the result tensor and the Task) |
| `native/MoGraphTest.cpp` | `tensor-max-unit`: 42 checks without MAX, 5 more with `--with-max` |
| `native/Probe.cpp` | `tensor-max-probe`: step 1's probe of dtypes, in-place writes, aliasing, alignment and the compile cache |

Deviations from sub-plan 13's spike design: `run` returns a `Task Error Tensor`, not a `Result`
(running MAX loads a 300 MB library, writes a file, fills MAX's on-disk cache and depends on the
machine; side effects only through Tasks); `Graph` is an alias of `Node` (a graph is its result node);
the program prints through `eco/system`'s `Stream`, so the spike also depends on `eco/system`; the
probe driver is kept in the spike folder (not thrown away under `/tmp/`) as the evidence for Q2/Q4/Q7.

**Hand link** (`eco make` has no option for extra libraries; `eco make --output=MatmulSum.o` gives the
program object). The line is the glibc build-tree link `eco-boot-native --verbose` prints, without its
temporary text-placement script (`-T`, layout only), plus the spike's objects and `eco_max` with its MLIR
libraries after the `--end-group` (`build.sh` has it in full, with every archive):

    ld.lld --eh-frame-hdr -pie -z notext -dynamic-linker /lib64/ld-linux-x86-64.so.2 -o MatmulSum
      Scrt1.o crti.o crtbeginS.o
      MatmulSum.o TensorMaxExports.o MaxRun.o
      --start-group libEcoEntryStatic.a libEcoRuntimeStatic.a libElmKernel_{Basics..List}.a
        --whole-archive libElmKernel_Utils.a --no-whole-archive libElmKernel_{JsArray..EffectRegistry}.a
        libEcoKernel_*.a libEcoSystem_*.a libEcoExperimental_{Dynamic,JsonAuto,Tensor}.a
      --end-group
      libeco_max.a libMLIRParser.a libMLIRBytecodeReader.a libMLIRAsmParser.a libMLIRBytecodeOpInterface.a
      libMLIRIR.a libMLIRSupport.a libLLVMSupport.a libLLVMDemangle.a
      -lpthread -lm -lc -lstdc++ -lcurl -lssl -lcrypto -lzip -lz -ldl -lrt -lgcc_s libgcc.a -lgcc_s
      libunwind.so crtendS.o crtn.o -rpath <llvm-mlir>/lib/x86_64-unknown-linux-gnu

`TensorMaxExports.cpp` is compiled with the eco/experimental Tensor kernel's flags (`-ffp-contract=off`,
`-DENABLE_GC_STATS=1`, the kernel include paths).

### Measurements

All on one machine, each measured once (the acceptance program once; the probe three times, the later
runs to see MAX's on-disk cache): **Intel Xeon 6521P, 24 logical CPUs, 15 GiB RAM, Linux 6.12 (Debian 13)
container, MAX 26.7.0 CPU, eco build tree `build` (RelWithDebInfo, asserts on), 2026-12-17.** Not to be
compared with numbers from other machines.

Cold compile (`M_compileModelSync` + `M_initModel` + `M_waitForModel`) of tiny graphs, first probe run,
MAX's default cache (`~/.cache/modular`), which already held MAX's own kernel caches from earlier use:

| graph | F64 | F32 | I64 | I32 | U8 |
|---|---|---|---|---|---|
| add [4,3] + [3] | 9.8 s | 9.5 s | 9.7 s | 9.5 s | 9.7 s |
| matmul [4,3] x [3,2] | 24.9 s | 24.8 s | 25.7 s | 29.8 s | 26.3 s |
| sum [4,3] -> [1] | 10.6 s | 10.5 s | 10.7 s | 10.6 s | 11.1 s |
| sum (matmul [64,32] x [32,16]) | | 31.8 s | | | |

- The same graph text compiled again: 1.1-1.6 ms in the same process, 1-5 ms in a new process (MAX's
  on-disk cache, `~/.cache/modular/.mogg_cache/<hash>/26.7.0/`, 163 files written by the first probe run;
  `MODULAR_CACHE_DIR` moves it). With eco's process cache a cached run does no compile call at all.
- Execute (`M_executeModelSync`) of these graphs: 0.05-0.34 ms; first execution of a fresh model 1.0 ms.
- Copy-in of the acceptance inputs (8 KiB + 2 KiB) 0.002-0.004 ms; copy-out of a [1] or [64,32] result
  0.000-0.003 ms. Write + verify of the graph text 0.3-0.5 ms.
- Acceptance program (`MODULAR_CACHE_DIR` set to an empty directory, so every graph compiled cold):
  wall 41.8 s, of which compile 32.3 s (matmul+sum) and 9.4 s (broadcast add); peak RSS 2.28 GB (MAX's
  compiler); user 70.8 s (MAX compiles on several threads).
- Not measured: throughput of MAX against the eager kernels (04) on large tensors (the graphs here are
  too small to say anything; Part 2 step 9 owes it).

### Worked example: `sum (matmul a b)` (the acceptance test, run 2026-12-17)

`a : [64,32]`, `b : [32,16]`, F32, entries `(i*7 + j*3) mod 11 - 5`. The op list `Tensor.Graph.run`
serialises for `sum (matmul (input 0) (input 1))`:

    input 0
    input 1
    matmul 0 1
    sum 2

and the `mo` text the kernel writes for it (printed by `writeMo` for these shapes; the kernel does not keep the
file):

    "builtin.module"() ({
      "mo.graph"() ({
      ^bb0(%arg0: !mo.tensor<[64, 32], f32>, %arg1: !mo.tensor<[32, 16], f32>):
        %0 = "mo.chain.create"() : () -> !mo.chain
        %1 = "rmo.matmul"(%arg0, %arg1) : (!mo.tensor<[64, 32], f32>, !mo.tensor<[32, 16], f32>) -> !mo.tensor<[64, 16], f32>
        %2 = "rmo.reshape"(%1) {newShape = #mosh<ape[1024]> : !mosh.ape} : (!mo.tensor<[64, 16], f32>) -> !mo.tensor<[1024], f32>
        %3 = "rmo.mo.reduce.add"(%2) {axis = 0 : index, outputParamDecls = #kgen<param.decls[]>} : (!mo.tensor<[1024], f32>) -> !mo.tensor<[1], f32>
        "mo.output"(%3) {parameters = #kgen<exprs[]>} : (!mo.tensor<[1], f32>) -> ()
      }) {counter = 0 : i64, functionType = (!mo.tensor<[64, 32], f32>, !mo.tensor<[32, 16], f32>) -> !mo.tensor<[1], f32>, inputParameters = #kgen<param.decls[]>, resultParameters = #kgen<param.decls[]>, signature = !kgen.generator<(!mo.tensor<[64, 32], f32>, !mo.tensor<[32, 16], f32>) -> !mo.tensor<[1], f32>>, sym_name = "eco_tensor_graph", _kernel_library_paths = [], argument_names = ["input0", "input1"], result_names = ["output0"]} : () -> ()
    }) {mo.device_info_mapping = {cpu = #M.device_info<"cpu", "cpu", "unknown", "cpu">}} : () -> ()

The program's stdout (`/tmp/b13-spike.txt`), every `-- CHECK:` line of `MatmulSum.elm` met:

    exact eager: 219
    exact max: 219
    exact max shape: [1]
    exact equal: True
    tolerance eager: 30.913207456469536
    tolerance max: 30.913188934326172
    tolerance within 1e-5: True
    broadcast equal: True
    cached run equal: True
    refused: Refused "matmul: shapes [64,32] and [64,32] do not match"

and its stderr, one kernel line per `run` (cold compile, then the process cache; the tolerance case has
the exact case's graph text, so it is a cache hit; the refused graph never reaches MAX):

    tensor-max: ok, write+verify 0.5 ms, compile 32297.1 ms, copy-in 0.004 ms, execute 1.013 ms, copy-out 0.001 ms
    tensor-max: ok, write+verify 0.0 ms, compile 0.0 ms (process cache), copy-in 0.003 ms, execute 0.126 ms, copy-out 0.001 ms
    tensor-max: ok, write+verify 0.3 ms, compile 9425.1 ms, copy-in 0.002 ms, execute 0.180 ms, copy-out 0.003 ms
    tensor-max: ok, write+verify 0.0 ms, compile 0.0 ms (process cache), copy-in 0.002 ms, execute 0.120 ms, copy-out 0.000 ms
    tensor-max: error, write+verify 0.0 ms, compile 0.0 ms, copy-in 0.000 ms, execute 0.000 ms, copy-out 0.000 ms

With `ECO_MAX_PACKAGE_ROOT=/nonexistent/modular` the same binary prints
`error: MaxUnavailable "MAX: /nonexistent/modular/lib/libmax.so does not exist; is the max wheel installed?"`
and still the `refused:` line, exit 0.

The expected values were computed independently (Python over the same formula: 219), and the
`-- CHECK:` lines are those the eager `Tensor` run gave in the same program. The tolerance case's relative
difference is 6.0e-7 (MAX sums in f32; the eager `Tensor.sum` returns the double sum of the f32 matmul
elements).

### Answers to Q1-Q10

**Q1. Route choice.** Route 1 covers batch numerics and training loops when a program runs a graph of
fixed shapes many times: after the first compile (10-32 s cold for tiny graphs on the machine above) a
run costs a cache lookup, two copies (microseconds at these sizes) and the execute. It does not suit
one-off computations on new shapes: every new shape is a new graph and a new 10-30 s compile (once per
machine, thanks to MAX's on-disk cache). Route 2 would pay the same compile per fused region, needs a
new MLIR boundary in MonoOpt, a cache and an eager fallback in every build, and would make compile
latency appear at unpredictable points of ordinary `Tensor` code. **Route 2 is not needed now**; revisit
only if Route 1 is used and shows that hand-built graphs are the bottleneck. Open: whether MAX's
execute beats the eager kernels on large tensors (not measured; Part 2 step 9).

**Q2. Element types.** On MAX 26.7 CPU, F64, F32, I64, I32 and U8 (MAX `f64`, `f32`, `si64`, `si32`,
`ui8`) all compile and run `add` (with broadcasting), `matmul` and the full `sum`, with exact results on
small integer data (`tensor-max-probe`). Boolean (`bool`) does not compile for any of the three ("The
graph compiler could not elaborate the generated KGEN"); 04 gives Boolean tensors no arithmetic
anyway. `Tensor.Graph` therefore **refuses at `run` with `Refused`** a Boolean input, mixed dtypes in one
graph, and empty tensors; it never casts silently. Not probed: integer overflow (eager I32 and U8 wrap;
MAX's wrapping is unverified) and `sum`'s result type (MAX keeps the input dtype, so an I32 or U8 sum
can overflow where eager `Tensor.sum`, a Float, does not).

**Q3. Semantics gap.** The contract: a `Tensor.Graph` result equals the eager result exactly when every
intermediate value is exactly representable (integer-valued data, integer dtypes without overflow) and
otherwise agrees within a tolerance documented per op:
- `add`: one IEEE operation per element, as eager: bit-identical (shown: `broadcast equal: True` on the
  whole [64,32] result).
- `matmul`: MAX's blocking, summation order and, likely, FMA contraction (04 forbids contraction, ruling
  M6): within a relative error of the order of `k * eps` for inner dimension `k`.
- `sum`: f32 accumulation in MAX's order for F32 (eager returns a double): shown 6.0e-7 relative on 1,024
  terms.
`Tensor.Graph` results may therefore differ from eager ones, and its documentation says so; equality
tests must use integer-valued data, as the acceptance test does.

**Q4. Memory and GC.** Evidence: (1) with inputs borrowed directly (the probe only), MAX wrote into no
input for `in0 + in0`, `in0 + in1` and `(in0 + in0) + in0` at 4, 4,096 and 1,048,576 f32 elements; but
(2) for the identity graph (`out = in0`) **the output is the input's buffer** at all three sizes, as
`plans/tensor-api-round2.md` saw ("8 outputs inside input buffers"); and (3) MAX's own `tensor.h` speaks
of "in-place mutations the model makes to its device input". No-write is not proven for graphs in
general, so **inputs stay copied (ruling M9)**, and zero-copy of `ElmTensor` data stays forbidden. The
copy is cheap: microseconds here, a `memcpy` of the input bytes in general, against a compile of seconds
and an execute of at least tens of microseconds. Alignment: MAX accepted and computed correctly with
inputs only 8- and 4-byte aligned (4,096 and 1,048,576 elements), so `ElmTensor`'s 8-byte alignment would
not have been a problem; the copies are 64-byte aligned anyway. GC: the kernel copies the inputs before
anything else (before the compile), holds no Elm-heap pointer across a GC point, and allocates the result
only after MAX's output was copied; a result of 8 KiB or more is a YLOS object (02), allocated once. The
spike copies the output twice (MAX buffer -> `std::vector` -> tensor); production copies once, from the
MAX buffer straight into the new tensor (the MAX buffer is not on the Elm heap, so allocating while it is
alive is safe). The output map must outlive that copy, since an output may alias a (copied) input.

**Q5. Rank 0 and broadcasting.** A rank-0 input goes to MAX as `[1]`; the logical shape is tracked
separately and restored on the result (`rank-0 + rank-0` comes back rank 0; `rank-0 + [3]` is `[3]`;
unit tests and MAX runs). `rmo.add` broadcasts numpy-style itself (`[4,3] + [3]` and `[1] + [3]` ran), so
no explicit broadcast op is needed for element-wise ops; the recorder checks broadcastability first so
that the error is eco's, not MAX's. A full `sum` reshapes to `[n]` (`rmo.reshape`) and reduces axis 0
(`rmo.mo.reduce.add`) to `[1]`.

**Q6. Packaging.** MAX is never shipped. A program finds it through `ECO_MAX_PACKAGE_ROOT` (the
`modular` directory of a `max` wheel the user installed with pip or uv), checked by `eco::max::load`
against the version eco was built for (`deps/versions.env` `MAX_VERSION`); the spike falls back to the
build tree's `max-env` path, which production must not bake in. When MAX cannot be loaded, `run` fails
with `MaxUnavailable <reason>` (shown above), never a crash. MAX's licence is the user's to accept when
they install it; eco redistributes nothing. Loading MAX changes the process: it sets `MODULAR_*`
variables, starts worker threads and uses about 2.3 GB while compiling (peak RSS of the acceptance run).

**Q7. Compile latency.** 9.5-32 s per structurally new graph on the machine above, cold. MAX's on-disk
cache (keyed by the graph; `~/.cache/modular`, `MODULAR_CACHE_DIR`) serves a known graph in 1-5 ms in any
later process, so **eco needs no on-disk cache of its own**; it keeps a per-process cache of initialised
models (keyed by the graph text), which makes a repeated run cost no compile call. Ahead-of-time
compilation is just warming MAX's cache: a `Tensor.Graph.compile : Graph -> List Shape -> Task Error ()`
(Part 2) that compiles without running. The compile blocks its caller; production must compile on a
worker thread so the Elm scheduler keeps running (the spike blocks it).

**Q8. Backends.** Route 1 is native only. On JS and the JVM `run` fails with
`MaxUnavailable "native only"`; it does not evaluate eagerly, so that a program always knows which engine
gave its numbers (an eager fallback is easy to write in Elm on top, with `Task.onError`). Found on the
way: eco's JavaScript backend cannot link a kernel that sits in an *application's* source directory
(`eco make --kernel-package ... --output=*.js` crashes with "Map.!: given key is not an element in the
map"; see the series index, "Found during implementation"); the spike's JS stub was therefore only
syntax-checked. Fixed 2026-12-17 (plans/eco-0.3.0-elm-exp-issue-fixes.md F7): the stub now compiles and
runs on Stage 1. Production puts the kernel in eco/experimental, a package, where JS kernels link
normally.

**Q9. Text or bytecode.** Text. The writer produces generic-form text in exactly the form of
`test/max/graph.mlir` (`tensor-max-unit` reproduces that fixture byte for byte), writing and verifying it
takes under a millisecond, and every graph the writer produced passed `eco::max::verifyModule` both as
text and as eco-written bytecode. Bytecode (`plans/mlir-bytecode-to-max.md`) pays off only for large
graphs or inline weights, which the recorder does not produce. MAX has no in-memory entry point, so a
file is written either way; `verifyModule` runs before every compile.

**Q10. Relation to `eco-lab/tensor`.** Its session host and typed DSL are not in this checkout (they left
for the elm-max repository). Recommendation: keep the small recorder, grown op by op, in eco/experimental
next to `Tensor`; do not re-import the port-based session host (a Task kernel is simpler, needs no ports,
and fits eco/system's conventions); keep typed shapes out of eco/experimental, whose `Tensor` is
dynamically shaped (04) — a typed layer can be a separate package on top. The user decides (D1).

---

## Part 2: production plan (not started)

### Decisions for the user

- **D1.** Do this at all, and where `Tensor.Graph` lives: in eco/experimental (recommended) or a
  separate package.
- **D2.** `verifyModule` in user programs. It needs MLIR's parser linked into every program that uses
  `Tensor.Graph` (with LLVMSupport; the size cost was not measured). Options: (a) link it (safest; MAX crashes on input it
  cannot parse); (b) trust the writer, which is golden-tested against MAX-accepted fixtures, and run
  `verifyModule` only in tests; (c) a small hand-written checker of the writer's own output. The study
  leans to (b).
- **D3.** How a program finds MAX: `ECO_MAX_PACKAGE_ROOT` only (recommended), or also an
  `eco-config.json` key or a search of Python site-packages.
- **D4.** The first op set beyond `add`/`matmul`/`sum` (step 4).

### Steps

1. **Kernel home and build.** `Eco.Kernel.TensorGraph` in eco/experimental:
   `experimental-kernel/src/eco-experimental/TensorGraph/` with `MoGraph.hpp` and `MaxRun.cpp` from the
   spike, `src/Tensor/Graph.elm` exposed, `src/Eco/Kernel/TensorGraph.js` (fails `MaxUnavailable`), the
   JVM twin (same failure). In configurations without MAX (`ECO_MAX_ENABLED` false: release bundles,
   musl, Windows) the native kernel is a stub that fails `MaxUnavailable "this eco was built without
   MAX"`, so every build compiles and links as today.
2. **Linking.** The native driver links `eco_max` (and per D2 the MLIR libraries) only when the program
   references `Eco_Kernel_TensorGraph_*` and the configuration has MAX. Replaces the spike's hand link.
3. **Asynchronous compile.** `makeAsyncBinding`: on the eco thread, check the graph, copy the inputs,
   park the resume; compile and execute on `SysWorkPool`; back on the eco thread, allocate the result
   tensor and copy MAX's output into it once (Q4), then free MAX's output map. The process cache of
   models is guarded by a mutex.
4. **Op set** (D4), each op's text taken from MAX's Python graph API (`max.graph`, as step 1 of 13 did)
   and pinned by a golden test: `sub`, `mul`, `div`, `max`, `transpose`, `reshape`, `cast`, per-axis
   reductions, batched `matmul`. Each with the eager API's shape rules and messages.
5. **`compile`.** `Tensor.Graph.compile : Node -> List ( DType, List Int ) -> Task Error ()`, to warm
   MAX's cache ahead of time (Q7).
6. **Compiler wiring as 04's:** `Visibility.elm` `kernelUse`/`inspectingKernels` rows for
   `TensorGraph`, `design_docs/elm_kernel_functions.csv` rows, the kernel-home and C-symbol checkers.
7. **Tests.** Unit: `MoGraphTest` as a registered suite (no MAX needed), including the fixture golden.
   E2E with MAX: a `run-tensor-graph-max` target run by `full` when MAX is on (as `run-max-smoke`), with
   exact integer-data cases per op and dtype and tolerance cases; a `MaxUnavailable` case with
   `ECO_MAX_PACKAGE_ROOT` pointing nowhere. JS and JVM: `MaxUnavailable "native only"`.
8. **Documentation:** the semantics contract of Q3 per op, Q6's installation steps, compile latency
   and the cache (Q7), in `experimental-kernel/README.md` and the module docs.
9. **Measurement** (named machine, once, in this plan's notes): eager `Tensor.matmul`/`sum` against
   `Tensor.Graph` execute for square F32/F64 matrices from 64 to 2,048, to settle Q1's open part.

### Gates

`run-max-smoke`; the new unit suite; `TEST_FILTER=TensorGraph --target full`; `check-jvm`; a release
preset configure and build (MAX off) to prove the stub path.

### Unverified

- Integer overflow semantics of MAX's `si32`/`ui8`/`si64` add, matmul and sum (Q2).
- Whether MAX's CPU matmul contracts to FMA (Q3 assumes it may).
- MAX on macOS arm64 and Linux aarch64 (only Linux x86_64 was run).
- Throughput against eager (step 9).
- The elm-max repository's current state.
