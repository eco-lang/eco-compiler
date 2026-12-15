# eco-box-census: the JVM box census agent

A Java agent that counts, exactly and by call site, every primitive box (a boxed Int, Float or
Char) an eco program makes on the JVM: in generated code, in the runtime and in the kernels. It is
the measure of JVM phase 4 (`plans/jvm-phase4-00-master.md`, decision G14;
`plans/jvm-phase4-01-box-census.md`), the JVM analogue of native's box census and
`ECO_FORBID_PRIMITIVE_BOXES` (`runtime/src/allocator/BoxPolicy.hpp`, REP_BOX_002).

It changes nothing in the tree: the classes are rewritten as they load, and program output is
unchanged (the compiler's output is byte-identical with and without it). It grew out of the phase-4 boxing research's
prototype agent (`design_docs/jvm-backend/values-and-shapes.md` §8).

Build: `flock /tmp/jvm/cmake.lock cmake --build build --target jvm-box-census` →
`build/jvm/eco-box-census.jar`. It needs only the JDK (it names no runtime class at compile time).

## Use

```
java -javaagent:build/jvm/eco-box-census.jar=census=out.tsv -cp build/jvm/eco-runtime.jar:Test.jar eco.program.Main
```

Options, comma-separated after `=`:

| Option | Meaning |
|---|---|
| `census=<file>` | the per-site census written at exit (default `eco-box-census.tsv` in the working directory) |
| `stacks=<n>` | every n-th box of a site records the five frames above it into `<file>.stacks.tsv` (weight n); 0, the default, is off. `stacks=1` records every box (the runner uses it for `-- BOXES:` tests) |
| `forbid` | hard mode: a box whose cause is not on the allow-list throws `java.lang.Error("eco box census: forbidden box: <kind> box at <class.method:line> (<target>; cause <cause>) -- not on the allow-list")`; the first one is also printed to stderr and the census written. The program then ends as an internal error (exit 3) unless something catches it |
| `allow=<file>[#section]` | the allow-list (below); with `forbid` it decides, without it the census only marks allowed sites (column `allowed`). `forbid=<file>` is short for `forbid,allow=<file>` |
| `limit=<n>` | the box after the n-th throws an `Error` naming its site (the census is written first) |
| `events` | also count the boxed-path calls (no box by themselves): `Closure.apply`, `Fn.boxed_*` (the guarded program-entry slow path), `Shapes`/`Rt` `record/custom/tuple2/tuple3/cons(Object,Object)`, the generic `get(I)`, `ListOps.*` (kind `event`) |

The census is written just before each `Runtime.halt` in eco code (eco programs end through
`EcoMain.terminate`, which halts and so skips shutdown hooks) and from a shutdown hook; writing is
atomic and idempotent. A program killed by a signal or a timeout writes none.

### The census file

TSV, one row per site that boxed at least once, largest first:

`site kind cause class method line target count allocating bytes allowed`

- `kind`: `Int`, `Float`, `Char` (or `event`); `target`: the boxing call (`Long.valueOf`, `Rt.boxInt`, ...);
  `line`: the source line when the class has line numbers (kernels and runtime do, generated code does not).
- `count`: box operations, the analogue of native's count (natively every box allocates).
- `allocating`: those that allocated (outside `Long`'s cache [-128, 127] and `ElmChar`'s table
  [0, 256); a `Double` and a constructor always allocate); `bytes`: 16 per allocating box.
- `allowed`: the allow-list pattern that covers the site, if any.

Sum several with `test/scripts/jvm-box-census-report.py FILE|DIR...`.

## What is counted

Every call, in a class under `eco/` (the generated `eco/program/**`, the runtime `eco/runtime/**`,
the kernels `eco/kernel/**`), of `Long.valueOf(J)`, `Double.valueOf(D)`, `eco.runtime.ElmChar.of(I)`,
`Rt.boxInt/boxFloat/boxChar`, `new Long(J)` and `new Double(D)`; autoboxing compiles to `valueOf`,
so it is included. The counter is inserted before the call and hands the primitive back, so the
program's own box still happens. Counters are `AtomicLongArray`s (exact under any number of
threads).

Not counted: the bodies of `ElmChar` and `Rt.boxInt/boxFloat/boxChar` (their call sites are), boxes
of other types (`Integer`: never an Elm value), and boxes made inside JDK code on eco's behalf
(`MethodHandle.asType` conversions, a lambda's generated bridge, reflection). The phase-3 runtime
makes none of the latter on a value path; a design that introduces them must count them itself.

## Causes

Decided once per site, when its class is rewritten (`Rules.java` has the rules in order):

| Code | Cause | Rule |
|---|---|---|
| `S1 shape-get` | generic shape accessor | `get(I)` / `head()` of a generated shape class (`eco/program/shapes/*`) or a runtime family (`eco/runtime/shape/*`: `Tuple2JO.get`, `ConsJ.head`); its callers are generic walkers (printer, equality, Json, list kernels). `S3 shape-other`: other methods of a generated shape class. The `create(Object[])` factories unbox and are not counted. |
| `W3 wide-apply` | array convention | generated code: an element of the `Object[]` given to `Closure.apply` (an application of more than four arguments, or of five to eight with no program entry; `Fn`'s default above four), and the result a generated class's `sat` returns (the array convention's entry) |
| `A1 apply-arg` | closure application | generated code: operand of a boxed closure entry (`call1..4`, `sat`, the base `call_<sig>`, `eco/program/Fn.boxed_<sig>`), including `Fn`'s typed entries' boxing defaults |
| `E1 entry-result` | closure entry | generated code: returned from a method of a closure class `eco/program/fn/**` (a boxed entry `call<N>`/`sat`, a typed PAP's `heldValue`) |
| `P1 pap-capture` | closure creation | generated code: a capture boxed for a closure class's constructor (the wide array convention) |
| `K1 kernel-arg[K.m]` | kernel parameter | generated code: operand of a kernel call (`String.foldl` accumulator, `FNV.hash`, ...) |
| `H1 hash`, `L1 listops-arg[m]`, `D1 dbg`, `W1 wide-generic-construct`, `C1`, `R1`, `J1`, `G1`, `F1`, `O1`, `X1` | as `test/scripts/jvm-box-census-static.py` | generated code: `ValueHash`, `ListOps`/`ListBuilder`, `Rt.dbg*`, `Rt.record/custom` of a layout over 125 slots, direct call, return, join, global, heap slot, other runtime call, undecided |
| `KI <pkg.Class>` | Java-internal | runtime or kernel: the box goes (by simulating the operand stack after it, through stores to the next load) into a `java.util` map or set (handle and id tables, `MVar` ids) or into formatting (`String.format`, `StringBuilder.append(Object)`, `Formatter`, `Objects.hash`). Not an Elm value, but it allocates. |
| `K3 kernel-wide-apply` | kernel callback | `eco/runtime/ApplyArgs.boxJ/D/C`, the one boxing helper of kernels applying a callback of three or more arguments in one `Object[]` (Json `map3..map8`, `List.map3..5`); any other box feeding `Closure.apply`/`sat` from a kernel is a defect |
| `W3 wide-apply` (runtime) | closure runtime | `eco/runtime/Closure.wideJ/D/C`: the raw last arguments of a stage wider than eight reached through a typed tail |
| `U1 under-application` | closure runtime | `eco/runtime/Closure.holdJ/D/C`: a raw argument given by a typed entry to a closure whose stage takes more arguments, held boxed by the generic `Pap` (G5) |
| `RC <Class>` | closure runtime | `eco/runtime/Closure*`, `eco/runtime/closure/**` |
| `KJ <pkg.Class>` | kernel | `eco/kernel/**`, by class (`elm.bytes.Reads`, `elm.Scheduler`, `io.stream.StreamTable`); the site row has the method and line |
| `RJ <Class>` | runtime | the rest of `eco/runtime/**` |

The closure rules name phase 4's closure ABI (design_docs/jvm-backend/closures-and-calls.md: closure classes in
`eco/program/fn/**`, the program's `eco/program/Fn`, the runtime's `Closure` entries); a change of that
ABI changes `Rules.invokeCause` and `Rules.cause`.

## Allow-list

Glob patterns (`*` any text, `?` one character, whole-string match) over
`"<cause> @ <class>.<method>"`, e.g. `W1 * @ *` or `KJ * @ eco.kernel.elm.Debug.*`; one per line,
`#` starts a comment. From a Markdown file only the lines of fenced blocks whose info string is
`box-allowlist <section>` count (default section `runtime`): the project's list, with each entry's
reason, is `test/jvm/box-allowlist.md`.

## Static scan

`java -cp build/jvm/eco-box-census.jar eco.tools.boxcensus.Scan [--prefix p,..] [--allow F] [--tsv OUT] JAR|DIR...`
lists every box site in compiled classes with the cause the agent would give it, without running
anything. `test/scripts/check-jvm-kernel-boxing.sh` runs it over the runtime jar: a report (the to-do
list of the kernel sub-plans), not a gate, because the agent sees every box by construction.

## Where it is used

- `test/scripts/run-jvm-e2e.js`: every `-- BOXES: n` test runs under the agent (`stacks=1`) and,
  by default since sub-plan 09, fails when it makes more than n boxes outside the run-time allow-list
  (class `boxes`; `--no-enforce-boxes` reports only), `--box-census` runs a whole selection
  under it and writes the tier census, `--box-forbid[=ALLOW]` runs it in forbid mode.
- `test/scripts/jvm-box-census-programs.sh compiler|bench`: the JVM-hosted compiler and phase 3's
  micro-benchmarks.
- The target `jvm-e2e-forbid`: tiers e2e and stress in forbid mode with the runtime allow-list.
- Baseline and later measurements: `design_docs/jvm-backend/README.md §6.4`.
