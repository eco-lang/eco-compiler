---
status: done
updated: 2026-12-17
---

# eco 0.3.0 explorations 05: the elm-explorations/test kernels

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline A3, decision D8).

**Depends on:** 01 (`elm-explorations-kernel/`, `ECO_EXPLORATIONS_KERNEL_MODS`, the JVM binding row
for explorations modules, the test projects `test/elm-explorations` and
`test/eco-elm-explorations`, and the kernel-wiring checklist). This plan adds two modules to that
list: `Test` and `HtmlAsJson`.

**Depended on by:** 10 (the worker calls `Test.Runner`, so every test goes through
`Elm.Kernel.Test.runThunk`), and 12 (the compatibility corpus has `Test.Html` and crash projects).
07 (markdown) only constrains this plan; see "Contract with 07".

**Rulings applied (master, 2026-12-16).**
- **M1 (JVM crashes).** Today `Debug.todo` (`elm-kernel/jvm/src/eco/kernel/elm/Debug.java` `todo`)
  and `Rt.crash` (`runtime/jvm/src/eco/runtime/Rt.java`, which generated code calls for
  `eco.crash`/`eco.expect`) write their message to stderr and run `throw EcoMain.terminate(1)`;
  `EcoMain.terminate` flushes, runs the exit hooks (`EcoMain.addExitHook`) and calls
  `Runtime.getRuntime().halt(code)`. Nothing is catchable. This plan adds
  `eco.runtime.ElmCrash extends Error`, thrown by those two **only while a `runThunk` is active**
  (a depth counter on the eco thread); at depth zero they behave exactly as today. `runThunk` also
  catches `StackOverflowError`. Natively `runThunk` cannot catch (process isolation, D8).
- **M2 (fuzz inputs).** eco's `Bitwise` is 64-bit natively (`elm-kernel/src/core/Bitwise.cpp`,
  CGEN_085) and on the JVM (`Bitwise.java`), while elm/random's PCG and elm-explorations/test's FNV
  (`Test/Runner.elm` `fnvHash`, `MicroBitwiseExtra.elm`) rely on `shiftRightZfBy 0` truncating to
  32 bits. So identical fuzz inputs to elm-test-rs hold on `--target js` only; native and JVM runs
  are deterministic for a given seed but draw other inputs. Exit codes and the pass/fail of
  non-fuzz tests match on all targets. Changing `Bitwise` is out of scope.

## Current state (verified 2026-12-16)

**The package.** `~/.elm/0.19.1/packages/elm-explorations/test/2.2.1/`:
- Dependencies: `elm/bytes`, `elm/core`, `elm/html`, `elm/json`, `elm/random`, `elm/virtual-dom`.
  It does not depend on `elm/browser`.
- Versions 1.2.2, 2.2.0 and 2.2.1 are in `~/.elm`. `compiler/elm.json` and
  `system-kernel/tests/elm.json` pin 2.2.0. The two kernel files are the same in 2.2.0 and 2.2.1:
  the implementer checks this with a `diff` before relying on it.
- `~/.eco/0.2.0/packages/elm-explorations/` holds only `linear-algebra` and `webgl`. No project
  under `test/` depends on elm-explorations/test.

**`src/Elm/Kernel/Test.js`**, all of it:
```js
function _Test_runThunk(thunk)
{
  try { return __Result_Ok(thunk(__Utils_Tuple0)); }
  catch (err) { return __Result_Err(err.toString()); }
}
```

**`src/Elm/Kernel/HtmlAsJson.js`:**
- `toJson(html)` forces thunks (`$ === 5`), walks taggers (`$ === 4`) and kids (field `e`), and
  returns `_Json_wrap(node)`: the raw JS virtual-dom object.
- `eventHandler(event)` returns `event.a`, and `taggerFunction(tagger)` returns `tagger.a`. Both
  only unwrap the dev-mode `Json.Decode.value` wrapper `{$:0, a:x}`.
- `attributeToJson(attribute)` returns `_Json_wrap(attribute)`.

**Every Elm call site:**

| Kernel | Caller | Use |
|---|---|---|
| `Test.runThunk` | `Test/Runner.elm` `runThunk`, used only by `run (Thunk fn)` | `Err message` becomes `Expect.fail ("This test failed because it threw an exception: \"" ++ message ++ "\"")`. Every `Runner.run` goes through it. |
| `HtmlAsJson.toJson` | `Test/Html/Internal/Inert.elm` `toJson` | Decoded by `decodeElmHtml taggedEventDecoder` (`fromHtml`). |
| `HtmlAsJson.attributeToJson` | `Inert.elm` `attributeToJson` | `parseAttribute`, called from `Test/Html/Selector.elm`. |
| `HtmlAsJson.taggerFunction` | `Inert.elm` | Turns a `Tagger` (a `Json.Decode.Value`) into a function. |
| `HtmlAsJson.eventHandler` | `Inert.elm` `eventDecoder` | Turns an `EventHandler` value into a `VirtualDom.Handler`; `taggedEventDecoder` then folds the taggers with the pure-Elm `mapHandler`. |

`Test/Internal.elm` also has `toString = Elm.Kernel.Debug.toString`. It is used for every
`Expect.equal`, `Expect.within`, `ListDiff` and `CollectionDiff` message and for the fuzz `given`
text. It is an elm/core kernel that already exists natively.

**The JSON shape the decoders read.** Elm's kernel compiler renames `__field` names to `a`, `b`, … in
order of first use in `VirtualDom.js`. The package hard-codes the result in
`Test/Html/Internal/ElmHtml/Constants.elm` and `KernelConstants.elm`:

| Node (`"$"`) | Fields |
|---|---|
| text, 0 | `"a"`: the text |
| element, 1 | `"c"` tag, `"d"` facts, `"e"` kids, `"b"` descendants count, `"f"` namespace (not decoded) |
| keyed, 2 | as element; each kid is `{"$":"#2","a":key,"b":node}` and is decoded through `field "b"` |
| custom, 3 | `"d"` facts, `"g"` model; markdown is recognised by `field "b" string` inside the model |
| tagger, 4 | `"j"` the tagger, `"k"` the node, `"b"` = 1 + the node's count |
| thunk, 5 | `"k"` the forced node |

Element and keyed nodes count descendants as: number of kids plus the sum of each kid's `b`.

Facts (`InternalTypes.elm`; this is the result of JS `_VirtualDom_organizeFacts`):
- `"a0"`: events, `{ name: handler }`;
- `"a1"`: styles, `{ key: value }`;
- `"a3"`: attributes, `{ key: value }`;
- `"a4"`: namespaced attributes, `{ key: { "f": namespace, "o": value } }`;
- properties go at the top level as `key: value` (the `Json.Value` unwrapped);
- a `class` attribute merges into earlier ones with a space, as does a `className` property;
- `decodeOthers` reads `a3` plus every top-level key whose value decodes as a string or a bool,
  leaving out the known keys `a0`, `a1`, `a3`, `a4`.

`decodeAttribute` (for `attributeToJson`) dispatches on `field "$" string`:
- `"a3"`: `"n"` key, `"o"` string;
- `"a4"`: `"n"`, `["o","o"]` value, `["o","f"]` namespace;
- `"a1"`: `"n"`, `"o"`;
- `"a2"`: `"n"`, `["o","a"]` (the dev-mode `Json.Value` wrapper);
- anything else fails with `"Unexpected Html.Attribute tag: …"`.

**Native virtual-dom** (`elm-kernel/src/virtual-dom/VirtualDomLayout.hpp`, `VirtualDomExports.cpp`).
Nodes and facts are ordinary `Tag_Custom` objects whose fields are all boxed:
- Nodes: `NODE_TEXT`, `NODE_ELEMENT`, `NODE_KEYED_ELEMENT`, `NODE_MAPPED`.
- Field indices: `EL_NS`, `EL_TAG`, `EL_FACTS`, `EL_KIDS`, `MAPPED_TAGGER`, `MAPPED_NODE`, `TEXT_STRING`.
- Facts: `FACT_ATTRIBUTE`, `FACT_ATTRIBUTE_NS`, `FACT_PROPERTY`, `FACT_STYLE`, `FACT_EVENT`, with
  `FACT_KEY`, `FACT_VALUE`, `NS_*`, and `EV_NAME`, `EV_HANDLER`, `EV_TAGGERS`.
- Facts are kept as the raw list; nothing is organised.
- `on` stores the Elm `Handler` value with an empty tagger list.
- `mapAttribute` conses the tagger onto that list instead of composing a new handler.
- `lazyThunk` calls the thunk at once (`eco_apply_closure(thunk, &unit, 1)`), so there are no thunk
  nodes natively.
- No descendants count is stored.
- The header comment holds the GC rooting rules R1–R4.

**JVM virtual-dom.** `elm-kernel/jvm/src/eco/kernel/elm/VirtualDom.java` ports the C++ one to one.
It uses `html/Layout.java` for the same constants.

**Native `Json.Value`** (`runtime/src/allocator/JsonValue.hpp`, HEAP_093):
- an object is a `kObject` Custom (keys array plus values array, in member order);
- strings are Elm strings, and booleans are the True/False constants;
- `kInt` and `kFloat` are Customs.

Builders:
- `JsonMapping.hpp`: `json::buildObjectForm`, `buildObjectFormWithKeys`, `buildArrayForm`,
  `makeInt`, `makeFloat`;
- the kernels `Elm_Kernel_Json_emptyObject`, `Elm_Kernel_Json_addField`, `Elm_Kernel_Json_wrap` in
  `elm-kernel/src/json/JsonExports.cpp`. That file is under the licence manifest (LSS_022), so do
  not edit it.

`Json.Decode.value` and `Elm_Kernel_Json_wrap` hand back an Elm value that is not JSON unchanged.

**JVM `Json.Value`.** `elm-kernel/jvm/src/eco/kernel/elm/json/JsonValue.java` has `objectForm(keys,
values)`, `arrayForm`, `makeInt`, `makeFloat` and `NULL`. `Json.java` has `wrap` and `addField`.

**Crashes natively.**
- `Elm_Kernel_Debug_todo` (`elm-kernel/src/core/DebugExports.cpp`) writes `Debug.todo: <msg>` to
  stderr and calls `eco_terminate_process(1)`.
- `eco_crash` (`runtime/src/allocator/RuntimeExports.cpp`) writes `Elm runtime error: <msg>` and
  terminates with 1.
- `eco_terminate_process` flushes and calls `std::exit` on POSIX (so `atexit` handlers run) and
  `TerminateProcess` on Windows.
- Out of memory and fatal errors `abort()` (SIGABRT).
- There is no stack-overflow guard: overflowing the 64 MiB mutator stack (`ECO_DEFAULT_STACK_SIZE`,
  `eco_entry.cpp`) is a plain SIGSEGV.

**Calling a closure and building a `Result` in C++:**
- calling: `Elm_Kernel_VirtualDom_lazyThunk` (`VirtualDomExports.cpp`) is exactly the shape needed,
  `eco_apply_closure(thunk, &unit, 1)`;
- `Ok`/`Err`: `alloc::ok` and `alloc::err` (`runtime/src/allocator/HeapHelpers.hpp`);
- Java: `Shapes.customO(0, v)` for `Ok`, as `json/Decoders.java` does.

**Marked unavailable today:**
- `design_docs/elm_kernel_functions.csv` has five rows for `Elm.Kernel.Test.runThunk` and
  `Elm.Kernel.HtmlAsJson.{attributeToJson,eventHandler,taggerFunction,toJson}`, each `C++ Export = no`
  and `deny-all (not listed; package not installed)`.
- `deny-all` is only `Visibility.elm`'s conservative default (no `kernelUse` entry). What fails today
  is the missing symbol: at the AOT link, in the JIT, or the JVM kernel-table check.

**`compiler/src/Terminal/Init.elm`:**
```elm
{-| The test dependencies of a new application, which are none.
`elm-explorations/test` is not included because it relies on JavaScript kernel
modules that eco cannot compile, so the new project would not build.
-}
testDefaults : Dict Pkg.Name Con.Constraint
testDefaults =
    Dict.empty
```

## Would a simple test program compile natively apart from the kernels?

The code says yes, with these caveats. None of them has been tried by building; step 1 does that
first.

1. **Every dependency kernel exists natively and on the JVM.** `ECO_ELM_KERNEL_MODS`
   (`runtime/src/codegen/CMakeLists.txt`) covers Basics, Bitwise, Char, String, List, Utils,
   JsArray, Debug, Scheduler, Platform, Process, VirtualDom, Json, Browser, Bytes, … . elm/random
   has no kernel.
2. **A known codegen bug in `Fuzz.listOfLengthBetween` (CGEN_CLOSURE_005) is fixed**
   (`plans/let-group-capture-order.md`, done; `test/elm/src/MutualLetRecIntAfterSiblingCaptureTest.elm`).
   That shows the package was compiled natively at least once (PR #38).
3. **Bitwise width** (M2): this changes values, not whether the program compiles.
   - The package's `MicroBitwiseExtra.signedToUnsigned` and `int52FromTuple` assume 32-bit
     results.
   - Natively, `shiftRightZfBy 0` of a negative number stays negative, so a `remainderBy` downstream
     can be negative.
   - Step 2 runs a fuzz smoke test (ints, floats, lists, strings, shrinking) to find out whether
     anything crashes or loops, rather than merely differing.
4. **`Test.Internal.toString` is a second-level alias of `Elm.Kernel.Debug.toString`.**
   - A direct `Debug.toString` call is typed (`Elm_Kernel_Debug_toString_typed`,
     `compiler/src/Compiler/GenerateMlir/Expr.elm`) and prints constructor names.
   - A closure value of it calls the one-parameter `Elm_Kernel_Debug_toString`, which prints a Custom
     as `Ctor<n>`.
   - The alias-forward path (LSS_025, SPAN_018) probably resolves `Internal.toString x` to the typed
     call, as it does for elm/core's own `Debug.toString = Elm.Kernel.Debug.toString`. This is
     **unverified**. If it does not, every `Expect.equal` failure message on a custom type differs
     from JS. Step 2 checks it.
5. **Packages in the eco cache.** elm-explorations/test is not in `~/.eco/<ver>/packages`. 01's test
   projects fetch it.

## Design

1. **Native `Elm_Kernel_Test_runThunk(thunk)`** (D8): call the thunk with unit, and return
   `Ok result` (`alloc::ok(…, /*is_boxed=*/true)`). It does not catch anything; a crash ends the
   process.
   - The thunk is `() -> a` with `a = List Expectation` at the only call site, so the payload is
     always boxed. The kernel still asserts that the closure result is a boxed pointer, because the
     ABI of a polymorphic kernel returns `!eco.value`.
2. **Native `HtmlAsJson` builds a real `Json.Value` object in the JS shape** (the tables above).
   - The JS kernel can hand over the virtual-dom object itself, because its fields already are
     `$`, `a`, `b`, … . Native nodes are Customs, so `toJson` translates them into a new `kObject`
     tree: `Elm.Kernel.Json`'s object form, built with `json::buildObjectFormWithKeys`.
   - Event handlers and taggers are stored in that object **as the raw Elm values** (the `Handler`
     Custom, the tagger closure). `Json.Decode.value` hands them back unchanged.
   - Therefore `eventHandler` and `taggerFunction` are the identity natively and on the JVM. There
     is no dev-mode wrapper to strip.
   - `descendantsCount` is computed during the walk.
   - The namespace (`"f"`) is written when `EL_NS` is `Just`.
   - Facts are organised the way `_VirtualDom_organizeFacts` does it, in list order:
     - a later key overwrites an earlier one;
     - `class` attributes and `className` properties merge with a single space.
   - Native `lazy` is eager, so no thunk node is ever emitted.
   - `attributeToJson` emits `{"$":"a3","n":k,"o":v}`, `{"$":"a4","n":k,"o":{"f":ns,"o":v}}`,
     `{"$":"a1","n":k,"o":v}`, `{"$":"a2","n":k,"o":{"$":0,"a":value}}` (the wrapper the decoder's
     `at ["o","a"]` expects), and `{"$":"a0","n":name,"o":handler}` for events, which the decoder
     rejects as JS does.
3. **JVM `runThunk` catches crashes** (M1).
   - It increments a thread-local depth, calls the thunk, and on `ElmCrash` or `StackOverflowError`
     returns `Err message`. It decrements the depth in `finally`.
   - Message text:
     - for `Debug.todo`, `"Error: TODO: <msg>"`;
     - for `eco.crash`, `"Error: <msg>"`;
     - for a stack overflow, `"RangeError: Maximum call stack size exceeded"`, the text node gives.
   - JS's `Debug.todo` text names the module and the region. eco has neither natively nor on the
     JVM (`Debug.todo` carries only the message), so this text is eco's. 12's corpus normalises it.
   - **Unwinding is safe here (checked).** The `ElmCrash` is thrown and caught inside one
     `runThunk` call, so only frames of the test's own pure code and of kernels it called are
     unwound; the scheduler's frames are outside the `try`. CAF memo slots have no in-progress
     state on the JVM (`EcoToJvmFunction.cpp`: the slot is written only by the body's return; "a
     thunk that refers to itself recomputes"), so a CAF whose evaluation crashed is recomputed later.
     The JVM runtime has two `ThreadLocal`s (`DebugOutput.CAPTURE`, `Ports.lastError`); the first is
     set and restored by the eco/test worker outside `runThunk` (10), pure code never touches the
     second.
   - **After a caught `StackOverflowError`** the JVM's class-initialisation state may be poisoned
     (an SOE inside a `<clinit>` leaves that class unusable: later uses throw
     `NoClassDefFoundError`). `runThunk` sets a sticky flag when it catches an SOE; the eco/test
     worker (10) reports that test and then exits, so the supervisor starts a fresh worker.
     `ElmCrash` needs no such flag.
4. **Html.Attributes.map on events.** JS `_VirtualDom_mapHandler` composes the tagger into the
   handler's decoder: `Json.map` for `Normal`, `Json.map2` with `_VirtualDom_mapEventTuple`/`Record`
   for the others.
   - Natively the taggers are kept in `EV_TAGGERS`, so `toJson` must compose them the same way. It
     calls the existing Json `map`/`map2` kernels with closures for the tuple and record mappers.
   - If making those closures in C++ turns out to need machinery that does not exist, the fallback
     is an `eco-divergence` test: `Test.Html.Event` ignores the taggers of `Html.Attributes.map`,
     with the reason. `Html.map` taggers (`NODE_MAPPED`) are not affected, because the decoder folds
     them itself.
5. **Visibility entries.** The kernels are not `Transparent`:
   - `runThunk` calls a closure and wraps its result: it is the shape of `lazyThunk`. Give it the
     same `kernelUse` entry as `Elm.Kernel.VirtualDom.lazy`.
   - `HtmlAsJson.*` read `Html` values: `Inspects` the virtual-dom types, as the `VirtualDom` writer
     kernels are listed.
   - The implementer copies the closest existing entries in
     `compiler/src/Compiler/IR/Kernel/Visibility.elm` and records the choice in the CSV row.

## Steps

1. **Baseline, before any kernel.** Make a smoke project `test/elm-explorations/src/TestKernelSmoke.elm`
   (01 creates the project). It is a `Platform.worker`, not a test runner, that:
   - builds a small suite (`test`, `describe`, `fuzz` on Int, Float, String and List, a failing
     `Expect.equal` on a record and on a custom type, `Expect.within`);
   - calls `Test.Runner.fromTest 100 (Random.initialSeed 42)`, runs every runner, and prints
     `Test.Runner.getFailureReason` of each expectation with `Debug.log`.

   Build it natively with `eco make --optimize --debug`. It must fail only on the missing
   `Elm_Kernel_Test_runThunk`. Record any other failure under "Unverified / risks" and in a note to
   the master.
2. **Native `runThunk`.** In `elm-explorations-kernel/src/test/TestExports.cpp`:
   ```cpp
   HPtr Elm_Kernel_Test_runThunk(HPtr thunk);   // inside extern "C"
   ```
   Declare it in 01's single export header `elm-explorations-kernel/src/ExplorationsKernelExports.h`
   (01's checklist step 5: `HPtr` for everything but Int, Float and Char). `runThunk` returns a
   `Result` built by the kernel, never a bare Int or Float, so no primitive box arises
   (`ECO_FORBID_PRIMITIVE_BOXES` is 1 by default, `BoxPolicy.hpp`, REP_BOX_002): the `Ok`/`Err`
   payload is the `List Expectation` / `String`, both pointers. Its `kernelUse` entry is
   `Inspects [Result]` (it builds a `Result`; 01 checklist item 10). The call is
   `Elm_Kernel_VirtualDom_lazyThunk`'s (`VirtualDomExports.cpp:170`: `Export::encode(alloc::unit())`,
   then `eco_apply_closure(thunk, &unit, 1)`), followed by the `Ok`. Root nothing across the call: the argument is not used
   after it. Build the `Ok` after the call returns.
   - Register the module `Test` in `ECO_EXPLORATIONS_KERNEL_MODS` (01's list) and the JIT symbol
     (`KERNEL_SYM(Elm_Kernel_Test_runThunk)` in `runtime/src/codegen/RuntimeSymbols.cpp`, or the
     generated table if `plans/eco-run-jit-03-symbol-table.md` has landed by then).
   - Rerun step 1's program: the output is the expectation list, and it is compared with node's
     (`run-elm-e2e.js --record`) to measure caveats 3 and 4.
3. **Native `HtmlAsJson`.** In `elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp`, write
   `Elm_Kernel_HtmlAsJson_toJson`, `_attributeToJson`, `_eventHandler` and `_taggerFunction`, per
   Design 2 and 4.
   - Read nodes only through `VirtualDomLayout.hpp`. Include it from `elm-kernel/src/virtual-dom/`;
     01 adds that include directory.
   - Follow the header's rooting rules: every allocation can move earlier results, so keep the
     partial object in `RootedSlots` (as `json::buildObjectForm` callers do).
   - Recursion depth is the depth of the `Html` tree; an iterative walk is not needed.
4. **JVM.**
   - Add `runtime/jvm/src/eco/runtime/ElmCrash.java` (`final class ElmCrash extends Error`, no stack
     trace: override `fillInStackTrace`).
   - `Rt.crash` and `Debug.todo` check `ElmCrash.depth()` (a `ThreadLocal<int[]>` or a field on the
     eco-main thread object). Above zero they throw `ElmCrash` with the JS-like text and do not
     write to stderr. Otherwise they are unchanged.
   - Add `elm-explorations-kernel/jvm/src/eco/kernel/explorations/test/Test.java` (`runThunk`) and
     `HtmlAsJson.java`, mirroring the C++ over `html/Layout.java` and `json/JsonValue.objectForm`.
   - Add the JVM binding row in `runtime/src/codegen/jvm/JvmSymbols.cpp` `kernelBindingRules()`,
     before the `Elm_Kernel_` catch-all, as 01's W4 and checklist step 3 ask of each kernel plan:
     `{"Elm_Kernel_", "eco/kernel/explorations/test/", "", "", {"Test", "HtmlAsJson"}}`. Mirror it in
     `test/scripts/jvm-check-kernel-abi.sh` and `test/scripts/jvm-e2e/report.js`, and add the
     `// MAP:` line to `test/jvm/lowering/kernel-binding.mlir`. Only
     `test/scripts/jvm-check-kernel-table.py` (a `.py`: there is no `.sh` of that name) reads
     `JvmSymbols.cpp`; `jvm-check-kernel-abi.sh` and `report.js` hold hard-coded tables, so the row
     is added there by hand (01's W4 / step 8).
   - The `runThunk` depth lives on the eco thread (only the eco thread runs Elm code,
     JVM_SCHED_002), e.g. a static `int` in `ElmCrash` guarded by an assertion that the caller is
     `EcoMain`'s eco thread; `runThunk` increments it before the call and decrements it in `finally`.
   - **The `Debug.todo` text.** The text inside `runThunk` must reproduce what the native/JVM process
     prints, minus the process ending. Use `"TODO: " + msg`, documented in the class comment.
5. **E2E tests** (in 01's `test/elm-explorations`; plain programs that print with `Debug.log`, with
   expectations recorded from node with `run-elm-e2e.js --record` wherever JS and eco agree):
   - `TestRunThunkPassTest.elm` / `TestRunThunkFailTest.elm`: a passing test and a failing `Expect`
     on Int, String, a record and a custom type. This pins caveat 4.
   - Programs that hit `Debug.todo`, in `test/eco-elm-explorations` (not `test/elm-explorations`:
     stock Elm's text names the module and region and would be recorded as the expectation):
     - `TestRunThunkTodoNativeTest.elm`: `-- EXIT: 1` (the exit directive of `ElmE2ETestBase.hpp`,
       `run-js-e2e.js` and `jvm-e2e/directives.js`) and a CHECK on the `Debug.todo: <msg>` stderr
       line; `-- SKIP-JVM:` and `-- SKIP-JS:` with the reason "native ends the process by design (D8)".
     - `TestRunThunkTodoCaughtTest.elm`: prints only whether the failure reason starts with
       `This test failed because it threw an exception`, so the JVM and JS share one CHECK line. It
       carries `-- XFAIL-NATIVE:` with the reason "native ends the process by design (D8); the JVM
       (M1) and JS catch". The native harnesses then expect the run to fail (the `Debug.todo` exit 1
       misses the CHECK line; an XPASS is an error, `ElmE2ETestBase.hpp`), while `run-js-e2e.js` and
       `jvm-e2e/directives.js` ignore the directive and run it normally. **Not `-- JS-ONLY:`**: that
       skips the JVM too (`jvm-e2e/directives.js`, `selftest.js` "JS-ONLY skips"), so M1's path would
       never be tested.
     - `TestRunThunkStackOverflowTest.elm`, marked the same way (`-- XFAIL-NATIVE:`): unbounded
       recursion inside a test gives the "threw an exception" failure on the JVM and JS; natively
       it dies of SIGSEGV, which the harness counts as the expected failure.
   - `TestHtmlQueryTest.elm`, `TestHtmlEventTest.elm`, `TestHtmlSelectorTest.elm`, recorded from
     node. They cover: text, element with attributes, styles, properties (`value`, `checked`),
     `class` merging, namespaced attributes (an `svg` node), events with `Html.Events.on`/`onClick`/
     `onInput`, `Html.map`, `Html.Lazy.lazy`, `Html.Keyed.node`, and `Html.Attributes.map` on an
     event (or the divergence test of Design 4).
   - `TestFuzzSmokeTest.elm` (step 1's fuzzers). It prints only shapes (counts, pass/fail), not
     values, so it is backend-independent. A copy that prints values is `eco-divergence` under
     M2.
6. **Bookkeeping.**
   - Set the five CSV rows of `design_docs/elm_kernel_functions.csv` to `C++ Export = yes`, with
     their visibility and evidence.
   - Add the `kernelUse` entries in `Visibility.elm` (Design 5).
   - Add the rows to `kernel-license-audit.csv`. The C++ is new code that reads the JS only for
     its shape: note "behaviour from Test.js/HtmlAsJson.js (BSD-3, elm-explorations)".
7. **`Terminal/Init.elm`.** Set `testDefaults` to
   `Dict.singleton Pkg.test (Con.untilNextMajor (V.Version 2 0 0))`, i.e. `2.0.0 <= v < 3.0.0`, the
   range elm-test-rs requires (`check_compatible_testlib` in `elm-test-rs/src/deps.rs`).
   - `Compiler/Elm/Package.elm` does not name `elm-explorations/test` today. Add
     `test : Name`, `test = toName elmExplorations "test"`, beside `webgl` and `linearAlgebra`, with
     its doc comment and export.
   - `Con.untilNextMajor` exists in `Compiler/Elm/Constraint.elm`, and `V.Version` is
     `Version Int Int Int`.
   - Rewrite the doc comment, and update `compiler/tests/Terminal/` if a test pins `testDefaults`.

## Contract with 07 (markdown)

07's M8: natively and on the JVM a markdown node is an ordinary `Element "div"` with children, and
only JS has a custom node. So `toJson` needs no custom-node case, and `Test.Html` sees the rendered
markdown on native and the JVM but only the widget on JS. Any `Test.Html` test over markdown is
therefore an `eco-divergence` test (07 owns it). This plan emits no `"$":3` node.

## Tests

- The E2E files of step 5, on native (JIT E2E and AOT), on the JVM (manifest), and on JS
  (`run-js-e2e.js` `projectSpecs`, registered by 01).
- A unit test `test/kernel/HtmlAsJsonKernelTest.cpp` (in the style of the existing kernel unit
  tests): builds nodes through the `Elm_Kernel_VirtualDom_*` exports, calls `toJson`, and checks the
  object with `Elm_Kernel_Json_*` readers. It forces a minor GC in the middle of a large tree
  (10,000 kids), as the rooting rules require.

## Gates

- `cmake --build build --target check` with `TEST_FILTER=elm-explorations` and output in
  `/tmp/test_output.txt` (run once).
- `check-jvm` filtered to the same suite.
- `run-js-e2e` with `TEST_FILTER=elm-explorations`.
- `elm-tests`, filtered to `Terminal`, for step 7.
- The full gate is the series' end gate, on the user's go.

## Corrections to the outline

- D8 and A3.1 assume the JVM throws a catchable exception on `Debug.todo`/`eco_crash`. It halts;
  M1 adds `ElmCrash` (Design 3, step 4).
- D13 (same fuzz inputs as elm-test-rs) holds on `--target js` only (M2).
- A3.2 says the JVM reads "`elm-kernel/jvm/.../html`" classes. The node classes are not there:
  `html/` holds `Layout.java` (constants), `HtmlWriter`, `JsonRead` and `Xss`, and nodes are
  generic `Shapes.custom` objects built by `elm-kernel/jvm/src/eco/kernel/elm/VirtualDom.java`.
- `eventHandler` and `taggerFunction` only unwrap the dev-mode `Json.Decode.value` wrapper in JS.
  On eco they are the identity.
- Natively there are no thunk nodes (`lazy` is eager), so `toJson` never forces anything.

## Unverified / risks

- Caveat 4 (`Test.Internal.toString` printing) and caveat 3 (Bitwise effects beyond differing
  values) are found out by step 1/2, not before.
- **Native `Json.Decode` on non-JSON values.** Handlers sit only under `a0` (an object) and taggers
  under `j` (`decodeTagger` reads it with `Json.Decode.value`). `decodeOthers` reads the top-level
  fact keys, whose values are properties (already `Json.Value`s natively) or the `a*` objects, so it
  never meets a raw Elm value. What must work is `Json.Decode.dict Json.Decode.value` over `a0` and
  `field "j" value` returning a non-JSON member unchanged (`JsonValue.hpp` `Kind::Other`). Step 5's
  event tests exercise it.
- **JS needs dev mode.** `HtmlAsJson.js` `eventHandler`/`taggerFunction` unwrap the dev-mode
  `Json.Decode.value` wrapper (`.a`). Under `--optimize` JS `_Json_wrap` is the identity, and
  `event.a` would be the handler's decoder, not the handler. elm-test-rs compiles in dev mode; so
  must 12's `--target js`.
- Composing `Html.Attributes.map` taggers in C++ (Design 4) may need a way to make an Elm closure
  from C++ that is not known to exist. The fallback is a divergence test.
- The `ElmCrash` path unwinds Java frames of kernels that called back into Elm, e.g. `List.map`'s
  kernel calling a closure that crashes. Such kernels must not leave thread-local state half-set.
  `DebugOutput`'s capture buffer is the known case: `runThunk` restores it in `finally`.
- elm-explorations/test 2.2.0 vs 2.2.1 kernel identity is assumed.

## Review (2026-12-16)

Adversarial review against the tree, elm-explorations/test 2.2.1 and the master rulings.

**Changed:**
- The two "PROBLEM FOR THE MASTER" notes are replaced by the rulings M1 (JVM `ElmCrash`, only
  inside `runThunk`, also catching `StackOverflowError`) and M2 (identical fuzz inputs on
  `--target js` only). Every later reference now names the ruling.
- Step 2: the export signature was `uint64_t ... (uint64_t)`; 01's checklist (step 5) and
  `VirtualDomExports.cpp` use `HPtr`. Fixed.
- Step 4: `test/scripts/jvm-check-kernel-table.sh` does not exist (it is `.py`); the row must also
  be mirrored in `jvm-check-kernel-abi.sh`, `jvm-e2e/report.js` and `kernel-binding.mlir`, as 01's
  checklist step 3 says; only the `.py` reads `JvmSymbols.cpp`, the other two are hand-edited
  tables. Fixed. Where the depth counter lives is now stated (eco thread only).
- `runThunk`'s `kernelUse` is `Inspects [Result]` (it builds a `Result`), and it creates no
  primitive box (`ECO_FORBID_PRIMITIVE_BOXES`).
- Step 5: the directive `-- EXPECT-EXIT:` does not exist; it is `-- EXIT:`. There is no
  "JVM-only" marker; the todo tests now use `-- SKIP-JVM:`/`-- SKIP-JS:` (native) and
  `-- XFAIL-NATIVE:` (JVM and JS run it, native expects failure; `-- JS-ONLY:` would also skip the
  JVM, `jvm-e2e/directives.js`), and live in `test/eco-elm-explorations`, because stock
  Elm's `Debug.todo` text (module and region) would otherwise be recorded as the expectation.
- Design 3: added why unwinding is safe (checked: JVM CAF slots have no in-progress state,
  `EcoToJvmFunction.cpp`; the only runtime `ThreadLocal`s), and the one hazard found: a caught
  `StackOverflowError` can poison class initialisation, so the worker restarts after one (10).
- Risks: the "decodeOthers meets raw Elm values" risk was wrong (handlers are nested under `a0`,
  taggers under `j`; checked against `InternalTypes.elm`); replaced by the real requirement. Added
  that JS must be built in dev mode (`HtmlAsJson.js` unwraps the dev-mode `Json.Decode.value`
  wrapper; checked against `Elm/Kernel/HtmlAsJson.js`).

**Checked and found correct:** the JSON node and facts shape (`KernelConstants.elm`,
`Constants.elm`, `InternalTypes.elm` decoders: the constants are hard-coded in Elm, not passed by
the kernel), `decodeAttribute`'s tags, the descendants count rule, the JS kernel files, the native
crash path (`eco_terminate_process` = `std::exit` on POSIX), `Init.elm` `testDefaults`,
`Con.untilNextMajor`, `V.Version`, the 07 contract (M8).

**Still unverified:** caveats 3 and 4 (found by steps 1-2); whether C++ can build the closures
Design 4 needs (fallback is a divergence test); the 2.2.0/2.2.1 kernel identity (a `diff` at step 1).


## Implementation notes (2026-12-16)

**Built.**
- `elm-explorations-kernel/src/test/TestExports.cpp`: `Elm_Kernel_Test_runThunk` applies the thunk to
  `()` (`eco_apply_closure`, as `VirtualDom.lazyThunk`) and returns `alloc::ok(result, true)`. It aborts with
  a message if handed a closure with an unboxed result kind, which a `() -> List Expectation` thunk never has.
- `elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp`: `toJson`, `attributeToJson`, `eventHandler`
  and `taggerFunction`, per Design 2 and 4. The header comment gives the JSON shape.
  - Nodes are read through `VirtualDomLayout.hpp`, and the facts are organised as `_VirtualDom_organizeFacts`
    does (`class`/`className` joined).
  - Objects are built with `Elm_Kernel_Json_emptyObject/addField/wrap`, which give JavaScript's member
    order; arrays with `json::buildArrayForm`.
  - One `RootedSlots` per conversion is used as a stack, and the recursion depth is the depth of the tree.
  - Design 4 is implemented, not the divergence-test fallback. `Html.Attributes.map` taggers are
    composed into the handler: `Json.map1 f` for `Normal`, and for the others C++ closures
    (`alloc::allocClosure` with evaluators) that rebuild the `(msg, Bool)` tuple or the
    `{ message, preventDefault, stopPropagation }` record. The message keeps its own kind
    (`callClosureK`), so these mappers box nothing.
- Declarations go in `ExplorationsKernelExports.h`. Also added: `elm_explorations_module(Test ...)` and
  `(HtmlAsJson ...)` (linked to `ElmKernel_Json`) in `elm-explorations-kernel/CMakeLists.txt`, and `Test`
  and `HtmlAsJson` in `ECO_EXPLORATIONS_KERNEL_MODS`. JIT hosts whole-archive the libraries, so there
  are no `KERNEL_SYM` rows.
- JVM (M1):
  - `runtime/jvm/src/eco/runtime/ElmCrash.java` (`extends Error`, no stack trace). The depth is a static
    `int`, asserted to be on the eco thread.
  - `Rt.crash` and `Debug.todo` throw it while `ElmCrash.active()`, with the texts `Error: <msg>` and
    `Error: TODO: <msg>`, writing nothing. Otherwise they are unchanged.
  - `elm-explorations-kernel/jvm/src/eco/kernel/explorations/test/Test.java` (`runThunk`) catches
    `ElmCrash` and `StackOverflowError` (`RangeError: Maximum call stack size exceeded`) and decrements
    the depth in `finally`. It keeps a sticky `stackOverflowCaught()` flag for 10's worker. `DebugOutput`'s
    capture restores itself in its own `finally`.
  - `HtmlAsJson.java` is a port of the C++: lists are read through `ListCursor`, objects through
    `Json.emptyObject/addField/wrap`, and the mappers are `Closure.Of1` with `SlotRow` rebuilds.
  - The binding row `{"Elm_Kernel_", "eco/kernel/explorations/test/", "", "", {"Test", "HtmlAsJson"}}`
    goes before the catch-all. It is mirrored in `jvm-check-kernel-abi.sh` and `jvm-e2e/report.js`, with a
    `// MAP:` line and a call (`HtmlAsJson.toJson`) in `test/jvm/lowering/kernel-binding.mlir`.
    `test/jvm/manifest.tsv` was regenerated.
- `Visibility.elm`:
  - `Test.runThunk` is `Inspects [Result]`.
  - `HtmlAsJson.toJson`/`attributeToJson` are `Inspects` the `Html.Dom` `Fact`/`Handler`/`Node`, `Maybe`,
    `Json.Encode.Value` and the `VirtualDom` `Attribute`/`Handler`/`Node`. The C++ builds `Handler`.
  - `eventHandler`/`taggerFunction` are `Transparent`.
  - `checkedSafe` gained `Test.Html.Internal.Inert.Node`, `Test.Runner.Runnable` and `Simplifiable`
    (Elm-only types beside the kernel imports). `check-kernel-opaque.py` now reports only 06's
    (benchmark `Operation`) and 08's (webgl `Bigger`/`Smaller`) lines.
- `design_docs/elm_kernel_functions.csv`: the five rows are now `yes`, each with its verdict, types,
  `path:line` and evidence. `design_docs/elm-divergence.md`: 4.11 and a summary row (a crash inside a test).
- Step 7:
  - `Compiler/Elm/Package.elm` gains `test` (doc and export).
  - `Terminal/Init.elm` sets `testDefaults = Dict.singleton Pkg.test (Con.untilNextMajor (V.Version 2 0 0))`,
    with a new doc comment.
  - No test in `compiler/tests/Terminal/` pins it. Stage 1 still builds with stock `elm make`.
- Tests:
  - Native unit suite `HtmlAsJsonKernel` (`test/kernel/HtmlAsJsonKernelTest.cpp`, 3 cases):
    - every node and fact shape as `Json.encode` text;
    - `attributeToJson` for each kind;
    - 10,000 kids in a 256 KB nursery, asserting at least 2 minor GCs inside `toJson` and the exact output.
  - E2E in `test/elm-explorations`, with CHECK lines recorded from stock Elm. Programs that use the shared
    `TestRunnerHelp.elm` (each runs `Test.Runner` and logs every runner's outcome; non-ASCII as `<U+XXXX>`):
    - `TestRunThunkPassTest`;
    - `TestRunThunkFailTest` (Int, String, record, custom, Maybe, tuple, within, lessThan, equalLists,
      equalDicts, equalSets, err, fail, onFail, all, todo, blank description);
    - `TestFuzzSmokeTest` (23 fuzzers, shapes only);
    - `TestHtmlQueryTest`, `TestHtmlSelectorTest`, `TestHtmlEventTest`,
      `TestHtmlEventPrimitiveMsgTest` and `TestHtmlEventMixedMsgTest`;
    - `TestRunnerSuiteTest`: the "real runner" proof, with passing, failing, fuzz, Test.Html, todo and
      skip tests; it prints the runner shape, each outcome and the totals (6, 4).
  - In `test/eco-elm-explorations`, recorded from eco's JS backend:
    - `TestRunThunkTodoNativeTest`: `-- EXIT: 1`, plus SKIP-JVM/SKIP-JS (D8);
    - `TestRunThunkTodoCaughtTest`: `Debug.todo`, and a `Tensor.sub` crash printed whole, since its text
      is the same on the JVM and in JS; XFAIL-NATIVE;
    - `TestRunThunkStackOverflowTest`: XFAIL-NATIVE.
  - Both projects' `elm.json` now list `elm/random` and `elm/virtual-dom` as direct dependencies, which
    the programs import.

**Deviations.**
- **`taggerFunction` takes two parameters natively and on the JVM.** It applies the tagger instead of
  returning it. `taggerFunction tagger = Elm.Kernel.HtmlAsJson.taggerFunction tagger` is no alias, so the
  compiler calls the kernel at the arity of the reference's type `Tagger -> (a -> msg)` (MONO_037). An
  identity kernel taking one argument crashed (`spliceArgsForSaturatedCall`). `eventHandler` is an alias
  and stays one-argument.
- **A compiler fix (caveat 4).** `TestRunThunkFailTest` aborted natively ("a boxed Int was created") in
  `Expect.equalLists`. The cause is `List.map Internal.toString`, where `Test.Internal.toString =
  Elm.Kernel.Debug.toString` is a package-level kernel alias used as a function value.
  - `TypedKernelValues` leaves home `Debug` to `TypedDebugValues`, which matched only `VarDebug`/`VarKernel`.
  - The fix: `compiler/src/Compiler/PreMono/TypedDebugValues.elm` also matches a `VarGlobal` whose
    `AliasForward.aliasMap` target is `Debug.toString`/`log`.
  - Pinned by `TestRunThunkFailTest` (it failed before the fix). In the package cache only
    elm-explorations/test has such an alias outside elm/core.
- `kernel-license-audit.csv`: no rows. Step 6 is wrong about the tree. That file records audits of
  lambda-set licenses (`KernelSetFacts`) and `KernelIntrinsics` rows only, as 01 found (its finding 5);
  these kernels get no license. The provenance ("behaviour from Test.js/HtmlAsJson.js, BSD-3-Clause") is
  in the C++ and Java file headers.
- `test/scripts/check-kernel-homes.sh` counted every `Elm_Kernel_<Home>_` token in elm-explorations-kernel/src
  as a home. HtmlAsJson's calls to `Elm_Kernel_Json_*` then read as a collision with elm/json. It now takes
  only declarations and definitions (a return type at column 0).
- The caught-crash test uses `Tensor.sub` of Boolean tensors, because eco has no `modBy 0` crash
  (`modBy 0 x = 0`, CGEN_084).
- Step 1's smoke program was a temporary file and is not kept. Its native output matched stock Elm's line
  for line once `runThunk` existed, including fuzz counterexamples (`given Just "Infinity"`, a list
  shrunk to `[0,0,0]`): shrinking hid M2's different inputs there. `TestFuzzSmokeTest` still prints
  shapes only. The "copy that prints values" for eco-divergence was not made.
- The JSON `"b"` count includes a `lazy` node's descendants (native `lazy` is eager; JavaScript does not
  count them). Nothing in elm-explorations/test reads it beyond decoding it.

**Problems found (not in the kernels; for the master).**
1. **Int/Float messages in `Test.Html.Event` abort natively.** `Test.Html.Internal.Inert.taggerFunction :
   Tagger -> (a -> msg)` is a polymorphic kernel with the boxed ABI (REP_ABI_001) and no `_Int`/`_Float`
   variants, so an Int or Float message is boxed to cross it (`eco.box` in the eta-expanded tagger
   lambda), and `ECO_FORBID_PRIMITIVE_BOXES` aborts. The JVM and JS pass.
   - Pinned by `TestHtmlEventPrimitiveMsgTest` (`-- XFAIL-NATIVE:`).
   - A fix needs a compiler decision: suffix variants for a kernel with two phantom type variables, or
     treating fabricated-type kernels specially.
   - 2026-12-17, plans/eco-0.3.0-elm-exp-issue-fixes.md F5 (user decision D2, option (c)): fixed.
     `HtmlAsJson.taggerFunction` is a coercion kernel (`Compiler.IR.Kernel.Abi.coercionKernels`,
     MONO_037's exception): `taggerFunction tagger` is no longer eta-expanded and lowers to the tagger
     itself, which the Json kernel applies at the message's own kind. The test passes natively
     (`-- XFAIL-NATIVE:` removed), on the JVM and in JS; `TestHtmlEventMsgKindsTest` adds Float, Char
     and nested kind-changing `Html.map` chains.
   - Found by F5's analysis (B4), not fixed: `Html.map` of an Int/Float/Char message over a
     `stopPropagationOn`, `preventDefaultOn` or `custom` handler fails natively and on the JVM
     (`Inert.mapHandler` reads the tuple or record at the erased layout). Recorded by the user's
     decision as a divergence, `elm-divergence.md` 4.15, and as an open defect in the series plan's
     Part 6; pinned by `TestHtmlEventMapPrimitiveHandlerTest` (`-- XFAIL-NATIVE:`, `-- SKIP-JVM:`).
2. **Mixed message types get the wrong tagger specialisation, natively and on the JVM.**
   - `Inert.taggedEventDecoder` calls `mapHandler (taggerFunction tagger) (eventDecoder handler)`, whose
     argument type is free. In a program that has both a custom-type message and an Int message under
     `Html.map`, eco gives the custom-message site the tagger lambda specialised with an Int parameter.
     Natively, `spliceArgsForSaturatedCall` asserts ("cannot un-box null/embedded HPointer"); on the
     JVM there is a `ClassCastException` (NullCons -> Long).
   - Each message type alone works.
   - Pinned by `TestHtmlEventMixedMsgTest`, with `-- XFAIL-NATIVE:` and `-- SKIP-JVM:` (the JVM runner
     has no XFAIL directive). JS passes.
   - Likely the monomorphizer's choice for an unconstrained type variable (cf. the shared-lambda-id
     class of bugs); not investigated further.
   - 2026-12-17, plans/eco-0.3.0-elm-exp-issue-fixes.md F4: the cause was the solver engine's
     run-global super table, which kept `taggerFunction`'s and `eventDecoder`'s own type variables
     as `number` after the Int use instantiated them; fixed there. The test passes on the JVM
     (`-- SKIP-JVM:` removed) and in JS; natively it stays `-- XFAIL-NATIVE:` for problem 1 (F5).
   - 2026-12-17, F5: passes natively too (`-- XFAIL-NATIVE:` removed).
3. Native `runThunk` cannot catch (D8), as planned: `Debug.todo`, crashes and stack overflows inside a
   test end the process. This is recorded in `elm-divergence.md` 4.11.

**Gate results (this container, 2026-12-16).**
- Native, `TEST_FILTER=elm-explorations cmake --build build --target check` (`/tmp/t05/check-expl.txt`):
  36/36 passed. Three are expected failures: TestHtmlEventPrimitiveMsgTest, TestRunThunkStackOverflowTest
  and TestRunThunkTodoCaughtTest.
  - TestHtmlEventMixedMsgTest was added after that run. Its native run is an expected failure.
  - `--filter HtmlAsJsonKernel`: 3/3.
- AOT (`eco-boot-native`) of `TestRunnerSuiteTest`: output identical to its 14 CHECK lines.
- JVM:
  - `run-jvm-e2e.js --suite elm-explorations,eco-elm-explorations`: 35/35, with 1 skip
    (TestRunThunkTodoNativeTest). After the split, `--filter TestHtmlEvent`: 2/2, with 1 skip (Mixed).
  - `--suite eco-divergence --filter DebugTodo,Crash`: 3/3, so the process still ends outside `runThunk`.
  - `check-jvm`: 69 self-test classes with 0 failures, `jvm-lowering-test` 45/45 (kernel-binding
    included), fixtures 243/243.
  - `jvm-check-kernel-table.py` OK. `jvm-check-kernel-abi.sh`: 77/77 pairs, 21 twin rows.
- JS:
  - `run-js-e2e.js` (dev mode): elm-explorations 16/16; eco-elm-explorations 16/16 with 4 skips (3
    Tensor, TodoNative). After the split, TestHtmlEvent* 3/3.
  - `run-elm-e2e.js --project elm-explorations` (stock Elm): 16/16, plus the Mixed test when recorded.
- `elm-tests` (once): 918 + 22,674 passed, 0 failed.
- Guards:
  - `check-kernel-abi-bool`, `check-kernel-c-symbols`, `check-kernel-homes` (after the fix),
    `check-kernel-license-manifest`, `check-root-bounded`, `check-scanner-names`: OK.
  - `explorations-kernel-inventory.py --build build --allow-missing`: test 5/5 native, 5/5 JVM, 5 CSV
    rows agree.

**Unverified.** Windows and macOS builds. Not run: the full gate, `build-validate`, `full-jvm` and
`bootstrap`. Also untested is 10's worker restart after a caught `StackOverflowError`, since 10 does not
exist yet.

