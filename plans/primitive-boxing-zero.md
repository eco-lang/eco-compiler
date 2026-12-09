---
status: done
updated: 2026-12-08
---

# Primitive boxing to zero, then forbidden

plans/primitive-boxing-elimination.md took the self-build from 76,568 boxed Ints to 0 and the E2E
corpus from 311,554 boxes to 44. This plan:
- removes the last 44;
- removes every boxing path the corpus does not reach;
- adds an assert, compiled in or out by a `#define`, under which creating a boxed Int, Float or Char
  aborts the program.

Removing `Tag_Int`, `Tag_Float` and `Tag_Char` from the heap is a later decision (§9).

A *box* is an `ElmInt`, `ElmFloat` or `ElmChar` heap object. `eco.box` of an `i1` is not one: True
and False are embedded constants and allocate nothing.

Read first: design_docs/invariants.csv rows REP_BOX_001, HEAP_045, HEAP_046, REP_CLOSURE_003,
PORT_002, MONO_031, and `runtime/src/platform/ClosureCall.hpp`, which defines `KSlot`,
`callClosureK` and `callClosureBoxed`, the tools this plan uses throughout.

## 0. Review record (2026-12-08)

An adversarial review of the first draft checked each claim against the code and corrected these:

1. **The message path is about 14 files, not 3.** The draft named the Task manager and
   `workerSendToAppEvaluator`, and listed three more sites as unreached. In fact, every native effect
   manager calls its taggers with `Scheduler::callClosure1` or `eco_apply_closure`, which box a
   primitive result, and then passes the message to `PlatformRuntime::sendToApp(router, HPointer)`.
   That is 11 managers: Task, Time, Http, HttpServer, FileSystem, Socket, Udp, WebSocket, Terminal,
   ChildProcess and System.
   - Eight of them each have their own `composedTaggerEval` for `Sub.map`/`Cmd.map`. Each calls both
     taggers boxed, so an intermediate primitive message is boxed too.
   - The Task manager's `taskMapContinuationEvaluator` (its `Cmd.map`) and Http's `httpMapHandler`
     box both in and out.
   - `PlatformRuntime::applyTaggers` chains taggers through `boxedSlot(result)`, so it boxes every
     intermediate primitive in a tagger chain.
   - §3 now covers all of these, and puts the composition in one shared helper.
2. **A suspected defect, not just a box.** `SystemManager::onEffectsEval` reads each subscription's
   message with `sub->values[SUB_MSG_FIELD].p`. `MySub msg = OnEmptyEventLoop msg | …` holds the
   message itself, so when the app's `Msg` is a raw Int, that field holds a raw number and is read as
   an HPointer. §3.6 exposes this with a test first.
3. **Two of the three "unreached" sites were misclassified.** `Scheduler.cpp:428` is a process
   mailbox, which carries manager self-messages, not app messages. `PlatformRuntime.cpp:520` is a
   manager's raw subscription value, not a message either. §6's inventory now classifies them as
   such.
4. **`lazy` as a function value is already handled.** `TypedKernelValues` already rewrites it: its
   spine has a bare `a`, so `List.map2 Html.Lazy.lazy fs xs` becomes a lambda around a saturated call.
   The draft's step "extend TypedKernelValues" is gone.
5. **`lazy` is kept, as a thunk (D2).** The draft removed it natively. Per the user's decision, a
   saturated `lazyN` now passes the kernel a thunk: a partial application with a final `()`
   parameter, whose captures are `[f, a1 … an]` in their own kinds (§4). The thunk is opaque, so it
   is built in code generation, with the `PendingLambda` mechanism the `_tail_` functions already use.
6. **The flag as drafted would abort the unit tests.** 46 unit-test files create boxes on purpose:
   GC tests use `ElmInt` as a convenient leaf, and there are HeapHelpersTest, GCPressureTest and
   more. A blanket build-time define that aborts inside `allocInt` would kill the whole unit binary.
   Following D1, it is now an assert compiled in or out by a `#define`, with a permit flag that only
   the unit suites set (§7).
7. **The draft missed compiled-code box paths.** It named `eco.box` lowering only. There are three:
   - `BoxOpLowering`'s inline path, which writes a `Tag_Int` header itself and calls nothing;
   - the alloc-group path (`emitInitAtPtr`, which calls `eco_init_*_at`);
   - the closure-wrapper return boxing in `EcoToLLVMClosures.cpp:608`, which calls `eco_alloc_*`.

   §5 routes every primitive box through a runtime call. That also removes the census's need for
   `ECO_INLINE_ALLOC=0`.
8. **`SnapshotStore` allocates boxes directly** (`object<ElmInt>(Tag_Int, …)`, SnapshotStore.cpp:390-402),
   not through `allocInt`. The policy check goes there too.
9. **The draft's table was too vague.** Its "to classify" rows are now classified where the code
   says, in §6: `BasicsExports` `boxInt`/`boxFloat` are the untyped `number` arithmetic results, and
   `JsArrayExports.cpp:965` is `unsafeGet`'s boxed result.

## 1. The 44, traced

Source: the final corpus census (3,403 of 3,403 tests passing). Its 8 census files were symbolized
against the test binary, and the compiled tests' MLIR was printed as text (`ecoc --emit=mlir`).

| Test | Boxes | Producer | Cause |
|---|---|---|---|
| elm/TaskSucceedAsArgTest | Int 1 | `spliceArgsForSaturatedCall` < `eco_apply_closure_eval` < `Scheduler::stepProcess` | A |
| elm-core/TaskOnErrorCascadeTest | Int 1 | same | A |
| eco-kernel/MVarNewPutTakeRoundtripTest | Int 1 | same | A |
| eco-mlir/KernelValueCanonicalTest | Int 1 | same | A |
| elm/EraseWrapperModelTest | Float 2 | same | A |
| elm-html/HtmlLazyTest | Int 36 | compiled `eco.box` | B |
| eco-system/DomGoldenTest | Int 1 | compiled `eco.box %c5_i64` before `Elm_Kernel_VirtualDom_lazy` | B |
| eco-system/DomLayoutTest | Int 1 | compiled `eco.box %c7_i64` before `Elm_Kernel_VirtualDom_lazy` | B |

The total is 6 + 38 = 44.

**A. A primitive message crosses the platform boxed.** Each of these tests has a message type that
wraps one primitive (`type Msg = Got Int`, `Done Int`, `Add Float`). `EraseWrappers` erases it:
`Got_$_1 : i64 -> i64`. `Task.perform Got task` then yields a raw Int message (an app can also just
have `Program () Model Int`). The path:
1. The native Task manager runs `task |> andThen sendToAppCl`, where `sendToAppCl =
   allocClosure(taskSendToAppEvaluator, 2)`; its message slot is kind 0.
2. `Scheduler::stepProcess` applies `sendToAppCl` to the raw Int with its kind, and the splice boxes it.
   That is one box per `Task.perform` or `Task.attempt`; EraseWrapperModelTest has two.
3. `PlatformRuntime::sendToApp` calls the worker's `sendToApp` closure, also kind 0, and that calls
   `update` with `boxedSlot(msg)`.
4. `update` takes `i64`, so the splice unboxes again.

**B. `VirtualDom.lazy` arguments.** `Elm_Kernel_VirtualDom_lazy*` take every argument boxed. The
native kernel defers nothing; it is `applyNow(closure, {args})` (VirtualDomExports.cpp, rule R4). So
the box exists only to cross a kernel call whose whole effect is the application `f a…`.

## 2. Order of work

Each step is test-first (the user's rule): write or mark the test, see it fail, then fix.

1. §5: compiled primitive boxes always call the runtime. This is small and lets every later
   census run with normal lowering.
2. §4: `lazy` thunks (38 boxes).
3. §3: messages as slots (6 boxes, plus the paths the corpus misses).
4. Corpus census: expect 0.
5. §6: inventory the remaining sites, and the wider census.
6. §7: the assert, with the define at 0, then one run with it at 1.
7. §8: set the define to 1.
8. Gates, on the user's go.

## 3. Fix A: the message is a slot

Goal: from the moment a tagger produces a message to the moment `update` receives it, a primitive
message travels as a `KSlot`, never as a box. The model is already carried this way (HEAP_045).

### 3.1 The runtime knows the message kind

- `PlatformRuntime` gains `u8 msgKind_` (0 by default, reset where `modelKind_` is reset) and an
  accessor `msgKind()`.
- In `initWorker`, before `setupEffects`, read `update` (impl field 2). Then
  `ClosureKinds ks; snapshotClosureKinds(cl, ks); msgKind_ = closureKindAt(ks, cl->n_values);`.
  Every message reaching the router has the app's `Msg` type, because `Cmd.map`/`Sub.map` taggers have
  already run, so this one kind covers every delivery.
- Add a runtime-closure parameter-kind setter in HeapHelpers.hpp, next to `closureCapture`:
  `setClosureParamKind(void* closure, u32 slot, u8 kind)`.
  - Precondition: `slot >= n_values`, `slot < CLOSURE_HDR_SLOTS`, and the closure has not yet
    survived a collection.
  - It writes the kind into `cl->unboxed` with `bitmapSetKind`.
  - `allocClosureK` leaves `unboxed = 0`. `closureCapture` sets only the bits of the slot it
    captures, so a preset parameter kind survives the captures before it.

### 3.2 One entry point for delivering a message

- Change `PlatformRuntime::sendToApp(HPointer router, HPointer msg)` to `sendToApp(HPointer router,
  KSlot msg)`. It calls the router's field-0 closure with `callClosureK(fn, &msg, 1)`.
- Under `ECO_HEAP_VALIDATE`, assert `msg.kind == msgKind_`.
- `deliverToApp(HPointer)` becomes `deliverToApp(KSlot)` with the same body shape.
- Add `KSlotRoot` to ClosureCall.hpp: a guard that roots `slot.bits` as an HPointer only while
  `slot.kind == 0`, for the callers that hold a message across a GC point. Every caller that today
  roots its `HPointer msg` with a `StackRootGuard` uses `KSlotRoot` instead.

### 3.3 The worker side

- In `initWorker`, after allocating `sendToAppCl` and capturing `impl`, call
  `setClosureParamKind(clPtr, 1, msgKind_)`.
- `workerSendToAppEvaluator` builds `KSlot msg{reinterpret_cast<uint64_t>(rawArgs[1]), msgKind()}`.
  For a Char, mask the bits to 32, as `callClosureK` does.
- It passes `update` the slot `{msg, runtime.model()}` instead of `boxedSlot(msg)`.
- Delete the comment claiming a message is always boxed.

### 3.4 Shared tagger composition

Add `HPointer composeTaggers(HPointer f, HPointer g)` to `runtime/src/platform/ClosureCall.hpp`, or
to a new ClosureCompose.hpp next to it. It returns the closure `\x -> f (g x)`:
- `allocClosureK(&composedEval<RK>, 3, RK)`, where `RK` is `f`'s result kind (`f->result_kind`).
- It captures `f` and `g`, both boxed.
- `setClosureParamKind(cl, 2, kindOfNextParam(g))`, where `kindOfNextParam(g)` is
  `closureKindAt(ks, g->n_values)`.

`composedEval<RK>` is a template on the result kind, because a runtime evaluator must be declared
with the C return type its closure's result kind names (RuntimeExports.cpp calls kind 1 as
`int64_t(*)(void**)`, kind 2 as `double(*)(void**)`, kind 3 as `uint32_t(*)(void**)`). It:
1. reads `x` from `args[2]` in `g`'s next-parameter kind;
2. roots `f` across the first call;
3. computes `mid = callClosureK(g, {x}, 1)` and then `out = callClosureK(f, &mid, 1)`;
4. asserts `out.kind == RK` and returns `out` in its C type.

Replace each manager's own composition with `composeTaggers`:

| File | Function today |
|---|---|
| system-kernel-cpp/src/eco-system/HttpServer/HttpServerManager.cpp | `composedTaggerEval` (l.228), built l.247 |
| system-kernel-cpp/src/eco-system/FileSystem/FileSystemManager.cpp | `composedTaggerEval` (l.241), built l.264 |
| system-kernel-cpp/src/eco-system/Socket/SocketManager.cpp | `composedTaggerEval` (l.124), built l.144 |
| system-kernel-cpp/src/eco-system/Socket/UdpManager.cpp | `composedTaggerEval` (l.120), built l.139 |
| system-kernel-cpp/src/eco-system/WebSocket/WsManager.cpp | `composedTaggerEval` (l.355), built l.378 |
| system-kernel-cpp/src/eco-system/Terminal/TerminalManager.cpp | `composedTaggerEval` (l.165), built l.182 |
| system-kernel-cpp/src/eco-system/ChildProcess/ChildProcessManager.cpp | `composedTaggerEval` (l.282), built l.289 |
| elm-kernel-cpp/src/time/TimeEffectManager.cpp | `composedTaggerEvaluator` (mapper call l.345), built l.377 |
| elm-kernel-cpp/src/http/HttpEffectManager.cpp | `httpSubComposeEvaluator` (l.348-350), built l.375 |

Check each one's argument order (`f (old x)` or `f (tagger x)`) before replacing it, and keep that
order. Delete the old evaluators. The licence rows for every changed file need re-audit rows, then
`--update`.

### 3.5 Every delivery uses `callClosureK`

At each site below, replace the tagger call with `KSlot msg = callClosureK(tagger, &arg, 1)`, where
`arg` is the payload in its own kind (`boxedSlot(x)` for a heap payload), and pass `msg` to
`sendToApp`. Root it with `KSlotRoot` wherever an `HPointer msg` is rooted today.

| File:line | Today |
|---|---|
| TimeEffectManager.cpp:208-211 | `eco_apply_closure` then `sendToApp` |
| TimeEffectManager.cpp:339 | the tick's tagger call |
| HttpEffectManager.cpp:263-264 | progress `callClosure1` then `sendToApp` |
| HttpServerManager.cpp:140-141 | `callClosure1` then `sendToApp` |
| FileSystemManager.cpp:128-129 | same |
| SocketManager.cpp:181-182 | same |
| UdpManager.cpp:176-177 | same |
| WsManager.cpp:135-136 | same |
| TerminalManager.cpp:101-102 | same |
| ChildProcessManager.cpp:210-212, 219-220 | same |
| ChildProcess.cpp:432-433 | same |
| PortRuntime.cpp:666-671 | `callClosureBoxed` then `deliverToApp` |

Then the continuations a Task hands a message or a value to:
- **TaskEffectManager.cpp:83** (`sendToAppCl`): call `setClosureParamKind(clPtr, 1, msgKind())`
  after the router capture. `taskSendToAppEvaluator` builds `KSlot{args[1], msgKind()}`.
- **HttpEffectManager.cpp:169, 198** (`successCl` of `httpSuccessHandler`): the same.
- **TaskEffectManager.cpp `taskCmdMapEvaluator`/`taskMapContinuationEvaluator`**:
  - set the continuation's slot 1 to the mapper's next-parameter kind;
  - the evaluator calls `callClosureK(mapper, {value}, 1)`;
  - it returns `Scheduler::taskSucceedKind(unboxableOf(out), out.kind)` instead of
    `taskSucceed(boxed)`.
- **HttpEffectManager.cpp `httpMapHandler`** (l.110, built l.332): the same.
- **SystemManager.cpp `cmdMapEval`** (l.247): it maps a stored message. Use `callClosureK` with the
  message's kind from §3.6.

`PlatformRuntime::applyTaggers(HPointer, KSlot)` (PlatformRuntime.cpp:608):
- chain slots: `arg = first ? value : result`, with `result` a `KSlot` from `callClosureK`;
- return the `KSlot`;
- the empty-taggers case returns `value` unchanged.

Its callers (l.81 evaluator, l.527, l.560) take the slot and store it as a slot (the command list
already holds `KSlot`s through EffSlot). Delete the `applyTaggers(HPointer, HPointer)` overload once
nothing calls it. If an evaluator's result kind must stay boxed because its closure is built with
result kind 0, give it the kind-templated treatment of §3.4.

### 3.6 SystemManager's stored messages (suspected defect; test first)

`onEffectsEval` collects `enc(sub->values[SUB_MSG_FIELD].p)` into `st.msgs[...]`, a
`std::vector<uint64_t>`, and `deliver` decodes these words back into HPointers.
1. **Test first:** eco-system/SystemEmptyLoopIntMsgTest.elm, a worker with `type Msg = Tick Int`
   that subscribes `System.onEmptyEventLoop (Tick 3)` and logs the delivered value. Expect `3`. If
   it already passes, the field is boxed after all: record why in the test's doc comment and keep
   the test.
2. **The fix:** store each message as a `KSlot`. Read its kind with `customSlotKind(sub,
   SUB_MSG_FIELD)` (Heap.hpp's custom kind reader), and its bits with `memcpy` from the field.
   - Root only the kind-0 entries. `deliver` pushes a stack root range today; push only the kind-0
     words, or keep two vectors.
   - `deliver` calls `sendToApp(router, slot)`.

### 3.7 Invariants

- **New row PLAT_MSG_001**, in HEAP_045's style: "THE MESSAGE IS A SLOT AT THE PLATFORM BOUNDARY.
  PlatformRuntime keeps msgKind_, read from update's closure at initWorker. sendToApp and
  deliverToApp take a KSlot. Runtime-built closures that receive a message or a mapped value are
  made with that parameter kind (setClosureParamKind). Taggers are called and composed in their own
  kinds (callClosureK, composeTaggers)."
- **REP_BOX_001:** remove "a primitive message given to deliverToApp" from the allowed list.
- **HEAP_046 / PORT_002:** where they say the message is boxed for `deliverToApp`, say it is a slot.
- **docs:** design_docs/theory/scheduler-and-services.md, the platform section, in the same terms.

### 3.8 Tests

- **The five A tests:** add `-- BOXES: 0` to each. They fail today with 1 or 2 boxes.
- **New E2E tests,** each with `-- BOXES: 0` and a CHECK on the delivered value:

| Test | Path |
|---|---|
| eco-elm/MsgIntPortSubTest | `port recv : (Int -> msg) -> Sub msg`, `type Msg = Got Int`; the host sends 5 |
| eco-elm/MsgFloatTimeTest | `Time.every 10 (\p -> Tick (toFloat (posixToMillis p)))`, `type Msg = Tick Float`; one tick, then stop |
| eco-elm/MsgCharCmdMapTest | `Cmd.map Outer (Task.perform identity (Task.succeed 'x'))` with `type Msg = Outer Char` (an inner Char message, mapped) |
| eco-elm/MsgIntSubMapTest | `Sub.map Outer (port sub with Int tagger)`: composition through `composeTaggers` |
| eco-elm/ProgramIntMsgTest | `Program () Int Int` with `Task.perform identity` |
| eco-system/SystemEmptyLoopIntMsgTest | §3.6 |
| eco-system/TerminalResizeIntMsgTest or similar | one eco/system manager through `composeTaggers`; pick a manager the test environment can trigger without I/O, e.g. Terminal's size subscription if it fires on subscribe |

- **Unit test:** `test/platform/ComposeTaggersTest.cpp`. It composes two `allocClosureK` closures
  with result kinds Int→Float and Float→Int, calls the composition with `callClosureK`, checks the
  result and its kind, and uses `eco_box_census_start` to show the call made 0 boxes.

## 4. Fix B: native `lazy` takes a thunk

Decided D2 (user, 2026-12-08): keep `lazy`, and make its argument a thunk. A thunk is a partial
application with one extra `()` parameter at the end, `lazyApplyN f a1 … an`, whose captures are
`[f, a1, …, an]` in that order, each in its own kind.

### 4.1 Code generation

`lazyN f a1 … an` reaches MLIR generation as a saturated `MonoVarKernel "VirtualDom" "lazyN"` call.
`lazy` used as a value has already become a lambda around such a call (TypedKernelValues, §0 item
4). In `Expr.generateCall`'s kernel dispatch, intercept `("VirtualDom", "lazy" | "lazy2" … "lazy8")`
when saturated:

1. Generate `f` and each `ai` to SSA in their natural types, as any call's arguments are generated.
2. Push a `Ctx.PendingLambda`, the mechanism the `_tail_` functions use:
   - name `_lazy_<N>_<nextOpId>`;
   - captures `[("_lz_f", typeOf f), ("_lz_a1", typeOf a1), …]`;
   - params `[("_lz_u", MUnit)]`;
   - body `MonoCall` of `MonoVarLocal "_lz_f"` to the `MonoVarLocal "_lz_ai"`, with the call's
     result type;
   - `returnType` the call's result type.

   This is `lazyApplyN`, one per site, with a fixed capture order.
3. Emit `eco.papCreate` of that function, with arity `n + 2` and the `n + 1` captured operands
   (`boxArgsForClosureBoundary`, which boxes only Bool), so `num_captured < arity` (CGEN_033) and
   `slot_kinds` come from the SSA types (CGEN_049).
4. Emit `eco.call @Elm_Kernel_VirtualDom_lazyThunk(%thunk) : (!eco.value) -> !eco.value`, and
   register its kernel declaration the way other kernel calls do.

`lazyThunk : (() -> Node msg) -> Node msg` has no primitive-capable type variable, so it needs no
typed variants and boxes nothing. The thunk is opaque, so doing this in code generation loses no
optimization. The JS target is untouched.

### 4.2 The runtime

- Add `HPtr Elm_Kernel_VirtualDom_lazyThunk(HPtr thunk)` in VirtualDomExports.cpp. It applies the
  thunk to `()` at once and returns the node (rule R4, today's behaviour). Declare it in
  KernelExports.h, add its `KERNEL_SYM`, and add a licence row.
- Delete `Elm_Kernel_VirtualDom_lazy` … `lazy8`, `applyNow` if nothing else uses it, their
  declarations, their `KERNEL_SYM`s, and their unit cases (replace them with a `lazyThunk` case).
- Update the file header's `lazy` sentence. It should say: a `lazy` node's argument is a thunk whose
  captures are `[f, a1 … an]` in their own kinds, so a renderer could memoize by comparing captures
  (f by reference, primitives by value, heap values by reference), as JS `lazy` compares its refs.

### 4.3 Tests

- **The three B tests:** add `-- BOXES: 0` to HtmlLazyTest, DomGoldenTest and DomLayoutTest. They
  fail today with 36, 1 and 1.
- **eco-mlir/LazyThunkTest:** `lazy`, `lazy3` and `lazy8` at Int, Float and Char arguments, through
  `Html.Lazy` and `VirtualDom`, and `lazy` as a value (`List.map2 Html.Lazy.lazy`), with:
  - `-- CHECK-MLIR: Elm_Kernel_VirtualDom_lazyThunk`
  - `-- CHECK-MLIR-NOT: Elm_Kernel_VirtualDom_lazy(`
  - `-- BOXES: 0`
  - CHECKs of the rendered text.

## 5. Every compiled primitive box calls the runtime

Today a compiled `eco.box` of `i64`/`f64`/char takes one of three routes:
- inline allocation, which writes the header and calls nothing (`BoxOpLowering`, EcoToLLVMHeap.cpp
  ~l.251);
- the alloc-group route (`emitInitAtPtr`, which calls `eco_init_*_at`);
- the call to `eco_alloc_*`.

The closure-wrapper return path (EcoToLLVMClosures.cpp:608-615) calls `eco_alloc_*`.

The change:
1. **No inline primitive boxes.** In `BoxOpLowering::matchAndRewrite`, drop the
   `inlineAllocEnabled()` branch for primitives, so they always take the `emitAllocWithSafepoint`
   call path.
2. **No primitive boxes in alloc groups.** Change `lowerAllocGroups`' membership test, so a primitive
   `eco.box` cuts the group the way an op it does not admit does today. The box then lowers in
   Stage 2 through step 1.
3. **Delete what step 2 leaves unused:** `eco_init_{int,float,char}_at`, their `getOrCreateInit*At`
   getters, their `RuntimeSymbols` entries, and the `BoxOp` arm of `emitInitAtPtr`.
4. **Why this is safe:** boxes are now (near) zero, so this costs nothing measurable, and afterwards
   every box passes through a runtime function. The census then counts compiled boxes without
   `ECO_INLINE_ALLOC=0`; say so in scripts/box-census-selfbuild.sh's comment and in docs/options.md,
   and keep the variable in the script (it is harmless).

**Test:** eco-mlir/BoxNoInlineTest, a program that must still box: a closure slot of kind 0 given an
Int, through an erased type variable, if one can be written. If none can, use the `-- TEXT-MLIR`
form with a hand-written `eco.box %c : i64`. Run it with `-- BOXES: 1` and no `ECO_INLINE_ALLOC`
setting. It fails today, because the inline box goes uncounted.

## 6. The boxes the corpus does not reach

The corpus proves zero only on the paths it runs. Before the define goes to 1, every place that
can still make a box ends as one of:
- **removed:** the path is gone, or takes a slot;
- **unreachable:** the site's comment says why no primitive gets there, and in a validate build an
  `assert` checks it where it can;
- **exception:** a named hard case, which per D3 blocks the define going to 1 until it is fixed.

### 6.1 Runtime and kernel sites

These call `allocInt`/`allocFloat`/`allocChar`/`boxElement`/`eco_alloc_*` (grep, 2026-12-08;
excluding the helpers themselves and the sites §3 removes):

| Site | Role | Expected outcome |
|---|---|---|
| RuntimeExports.cpp:2581/2589/2597 (`eco_apply_closure_eval` fast path) and 3137/3150/3163 (saturated path) | a primitive closure result, caller asked for kind 0 | Classify each caller that passes `desired_kind = 0` against a primitive result: after §3 the scheduler and the platform pass the real kind; list the rest |
| RuntimeExports.cpp:2776-2778 (`convertArgToSlotKind`), 2929-2938 (splice) | raw argument into a kind-0 closure slot | After §3, kind-0 slots given a primitive should be only kernel-built closures of the boxed ABI; find any by census, else mark unreachable |
| DirectCall.hpp:156-158 (`DirectCall::box`) | kernel direct call into a kind-0 callback slot | as above |
| ListExports.cpp:258, 393 (`kernelListMapN` prebox) | element into a kind-0 callback slot | as above |
| JsArrayExports.cpp:238 (`directElementArg`), 707, 769 | element/accumulator into a kind-0 slot | as above |
| JsArrayExports.cpp:965 (`JsArray_unsafeGet_Int`) | `unsafeGet`'s boxed result for a primitive array | find its callers (Array ops went to spans, eco-span-03); remove if unused, else a result-selected variant |
| BasicsExports.cpp:83-89 (`boxInt`, `boxFloat`) | the untyped `number` arithmetic kernels' results (`add`/`sub`/`mul`/`pow` on boxed args) | reached only by a boxed-ABI use of `number` arithmetic; TypedKernelValues should leave none. Mark unreachable with an assert, or delete if KernelAbi never selects them |
| FNVExports.cpp:124 | `Hash.value`'s untyped variant | step 2 of the previous plan selects typed variants by result; classify the remaining untyped use |
| DynamicHeap.hpp:88, DynamicBuilder.cpp:174 (`HeapStore::box`), SnapshotStore.cpp:387-402 | Dynamic and snapshot reads into a boxed place | classify each caller |
| ClosureCall.hpp:102 (`callClosureBoxed`) | runtime caller with an HPointer contract | list every caller; after §3 none should pass a primitive-returning closure |
| Scheduler.cpp:428 | process mailbox receive (manager self-messages) | native managers make heap self-messages; mark unreachable, or pass the slot to the receive callback with `callClosureK` (cheap; preferred) |
| PlatformRuntime.cpp:520 | a manager's raw subscription value with no taggers | raw only if a manager's `MySub` erases to a primitive; none does. Store it as a slot anyway (as `cmdHPs`), since the command side already does |
| PortRuntime.cpp:703 | test accessor `queuedHeapKindForTest` | test-only; exempt by name in REP_BOX_002 |
| PlatformExports.cpp:58-101 (`Elm_Kernel_Platform_sendToApp`, `sendToAppBody`) | the Elm-level `Platform.sendToApp` kernel: boxedAbi, so compiled code boxes a primitive message for it | used only by the eco/system Elm managers' JS-target code (`System.elm` l.742, `Terminal.elm` l.287), which native C++ managers replace. Confirm no native MLIR references it (census plus grep of the corpus MLIR); if one does, add `sendToApp_Int/_Float/_Char` selected by argument, with `makeBindingRaw` |

### 6.2 Compiler emission sites

Grep `GenerateMlir` for `eco.box` emission of a primitive: `ecoBox`, `boxIfUnboxed`,
`boxToMatchSignature` and their kin (Expr.elm about 49, Functions.elm 7, TailRec.elm 5,
Lambdas.elm 1). For each, write down which callee slot is boxed there. Then list the kernels in
`KernelAbi.boxedAbiKernels`, and the kernels with a primitive-capable type variable and no typed
variant. Each such kernel, used at Int, Float or Char, is a box. Either give it typed variants (the
`callInstanceArgTypes`/`callInstanceResultType` mechanism), or show no program can reach it at a
primitive type.

### 6.3 A wider census

After §5, the census needs no special lowering. Run it with `ECO_BOX_CENSUS_OUT` (one file per
process) over:
- the AOT E2E suite (`aot_e2e_main.cpp` already supports `BOXES`);
- the stress suite;
- the benchmark workloads (bench harness, one process per workload);
- `examples/*`;
- the node-addon tests;
- the eco/system service tests.

Fix what each finds in §3's or §4's way, with a test first.

**Done when:** every workload censuses at 0, every §6.1 and §6.2 site has its outcome written in the
site's comment, and the exception list is empty (D3).

## 7. The assert: a box aborts

Decided D1 (user, 2026-12-08): an assert controlled by a C++ `#define`, compiled out entirely when
disabled.

### 7.1 The define and the macro

Add runtime/src/allocator/BoxPolicy.hpp:

    #ifndef ECO_FORBID_PRIMITIVE_BOXES
    #define ECO_FORBID_PRIMITIVE_BOXES 0     // 1 once every workload boxes nothing (§8)
    #endif

    #if ECO_FORBID_PRIMITIVE_BOXES
    extern "C" bool eco_primitive_boxes_permitted;              // false; see 7.3
    extern "C" [[noreturn]] void eco_primitive_box_forbidden(uint32_t tag);
    #define ECO_ASSERT_NO_PRIMITIVE_BOX(tag) \
        do { if (__builtin_expect(!eco_primitive_boxes_permitted, 0)) eco_primitive_box_forbidden(tag); } while (0)
    #else
    #define ECO_ASSERT_NO_PRIMITIVE_BOX(tag) ((void)0)
    #endif

- With the define at 0, the macro is nothing: no load, no branch, no code.
- The define is set in the header, so flipping it is a one-line code change. A one-off build can
  override it with `-DECO_FORBID_PRIMITIVE_BOXES=1` (CMake `add_compile_definitions` in a separate
  build dir, used in §8).
- It is independent of `NDEBUG`. The release preset defines `NDEBUG` and the assert must still hold
  there.

### 7.2 Where the assert goes

Put it at every place a box is created, before the allocation. These are the places the census hooks
today:
- HeapHelpers.hpp `allocInt`, `allocFloat`, `allocChar`;
- RuntimeExports.cpp `eco_alloc_int/float/char` and their `_fast` and `_slow` forms;
- SnapshotStore.cpp's direct `object<ElmInt|ElmFloat|ElmChar>` allocations (l.390-402).

§5 routes every compiled box through `eco_alloc_*`, so compiled code is covered without any codegen
change. §5 also deletes `eco_init_*_at`. The census hooks stay as they are, so the census still works
in a build with the define at 0.

`eco_primitive_box_forbidden(tag)` is in RuntimeExports.cpp, `noinline` and cold. It:
1. prints `[eco] FATAL: a boxed Int was created (ECO_FORBID_PRIMITIVE_BOXES, REP_BOX_002)` (or Float
   or Char);
2. prints the current stack, captured and named the way the census does (`backtrace` plus `dladdr`;
   the message alone on Windows);
3. calls `std::abort()`, like the runtime's other FATAL paths.

### 7.3 The unit tests

46 unit-test files create boxes on purpose (GC tests use `ElmInt` as a leaf object; HeapHelpersTest,
GCPressureTest and others). They link the same runtime library, so with the define at 1 they would
abort.
- `eco_primitive_boxes_permitted` (default `false`) lets them run. The unit-test suites set it to
  `true` before they run.
- E2E children and every real program leave it `false`.
- test/main.cpp hosts both the unit suites and the E2E harness. Before choosing where to set the
  flag, check how an E2E child process enters (whether it re-runs this `main`). The flag must be set
  for the unit suites and never in an E2E child. The child entry path should set it to `false`
  explicitly, so a stray earlier setting cannot leak in.
- The flag exists only when the define is 1, so it costs nothing in a build with the define at 0.
  Programs have no way to set it: it is not exported to the JIT's symbol map, and not declared in
  `eco_embed.h`.

### 7.4 Tests (built only when the define is 1)

- **Unit death tests,** in test/allocator/BoxPolicyTest.cpp, under `#if ECO_FORBID_PRIMITIVE_BOXES`.
  In a spawned child (test/SpawnedChildren.hpp, over runtime/src/platform/Spawn.hpp), set
  `eco_primitive_boxes_permitted = false` and call:
  - `allocInt`;
  - `boxElement` of a Float;
  - `eco_alloc_char`;
  - the SnapshotStore box.

  Each child must die by SIGABRT, with the FATAL line naming the type. A second child with the flag
  `true` succeeds.
- **E2E death test:** eco-mlir/BoxForbiddenTest, a `-- TEXT-MLIR` program whose `@main` boxes an
  `i64`. It is guarded so it runs only in a define-1 build: a CheckPatterns directive such as
  `-- REQUIRES: forbid-boxes`, which the harness checks against the compiled define.
  - First check how ElmE2ETestBase reports a child killed by a signal. If `-- EXIT:` cannot express
    SIGABRT, add `-- EXIT: abort` to CheckPatterns.hpp (and the AOT harness), with a test of the
    directive itself.

### 7.5 Invariants

- **New row REP_BOX_002:** "No Int, Float or Char box is created by a program. With
  ECO_FORBID_PRIMITIVE_BOXES at 1 (BoxPolicy.hpp), creating one aborts with a FATAL naming the type;
  at 0 the check is compiled out. Every compiled box goes through eco_alloc_* (no inline primitive
  box), so the check covers compiled code. Only unit tests may permit boxes
  (eco_primitive_boxes_permitted)." Per D3 there are no other exceptions.
- **REP_BOX_001:** becomes the rule for define-0 builds and points to REP_BOX_002.

## 8. Flip the default, and the gates

1. With the define still 0, configure a separate build dir with `-DECO_FORBID_PRIMITIVE_BOXES=1` and
   run, once each with output to a file:
   - the JIT corpus;
   - the self-build workload (`scripts/box-census-selfbuild.sh`, the binary built with the define at 1);
   - the AOT suite;
   - the stress suite.

   Any abort is a §6 miss: write the test, fix it, then run again.
2. Set the define to 1 in BoxPolicy.hpp.
3. On the user's go: the full gate and the ECO_HEAP_VALIDATE gate, both with the define at 1. Then the
   benchmarks once against the recorded baseline (user rule: measure once).
4. Set this plan's status and the docs (value-representation, closures-and-calls,
   scheduler-and-services, options.md).

## 9. Later: no primitive tags (not in this plan)

Once the define has been 1 for a while, `Tag_Int`, `Tag_Float` and `Tag_Char` can go. That removes:
- `ElmInt`, `ElmFloat` and `ElmChar`;
- their collector, printer and equality arms;
- `boxElement`, and the unboxing arms of the splice and `convertArgToSlotKind`;
- the primitive `eco.box`/`eco.unbox` forms;
- the define itself.

It also means rewriting the 46 unit-test files that use `ElmInt` as a leaf object. It is a separate
decision.

## 10. Implementation record (2026-12-08)

**Result.** No boxed Int, Float or Char remains in any workload measured, and the assert is on.

| Workload | Before this plan | After |
|---|---|---|
| E2E corpus (JIT, all suites, census mode) | 44 (Int 42, Float 2) | **0**: no test wrote a census file (3,415 tests, 3,413 passed; the 2 failures are fixed below) |
| Self-build, Stage 5 MLIR (fresh bootstrap, cold cache) | 0 | **0**, exit 0 |
| Self-build, Stage 7a MLIR | 0 | **0**, exit 0 |
| Full JIT suite with `ECO_FORBID_PRIMITIVE_BOXES` 1 | - | 3,416 run, 3,415 pass; the 1 failure was this plan's own codegen test pattern, fixed and rerun (13 of 13 `box_` codegen tests pass); no `FATAL: a boxed` line |
| Self-build, Stage 5, assert on | - | exit 0, no abort |

**Departures from the text above.**

- §4: done in code generation as written, with `Ctx.PendingLambda` captures `[_lz_f, _lz_a1 …]` and a body
  applied through `CallSegmentationUnknown`; the native `lazy` … `lazy8` kernels are deleted and
  `Elm_Kernel_VirtualDom_lazyThunk` replaces them. The tests are `elm-html/LazyThunkTest` (the `elm-html` suite,
  which has `Html.Lazy`; `VirtualDom` is not a direct dependency there, so it is not imported directly) and the three
  B tests at `BOXES: 0`; the separate `NativeLazyValueTest` is folded into `LazyThunkTest` (`List.map2 Lazy.lazy`).
- §3: a twelfth composition site was found and converted: an incoming port's `subMap`
  (`PortRuntime.cpp`, `portComposedTaggerEvaluator`). The `applyTaggers` closure a `cmdMap` is given composes
  message taggers, so it is built kind-aware too (`kindedEvaluator`, `makeApplyTaggersClosure`). The
  `applyTaggers(HPointer, HPointer)` overload is gone, and subscription values are slots (`subHPs`).
  `Http.mapExpect` (HttpExports.cpp) composes with `composeTaggers`, and Http's response path passes the expect's
  message to `resultToTask` as a slot. The §3.8 tests are `eco-elm/MsgIntPortSubTest`, `MsgIntSubMapTest`,
  `ProgramIntMsgTest`, `MsgCharCmdMapTest`, `MsgErasedWrapperTaskTest` and `eco-system/MsgFloatTimeSubMapTest`,
  `SystemEmptyLoopIntMsgTest` (no eco/system manager other than System and Time could be triggered without I/O).
- §3.6: the suspected defect was real. Before the fix `SystemEmptyLoopIntMsgTest` crashed with SIGSEGV (the raw Int
  message read as a pointer); it passes now.
- §6, `Scheduler.cpp:428`: the first attempt replaced the mailbox re-box with a fatal report, on the reasoning that
  `rawSend` takes an HPointer. That was wrong: `platform-services/RB-448` sends boxed Ints, and the mailbox cell
  stores a boxed primitive raw (HEAP_046), so the head comes back raw. The re-box is restored; its comment says a
  program's self-messages are custom values, so it follows only a box made upstream.
- §6 sites are classified in a comment at each (one uniform note: why it is unreachable, and that the assert aborts
  there); none was removed beyond `eco_init_*_at` (§5) and the lazy kernels. `Elm_Kernel_Platform_sendToApp`
  converts to the program's message kind (`toKind`) rather than gaining typed variants: natively no manager calls it.
- §7: the flag is the `#define` the user chose (D1), not a CMake option, and programs are not armed from `@main`:
  the assert is compiled into the runtime's box helpers and is on for every process except those that set
  `eco_primitive_boxes_permitted` (the unit-test binary for its unit suites and its non-`elm` isolated children, and
  `ecoc`). The death test is a codegen test, `test/codegen/box_assert_aborts.mlir`, through the new
  `ecoc -forbid-primitive-boxes` option and the harness's `not --crash`; it covers the `eco_alloc_int` path that
  compiled code takes. No unit death tests (`BoxPolicyTest`) or E2E death test were written: the E2E harness's
  `-- TEXT-MLIR` only prints the compiler's MLIR as text, and every program now boxes nothing, so no E2E program can
  reach the assert. The other helpers (`allocInt`, `boxElement`, `SnapshotStore::box`) share the same macro but are
  not death-tested.
- §5: `test/codegen/box_primitive_always_calls_runtime.mlir` checks three adjacent boxes lower to three helper calls
  and no group initializer.
- `toKind` (ClosureCall.hpp) was added for the Elm-level `sendToApp`; `argSlot`, `nextParamKind`, `appliedResultKind`,
  `KSlotRoot`, `kindedEvaluator` and `setClosureParamKind` are the helpers §3 needed.

**Gates and benchmarks (2026-12-08, on the user's go), all with the assert on.** Full gate: JIT 3,416/3,416, AOT
1,634/1,634, JS, overrides, stress 115/115, node addon, driver CLI and MAX smoke pass; bootstrap green; elm-tests
22,529/22,529 (run before the gate on the same compiler). ECO_HEAP_VALIDATE: check 3,417/3,417, stress 115/115.
The first gate pass failed four ways, all in tests, all fixed: eco-system-core's `streamRead` helpers still boxed the
stream id for the old `streamReadBody` (the previous plan's step 6b); the unit-test binaries other than test/test
(eco-system-core-test, elm-kernel-time-test, the gc-heap-tsan harnesses) now permit boxes as test/main.cpp does;
`TypeGraphTest`'s Dynamic case built a boxed Int payload, which the validator's G1 rightly refuses (HEAP_092);
`WorkerIntModelTest` gained `SKIP-AOT` (it needs `-- FLAGS:`) and `MsgIntPortSubTest` dropped its flags; and the
driver CLI's fixture `test/codegen/order_from_sign.mlir` boxed Ints only to print them, which the assert refused in
the linked executable (it now prints them raw). Benchmarks: self-build median 60.64 s (previous 61.03 s); suite
geomean 0.993 against the previous run, with `kernel-callbacks` +15 % (105-109 -> 121 ms; `List.sortBy` on Int keys,
rewritten by the previous plan) the one likely regression, not yet investigated.

## Decisions

- **D1 (decided 2026-12-08):** an assert compiled in or out by `#define ECO_FORBID_PRIMITIVE_BOXES`
  (§7). Unit tests that box on purpose set `eco_primitive_boxes_permitted`, which exists only when the
  define is 1.
- **D2 (decided 2026-12-08):** keep `lazy`; its argument is a thunk `lazyApplyN f a1 … an` with a
  final `()` parameter and captures `[f, a1 … an]` (§4).
- **D3 (decided, a):** every §6 site is removed or proven unreachable before the define goes to 1.
  No exceptions (test-only code aside).
- **D4 (decided, a):** all 11 native managers move to slots through `composeTaggers` (§3).
