# RC — What the compiler knows and emits at closure creation and call sites

Scope: input for the phase-4 JVM closure redesign, which aims at typed functional interfaces, no argument arrays and maximal type specialization. This report covers what the eco MLIR says at every `eco.papCreate`, `eco.papCreateGroup`, `eco.papExtend`, `eco.project.closure`, `eco.call` and list-template `callee`. For each attribute it says what is proven and what is only a hint, gives statistics for the self-compile (M1) and the E2E corpus, and proposes small compiler additions behind a JVM-profile switch.

Inputs:

- **M1.** The compiler compiled by itself under the JVM profile, in eco text: `/tmp/jvm3/p01/m1post.txt`, the newest eco-dialect M1 on disk. `/tmp/jvm3/p08/m1-new.mlir` is already `jvm` dialect.
- **Corpus.** All 1,859 `*.ecoc.mlir` files under `/work/build/test-jvm/corpus/jvm/*/`, copied to `/tmp/jvm4/rc/corpus/`. These are `ecoc --emit=mlir` text of the JVM-profile compile, parse and verify only.
- **Scripts.** `RC-method/callsites.py` (census), `RC-method/ho_kernels.py` (higher-order kernel inventory) and `RC-method/run.sh`. The lambda-set runs are `RC-method/lss-run.sh` and `lss-summarize.py`.
- **Outputs.** `RC-tsv/`. Each `{m1,corpus}-stat-*.tsv` holds one counter, and `*-create-sigs*.tsv`, `*-extend-sigs.tsv`, `*-kernel-callback-args.tsv` and `lss-summary.tsv` hold the tables below.

Kind letters used throughout: **J** = Int `i64`, **D** = Float `f64`, **C** = Char `i32`, **L** = boxed `!eco.value` (Bool included).

The JVM profile (`Config.jvmProfile`, `compiler/src/Compiler/Config.elm:806-829`) changes nothing in closure or call emission. It switches off the `repr.*` passes, `aggPromote`, the `sret*` and `psplit` workers, `hashIntrinsic`, `hashedSpine`, `bytesFusion`, `kernelGcLeaf`, `arrayTemplates` and `spanIntrinsics`, and keeps `list.chunks` and `projectionLayouts` on. Staging, AbiCloning stamps, stage hints and list templates run exactly as on native. So no `eco.array.*` or `eco.string.*` callback templates appear, and JsArray and String higher-order functions stay kernel calls with a closure operand (§4).

---

## 1. Attribute reference

### 1.1 `eco.papCreate` (`runtime/src/codegen/Ops.td:1153-1208`; verifier `EcoOps.cpp:868-910`, symbols `:105-115`; emitters `Expr.elm:1134-1300` for lambdas, `:965-1010` for kernels, `:860-890` for a global used as a value; native `EcoToLLVMClosures.cpp:659-860`)

| Attribute / operand | Meaning | Proven? |
|---|---|---|
| `function` | The evaluator. Its parameters are the captures followed by the stage's parameters. There are four target kinds. **`$cap`**: a lambda with captures (M1 11,341 / corpus 12,960 sites). **Capture-less nested lambda** `X_lambda_N` (2,675 / 8,088). **A specialization used as a value** `X_$_N` (11,960 / 22,531). **A kernel symbol**, possibly with a type suffix chosen by `registerKernelInstance` (450 / 693; the targets are only `Bytes.read_*`, `Bytes.decodeFailure` and `VirtualDom.node`). | Proven. The verifier resolves it, and a kernel must have an `is_kernel` declaration (CGEN_057). |
| `arity` | Captures plus stage parameters: the closure's `max_values`. For a kernel it is the **flattened total arity of the use type** (`Expr.elm:938-940`, `Types.countTotalArity`), which can span several Elm stages. | Proven by construction. The verifier checks only `num_captured < arity ≤ 2047`. Measured: `arity == #params of function` at 100% of 70,698 creates. |
| `num_captured` | The number of capture operands. | Verified (`EcoOps.cpp:877`). |
| `slot_kinds` | The kind of each capture operand. | Verified equal to the operand SSA types. Measured equal to the target's leading parameter kinds at 100%. Native ignores it and derives the kinds from the signature (`closureKindsFor`). |
| `_result_kind` (i8, default 0) | The ABI kind of the stage body's result (`Expr.elm:1257-1268`), of a kernel's result (`:985-991`) or of a global's (`:869-879`). A body that returns a further stage is boxed. | Proven by construction. Measured equal to the target's result type at 100% (M1: L 25,066, J 748, D 601, C 11; corpus: L 41,337, J 2,572, C 189, D 174). Native writes it into the header and chooses the wrapper by it. |
| `_fast_evaluator` | Equals `function` when there are captures. | Verified (`:870-874`). Informational on a create. |
| `self_capture_indices` (discardable) | These capture slots hold the closure itself. The operand there is a placeholder (`Expr.elm:267-310`, `fixSelfCaptures`). M1 204, corpus 495. | Semantically required: patch the slot with `this`. |
| `_closure_kind` | Declared in Ops.td. | Never emitted (0 sites). |
| result | Always `!eco.value`. | — |

The kinds of the uncaptured parameters are not on the op. They are the target `func.func`'s parameter types after `num_captured`, and FORBID_CLOSURE_002 requires them to be read from there. The target's signature is the closure's whole typed ABI: (capture kinds, remaining parameter kinds) → result kind.

### 1.2 `eco.papCreateGroup` (`Ops.td:1210-1268`; verifier `EcoOps.cpp:982-1100`)

The attributes are `functions` (the `$cap` of each sibling), `fast_evaluators` (equal to `functions`, verified), `arities`, `num_captured`, `capture_counts`, `slot_kinds` (per sibling: the operand captures' kinds, then 0 for each sibling slot), `cross_edges` (`(producer, consumer, slot)` triples, always boxed) and `_result_kinds`. All are proven and verified.

It is rare: M1 has 5 ops with 11 siblings and the corpus 11 ops with 23 siblings. On the JVM it needs a two-phase construction: allocate every sibling, then store the sibling fields.

### 1.3 `eco.papExtend` (`Ops.td:1270-1354`; verifier `EcoOps.cpp:919-980` and `verifySymbolUses` `:240-340`; emitters `Expr.elm:1720-1822` `generateCall`, `:2011` `generateGenericApply`, `:2044` `emitGenericPapExtend`, `:2120` `generateUnknownSegmentationCall`, `:2148`/`:2169` staged stamps, `:2284`/`:2336` hinted split, `:2388`/`:2421` stamped call, `:2538` `applyByStages`, `:2688` `generateFlattenedPartialApplication`, `:2800` `generateClosureApplication`; native `EcoToLLVMClosures.cpp:2390-2760`)

The front end emits five forms, told apart by attributes. Counts are M1 / corpus.

| Form | Recognised by | M1 | Corpus |
|---|---|---|---|
| **stamped-sat** | `remaining_arity == #args`, `_fast_evaluator`, `_capture_abi`, `_call_kind="singleton_fast"`, and optionally `_pap_prefix` | 24,840 (58.8%) | 46,667 (80.1%) |
| **typed-sat** | `remaining_arity == #args`, no stamp, `_call_kind="direct_known_segmentation"` | 1,502 (3.6%) | 1,574 (2.7%) |
| **typed-partial** | `#args < remaining_arity`, `_call_kind="direct_known_segmentation"` (first batch of `applyByStages`) | 3,473 (8.2%) | 5,968 (10.2%) |
| **typed-partial-flat** | `#args < remaining_arity`, no `_call_kind`: a partial application of a global or kernel, where `remaining_arity` is its total flattened arity (`Expr.elm:2688-2760`) | 1,450 (3.4%) | 699 (1.2%) |
| **generic segmentation_unknown** | no `remaining_arity`, `_call_kind="segmentation_unknown"` | 10,873 (25.7%) | 3,323 (5.7%) |
| **generic generic_apply** | no `remaining_arity`, `_call_kind="generic_apply"` | 97 (0.2%) | 29 (0.05%) |
| total | | 42,235 | 58,260 |

No `stamped` op is partial, and no `direct_flat` call kind is ever written: `CallDirectFlat` produces `eco.call`, or the flat form above with no kind.

| Attribute / operand | Meaning | Proven or hint |
|---|---|---|
| `closure` operand | An `!eco.value`. Its origin, by the defining op: a function parameter or block argument (M1 stamped 23,044, generic 6,224), a `project.custom`/`project.record` field (generic 4,121 in M1), a papCreate in the same function (M1 5,723; corpus 8,849), the result of a previous papExtend (M1 1,168), or an `eco.call` result (M1 119). | — |
| `remaining_arity` | Typed mode: the arguments the closure's current stage still takes before this op (`Expr.elm:2600-2606`). It decides saturation statically. | **Proven** (CGEN_052, GOPT_003/016). The value comes from the producer's own closure (`computeCallInfo`, `GlobalOptimize.elm:1497-1644`, "trust only what a producer shows"), never from the type. Native checks it only in debug builds. |
| `slot_kinds` | The kind of each new argument. | Verified equal to the operand SSA types (`verifyClosureKinds`). |
| newarg SSA types | Typed mode: **the evaluator's parameter types at that offset**. The verifier checks this when `_fast_evaluator`/`_capture_abi` are present, or when the closure traces to one papCreate through partial extends and block arguments (CGEN_003, `EcoOps.cpp:300-340`). Generic mode: the static kinds of the argument expressions. `generic_apply` boxes only Bool (`boxArgsForClosureBoundary`, `Expr.elm:2866`). `segmentation_unknown` also boxes a primitive whose parameter in the **known** evaluator is `!eco.value`, when the callee is a global, a kernel or a let-alias of one (`boxArgsToEvaluatorParams`/`knownEvaluatorParamAbi`, `:2896-2960`). | Typed: proven. Generic: these are the site's static kinds (see (b)). |
| result SSA type | Typed saturating: the evaluator's result type (CGEN_056, verified when traceable). Typed partial: `!eco.value`. Generic: `monoTypeToAbi` of the call's static result type, which is primitive only for Int, Float or Char, with a matching `_result_kind` (CGEN_034). | Typed: proven. Generic: a promise by the compiler (see (c)). |
| `_result_kind` | Present on generic and typed-sat ops when the result is primitive. **Not written on stamped ops** (`generateFastDispatchCall`, `Expr.elm:2421-2536`): 244 M1 and 730 corpus stamped ops have a J/D/C result type with `_result_kind` 0. | Use the result SSA type, not this attribute. |
| `_call_kind` | One of `singleton_fast`, `direct_known_segmentation`, `segmentation_unknown`, `generic_apply`, or absent. Native reads it only in generic mode (`EcoToLLVMClosures.cpp:2658`), and the two generic kinds lower identically. | A record of the front end's classification. |
| `_fast_evaluator` + `_capture_abi` | The callee value **is** one specific closure (AbiCloning stamp, LSS_017/018/036, CGEN_080). Load `len(_capture_abi)` leading slots at those types, then `invokestatic _fast_evaluator(captures…, args…)` (`emitFastClosureCall`, `:1181`). Verified against the clone's signature (`EcoOps.cpp:251-300`). | **Proven but trusted**: nothing checks it at run time, and a wrong stamp is a silent miscompile. |
| `_pap_prefix` (discardable) | The stamped value is a partial application holding k arguments. They are counted in `_capture_abi` but are not the lambda's captures (`Expr.elm:2486-2500`). M1 3,376 stamped sites. | Informational. No C++ reads it. The capture load treats prefix and captures alike. |
| `_stage_hint` (discardable) | Generic mode only. `CallInfo.setArity` is the first-stage arity on which every member of the callee's complete head lambda set agrees (`MemberArity.setArity`, `MonoOpt/MemberArity.elm:322`). It is written only for 1 ≤ h ≤ 8 (`stageHintMaxArgs`, `Expr.elm:2262`). A call passing more than h arguments is split into an extend of h arguments plus a `segmentation_unknown` extend of the rest (`generateHintedSplitCall`, `:2336`). M1 has 1,196 of 10,970 generic sites hinted (n==h 923, n<h 273); the corpus has 849 of 3,352 (n==h 809, n<h 40). | **Advisory** (CGEN_094). Only EcoPAPSimplify reads it (`EcoPAPSimplify.cpp:270-325`). The front end may use it only behind run-time guards. |
| `_gencall_reason` | Present only under `mono.stagingReport`. | Census only. |
| `_operand_types` | Internal to the emitter. | Not in the printed MLIR. |

#### (a) How many arguments the closure still needs

- **Typed mode** (stamped, typed-sat, typed-partial, typed-partial-flat; 74% of M1 sites and 94% of the corpus): `remaining_arity` is a **proven** fact.
- **Generic mode**: nothing is proven. `_stage_hint` says the lambda set's first stage takes h arguments. That was derived soundly from a complete set, but it is declared advisory. Generic apply finds the arity in the header at run time.
- **The static type's arrow grouping is not the closure's staging.** `Staging.regroup` retypes only the closures themselves (`MonoOpt/Staging.elm:1-60`). A use-site type such as `Int -> Int -> Int` can be `MFunction [Int] (MFunction [Int] Int)` while the closure takes both arguments in one stage, or the reverse. That is why a callee whose arity is known only from its type is `CallSegmentationUnknown` (`GlobalOptimize.elm:1590-1605`).
- **Kernel closures** have stage arity equal to the flattened arity of their use type, whatever its Elm grouping.

#### (b) Argument kinds versus the callee's slot kinds

REP_CLOSURE_003 says every closure has the kinds of its Elm type at every stage: Int, Float and Char raw, everything else boxed, Bool included. REP_ABI_001 gives argument SSA types the same rule (`monoTypeToAbi`). So for a site passing N arguments whose callee's current stage takes exactly N, the **argument kinds equal the slot kinds** and the **result kind equals the stage's result kind**. When the stage ends exactly there, that is the static type peeled by N: a function means L, otherwise the kind of the type.

The exceptions, as completely as the code allows:

1. **Erased type variables** (`MVar _ CEcoValue`) at a parameter or the result of the callee's specialization, where the site's view is concrete.
   - The code anticipates this in two places. `boxArgsToEvaluatorParams` boxes a primitive into a known evaluator's boxed parameter (`Expr.elm:2886-2895`). `exprHasPolymorphicReturn`/`calleeHasPolymorphicReturn` turns a call through a local bound to a call with a `CEcoValue` final return into `generic_apply` (`GlobalOptimize.elm:1370-1420`); this accounts for most of the 97 / 29 `generic_apply` sites.
   - MONO_029 forbids disagreeing views at aggregate interiors. REP_BOX_002 (no primitive is ever boxed, run-time enforced) means such a site cannot actually pass a raw Int into a boxed slot.
   - **Measured:**
     - 0 of 15,175 traced sites (6,323 M1, 8,852 corpus) disagree. These are sites whose closure traces to a papCreate in the same function, comparing newarg kinds with the target's remaining parameter kinds.
     - 0 primitive `eco.box` ops feed any papExtend argument or capture, and 0 `eco.unbox` ops take a papExtend result.
     - The only primitive boxes left in the IR (M1 106, corpus 384) feed kernel calls with boxed type-variable roots: `FNV.hash`, `JsArray.foldl`/`foldr` (the accumulator) and `String.foldl`/`foldr` (`RC-tsv/*-stat-primitive_box_consumers.tsv`).
2. **Kernels in closure position.**
   - Kinds are safe. `TypedKernelValues` (`PreMono/TypedKernelValues.elm:1-60`) turns every polymorphic kernel whose bare type variable is a top-level parameter or the result into a lambda. Both monomorphizers crash on a kernel value whose ABI would box a use-site primitive (`checkKernelValueAbi`, `Solver/Translate.elm:611`). So a kernel closure's kinds equal its use type's.
   - **Staging is the exception**: the closure's single stage is the flattened arity (`Bytes.read_u32` is created with arity 3 and partially applied to 1). A typed interface for the Elm type's first stage would be wrong for it.
3. **Closures the runtime or kernels build.**
   - `composeTaggers`, `eco_alloc_closure_fn` and the platform's tagger, manager and stream closures (closures-and-calls.md, "Applying a closure at run time") are not papCreates.
   - On the JVM they are whatever the Java kernels construct. They implement a typed interface only if those kernels are written to.
4. **Over-application at a generic site.** The site's N exceeds the closure's stage arity, so no single interface method fits. Generic apply chains.
5. **Bool** is not an exception: it is L on both sides.

**Conclusion.** "The typed interface chosen from the static mono type, namely N, the kinds of the first N parameters and the kind of the peeled result, is implemented by the closure object" holds for every compiled closure **whenever the closure's current stage takes exactly N**.

- Kinds never disagree in the measured outputs.
- Erased variables are theoretically possible and would be caught at run time by the existing no-box abort.
- Kernel-built and runtime-built closures (exception 3) hold only if the runtime builds them typed.
- The stage arity is the only thing a site must know or check. A JVM `instanceof Fn<N>_<sig>` test is exactly that check, because kinds are given.

#### (c) Result kind

- **Typed saturating:** the result SSA type is the evaluator's result (proven).
- **Stamped:** the result SSA type is the stamped instance's return ABI, then coerced to the site's type. No `_result_kind` is written.
- **Staged calls** (`applyByStages`) emit **one papExtend per stage**. Every earlier stage's op returns `!eco.value`, the next closure. Only the op that completes the last stage carries the primitive result and `_result_kind` (`Expr.elm:2608-2630`). Later batches are `segmentation_unknown` with no arity (`isCrossStage`, `:2632-2650`), because the closure an earlier stage returns is "computed at run time, about which nothing is known".
- **Generic:** the result SSA type is the static result kind of the whole call, including over-application. Native generic apply converts a raw result to boxed when asked, but never unboxes. Measured: 0 disagreements visible in the IR.

#### (d) Callee identity

- **Stamped sites:** `_fast_evaluator` (+ `_capture_abi`, `_pap_prefix`) names the code. This is proven and covers 58.8% of M1 and 80.1% of corpus papExtends.
- **typed-sat and typed-partial(-flat) sites** have no stamp. But the closure operand traces syntactically to a papCreate in the same function for 1,347 of 1,502 typed-sat sites in M1 (1,549 of 1,574 in the corpus), 3,441 of 3,473 typed-partial (5,966 of 5,968) and all 1,450 typed-partial-flat (all 699). The verifier already does that trace (`traceClosureOrigin`, `EcoOps.cpp:178-215`).
- **Generic sites:** no identity on the op.

### 1.4 `eco.project.closure` (`Ops.td:1356-1400`; verifier `EcoOps.cpp:1105-1130`)

`index` and `is_unboxed` read capture slot `index` of a closure (the result type gives the kind). The emitter uses it to unpack captures for a list template whose `callee` is a `$cap`: `project.closure` of the callback, passed as the template's `captures`. M1 has 3,709 and the corpus 8,871.

### 1.5 `eco.call` (`Ops.td:1098-1150`; verifier `EcoOps.cpp:1137-1185`)

`callee` is always present in compiler output, so it is always a direct `invokestatic`. `remaining_arity` (indirect) and `musttail` are never emitted. `eco.cse_safe` marks a droppable kernel call: merge or erase only, never motion. A function-typed argument is a closure `!eco.value` (§4).

### 1.6 List templates' `callee` and `captures` (`EcoListOps.td:15-60`; emitter `Functions.elm:880-920`; array templates `Expr.elm:8930-8955`, off under JVM)

- The operands are `callback`, then the kernel operands, then `captures…`.
- `callee`, when present, is AbiCloning's `callbackStamp` (proven, trusted like `_fast_evaluator`; SPAN_006). It is either a lambda's `$cap`, called with the projected captures first, a specialization, or a specialization partially applied to `bound` arguments.
- `in_kinds` gives the element kinds of the inputs and `result_kind` the callback result kind, which for folds is the accumulator. Both come from the callback's mono type and are proven.
- Without `callee`, the template applies `callback` generically.
- Counts: M1 has 5,775 template ops with `callee` and 136 without. The corpus has 15,972 with and 323 without.

---

## 2. Statistics

All numbers come from `callsites.py` (`RC-tsv/{m1,corpus}-*.tsv`). Site counts are static op counts in the emitted MLIR.

### 2.1 papCreate sites

| | M1 | Corpus |
|---|---|---|
| papCreate sites | 26,426 | 44,272 |
| distinct targets | 18,743 | 31,764 |
| by target kind: `$cap` / capture-less lambda / global as a value / kernel | 11,341 / 2,675 / 11,960 / 450 | 12,960 / 8,088 / 22,531 / 693 |
| sites with 0 / 1 / 2 / 3+ captures | 15,085 / 5,001 / 4,580 / 1,760 | 31,312 / 10,038 / 2,160 / 762 |
| capture-kind signatures | in `*-stat-create_capkinds.tsv` (mostly all-L) | |
| `self_capture_indices` | 204 | 495 |
| papCreateGroup ops (siblings) | 5 (11) | 11 (23) |
| distinct targets with full arity ≤ 4 / ≤ 8 / > 20 / > 255 | 91.0% / 99.2% / 3 / 0 | 98.3% / 99.9% / 16 / 3 (300, 300, 2047) |

**Distinct closure signatures**, written as remaining parameter kinds then result kind (`LJ_L` takes a boxed value and an Int and returns a boxed value). Together with the remaining arity, this is the set of typed functional interfaces a JVM backend would need.

| Remaining arity | M1 distinct sigs | M1 targets | M1 sites | cum. share | Corpus distinct sigs | Corpus targets | Corpus sites | cum. share |
|---|---|---|---|---|---|---|---|---|
| 1 | 10 | 7,929 | 10,987 | 41.6% | 15 | 22,756 | 29,567 | 66.8% |
| 2 | 15 | 7,719 | 11,034 | 83.3% | 28 | 6,606 | 9,220 | 87.6% |
| 3 | 16 | 2,550 | 3,708 | 97.4% | 29 | 2,059 | 5,048 | 99.0% |
| 4 | 13 | 362 | 462 | 99.1% | 13 | 262 | 328 | 99.8% |
| 5 | 11 | 88 | 121 | 99.6% | 5 | 36 | 61 | 99.9% |
| 6 | 6 | 44 | 53 | 99.8% | 3 | 3 | 3 | 99.9% |
| 7 | 3 | 15 | 19 | 99.8% | 3 | 26 | 26 | 100% |
| 8 | 2 | 10 | 11 | 99.9% | 3 | 4 | 4 | 100% |
| 9+ | 17 | 26 | 31 | 100% | 12 | 15 | 15 | 100% |
| **total** | **93** | | | | **111** | | | |

- The most common signatures are `L_L`, `LL_L`, `LLL_L`, `LJ_L`, `J_L`, `JL_J`, `JJ_L`, `LJJ_L`, `L_J` and `J_D`. In M1, `J_D` is `toFloat` (601 sites) and `LD_L` is `Bytes.Encode.F64` (601 sites).
- The all-L signature of each arity covers about 73% of M1 creates and 78% of the corpus's.
- The union of M1 and corpus signatures is well under 200 interfaces. With arity ≤ 3 it is under 60 interfaces and covers more than 97% of creates.

### 2.2 papExtend sites

The forms and counts are in §1.3. Arguments passed (n) by form:

| Form | n=1 | 2 | 3 | 4 | 5-8 | 9+ |
|---|---|---|---|---|---|---|
| stamped-sat (M1) | 7,440 | 16,258 | 958 | 118 | 66 | 0 |
| stamped-sat (corpus) | 8,526 | 37,700 | 304 | 134 | 3 | 0 |
| segmentation_unknown (M1) | 3,971 | 6,405 | 453 | 39 | 5 | 0 |
| segmentation_unknown (corpus) | 2,013 | 1,228 | 46 | 9 | 13 | 14 |
| typed-sat (M1 / corpus) | 214 / 551 | 1,196 / 961 | 61 / 61 | 20 / 1 | 11 / 0 | 0 |

**Distinct (argument kinds, result kind) signatures at extend sites**, as (distinct, sites) by n:

- M1: 1 → (9, 14,783), 2 → (10, 25,369), 3 → (13, 1,661), 4 → (12, 254), 5-8 → 16 signatures, 9+ → 10.
- Corpus: 1 → (14, 13,985), 2 → (14, 43,579), 3 → (17, 484), 4 → (11, 154).

The top generic signatures:

- M1: `L_L` 3,849, `LJ_L` 3,656, `LL_L` 2,583, `JLL_L` 343, `JJ_L` 151.
- Corpus: `L_L` 1,251, `LJ_L` 781, `J_L` 406, `LL_L` 313, `J_J` 129, `C_L` 78, `D_L` 77.

**Primitive arguments or results: the boxes a typed ABI removes.** Today's JVM generic `Closure.apply(Object[])` boxes every one of them.

| | Sites with a J/D/C argument or result | Of all sites | Of generic sites |
|---|---|---|---|
| M1 | 6,785 | 16.1% | 4,319 / 10,970 = 39.4% |
| Corpus | 13,846 | 23.8% | 1,732 / 3,352 = 51.7% |

By form, as (arg only / result only / both):

- M1:
  - stamped: 1,910 / 138 / 106.
  - segmentation_unknown: 4,288 / 10 / 13.
  - typed-sat: 23 / 9 / 98.
- Corpus:
  - stamped: 10,405 / 128 / 602.
  - segmentation_unknown: 1,461 / 49 / 214.
  - typed-sat: 203 / 87 / 155.

**Over-application.** The compiler never emits a single op that the static type shows to be over-applied in typed mode. A call known to span stages becomes a chain: one op per stage (`applyByStages`), the stamped first stage plus a generic rest (`generateStagedFastDispatchCall`, reason 9), or the hinted split (reason 11). Extends whose closure operand is the result of a saturating extend:

| | M1 | Corpus |
|---|---|---|
| stamped-sat → generic | 128 | 6 |
| generic → generic | 92 | 63 |
| typed-sat → generic | 0 | 4 |
| generic → stamped-sat (an extend applied to the result of a generic extend) | 2 | 2 |

Partial chains, which are not over-application: typed-partial(-flat) → stamped-sat (870 / 125), → typed-sat (32 / 13), → generic (36 / 32).

Over-application hidden inside one generic op, where n exceeds the stage arity at run time, cannot be seen statically. With a hint, an op passing more than h arguments is always split, so no op with n > h exists.

**Closures created and applied in the same function**, from a papCreate result used as the callee of a papExtend in the same function:

| | M1 | Corpus |
|---|---|---|
| applied saturating | 2,249 (typed-sat 1,347, stamped 887, generic 15) | 2,138 (typed-sat 1,549, stamped 585, generic 4) |
| over-applied, generic | 83 | 49 |
| partially applied | 4,891 | 6,665 |

The saturating ones could all be direct calls of the known target with captures plus arguments. A JVM backend can do this itself by the same trace the verifier uses.

**How closure values are used** (`*-stat-create_uses.tsv`), as M1 / corpus:

- passed to a compiled function: 8,466 / 14,671.
- applied (extend callee): 6,493 / 8,437.
- stored in a constructor or record: 5,366 / 3,293.
- passed to a kernel: 1,299 / 10,621.
- passed as an extend argument: 1,289 / 4,048.
- captured: 1,011 / 591.
- template callback without `callee`: 189 / 111.
- unused, dead after inlining: 2,205 / 2,229.

The kernels that receive a papCreate result directly are listed in §4.

**How often the callee of a saturating call is statically known:**

| Source | M1 | Corpus |
|---|---|---|
| saturating papExtends (stamped + typed-sat + all generic) | 37,312 | 51,593 |
| stamped (`_fast_evaluator`, proven) | 24,840 (66.6%) | 46,667 (90.5%) |
| typed-sat traceable to a papCreate | 1,347 (+3.6 pt) | 1,549 (+3.0 pt) |
| generic traceable to a papCreate in the same function | 98 | 53 |
| only through lambda sets, which are not exported (§3) | the rest are mostly ⊤ | |

---

## 3. Lambda sets

**What is computed** (`design_docs/theory/compiler/lambda-set-specialization.md`; `IR/Mono.elm:1300-1345`):

- Every arrow of every `MonoType` carries a `LambdaSetAnno`:
  - `LSet` (complete: no function outside it can flow here; it may over-approximate),
  - `LPartial` (a lower bound),
  - `LVar` (unresolved),
  - `LTop` (⊤, with a provenance code).
- Members are interned ints. They name **code objects**: a lambda qualified by the specialization that created it and its capture signature, a global at a demanded type, a kernel, a constructor, an accessor, or a partial application of a global.
- A member is **not** one instance. One member can have several instances: inlined copies, or layout groups that differ in types. AbiCloning groups them by layout and stamps only when the group is interchangeable (`MonoOpt/AbiCloning.elm:1-60`, the fingerprint fence; LSS_017/018/036).

**Where the sets are used today:**

1. **AbiCloning** stamps singleton sites. It sets `fastEvaluator`, `captureAbi` and `fastPapPrefix` (the `_fast_evaluator`/`_capture_abi`/`_pap_prefix` attributes), devirtualizes singleton globals and constructors to direct calls, and stamps template callbacks (`callbackStamp`, the template's `callee`).
2. **MemberArity.setArity** gives the `_stage_hint` on generic calls (`GlobalOptimize.elm:1590-1640`).
3. Specialization keys inside monomorphization.

**What survives to code generation.** Global optimization step 4 (`GlobalOptimize.elm:210-225`) reads the member arities and then calls `Mono.clearLssTables`, which empties `lssMemberOrigins` and the other tables. The per-arrow annotations stay on the types. Nothing about multi-member sets reaches the MLIR: "a set with two or more members always lowers to generic dispatch" (LSS doc, "What the sets are for").

**Set-size distribution at call sites.** No report prints set size per call site. This is the closest available, the AbiCloning census under `ECO_REPORT_LSS=1 ECO_REPORT_ABI_CLONE=1 ECO_REPORT_STAGING=1` (the `lss globalopt:` and `lss census` lines, `Builder/Generate.elm:1787-1990`; counters `AbiCloning.elm:156`, classification `stampCall` `:1548`). It ran on 11 programs with the saved `guida.js` under the JVM profile, including the 15k-line `examples/benchmarks` Bench, giving 5,124 indirect call sites (`RC-tsv/lss-summary.tsv`):

| Set at the callee's head arrow | Sites | Share |
|---|---|---|
| singleton `LSet [m]` | 4,325 | 84.4% (97.2% of them stamped or devirtualized) |
| 2 members | 2 | 0.04% |
| 3–4 | 3 | 0.06% |
| 5–8 / > 8 | 0 / 0 | 0 |
| ⊤ | 755 | 14.7% (9.4% without the 300-field decoder test, which is 100% ⊤) |
| `LVar` (unknown) | 39 | 0.8% |

All five multi-member sites are in Bench: `{add, mul, sub}` twice, `{add, sub}`, `{vx, vy}` and `{vx, vy, vz}`. Sets of 11 to 163 members exist in Bench's read-backs but show as ⊤ at call sites. Of the ⊤, 592 of 595 come from destructuring (`clsDestr`): a closure read out of a record or custom value.

Caveats:

- The census walks only nodes containing a singleton site, so ⊤ and `LVar` are lower bounds.
- Counts are per specialized call, before code generation.
- The fix is to count all calls in `AbiCloning.stampCall` and skip the `scanExpr` shortcut (`:1093`) while the report is on.

**What is sound to rely on without a run-time check:**

- **A stamp** (singleton + interchangeable instance group): proven and trusted. This is the existing contract.
- **A complete `LSet`'s membership** as a set of members: sound as a superset. **But a member is not a class.** Dispatching on it needs every instance of every member, including inlined copies with fresh lambda ids, and a mapping member → instances that is complete. AbiCloning has that index (`collectInstances`) and declines on blocked or adopted members. An exported set would have to apply the same blocking rules, or it becomes the E11 "representative hijack".
- **`setArity` agreement** over a complete set: the derivation is sound when every member's arity is `Known`. It is still declared advisory (CGEN_094), and a typed-interface guard (`instanceof`) makes it unnecessary to trust.
- **`LPartial`, `LVar` and ⊤** prove nothing.

**What exporting more would cost and buy.** Multi-member sets cover 0.1% of indirect sites, so defunctionalized `switch`/`instanceof` chains over small sets buy almost nothing. The ⊤ sites (closures stored in data, about 10–15%) are where generic calls live. For them only the per-site static signature plus a guard helps (§5a). The one cheap and useful export is "all members agree on stage arity k". It already exists as `_stage_hint`, limited to h ≤ 8 and to generic sites.

---

## 4. The kernel boundary

**Kernels that take a function argument.** The closure is an `!eco.value` operand of a direct `eco.call`, and the kernel applies it through the runtime's generic apply with the header's kinds (`DirectCall`, `eco_apply_closure_eval`, `callClosureK`). The inventory comes from annotations in the package sources (`RC-method/ho_kernels.py`, `RC-tsv/ho-kernels.tsv`, 49 kernels) plus the observed calls (`RC-tsv/ho-kernel-calls.txt`, `*-kernel-callback-args.tsv`).

| Kernel (callback type) | Observed calls M1+corpus (symbols and variants) |
|---|---|
| `Scheduler.andThen (a -> Task x b)`, `onError (x -> Task y a)` | 8,272 + 3,788. The callback is always `L_L`. |
| `JsArray.foldl`/`foldr (a -> b -> b)` | 1,249 / 724. No variant: element and accumulator are boxed roots. |
| `JsArray.map (a -> b)` → `map`, `map_Int`, `map_Float`, `map_Char` | 240 / 57 / 17 / 10 |
| `JsArray.initialize Int Int (Int -> a)` → `initialize_Int`, `_Int_Int`, `_Int_Float`, `_Int_Char` | 114 / 75 / 8 / 12 |
| `JsArray.indexedMap (Int -> a -> b)` → `indexedMap_Int`, `_Int_Int`, `_Int_Float`, `_Int_Char` | 30 / 19 / 6 / 2 |
| `JsArray.initializeFromList` → `_Int`, `_Int_Int`, `_Int_Float`, `_Int_Char` | 615 / 46 / 23 / 25. Not a callback kernel: its tuple result holds the element kind. |
| `String.all`/`any`/`filter (Char -> Bool)`, `map (Char -> Char)`, `foldl`/`foldr (Char -> b -> b)` | 562 / 129 / 26 / 79 / 166 / 145 |
| `Parser.isSubChar (Char -> Bool)` | 44 |
| `List.sortBy (a -> comparable)`, `sortWith (a -> a -> Order)` | 177 / 1 |
| `List.map2`..`map5` → also `_Int`, `_Float`, `_Char` by result element | 2 / 1 / 0 / 0. Mostly list templates instead. |
| `Json.map1`..`map8`, `andThen`, `wrap (a -> Value)` → `wrap_Int`, `wrap_Float` | 192 / 115 / 3 / 2 / 1 / 0 / 0 / 1; 9; 152 / 92 / 31 |
| `Platform.map`, `VirtualDom.map`, `mapAttribute`, `lazy`..`lazy8` (as `lazyThunk`) | 19 / 8 / 3 / 29 |
| `Regex.replaceAtMost (Match -> String)` | 12 |
| `Http.expect`/`toTask`, `Time.now`, `Platform.registerFlagsInit`, the eco/system listeners (`Socket`/`WebSocket`/`HttpServer.attach*Listener`, `WebSocket.open`), `Stream.custom` | observed in the corpus (`corpus-kernel-callback-args.tsv`) |

**What the variant suffixes say** (`GenerateMlir/KernelAbi.elm:1-60`): they encode the **element kind of the container a kernel builds or reads**, so that the kernel stores results in the container's slot kind. Examples are `JsArray.map_Int` (the result array's element), `initialize_Int_Float` (the index parameter, then the element kind) and `List.map2_Int`. Suffixes **never describe the callback's parameter or result kinds**. Those follow from the callback's mono type (REP_CLOSURE_003), which is not on the `eco.call`; the kernel reads them from the closure header at run time. A typed Java kernel, for example a `String.foldl` calling a `Fn2_CL_L` without boxing the Char, would need either a run-time `instanceof` on the closure or the callback signature from the compiler (§5e).

**Kernels in closure position.**

- `generateVarKernel` (`Expr.elm:913-960`) emits `eco.papCreate` over the kernel's instance symbol, with arity equal to the flattened total arity, no captures, and `_result_kind` from the use type (`instanceClosureResult`, `:965-1010`).
- The kernel gets a declaration with its ABI types (CGEN_057).
- Native builds the `__closure_wrapper_*` and descriptor in the back end.
- `TypedKernelValues` rewrites polymorphic kernels into lambdas before monomorphization, so the remaining direct kernel closures are monomorphic-ABI kernels: in practice `Bytes.read_*`, `decodeFailure` and `VirtualDom.node` (12 distinct symbols, 1,143 creates).
- `etaKernels` (SPAN_018, default off) would also turn the pure-module kernels' partial applications into lambdas.

**What a JVM closure class for a kernel target needs:** a class, or a shared adapter per kernel symbol, whose single stage is the flattened arity, with the declaration's parameter kinds and result kind, calling the Java kernel's static method. Its typed interface is the **flattened** signature. A site that sees the Elm type grouped differently gets segmentation-unknown from the compiler and must take the guarded path.

---

## 5. Proposed compiler additions

Each would sit behind a JVM-profile switch, following the `spanIntrinsics` / `bytesFusion.decode` / `projectionLayouts` pattern:

- a field in `EcoConfig`, default off (neutral on native);
- a token in `hash` only when on;
- forced on by `Config.jvmProfile`;
- the attributes discardable, so the native lowering ignores them.

**(a) The site's typed signature and whether it is exact. Mostly already there; add a flag.**

- At a generic papExtend the **SSA types of the new arguments and the result already are the static kind signature** of the first N parameters and the peeled result. Only Bool is boxed (L either way), and a primitive is boxed only into a known evaluator's boxed parameter. So the backend can pick `Fn<N>_<kinds>_<res>` from the op today, guarded by `instanceof`.
- What is missing is a statement that no erased variable is involved. Proposal: `_sig_exact` (unit) on a papExtend when none of the callee's first N parameter types, nor the peeled result, contains `MVar _ CEcoValue`.
  - It is computed in `emitGenericPapExtend`/`applyByStages` from `Mono.typeOf func`: a few lines in `Expr.elm` near `:2044` and `:2600`.
  - With it, a failed `instanceof` can only mean "different stage arity". Without it, the backend must also allow a boxed slot for a primitive argument, though measured, that never happens.
- **Does REP_CLOSURE_003 make "slot kinds = kinds of the mono type's parameters" a proven fact?** For compiled closures, yes, by construction: lambdas are specialized at their types and the target signature is `monoTypeToAbi` of the parameter types. For kernel closures it holds by the `checkKernelValueAbi` crash. The exceptions are the erased-variable case, staging (§1.3 b), and closures built by the runtime or Java kernels.

**(b) Stage structure at the site.**

- Today `remaining_arity` is proven at typed sites and `_stage_hint` is advisory at generic ones.
- Proposal: write `_stage_hint` for every h ≥ 1 under the JVM switch, instead of 1–8. The 8 limit is a native `sat[N]` concern. And do not split at h on the JVM unless the backend wants it.
- Also add `_stage_arities = [k2, k3, …]` on stamped and typed ops when `remainingStageArities` is known, so the backend can type the closures returned by earlier stages: their interface is known when they come from the stamped instance's body.
- All of this is advisory. The JVM uses it to choose which interface to try, never without the `instanceof`.

**(c) Lambda-set members for small sets.** Not recommended. They cover 0.1% of sites in the sample, and exporting them requires the instance index and the blocking rules of AbiCloning. A sound version would be `_lset_instances = [@sym…]` emitted only when AbiCloning could stamp each member individually. That would be a new AbiCloning arm and an invariant, and it would add no measurable value.

**(d) papCreate.** Nothing new is needed for a typed closure class:

- target, arity, captures with kinds, and `_result_kind` are all there;
- the remaining parameter kinds are in the target's signature;
- self-captures and groups are marked.

Optionally add `_stage_arities` (as in b) on creates whose body returns a closure of known staging. Optionally add `_elm_stages` on kernel creates (the use type's Elm grouping), so the backend can also implement the curried interface on a kernel adapter. It is cheap, from `instanceClosureResult`.

**(e) Higher-order kernel calls.** Add `_callback_sigs = ["CL_L", …]` (one entry per function-typed argument, empty otherwise) on `eco.call`s to a kernel, computed from the call's mono argument types (`KernelAbi.callInstanceArgTypes` already has them). This lets the Java kernels (`String.foldl`, `JsArray.initialize`, `Json.map2`, …) call the typed interface method instead of `Closure.apply`, behind `instanceof`, or unguarded when combined with (a)'s exactness. Alternatively, the Java kernel can test `instanceof Fn2_CL_L` with no compiler change, because the expected signature is fixed per variant for the Char and Int kernels.

---

## 6. Summary for the plan

| Site form | M1 | Corpus | With today's attributes | Added by a proposal |
|---|---|---|---|---|
| stamped-sat | 24,840 | 46,667 | **Direct static call** of `_fast_evaluator`, after reading `len(_capture_abi)` typed fields. No guard, no array. | — |
| typed-sat, traceable to a papCreate | 1,347 | 1,549 | **Direct static call** of the traced target, by the verifier's trace (no compiler change). | — |
| typed-sat, untraceable | 155 | 25 | **Unguarded typed interface call**: N = `remaining_arity`, kinds from the SSA types, which are proven. Only a `checkcast`. | — |
| typed-partial and typed-partial-flat | 4,923 | 6,667 | Typed PAP with no array. The traced target is known for 99.4% (M1) and 99.97% (corpus): build a closure of that target with more slots filled. | — |
| generic `segmentation_unknown` / `generic_apply`, n ≤ hint or no hint | 10,970 | 3,352 | **Guarded typed call**: `instanceof Fn<N>_<sig from SSA types>`, else `Closure.apply`. 39% / 52% of these pass or return a primitive. | (a) `_sig_exact` removes the residual erased-variable doubt; (b) uncapped hints choose N for over-applied chains. |
| hinted split (first extend n == h, rest generic) | 273 + 40 rests | | Guarded typed call for the first extend, generic for the rest. | (b) `_stage_arities` types the rest. |
| over-application chains (sat → generic) | 220 | 73 | Each link is handled by its own row above. | (b) |
| list-template callback with `callee` | 5,775 | 15,972 | Direct static call in the loop. | — |
| list-template callback without `callee` | 136 | 323 | Guarded typed call. The signature is (`in_kinds` → `result_kind`), which is proven. | — |
| kernel callback (`eco.call` to a higher-order kernel) | 1,299 closures passed | 10,621 | The Java kernel tests `instanceof` on the signature the variant fixes, or falls back to `Closure.apply`. | (e) `_callback_sigs` |
| kernel in closure position | 450 | 693 | Adapter class with the flattened single stage. | (d) `_elm_stages` |
| multi-member lambda sets | 0.1% of LSS-census sites | | Generic, guarded. | (c) not worth it |

**Bottom line:**

- 62% of M1 and 83% of corpus papExtends can become direct static calls with no compiler change: the stamps plus the typed-sat sites traced to a papCreate.
- Another 12% / 11% are typed PAP constructions with a known target.
- The generic remainder (26% / 6%) can use typed interfaces behind a cheap `instanceof`. The interface family is small: 93 / 111 distinct creation signatures, and ≤ 3 parameters cover more than 97% of creates.
- The compiler additions are optional refinements, not prerequisites.
