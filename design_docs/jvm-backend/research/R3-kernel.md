# R3: The elm/core kernel surface a Java kernel must implement

Research for the planned JVM backend ("a minimal kernel for Java, just elm/core for the first pass").
Everything below was read from the repo on 2026-12-12; nothing under /work was modified.

Companion files:

- `/tmp/jvm-plan/research/R3-core-kernels.tsv`: one row per kernel function (131 rows; 218 C symbols counting typed variants).
- `/tmp/jvm-plan/research/core-refs.txt`: the 118 `Elm.Kernel.*` references in elm/core 1.0.5's Elm sources, with counts.
- `/tmp/jvm-plan/research/corpus-kernel-files.txt`: corpus files per kernel symbol.
- `/tmp/jvm-plan/research/corpus-ops.txt`: eco-dialect op frequencies in the corpus.
- `/tmp/jvm-plan/mlir-text/*.mlir`: the 654-file corpus converted to text MLIR (see the caveat).

**Corpus caveat.** `/work/build/test/elm/eco-stuff/mlir/*.mlir` is MLIR **bytecode**, not text. I converted it with
`ecoc --emit=mlir <f>`, which prints to **stderr**. The corpus was built on 2026-11-30, and 90 compiler `.elm` files are
newer than it, so it is **stale** in places:

- It still calls `Elm_Kernel_Platform_registerFlagsDecoder` and a three-argument `registerIncomingPort`. Today's C++ and
  compiler use `registerFlagsType(i64)`, `registerFlagsInit`, and `registerIncoming/OutgoingPort(name, i64 typeId)`
  (`elm-kernel-cpp/src/core/PlatformExports.cpp:155-175`, `compiler/src/Compiler/GenerateMlir/Functions.elm:207-228`).
- It builds flags decoders with `Json.succeed`.
- Its `eco.type_table` has no `type_meta`.

Treat the corpus counts as the relative weights of the kernels, not as exact current output. Regenerate the corpus
(`cmake --build build --target full`) before using it as a test oracle.

---

## 1. How a kernel call appears in MLIR, and who decides its convention

### Naming and declaration

- **Symbol.** The symbol is `<prefix>_Kernel_<home>_<name>`, for example `Elm_Kernel_List_cons`. A typed variant adds
  a suffix: `_Int`, `_Float` or `_Char`, and some kernels take two suffixes, as in
  `Elm_Kernel_JsArray_initialize_Int_Float` (`compiler/src/Compiler/GenerateMlir/KernelAbi.elm:160-460`,
  `kernelInstanceSymbol`). The prefix is `Elm` for elm/* packages and `Eco` for eco/kernel and eco/system
  (`design_docs/theory/kernels/kernels.md:9`).
- **Declaration.** Each distinct symbol is declared once per module as a `func.func private` with `is_kernel = true`,
  explicit parameter and result types, `eco.logical_param_types` / `eco.logical_result_types`, and optionally
  `eco.gc_leaf`. It has a **dummy body** (`eco.constant Empty; eco.return`). Example from the corpus:
  ```mlir
  func.func private @Elm_Kernel_String_slice(%arg0: i64, %arg1: i64, %arg2: !eco.value) -> !eco.value
      attributes {eco.logical_param_types = ["i64", "i64", "value"], eco.logical_result_types = ["value"], is_kernel = true} {
    %0 = eco.constant Empty : !eco.value
    eco.return %0 : !eco.value
  }
  ```
  The declaration is emitted by `generateKernelDecl` (`Compiler/GenerateMlir/Functions.elm:2068`).
- **Calls.** A call is `"eco.call"(args) <{callee = @Elm_Kernel_...}> {eco.cse_safe?}`. The `eco.cse_safe` attribute
  comes from the facts table (`Compiler/IR/Kernel/Facts.elm:239-251`).
- **Invariants.** CGEN_038 requires every call to one symbol to use identical types. CGEN_057 requires a declaration
  for every kernel symbol used in `eco.call`, `papCreate` or `papExtend` (`design_docs/invariants.csv:309,347`).
  KERN_006 makes the compiler the sole arbiter of a kernel's ABI types (`invariants.csv:378`).

### ABI types per argument

There is one policy, `ElmDerived` (`KernelAbi.elm:94`, `deriveKernelInstanceAbi` at :144). Each argument and the
result gets `monoTypeToAbi` of its monomorphized type (`Compiler/GenerateMlir/Types.elm:136`,
`Compiler/IR/Mono/Abi.elm:72`):

| Elm type | MLIR ABI type |
|---|---|
| Int, and a `number` type variable | `i64` |
| Float | `f64` |
| Char | `i32`, holding a Unicode code point |
| Everything else, including **Bool**, String, Unit, lists, records, functions and type variables | `!eco.value`, a boxed word |

Two consequences for Java:

- **Bool results are boxed.** `String.startsWith` returns `!eco.value`, the True or False constant, not `i1`. Only the
  inline intrinsic replacements produce `i1`.
- **The symbol and the ABI types are chosen independently.** An unsuffixed symbol does not imply boxed arguments: the
  Int indices of `String.slice` are still `i64`.

The C++ side reads a Char argument as `uint64_t` masked to 32 bits, because LLVM statepoints drop the `zeroext`
guarantee (`design_docs/theory/kernels/elm-kernel.md:27`). Java does not need to do this.

### Typed variants of polymorphic kernels

C++ cannot be polymorphic over unboxed values, so the compiler picks a variant per call
(`KernelAbi.elm:160-460`):

| Kernel | Variant chosen by |
|---|---|
| `Utils.compare/equal/notEqual/lt/le/gt/ge` | two arguments of the same primitive type |
| `Basics.add/sub/mul/pow` | Int,Int or Float,Float |
| `String.fromNumber` | the argument |
| `List.cons` | the head |
| `JsArray.singleton/push/unsafeSet` | the element |
| `JsArray.unsafeGet/slice/appendN` | `_Int`, from the Int parameter |
| `JsArray.initialize/initializeFromList/indexedMap` | `_Int` plus the element suffix of the **result** type |
| `JsArray.map` | the element suffix of the result |
| `List.map2..map5` | the element suffix of the result list |
| `Scheduler.succeed/fail` | the payload |
| `Debug.todo` (and `Crash.crash`) | the **result** type (`selectsByResult`, :619) |
| `Platform.leaf` | the payload |

`callInstanceResultType` and `callInstanceArgTypes` (:514, :550) refine the key at each call site.

The unsuffixed root takes and returns boxed values for type variables. For `Basics.add` that root dispatches on the
heap tag (`elm-kernel-cpp/src/core/BasicsExports.cpp:98`).

`Compiler.Monomorphize.KernelAbi` (516 lines) decides separately which type variables of a kernel stay boxed.

**For Java.** If the JVM backend consumes the same eco MLIR, the Java kernel must answer to every suffixed symbol the
compiler can emit; all of them are listed in the TSV. A Java backend that generates its own calls could fold the
variants into overloads or generic `Object` methods. The element-kind variants (`map_Int` and others) exist only
because native arrays and lists store unboxed slots (HEAP_046). On the JVM they collapse into one implementation unless
you specialise to `long[]` or `double[]`.

### Intrinsics: kernel calls replaced by eco ops

The whitelist is `Compiler/IR/Kernel/Intrinsics.elm:210` (`kernelIntrinsicOn`), and the emitter is
`Compiler/GenerateMlir/Intrinsics.elm`. A replacement happens only when the argument types are concrete.

| Kernel | Replaced by | Source |
|---|---|---|
| Basics, at Int, Float or Bool | `eco.int.*`, `eco.float.*`, `eco.bool.*`, `eco.int.toFloat`, `eco.float.round/floor/ceiling/truncate`, `eco.float.isNaN/isInfinite` | `basicsIntrinsic` :286 |
| `logBase` | two `eco.float.log` ops and a divide | `Expr.elm` |
| `pi`, `e` | float literals | `kernelFloatConstant` :261 |
| Bitwise | `eco.int.and/or/xor/complement/shl/shr/shru` | :455 |
| Utils at Int, Float or Char | int, float or char comparisons | `utilsIntrinsic` :518 |
| `==` / `/=` on Bool | `eco.bool.xor` (with `eco.bool.not` for `==`) | :518 |
| `==` / `/=` on Strings | `eco.string.eq` | :518 |
| `==` / `/=` on any other identical non-function boxed type | `eco.value.eq` | :518 |
| `compare` at Int, Float, Char or String | `eco.*.cmp_order` | :518 |
| String `<`, `<=`, `>`, `>=` | `eco.string.cmp3` plus an int compare | :518 |
| `compare` and ordering on tuples or lists of those | `CompositeCompare` span sequences | :518 |
| `++` on two Strings | `eco.string.append` | :518 |
| `++` on two Lists | `eco.list.append` | :518 |
| `Char.toCode`, `Char.fromCode` | `eco.char.toInt`, `eco.char.fromInt` | :662 |
| `Char.toUpper`, `Char.toLower` | ASCII inline, kernel fallback | :662 |
| `String.fromNumber` | `eco.string.from_int` / `eco.string.from_float` | :687 |
| `String.length/slice/reverse/startsWith/endsWith/toUpper/toLower/toInt/cons` | span sequences, with a kernel fallback for non-ASCII | :687 |
| `JsArray.singleton/push/slice/appendN/length/unsafeGet/unsafeSet`, element type known | span sequences | :928; `Compiler/GenerateMlir/ArraySpan.elm` |
| `List.cons` | `eco.construct.list` | :1032 |

Under config flags, higher-order kernels also become template ops: JsArray `map/indexedMap/initialize/foldl/foldr`
become `eco.array.*`, and String `foldl/foldr/any/all/map/filter` become `eco.string.*`
(`Compiler/GenerateMlir/Expr.elm:8568ff`, `generateArrayTemplate`). When `list.chunks` is on, the bodies of elm/core's
`List.reverse/append/concat/take/drop` are replaced by calls to `Elm_Kernel_List_reverse` and the other "shunt"
kernels; no Elm source names them (`Compiler/GenerateMlir/Functions.elm:30-33`,
`Compiler/IR/Kernel/Visibility.elm:328-330`).

**For Java.** Each intrinsic is a dialect op the JVM backend must lower itself, usually by calling the same Java
kernel method. The switches live in `Compiler/Config.elm:116-147`: `arrayTemplates`, `stringLengthOp`,
`stringOrderIntrinsic`, `valueEq`, `list.chunks`, `appendSplit`, and others. Turning them off for the JVM target leaves
more plain kernel calls and fewer ops to lower. The representation passes (`repr`: `eraseWrappers`, `nullableMaybe`,
`taggedUnions`) change what kernels receive and what the printer must decode, so turn them off for a first JVM
target.

### Kernels used as function values

- **Polymorphic kernels.** `Compiler/PreMono/TypedKernelValues.elm:1-60` rewrites a polymorphic kernel referenced as a
  value into `\x.. -> K x..`, a lambda around a saturated call, so the closure gets the kinds of its Elm type
  (REP_CLOSURE_003). It does the same for a partially applied kernel, such as `Platform.sendToApp router`.
- **Debug functions.** `Compiler/PreMono/TypedDebugValues.elm:1-50` does the same for `Debug.toString` and
  `Debug.log`, so they still print through the type table.
- **Other kernels.** A kernel with no bare type variable in its spine stays a direct closure over the kernel symbol:
  `"eco.papCreate"() <{arity = 3, function = @Elm_Kernel_Json_addEntry, num_captured = 0 ...}>`. CGEN_057 then
  requires the `func.func` declaration. In the corpus this happens only for `Json.addEntry` (10 sites).

**For Java.** Wrap a static kernel method as a closure object, either a method handle or a generated lambda class,
with the kernel's arity.

### Higher-order kernels that call back into Elm

C++ never calls a closure's code pointer directly. It goes through the runtime's generic apply, which reads the
closure header (stage arity, applied count, slot kinds, result kind) and handles currying across stages
(`design_docs/theory/closures-and-calls.md:1-60`):

- Entry points: `eco_apply_closure`, `eco_apply_closure_typed`, `eco_apply_closure_eval`, `eco_pap_extend_l` and
  `eco_closure_call_saturated(_eval)` (`runtime/src/allocator/RuntimeExports.h:680-735`).
- `Elm::DirectCall` (`elm-kernel-cpp/src/DirectCall.hpp:1-60`) is a per-loop fast path: it validates the closure once,
  then calls `sat[n]`.
- `callClosureK` and `KSlot` (`runtime/src/platform/ClosureCall.hpp:1-40`) are the kind-aware calls the platform runtime
  uses for `init`, `update` and taggers.
- Kernels root everything across each callback. An example is `String.foldl`
  (`elm-kernel-cpp/src/core/StringExports.cpp:424`, quoted in `design_docs/theory/kernels/elm-kernel.md:180-200`).

**For Java.** One generic `apply(closure, Object... args)` that handles under-, exact and over-application is enough.
Rooting disappears. Keep one rule: a kernel must not assume the closure's staging and must go through generic apply.

Higher-order core kernels:

- `List`: `map2..5`, `sortBy`, `sortWith`
- `JsArray`: `initialize`, `map`, `indexedMap`, `foldl`, `foldr`
- `String`: `map`, `filter`, `any`, `all`, `foldl`, `foldr`
- `Scheduler`: `andThen` and `onError` store the callback and call it later, when the task is stepped
- `Platform`: `worker` calls `init`, `update` and `subscriptions`; `map` stores a tagger

---

## 2. The complete elm/core kernel list

**Source.** eco uses the **unmodified** elm/core 1.0.5. `~/.eco/0.2.0/packages/elm/core/1.0.5/src` is byte-identical
to stock `~/.elm/0.19.1/...`; `diff -rq` shows only the artifacts files differ. The `Elm/Kernel/*.js` files are only
read for their import headers on the native path (`design_docs/theory/kernels/kernels.md:11`). There are no eco
patches to elm/core's Elm.

`grep Elm.Kernel` over the Elm sources gives **118 distinct kernel functions** in 11 modules. The TSV adds 11 kernels
the compiler calls that no Elm source names, and 2 eco extras:

| Module | from elm/core source | compiler-only | C symbols incl. variants | corpus files (max over its functions) |
|---|---|---|---|---|
| Basics | 30 | – | 38 | 0 (all calls become intrinsics) |
| Bitwise | 7 | – | 7 | 0 (intrinsics) |
| Char | 6 | – | 6 | 1 |
| Debug | 3 (`log`, `toString`, `todo`) | `toString_typed{,_Int,_Float,_Char}`, `todo_{Int,Float,Char}` | 10 | `toString_typed` 7; **`eco.dbg` in 654/654** |
| JsArray | 14 | (+`unsafeInsert`, `removeIndex`, eco extras) | 43 | 8 |
| List | 9 | `reverse`, `append`, `concat`, `take`, `drop` (shunts) | 29 | **`reverse` 85**, `sortBy` 19, `sortWith` 13 |
| Platform | 5 | `leaf{,_Int,_Float,_Char}`, `register{Incoming,Outgoing}Port`, `registerFlags{Type,Init}` | 13 | 23 |
| Process | 1 (`sleep`) | – | 1 | 1 |
| Scheduler | 6 | – | 12 | 6 |
| String | 29 | – | 31 | 7 |
| Utils | 8 | `cmp3` | 30 | `compare` 13 |
| **Total** | **118** | **11 (+2)** | **218 (+2)** | |

Other kernel symbols in the corpus:

- `Elm_Kernel_VirtualDom_text` is in **631/654** files. Nearly every test's `main` is `Html.text "..."`.
- `Elm_Kernel_Json_*` is in 25 files: ports, and flags decoders in the stale corpus.
- No corpus file needs anything outside elm/core, `VirtualDom.text` and Json.

Cumulative coverage of the corpus, by the kernel set a file needs:

| Kernels implemented | Files runnable |
|---|---|
| `VirtualDom.text` only | 490 |
| + `List.reverse` | 540 |
| + `Utils.*` and `Debug.toString_typed` | 562 |
| + the rest of List, String, Char, JsArray and Basics | **629** |

The 25 worker programs left over also need Json in this stale corpus. These counts assume the runtime-backed dialect
ops (section 3) already work: `eco.dbg` is in every file.

TSV columns: kernel module, function, origin (`core` / `compiler` / `eco-extra`), Elm type, MLIR symbols including
typed variants, signature as emitted, intrinsic replacement, C++ `file:line` of each symbol, allocates, calls
closures, corpus files referencing any of its symbols, and notes.

Declarations of every symbol: `elm-kernel-cpp/src/KernelExports.h:56-595`. Implementations:
`elm-kernel-cpp/src/core/*Exports.cpp`, with logic in `Basics.cpp`, `Utils.cpp`, `String.cpp`, `JsArray.cpp`,
`List.cpp`, and the runtime's `StringOps.*` and `ListOps.cpp`.

---

## 3. Runtime entry points that generated code calls directly (not kernels)

The lowering (`runtime/src/codegen/Passes/EcoToLLVM*.cpp`) declares the functions below. Most exist because the
native heap is hand-managed. Declarations are in `runtime/src/allocator/RuntimeExports.h` unless noted.

| Group | Functions (RuntimeExports.h line) | Purpose | On the JVM |
|---|---|---|---|
| Allocation | `eco_alloc_{custom,cons,tuple2,tuple3,record,string,closure,int,float,char}` and their `_fast/_slow/_uninit/_k/_fn` forms (121-603); `eco_allocate` (500); `eco_init_*_at` (626-638); `eco_gc_alloc_region_*` (611-615); `__eco_alloc_inline`, `eco_bump_state`, `eco_alloc_inline_slow`, `eco_ensure_nursery_slow` (335-375); `eco_alloc_closure_group_l` (584); `eco_intern_closure0` (473) | heap objects and boxes | **Disappear.** Use `new`; boxes become `Long`/`Double` or nothing. |
| Field stores and loads | `eco_store_{field,record_field,tuple_field,cons_head,cons_tail}[_i64/_f64]` (300-404, 652-660); `eco_set_unboxed` (508); `eco_{cons_head,tuple2_get*,tuple3_get*,record_get,custom_get,array_get}_{i64,f64,char}` (897-980) | unboxed slot access | **Disappear.** Use typed fields. |
| Pointer resolution | `eco_resolve_hptr`, `eco_follow_forward`, `__eco_resolve_fwd`, `eco_get_tag`, `eco_get_header_tag`, `eco_get_custom_ctor` (875-1007); `eco_validate_nursery_hptr_bits` | tagged words, forwarding | **Disappear.** The constructor tag becomes a field or the class. |
| Lists and builders | `eco_list_head_hybrid/tail_hybrid` (367), `eco_list_pos_view` (192), `eco_scratch_*` (158-185), `eco_enable_list_chunks` (351), `eco_array_builder_*`, `eco_array_fill`, `eco_clone_array`, `eco_array_check_kind` (1018-1038) | chunked lists and array builders | **Disappear**, provided the JVM backend does not emit chunk or template ops. |
| Strings | `eco_string_append`, `eco_list_append` (KernelExports.h:323-325); `eco_string_eq` (231); `eco_string_cmp3`, `eco_string_cmp_order`, `eco_order_from_sign` (KernelExports.h:319-328, UtilsExports.cpp:53); `elm_string_from_int`, `elm_string_from_double` (KernelExports.h:228-230); `eco_string_uncons_char/rest` (197-201); `eco_alloc_string_literal[_utf8]`, `eco_string_literal_*fill` (419-440); views, flat, builders, utf8, leaves, scratch (211-272) | the behaviour behind `eco.string.*` ops | **Keep** append, eq, cmp3, the Order result, fromInt/fromFloat formatting and uncons. Literals become JVM string constants. Views, ropes and UTF-8 forms disappear. |
| Closures | `eco_apply_closure`, `_typed`, `_eval`, `eco_pap_extend_l`, `eco_closure_call_saturated[_eval]` (680-735) | generic apply, partial application | **Keep:** one generic apply plus partial-application support. |
| Equality, order, hash | `__eco_value_eq` (inline, then `Elm_Kernel_Utils_equal`); `Eco_Runtime_getOrder{LT,EQ,GT}` (KernelExports.h:381-385); `eco_hash_{value,string,i64,f64,char,mix_string,walk}` (ValueHash.hpp:50; eco/system `Hashed`/SeqDict only) | `eco.value.eq`, Order constants | **Keep** equality and the Order singletons. The hashes are not elm/core and can wait. |
| Int helper | `eco_int_pow` (990, IntArith.hpp) | `eco.int.pow` | Keep as a static helper. |
| Crash | `eco_crash` (741, RuntimeExports.cpp:3184), `eco_terminate_process` (751, :3202) | prints `Elm runtime error: <msg>` to stderr (non-ASCII as `?`), then `exit(1)` | Keep: print and `System.exit(1)`, or throw. |
| Debug printing | `eco_dbg_print[_int/_float/_char]` (762-771, untyped, prefix `[eco.dbg] `); `eco_dbg_print_typed` (782, behind the `eco.dbg` op = `Debug.log`); `eco_register_type_graph` (788); `eco_value_to_string[_typed[_slot]]` (803-814); `eco_print_elm_value`, `eco_print_value`, `eco_output_text`, `eco_set_output_stream` (76-800) | `Debug.log` / `Debug.toString` and the type table | **Keep and port** (section 5). Most important: **every** corpus file uses `eco.dbg`. |
| GC and roots | `eco_safepoint`, `eco_minor_gc`, `eco_major_gc` (821-831); `eco_gc_add/remove_root`, `eco_gc_*value_root`, `eco_gc_push_stack_range`, stack-range marks (837-866); `eco_tl_root_sp`, `eco_tl_bump_state`; `eco_caf_promote` (PermanentSpace.hpp:123) | precise moving GC, CAF promotion | **Disappear.** CAFs become lazily initialised static fields. |
| Statistics | `eco_dispatch_stats_fast`, `eco_gencall_stats`, `eco_ctor_census_*`, `eco_box_census_*`, `eco_call_census_register` | instrumentation | Disappear. |
| Program glue | `main` renamed `eco_main` (`runtime/src/codegen/eco_entry.cpp:103-170`); `__eco_init_globals`; `eco_set_exit_code`/`eco_get_exit_code` (88-91); `eco_register_all_effect_managers` (`elm-kernel-cpp/src/EffectManagerRegistry.cpp:13`); `eco_runner_input`; `eco_set_process_main_thread` | entry, exit code, registration of the Time, Http and Task managers | **Keep** a Java `main` that registers managers, runs `@__eco_register_ports` and then `main`, and exits with the recorded code. |
| Kernels the lowering calls by name | `Elm_Kernel_List_cons[_Int/_Float/_Char]`, `Elm_Kernel_String_length`, `Elm_Kernel_String_uncons`, `Elm_Kernel_Utils_{cmp3,compare,equal}`, `elm_list_reverse`, `elm_maybe_just/nothing` (ElmBytesRuntime.h:133-141), `elm_array_*` (KernelExports.h:447-467) | slow paths of inline ops | Fold into the Java kernel methods. |
| Bytes | `elm_bytebuffer_*`, `elm_encoder_*`, `elm_utf8_*` | elm/bytes fusion | Out of scope (not elm/core). |

---

## 4. Platform, Scheduler, Process and Task natively

### How `main` runs

- The generated `@main` calls `@__eco_register_ports` when the program has ports, flags or eco/system managers
  (CGEN_101, `Functions.elm:207-228`), then calls the main specialization.
- C `main` starts the eco thread with a 64 MB stack. That thread sets up the heap, registers the elm/* managers and
  calls `eco_main`. The exit code is whatever `eco_set_exit_code` recorded, not what `main` returns
  (`runtime/src/codegen/eco_entry.cpp:3-14,144-170`).
- **A static `Html`/`text` main** (`main = text "hello"`): `eco_main` evaluates the value, including any `Debug.log`
  side effects (`eco.dbg` ops), returns it, and nothing renders it. The process exits 0. This is how 490 or more
  corpus tests run.
- **`Platform.worker`**: `Elm_Kernel_Platform_worker` (`PlatformExports.cpp:113`) calls `PlatformRuntime::initWorker`
  (`runtime/src/platform/PlatformRuntime.cpp:873-967`), which:
  1. makes the flags (the host's value or the registered thunk);
  2. reads the impl record's fields **in canonical layout order** (`init` = 0, `subscriptions` = 1, `update` = 2:
     record fields are laid out by name, unboxed first);
  3. calls `init flags` and stores the model slot;
  4. builds the sendToApp closure (update, then subscriptions, then enqueue the effects);
  5. runs `setupEffects` (:228): for each registered manager, spawns a self-process whose root is a Receive, builds
     the router, runs `init`, drains;
  6. runs `enqueueEffects(cmd0, subs0)` (:347) and then `dispatchEffects` (:402): `gatherEffects` (:482) walks the
     bags, applies the taggers and hands leaves to their manager by home name; every manager's `onEffects` runs
     **even with empty lists**, its task is spawned, the queue is drained, and the new state is read back;
  7. calls `Scheduler::runEventLoop()` (`Scheduler.cpp:705`). The loop exits when the run queue is empty and no
     **holds** remain (`design_docs/theory/runtime/scheduler-and-services.md:80-120`).

### Scheduler (`runtime/src/platform/Scheduler.cpp`, `.hpp`)

- **Tasks** are heap objects with six constructors: Succeed, Fail, AndThen, OnError, Binding and Receive. A process
  has an id, a root task, a stack of frames and a mailbox.
- **Stepping.** `stepProcess` (:904; pseudocode in `scheduler-and-services.md:40-60`):
  - Succeed or Fail pops frames to the nearest one of the same kind and applies its callback.
  - AndThen or OnError pushes a frame and continues with the inner task.
  - Binding calls the callback with a resume closure, stores the returned kill handle, and stops until resumed.
  - Receive pops the mailbox.
- **Constructors.** `taskSucceed` (:200), `taskAndThen` (:234), `rawSpawn` (:500, 64-bit ids), `spawnTask` (:541,
  a sync Binding), `killTask` (:589), `enqueue` (:597), `drain` (:685).
- **Unhandled failure.** A `Task.fail` that reaches the bottom of its process prints
  `[eco-runtime] unhandled top-level Task.fail (no surrounding Task.onError) — failure value dropped` to stderr and
  ends only that process (SCHED_002, `Scheduler.cpp:1015-1019`). Stock Elm ends it silently.
- **Kernel exports.** `Scheduler.succeed/fail/andThen/onError/spawn/kill`
  (`elm-kernel-cpp/src/core/SchedulerExports.cpp:16-88`) only build task values. Spawn and kill are Bindings, so they
  act when stepped, not when called.
- **Process.sleep** (`elm-kernel-cpp/src/core/ProcessExports.cpp:124-151`) is an async Binding. When stepped it parks
  the resume under a **hold** and schedules a timer. A NaN, infinite or huge delay sleeps 1 ms, and a delay of 0 or
  less is a yield (Node's rule, `TimerService::sanitizeDelayMs`). The kill handle withdraws the timer.
  `core/Process.cpp` is empty on purpose.

### Effect bags and managers

- `Platform.batch` and `Platform.map` build `Fx_Node [bags]` and `Fx_Map tagger bag`
  (`PlatformExports.cpp:82-101`). `Platform.leaf home value` builds `Fx_Leaf` (ctor numbers 0, 1, 2:
  `runtime/src/allocator/HeapHelpers.hpp:2088-2090`).
- An effect module's `command`/`subscription` compiles to `Elm_Kernel_Platform_leaf("Task", Perform task)`. In the
  corpus, `Task_command` calls `Platform_leaf` with the string literal `"Task"`.
- `sendToApp` and `sendToSelf` return Binding tasks that send only when run (KERNEL_TASK_IO_001;
  `PlatformExports.cpp:37-76,103-111`).
- **The Task effect manager is C++**, not elm/core's Elm `Task.onEffects`
  (`elm-kernel-cpp/src/core/TaskEffectManager.cpp`, registered at :190):
  - state is `[]`;
  - `onEffects` spawns `task |> andThen (sendToApp router)` for each `Perform task` (:72);
  - `cmdMap` wraps `Task.map f` (:147);
  - `onSelfMsg` is the identity (:124).
- Registered managers: Task (elm/core), plus Time and Http (elm/time and elm/http, out of scope)
  (`EffectManagerRegistry.cpp:13-22`). elm/core defines **one** effect manager, `Task`; Cmd and Sub are only bags.
  `Process` has no manager.
- **Batch order.** A manager receives a batch's commands **last first** (Elm 0.19.1 behaviour), pinned by
  `test/elm/src/CmdBatchOrderTest.elm` (`-- CHECK: ... tasks: [3,2,1]`).

### The minimum the Java kernel needs

**(a) Static main** (`main = Html.text "..."` with `Debug.log` lets):

- `Elm_Kernel_VirtualDom_text(String) -> node`, any inert object. It is outside elm/core, but 631 of 654 tests need it.
- the `eco.dbg` printer and type table (section 5);
- the runtime helpers behind the ops used in `main` (string append, fromInt, equality and so on);
- exit 0 after evaluating `main`.

**(a') A simple `Platform.worker` that terminates:**

- `Platform.worker`, `batch`, `map`, `leaf`, and `registerFlagsType` (a no-op if unused).
- A manager table keyed by home string, with the Task manager in Java.
- `Scheduler.succeed`, `fail`, `andThen`, `onError`, `spawn` and `kill`, and a run-queue stepper. A direct port of
  elm/core's `Scheduler.js` (195 JS lines) fits, because there is no GC constraint on the JVM.
- `initWorker` dispatch with a synchronous drain.
- A loop that exits when the queue is empty and there are no holds.
- Elm's `init`, `update` and `subscriptions`, called through generic apply.
- `Sub.none` and `Cmd.none` are `batch []`.

**(b) `Task.perform`, `Process.sleep` and `Task.succeed` chains:** add

- the `Perform` command handling in the Task manager: spawn `andThen sendToApp`;
- `Process.sleep` as an async binding with a timer (a `ScheduledExecutorService` or a priority queue on the loop
  thread);
- a hold count that keeps the loop alive until the timer fires, and resumption on the loop thread, so that Elm code
  runs on one thread only.

`Task.map`, `andThen`, `sequence` and `attempt` are compiled Elm over these kernels. `Time.now` and `Time.every`
(elm/time) are out of scope, but `test/elm` has timer tests such as `TimerEffectTest`.

---

## 5. Debug.toString and Debug.log

### How the compiler emits them

- **`Debug.log label x`, saturated** (`Compiler/GenerateMlir/Expr.elm:4318`), becomes
  `eco.dbg %label, %value <arg_type_ids = [labelTypeId, valueTypeId]>`. Bits 31:30 of an id carry the slot kind when
  the value is passed raw (an Int, Float or Char). The op's result is the value itself, unboxed. It lowers to
  `eco_dbg_print_typed(values*, type_ids*, n)` (`runtime/src/allocator/RuntimeExports.cpp:3882`).
  - With two arguments and a String-typed label, it prints the label raw, without quotes, then `": "`, the typed
    value, and `"\n"`.
  - Otherwise it prints each value on its own line.
- **`Debug.toString x`** (`Expr.elm:4456-4530`) becomes
  `Elm_Kernel_Debug_toString_typed[_Int/_Float/_Char](value, i64 typeId)`
  (`elm-kernel-cpp/src/core/DebugExports.cpp:64-83`), which calls `eco_value_to_string_typed[_slot]`
  (`RuntimeExports.cpp:4688-4715`).
- **`Debug.toString` as a closure value** uses the untyped `Elm_Kernel_Debug_toString` (:58). `TypedDebugValues`
  rewrites most such uses into typed calls.
- **`Debug.todo msg`** (`Expr.elm:1817`, `DebugExports.cpp:44-53`) prints `Debug.todo: <msg>` to stderr and calls
  `exit(1)`.
- **Output stream.** Output goes to the thread's capture stream if one is set, otherwise to **stderr**
  (`RuntimeExports.cpp:103-130`). The E2E harness merges stdout and stderr before matching `-- CHECK:` lines
  (`test/aot_e2e_main.cpp:9,268-281`), so either stream works for tests.

### Where names come from: the type table (critical for the JVM)

The heap records no types. The compiler writes one module-level op:

```
eco.type_table <types = [...], fields = [[name_idx, type_id]...], ctors = [[tag, name_idx, first_field, field_count]...],
                func_args = [...], strings = ["Circle","field0",...], type_meta = [...]>
```

The emitter is `Compiler/GenerateMlir/TypeTable.elm:1-120` (`generateTypeTable` at :216).

**`types` entries** are `[id, kind, ...]`, with these kinds:

| Tag | Kind | Rest of the entry |
|---|---|---|
| 0 | Primitive | prim kind: 0 Int, 1 Float, 2 Char, 3 Bool, 4 String, 5 Unit |
| 1 | List | elem id |
| 2 | Tuple | arity, first field, count |
| 3 | Record | first field, count |
| 4 | Custom | first ctor, count |
| 5 | Function | first arg, count, result id |
| 6 | Polymorphic | – |
| 7 | Wrapper | an erased one-constructor wrapper |
| 8 | Nullable | `nullableMaybe` |
| 9 | Tagged | tagged unions |

**Fields.**

- Record fields are listed in **heap layout order** (unboxed first, then by name), each with its name.
- Constructor fields are named `field0`, `field1`, and so on.
- Constructors are listed by tag.
- `type_meta` is `[name_index, builtin, flags, items...]`. `builtin` is 1 Maybe, 2 Dict, 3 Set, 4 Array, 5 Json.Value,
  9 Bytes, 10 Hashed (`builtinTag`, `TypeTable.elm:512-555`).

**How the runtime gets it.** The lowering turns the op into LLVM globals rooted at `__eco_type_graph`, and
`__eco_init_globals` calls `eco_register_type_graph` (`runtime/src/allocator/TypeInfo.hpp:1-40`). Each `Debug` call
site passes an `i64` type id: an `arith.constant` in the corpus.

**Constructor names elsewhere.** `eco.construct.custom` also carries `constructor = "Point"`, `tag` and `slot_kinds`,
but the printer does not use those attributes; the type table is the source.

**For Java.** Parse `eco.type_table` into a static table, or simply give every generated class its Elm constructor
name, record field names and type arguments. A JVM backend that keeps per-object type information (class per
constructor, field names) could print without a type table. It would still need type ids for:

- Int vs Float: a Float `1.0` prints `1`, the same as an Int;
- an empty list, Unit, `""`, `Nothing` and `{}`, which are all one Empty constant natively;
- the element types of containers.

A JVM representation that keeps those distinct (`Long` vs `Double`, distinct singletons) can mostly print from
runtime classes alone.

### Formatting rules

The rules follow elm/core 1.0.5's `_Debug_toAnsiString` with ANSI off (`RuntimeExports.cpp:3217-3230`; typed printer
`print_typed_value` at :4178-4628; untyped `print_value` at :3645-3796).

| Value | Prints as |
|---|---|
| Int | decimal |
| Float | **JavaScript `Number#toString`** (`print_float`, `RuntimeExports.cpp:132-190`; `StringOps.hpp` `formatFloatShortest`; see below) |
| Char | `'c'`, escaped as a String is but quoting `'` |
| String | `"..."`, escaping only `\\`, `\n`, `\t`, `\r`, `\v`, `\0` and the quote (`print_escaped_cp` :3293-3311); everything else raw UTF-8; a surrogate pair combined; a lone surrogate written as U+FFFD (:3261-3330) |
| Bool | `True` / `False` |
| Unit | `()` |
| List | `[a,b,c]`, no spaces |
| Tuple | `(a,b)` / `(a,b,c)`, no spaces |
| Record | `{ a = 1, b = 2 }`, **fields sorted by name** with `strcmp`, not layout order (:4427-4440); the empty record prints `{}` |
| Custom value | `Ctor arg1 arg2`; each argument in parentheses when its text contains a space and does not start with `{ ( [ < "` (`print_ctor_arg` :3241-3259); so `Just -1` has no parentheses and `Just (Just 1)` has them |
| Nullary constructor | its name |
| Dict | `Dict.fromList [(k,v),...]`, in key order by walking `RBNode_elm_builtin color key value left right` (:3973-3996) |
| Set | `Set.fromList [k,...]` |
| Array | `Array.fromList [...]`, by walking `Array_elm_builtin len shift tree tail` (:4063-4110) |
| Bytes | `<N bytes>` |
| Function | `<function>` |
| Custom type with no constructors, or a shape mismatch | `<internals>` |
| Process | `<process:N>` (untyped printer) |
| Task | `<task>` (untyped printer) |
| Nesting deeper than 1000 | `...`; Elm has no limit |

Float output follows JavaScript `Number#toString`:

- `NaN`, `Infinity`, `-Infinity`;
- both zeros print `0`;
- otherwise the shortest round-trip digits: integer form when the exponent is at most 21, `0.000ddd` when the exponent
  is above -6, and `d.ddde+N` / `e-N` otherwise.

Java's `Double.toString` is not usable as is. It prints `1.0`, `1.0E10` and `1.0E-5`. It gives shortest digits only
since JDK 19 (JDK-4511638). Take the digits from `Double.toString` on JDK 19 or later, or from `BigDecimal`, and
re-lay them out by the JS rules. `String.fromFloat` uses the same formatter.

Without type information the untyped printer prints `Ctor<n>`, `{ f0 = ... }`, `<empty>` or `<ctor n>`. Avoid that
path on the JVM.

---

## 6. Structural equality and comparison

### Equality (`Utils::equal`, `elm-kernel-cpp/src/core/Utils.cpp:521-535` and `eqHelp` :597-813)

- Identical words are equal. A null-vs-object pair is equal only when the object is a zero-length String.
- Strings compare by content across all native forms; Bytes by `memcmp`.
- Int by value. Float by **IEEE `==`**: `NaN /= NaN` and `-0 == 0`. Char by code point.
- Tuples, list cells and Customs (constructor tag, then fields) compare slot by slot, a boxed slot matching an unboxed
  one of the same value. Records compare field by field in layout order. Arrays compare by length, then elements.
- **Dict**: a Custom with the reserved ctor tag `0xFFFF` (`RBNode_elm_builtin`; `Utils.cpp:36-51`;
  `compiler/src/Compiler/IR/Runtime/CtorTag.elm:16,64-75`) is compared by an **in-order walk** of key/value pairs,
  ignoring tree shape and colours (`dictEq` :865-913). Set is a wrapper of Dict, so it gets the same treatment. elm/core
  JS does the same through `_Utils_eqHelp`'s Dict special case.
- Json.Value and SeqDict (eco/system) have their own cases.
- **Functions compare `False`** (`Tag_Closure`, :810). elm/core JS **crashes** instead ("Trying to use `(==)` on
  functions").
- Recursion is bounded at depth 100, with deferred pairs, so the C stack stays small.

On the JVM:

- Never use `Double.equals` or `Double.compare` for Elm equality: they make NaN equal NaN and `-0.0` differ from `0.0`.
- A Dict must compare by entries. Either compare `RBNode` constructor objects specially, or give the generated Dict node
  class an `equals` that walks in order.

### Comparison (`Utils::cmp` :363-499; `compare` :505)

- Int numerically. Char by code point (elm/core JS uses UTF-16 order, which differs between U+E000..U+FFFF and astral
  characters; KERN_008).
- Strings by **UTF-16 unit order**, unsigned, the same as Java's `String.compareTo`
  (`runtime/src/allocator/StringOps.hpp:2173-2178`).
- Tuples left to right. Lists element-wise, with a prefix ordering below the longer list.
- Different heap tags order by tag. Customs and Records compare 0; they are not comparable in Elm.
- Floats use a total order for `compare` (`compareFloat`, `Utils.hpp:89-96`): NaN equals NaN and is above every number;
  `-0` equals `0`.
- **But** `lt/le/gt/ge` on two Floats use IEEE `<`, so any comparison with NaN is False (`Utils.cpp:921-950`).
- `compare` returns the Order constants LT/EQ/GT (ctor indices 0, 1, 2; `Utils.cpp:18-35`).
- `List.sortBy` sorts by `Utils.compare` on the keys, and `List.sort` is `sortBy identity`.

`eco.value.eq` lowers to an inline check, then `Elm_Kernel_Utils_equal`.

---

## 7. Strings

- **Representation.** Natively a String is UTF-16 (with UTF-8 and rope forms that are invisible to semantics).
  Java's `String` is UTF-16, so **lengths and indices agree with Java `char` indices**.
- **Char is one code point** in an `i32`, `0..0x10FFFF`; a lone surrogate is its own value (KERN_008). In Java, Char
  must be an `int` code point, not a `char`.
- **Units vs code points** (`design_docs/theory/kernels/elm-kernel.md:142`):
  - **UTF-16 units**: `length`, `slice`, `left`/`right`/`dropLeft` (Elm built on `slice`), `indexes`, and the parser
    offsets.
  - **Code points**, with a surrogate pair combined: `toList`, `uncons`, `foldl`, `foldr`, `map`, `filter`, `any`,
    `all`. A lone surrogate is its own Char and is never joined to a neighbour, so `fromList (toList s) == s` always
    holds.
  - Java's `String.codePoints()` and `Character.toChars` behave the same, lone surrogates included.
  - `cons`, `fromChar` and `fromList` write a Char above 0xFFFF as a surrogate pair. Java's
    `StringBuilder.appendCodePoint` does the same.
  - `reverse` keeps valid pairs in order. Java's `StringBuilder.reverse` also does.
  - **Divergence:** `split ""` gives one string per **code point**, where JS splits UTF-16 units
    (`StringOps.cpp:1160-1175`, `StringOps.hpp:1647-1649`).
- **Whitespace for `trim`, `trimLeft`, `trimRight` and `words`** is JavaScript's `\s` set: TAB, LF, VT, FF, CR, SPACE,
  U+00A0, U+1680, U+2000-200A, U+2028, U+2029, U+202F, U+205F, U+3000, U+FEFF (`StringOps.hpp:1426-1434`). Java's
  `trim()` (characters up to U+0020) and `strip()` (`Character.isWhitespace`, which excludes U+00A0, U+2007, U+202F
  and U+FEFF and includes U+001C-001F) both differ, so implement the set by hand.
  - `words` trims, then splits on runs; all-whitespace input gives `[""]`.
  - `lines` splits at `\r\n`, `\r` and `\n`, and a trailing break gives a final `""`.
- **`indexes`** reports overlapping occurrences as unit indices; an empty needle gives `[]`. `contains`, `startsWith`
  and `endsWith` accept an empty needle as always true.
- **Case.** `toUpper` and `toLower` apply the **Unicode simple case mapping per code point**, from UnicodeData 17.0
  (KERN_008; `runtime/src/allocator/CaseMapTables.hpp`). The length never changes: `'ß'` stays `ß`, and there is no
  final-sigma rule. `toLocale*` is the same.
  - Java's `Character.toUpperCase(int)` and `toLowerCase(int)` are the same simple mapping but from an older Unicode
    version (JDK 21 has 15.0), so a few code points may differ.
  - Java's `String.toUpperCase()` is **full** mapping and locale-sensitive, so do not use it.
- **`String.toInt`** (`StringOps.hpp:1685-1718`) gives `Just` only for ASCII input: an optional `+` or `-`, then at
  least one digit, nothing else, fitting in 64 bits. `"+5"` is `Just 5`; `"+"`, `"-"`, `"+-5"` and `" 5"` are
  `Nothing`. Java's `Long.parseLong` accepts non-ASCII Unicode digits, so check for ASCII first.
- **`String.toFloat`** (:1721-1775) mirrors `_String_toFloat`:
  - `Nothing` if the input is empty, non-ASCII, longer than 127 characters, or contains whitespace, `x`, `b` or `o`.
  - Otherwise JS `Number(s)`: `[+-]Infinity` is accepted; `inf`, `nan`, `NaN` and the hex-float `p` form are rejected;
    overflow gives ±Infinity and underflow gives 0; a NaN result gives `Nothing`.
  - Java's `Double.parseDouble` accepts `NaN`, `Infinity`, a trailing `d`/`f`, hex `0x1p3`, and surrounding whitespace,
    so validate the grammar first.
  - JS `Number("")` is 0, but Elm rejects empty input first. `"1e"` and `".5"`: check them against `strtod` grammar
    in tests.
- **`String.fromInt`** is decimal, the same as `Long.toString`. **`String.fromFloat`** uses the JS formatting in
  section 5.
- **`String.fromNumber`**, the generic root, dispatches on Int vs Float.
- **Equality and ordering** are by UTF-16 units; `""` equals every zero-length String.

---

## 8. Int and Float semantics

**Int is a 64-bit two's-complement integer that wraps** on `+`, `-`, `*` and `^` (`runtime/src/allocator/IntArith.hpp`,
design_docs/elm-divergence.md §1). Java `long` does the same: `Math.addExact` is **not** wanted.

| Operation | Native result | Java |
|---|---|---|
| `//` (idiv) | truncates toward 0; `x // 0 = 0`; `x // -1` is wrapping negation, so `minInt // -1 = minInt` (`Basics.cpp:87-89`; `EcoToLLVMArith.cpp:96-128`) | Java `/` throws on 0; guard for 0 |
| `modBy m x` | floored; `modBy 0 x = 0` (**deliberate**, where elm/core JS crashes; CGEN_084); `modBy -1 x = 0` (`Basics.cpp:91-102`; `EcoToLLVMArith.cpp:130-172`) | `Math.floorMod` throws on 0; guard |
| `remainderBy d x` | truncated; 0 for d = 0 or -1 (:104-106) | Java `%` throws on 0; guard |
| `^` on Int | exponentiation by squaring, wrapping; a negative exponent gives 0, except base 1 gives 1 and base -1 gives ±1 by parity (`IntArith.hpp:37-66`) | – |
| `^` on Float | libm `pow`; `std::pow(1, NaN) = 1`, but JS and Java give NaN | the native target differs from JS here; Java matches JS |
| `abs minInt` | `minInt` | same as Java |
| `negate` | wraps | same as Java |
| Bitwise | **64-bit**, where elm/core JS is 32-bit; shift counts are taken `& 63`, so `shiftLeftBy 64 1 = 1`; `shiftRightZfBy` is a logical shift (`elm-kernel-cpp/src/core/Bitwise.hpp:1-44`; `EcoToLLVMArith.cpp:1441-1490`); arguments are (offset, value) in Elm order | `<<`, `>>`, `>>>` on `long` mask by 63 exactly |
| `toFloat` | plain conversion | `(double) x` |
| `round` | JS `Math.round`: `floor(x)`, plus 1 when `x - floor(x) >= 0.5`, so ties go toward +∞ | `Math.round(double)` matches |
| `floor`, `ceiling`, `truncate` | the libm operation, then a **saturating** conversion: NaN gives 0, ≥2^63 gives maxInt, <-2^63 gives minInt (`Basics.cpp:112-141`, `Basics.hpp:12-14`) | Java's `(long) d` is that same saturating conversion; `(long) Math.floor(x)` |
| `isNaN`, `isInfinite` | return a boxed Bool | – |
| `fdiv` | IEEE division | – |
| `sqrt`, `log`, trig | libm | `Math` |

---

## 9. JsArray, List and containers

- **JsArray natively** is a flat `ElmArray` heap object: a length plus `Unboxable elements[]`, with **one slot kind
  for every element** in the header's low two bits (0 boxed, 1 Int, 2 Float, 3 Char; HEAP_046). Every operation
  returns a fresh array (`elm-kernel-cpp/src/core/JsArray.hpp:1-20`, `JsArrayExports.cpp:1-30`).
- Semantics follow `JsArray.js`:
  - `initialize n offset f` gives `[f offset .. f (offset + n - 1)]`;
  - `initializeFromList max list` returns `(array of up to max, rest)`;
  - `unsafeGet` and `unsafeSet` do not check bounds in Elm; eco checks the full 64-bit index;
  - `slice` follows JS `Array.slice`;
  - `appendN n dest src` appends the first `n - len dest` elements of src;
  - `foldl` and `foldr` take the element first and the accumulator second;
  - `indexedMap f offset arr` calls `f (offset + i) x`.
- **For Java:** `Object[]` is enough at first; `long[]` and `double[]` are an optimisation the typed variants allow.
  elm/core's `Array` is compiled Elm (`Array_elm_builtin len startShift tree tail`, branch factor 32) over these
  kernels, so nothing replaces it.
- **List natively** is cons cells (24 bytes) plus optional **chunk views** over dense backings when `list.chunks` is
  on (`design_docs/theory/runtime/data-structures.md:91-121`). The compiler then routes elm/core
  `reverse/append/concat/take/drop` to the List shunt kernels. With chunks off, those stay compiled Elm.
  - For Java, an immutable cons class with `head` and `tail` and a singleton Nil is enough.
  - `List.fromArray` and `List.toArray` are **identity** natively, typed `List a -> List a`
    (`elm-kernel-cpp/src/core/ListExports.cpp:590-627`;
    `compiler/src/Compiler/Type/KernelIntrinsics.elm:159-170`). `String.split` returns a List directly, and
    `String.join` takes a List.
  - `sortBy` and `sortWith` are **stable** (`std::stable_sort` over indices, `ListExports.cpp:720-900`).
    `Collections.sort` is stable too, but TimSort throws `IllegalArgumentException` on an inconsistent user comparator
    passed to `sortWith`. Use a plain merge sort.
  - `map2` to `map5` stop at the shortest list.
- **Dict and Set** are compiled elm/core Elm, a red-black tree.
  - The one native special case is the reserved ctor tag **0xFFFF** for `RBNode_elm_builtin`. It exists so that
    equality and the printer recognise a Dict. `RBEmpty` is the null-cons constant.
  - `runtime/src/allocator/ElmCoreContainers.cpp` is **not** a replacement. It builds elm/core-shaped Arrays and Dicts
    from C++ for the Dynamic builder and the JSON kernel (`ElmCoreContainers.hpp:1-15`).
  - **SeqDict** (`elm-kernel-cpp/src/core/SeqDict.hpp`, KERN_009) belongs to eco/system, not elm/core.
- **Maybe and Order** are built by kernels:
  - `Nothing` is the Empty constant. `Just x` is a Custom with ctor 0 and one field
    (`runtime/src/allocator/HeapHelpers.hpp:205-225,1425-1437`).
  - Order is LT/EQ/GT, ctor indices 0, 1, 2.
  - Natively, Unit, `[]`, `""`, `Nothing` and `{}` are all **one** Empty word (HeapHelpers.hpp:205).
  - A Java kernel must build these exactly as the JVM backend lays out Maybe and Tuple2. That is a contract between
    the JVM codegen and the Java kernel, so pin it in one shared class. The kernel-visible-types analysis
    (`compiler/src/Compiler/MonoOpt/KernelVisible.elm`, MONO_032) keeps the representation passes off types that
    kernels build, such as `String.toInt`'s `Maybe Int`.

---

## 10. Sizing and ordering

**Surface.**

- 118 elm/core kernel functions, plus 11 compiler-only ones (List shunts ×5, `Utils.cmp3`, `Platform.leaf`,
  4 Platform registrations).
- 218 C symbols counting typed variants. A JVM kernel needs about 130 methods, plus overloads or forwarding stubs for
  the suffixed symbols if it consumes the eco MLIR as is.
- About 25 runtime-support functions are behind dialect ops: string append, eq, cmp3 and Order; fromInt and
  fromFloat; generic apply and partial application; the debug printer; crash; uncons; int pow.

**Estimated Java size.** For reference, the elm/core JS kernels are 1,954 lines in total, and the C++ core plus its
runtime helpers are about 13,000 lines, most of them heap and GC concerns.

| Module | Java LOC | Notes |
|---|---|---|
| Basics | ~150 | Int and Float semantics guards |
| Bitwise | ~30 | |
| Char | ~60 | `Character` simple mapping |
| Utils (eq, compare, append, cmp3, Order) | ~250 | Dict special case, Float rules |
| String | ~500 | JS whitespace, toInt and toFloat grammars, code-point walks |
| List | ~250 | stable merge sort, map2..5, shunts |
| JsArray | ~250 | |
| Debug and type-table printer | ~500 | ~100 of it JS float formatting |
| Scheduler, Process, Platform, Task manager, event loop with timers and holds | ~700 | port `Scheduler.js` and the worker parts of `Platform.js` |
| Closure apply and runtime glue (main, exit code, crash) | ~250 | |
| `VirtualDom.text` stub | ~20 | |
| **Total** | **~3,000** | |

**Recommended order**, by corpus reach (section 2 tiers):

1. **Runtime glue and printer.** Closures and generic apply, the `eco.dbg` / `Debug.toString` printer with type-table
   parsing (every file uses `eco.dbg`), `Utils.equal` and `compare` and the Order constants, string append and
   fromInt/fromFloat, crash, and `VirtualDom.text`. With dialect-op lowering in place, this runs about **490** tests.
2. **`List.reverse`** (85 files, a shunt) and the other shunts: about **540**.
3. **`Utils.*` roots and `Debug.toString_typed`**: about **562**.
4. **The rest of String** (uncons 7, slice/cons 4, join, split...), **List** (`sortBy` 19, `sortWith` 13, `map2..5`),
   **JsArray** (`initializeFromList` 8, `empty` 8, `foldr` 6...), **Char** and the Basics/Bitwise roots (needed only
   where calls stay generic or kernels are used as values): **629** of 654.
5. **Platform.worker, batch, map and leaf, the Scheduler kernels, the Task manager and the event loop**, then
   **Process.sleep** with timers and holds. That covers the 23 worker or port tests, after the corpus is regenerated
   with the current compiler, which no longer needs `Json.succeed` for flags. Ports need
   `registerIncoming/OutgoingPort` and a host bridge. Json (25 files) and Time are beyond elm/core.

**Settle first for a fast start.** Configure the compiler for the JVM with `list.chunks`, `arrayTemplates`, span
sequences and the `repr` passes off, so the Java kernel sees plain cons lists and canonical constructors. Decide in
one shared class how Maybe, Tuple2/3, Order, Unit and Bool are represented, since both codegen and the kernel build
them.
