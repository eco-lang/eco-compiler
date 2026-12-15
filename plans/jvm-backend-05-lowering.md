---
status: done
updated: 2026-12-12
---

# JVM backend 05 — lowering eco dialect to JVM bytecode (`eco-jvmc`)

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md) (D1–D8). Needs: 02 (census,
profile), 03 (runtime interface), 04 (class-file writer). Research: `design_docs/jvm-backend/lowering.md §1` (all),
`design_docs/jvm-backend/README.md` §1.2.

## Goal

`eco-jvmc <in.mlir> -o <out.jar> [--classes-dir d] [--main-class Name] [--emit-map f]`:
parse an eco-dialect module (bytecode or text), lower every function to JVM bytecode, and write
a jar whose `Main-Class` starts the program on `eco-runtime.jar`.

Files in `runtime/src/codegen/jvm/`: `eco-jvmc.cpp` (driver; template `ecogen.cpp`, CMake target
as R4 §2: EcoDialect + MLIRIR/Parser/Support/FuncDialect/Arith/SCF + LLVMSupport),
`JvmLowering.{h,cpp}` (module level), `JvmFunction.cpp` (bodies), `JvmOps*.cpp` (op groups),
`JvmTypes.{h,cpp}`, `JvmSymbols.{h,cpp}`, `JvmTypeTable.cpp`.

## Design

**Types (D4).** `i64`→`J`, `f64`→`D`, `i32`→`I`, `i1`→`I`, `!eco.value` and every aggregate
type → `Ljava/lang/Object;`. One function `jvmType(mlir::Type)`; an unknown type is an error.

**Module pass 1: symbols (D7).** Walk all `func.func`:
- kernel declarations (`is_kernel`): bind to `eco/kernel/elm/<Module>.<name>` (prefix
  `Elm_Kernel_`; `Eco_Kernel_` and anything else is an error "kernel not available on the JVM",
  naming the symbol), descriptor from the MLIR function type;
- defined functions: assign to classes `eco/program/P0`, `P1`, … in module order, starting a new
  class when a budget is reached (e.g. 1,000 methods or an estimated constant-pool size); method
  names are the MLIR symbol sanitised injectively for JVM method names (JVMS 4.2.2 forbids
  `. ; [ / < >`);
- `eco.global` CAF slots → static fields on a `eco/program/Globals` class;
- write the optional symbol map (`--emit-map`) for debugging.
Calls resolve only through this map: one derivation of every signature.

**Module pass 2: bodies.** For each function, a `CodeBuilder`:
- every SSA value (op result, block argument) → one fresh local of its JVM type; prologue
  default-initialises all locals (D6);
- function arguments are the first locals;
- ops are emitted in order: load operands, compute, store result. No expression trees, no
  liveness: correctness first.

**Control flow** (R1 §5). Bodies are single blocks; regions nest.
- `eco.case`: results are locals; each alternative region is lowered in place, its `eco.yield`
  stores to the result locals and jumps to the join label. Dispatch by `case_kind`:
  `bool` (i1: `ifeq`), `ctor` (`Rt.getTag` on `!eco.value`, or the `i1` directly) and `int`/`chr`
  → `tableswitch` when dense else `lookupswitch` (long scrutinee: compare chain, or `l2i` only
  when all tags fit and the value is range-checked), `str` → chain of string equality against
  `string_patterns`; **last region is the default**.
- `scf.while` (before-region computing the condition + `scf.condition` args, after-region with
  `scf.yield`): loop with the iteration variables as locals. `scf.if`: two regions and result
  locals. Follow MLIR's SCF semantics exactly (block arguments of each region).
- `eco.return` only at top level. `eco.crash` → `Rt.crash` then an unreachable `athrow`.
- An `eco.joinpoint`/`eco.jump`/`cf.*` is an error (not emitted by the compiler).

**Ops.** Implement exactly the census set from sub-plan 02; the groups are:
- constants: `arith.constant` (int widths, `i1`, f64), `eco.constant` (Empty; True/False if they
  appear), `eco.constant.null_cons`, `eco.string_literal` (JVM `ldc` string; the empty literal →
  `Empty.INSTANCE`; literals over the 65,535-byte constant limit are split and concatenated);
- arithmetic: `eco.int.*`, `eco.float.*`, `eco.char.*`, `eco.bool.*`, `arith.cmpi`, `arith.xori`
  and the other `arith` ops in the census: one JVM instruction where semantics match
  (`ladd`, `lmul`, `lshl` — check operand order, R1 §2.1: the shift amount is the first operand),
  otherwise `Rt.*` helpers (D9). Each op's lowering cites R1's row;
- heap: `eco.construct.{list,tuple2,tuple3,record,custom}`, `eco.project.*`, `eco.get_tag`,
  `eco.box`/`eco.unbox` (by operand/result type), aggregates `eco.make.*`, `to_heap`,
  `from_heap` (identity, D4). Operands stored into objects are boxed by their SSA type; a
  projection unboxes to its result type. `slot_kinds`/bitmaps are not consulted;
- calls: `eco.call` direct → `invokestatic` via the symbol map, with the argument and result
  types taken from the call op and checked against the callee descriptor (a mismatch is a
  lowering error naming both — the check the native path lacks); CAF thunks (`eco.caf_memo`)
  get a lazily initialised static field: thunk body runs once, later calls return the field;
- closures (D5): for every function named by a `papCreate`/`papCreateGroup` (and kernels in
  closure position) emit a generic entry `static Object <name>$entry(Object[])`; `eco.papCreate`
  → `ldc MethodHandle` + `Closure.create(entry, arity, captured)`, then `patchSelf` for
  `self_capture_indices`; `eco.papCreateGroup` → create all members, then wire cross-captures;
  `eco.papExtend` → `Closure.apply(closure, args)` then unbox to the result type. Fast paths are
  optional; never trust an attribute the runtime does not check;
- intrinsics: `eco.value.eq`, `eco.string.*`, `eco.list.*`, `eco.array.*` in the census →
  `Rt.*` or kernel methods;
- debug: `eco.dbg` → `Rt.dbg(values, typeIds)`; `eco.type_table` → serialised per
  `design_docs/jvm-backend/lowering.md §5` into the main class's static initialiser;
- anything else: error `eco-jvmc: unsupported op '<name>' in @<function> (JVM profile: <switch
  if known>)`, exit non-zero. Reference-counting placeholders and allocation ops are errors.

**Entry.** Generated class `eco/program/Main` with `public static void main(String[])` calling
`EcoMain.run(<handle to the MLIR @main>, args)`; `__eco_register_ports` is not supported in G1
(error if called with a non-empty body; revisit for G2). Function attributes that are GC hints
(`eco.shadow_roots`, `eco.gc_leaf`, `eco.cse_safe`, `eco.list_chunks`) are ignored; unknown
function attributes are reported once as a warning.

**Limits.** Oversized method or class → error naming the function (sub-plan 08 handles any
in-scope case).

## Milestones (each ends with real programs running)

- **M1** driver, symbols, straight-line functions, constants, direct calls, `eco.dbg` with a
  stub printer path, entry: `AddTest` prints `AddTest: 42`.
- **M2** `eco.case`, `scf.while`/`scf.if`, int/float/char/bool arithmetic and comparisons.
- **M3** construct/project/tags/box/unbox/aggregates, strings and list ops, type table.
- **M4** closures: `papCreate`, `papExtend`, groups, self-captures, kernels as values, CAFs.
- **M5** every op in the G1 census; `eco-jvmc` runs over the whole G1 corpus with zero
  "unsupported op" and zero JVM verifier errors (`-Xverify:all`), independent of test results.

## Tests

- `test/jvm/lowering/*.mlir`: small text-MLIR fixtures per op group with expected output, run
  by a script target `jvm-lowering-test` (lower, run, compare).
- The corpus sweep of M5 as a script (`test/scripts/jvm-lower-corpus.sh`) reporting counts by
  error message.

## Done when

M5 holds, and the lowering tests pass. Test *results* are sub-plan 08's business.

## Owner and files

One agent at a time (serial C++ track after 04). Owns `runtime/src/codegen/jvm/` (except the
04 files' internals, which it may extend with missing emit functions), `test/jvm/lowering/**`,
`test/scripts/jvm-lower-corpus.sh`. Does not edit `Ops.td`, `EcoOps.cpp`, the LLVM lowering or
the Elm compiler.

## As built (2026-12-12)

M1–M5 hold; the whole G1 and G2 corpora lower and verify. Differences from the design above
(`runtime/src/codegen/jvm/README.md` describes the code):

- **Locals.** Not one local per SSA value: locals are shared by values of one JVM type whose live
  ranges do not overlap (`allocateLocals`, a linear scan; a value used inside an `scf.while` lives to
  the loop's end). Constants are re-emitted at each use, a projection used once in its block is
  emitted at that use, and a single-use value consumed first by the next op stays on the operand stack.
  These keep the largest corpus method at about 55 KB; no method is split (JVM_CGEN_005).
- **Symbols.** Budgets of 40,000 estimated pool slots and 2,000 methods per class, halved and redone on
  a pool overflow. CAF memo fields are `<method>~caf` in the thunk's own class (no `Globals` class).
  Kernel generic entries live in `eco/program/K`. A function over 255 parameter slots takes one
  `Object[]` (JVM_CGEN_004). A capture-free closure of arity at most 20 is interned per target through
  `<entry>~clo()` (JVM_CLOSURE_002).
- **Ops beyond the original groups.** `JvmOpsList.cpp` lowers the `eco.list.*` templates (the profile
  keeps `list.chunks` on) to `eco.runtime.ListOps` calls, `eco.list.filter_map` inline, and
  `eco.project.closure`. `eco.span.length` (string family only), `eco.string.eq` and `eco.expect` are
  lowered. `eco.dbg` with two operands calls `Rt.dbg2`.
- **`@__eco_register_ports`** is lowered like any function: its kernel calls bind normally, and a
  kernel the JVM lacks (a port registration) fails as a `NoSuchMethodError` when it runs.
- **Driver options** added: `--class-path` (manifest `Class-Path`) and `--method-stats`.
- Unknown function attributes are a warning printed once; `eco.flags_type` and `eco.flags_schema` are
  known (a misplaced comment had hidden them from the list until 2026-12-12, so every program printed a
  spurious warning).
- Tests: `jvm-lowering-test` (`test/jvm/lowering/*.mlir`, each lowered twice and compared, run with
  `-Xverify:all`); `test/scripts/jvm-lower-corpus.sh [--run]` sweeps the G1 corpus.
