---
status: done
updated: 2026-12-30
---

# Memory passes: list fusion, updates in place, an object stack and scopes

Written after the work was done, as a record from which it can be built again if this branch cannot be merged. It describes the code as it is, not how it was found. In the study that led here the combination was called `tokd-rec-heaplesso-markunp-lists`.

## What it does

Four passes in the back end make a program allocate less in the garbage-collected heap. No Elm source changes, and no dialect op is added.

| Pass | `ECO_MEMORY_PASSES` name | Name in the study | What it does |
|---|---|---|---|
| `EcoListFusion` | `lists` | `lists` | `List.sum (List.map f xs)` makes no list in the middle |
| `EcoOwnerTokens` | `tokens` | `tokd` + `rec` | `Array.set`, `Array.push` and `Dict.insert` write in place when nothing else refers to the value |
| `EcoScopes` | `scopes` | `markunp` | What a call or loop iteration allocated is freed at once if only plain values come out |
| `EcoStackObjects` | `stack` | `heaplesso` | Objects that do not outlive a stretch of code go on a second stack |

Results against the same compiler without the passes (one run each, quiet machine):

| | Benchmarks (230), before | after | Self-compile, before | after |
|---|---|---|---|---|
| Time | 1.000 (geometric mean) | 0.838 | 78.4 s | 77.9 s |
| CPU | 78.4 s | 67.2 s | 112.3 s | 111.1 s |
| Minor collections | 2,141 / 3.89 s | 937 / 2.51 s | 2,416 / 3.67 s | 1,970 / 3.46 s |
| Garbage | 127.8 GB | 52.9 GB | 198.7 GB | 159.6 GB |
| Promoted | 3,600 MB | 3,070 MB | 7,933 MB | 7,881 MB |

Earlier runs of nearly the same build gave 0.85 to 0.86 on the benchmarks. The self-compile's time does not change beyond noise, because collection is only about 4 s of it. Some benchmarks get slower: `dc-sortwith` and `adler32` by 40 to 50% in every run.

**Limits.** One mutator thread only (HEAP_007), because all the state is global. Only for a whole program compiled ahead of time to an executable: not the JIT, `eco run`, code compiled in parts, shared libraries or Node addons. Not tested on Windows or macOS.

## Where the passes run

`EcoPipelineOptions` gets a member `MemoryPasses memory { lists, tokens, stack, scopes, report }`, all false by default. `MemoryPasses::forExecutable()` turns all four on, or what `ECO_MEMORY_PASSES` says (`0`, or a comma list). `ECO_MEMORY_REPORT=1` makes each pass print one line of counts.

It is set in two places:
- `EcoNativeDriver.cpp`, `runPipeline`, when `capClosedWorld` is set.
- `eco-boot.cpp`, `capPipelineOptions`, only when `capRoots` contains `main` and nothing but `main` and `__eco_init_globals`. Any other kept function has callers that the passes do not see. Stage 9's object qualifies.

Order in `EcoPipeline.cpp`:

```
JoinpointNormalization, EcoControlFlowToSCF, EcoListTemplate
  EcoListFusion            lists     while list ops still name their callbacks
  EcoOwnerTokens           tokens    after fusion: no write may fall between a list's maker and its consumer
EcoSpanTemplate(shortFoldr = lists)
  EcoScopes                scopes    needs to see all the loops
EcoFoldProject             (the M4 slot)
  EcoStackObjects          stack     after every pass that adds or moves a use of an object
EcoMarkGCLeafCalls, EcoGCPrepare, SpanToLLVM, EcoToLLVM
  EcoStackObjectsLower     stack     expands the markers
EcoListCursor, EcoTailConversions, ...
back end:  expandScopes, after expandInlineAllocsDyn and before RS4GC
```

`buildPartEarlyPipeline` with `part = true` must ignore `memory`.

## Step 0: two older bugs to fix first

Neither comes from this work, but the passes make both easier to hit. If master has them fixed, skip this step.

1. **Relocates sunk past a later statepoint.** O2 runs after RS4GC, and InstCombine may sink a `gc.relocate` to its use. Instruction selection makes it a load of a spill slot that a later statepoint may have reused. `raiseRelocates(Module &)`, called first in `emitObjectTo` (`EcoBackend.cpp`), moves each relocate whose statepoint is not the last one before it in its block back to just after its statepoint. That is always legal, since the token is its only operand that is not a constant.
2. **`eco_string_flat` loses its rope.** `finishAsciiOut` can collect too, so the `StackRootGuard` for the rope must last until after it, not only around `allocAsciiOut` (`RuntimeExports.cpp`).

## Step 1: `EcoListFusion`

**Input.** Each specialization of a core List function is a function that holds one `eco.list.*` template op: a *wrapper*. So a maker and its consumer meet as two calls in their caller. `templateAt(op)` gives the template op that `op` is, or that the wrapper it calls holds.

**When a pair is joined.** All of these must hold:
- The list has one use.
- The use is in the maker's block, or below it through `scf.if` or `scf.index_switch` only (`reaches`). Never inside a loop: the maker's work would be repeated.
- Every callback still sees its elements in the order of SPAN_014 (`keepsOrder`).

**`keepsOrder(maker, consumer)`.** SPAN_014 says that every callback runs first to last, except in a fold, which keeps its own order.

| Maker | Consumers that may be joined |
|---|---|
| `reverse` | `foldl`, `foldr` (each turned round), `reverse`, `length`, `append` |
| `map` | `foldl`, `reverse`, `length`, `any`, `all`; `map`, `map2`, `map3`, `indexedMap`, `filterMap`, which keep their form |
| `filter`, `filterMap` | `foldl`, `reverse`, `length`, `any`, `all` |

Not joined: `map` or `filter` before `append`, `concat` or `foldr`, and `filter` before `map`. As a fold each would have to be built from the end, so the maker's callback would run last to first. The first version did this. It shows only in `Debug.log`, but it is wrong. Leaving these pairs out costs 11 of 371 joins in the benchmarks and 239 of 2,747 in the compiler.

**How.** Both wrapper bodies are copied to the consumer's place. The two callbacks become one new private function, `<caller>$fused<n>`, whose captures are the maker's followed by the consumer's. The consumer is described as a fold (`Fold { left, init, acc, env, step }`). `eco.list.filter_map`'s two regions are cloned with the constants that they use from outside.

**Short lists.** A maker may also be a list written out, or a call of a small pure function (at most 40 ops) that only builds one of at most 4 elements, perhaps in branches. The consumer is then unrolled over the elements. For `map`, `filter` and `filterMap` emit *all* the calls first, first to last, and only then the cells, from the last.

**Short `foldr`.** `EcoSpanTemplate` takes a flag `shortFoldr`. With it, `foldr` counts up to 4 elements ahead, and with fewer than 4 holds them in SSA values, so it makes no temporary list. Longer lists take the old path (`foldrLong`).

## Step 2: owner tokens (HEAP_110)

### Runtime: `allocator/OwnerTokens.cpp`

A *token* is a nonzero number in bits 0 to 13 of `header.refcount`. Bit 14 is `kHashSlotFlag` and is left alone. The root of an array or dictionary, and each node that only this root reaches, carry the same token. A node may be written if both hold:
- It has survived no collection: its address is in `[NurserySpace::freshBase(), bump pointer)`. `freshBase()` is new and returns `survivor_end_`, which `initializeFromConfig` must now set as well. No older object can refer to such a node and no collector has seen it, so HEAP_005 and HEAP_SNAPSHOT_001 stay true.
- It has the token of its root.

Anything else is copied, and the copy gets the token.

- **`eco_token_share(v)`** clears the token of a root. In constant time, everything below it is shared again.
- **Numbers run out (`rec`).** They are given in turn from 1. At `0x3FFF` they start again, and `valid_from` moves to the bump pointer: every object below it counts as having no token. Each collection resets both (`Tokens::sync`, by `scopes::minor_epoch`).
- **Room first.** Each operation makes sure of its nursery room before it reads a token: 4 KiB for arrays, 32 KiB for dictionaries. After that nothing in it may collect. The 32 KiB is over the bound in `ensureNursery`, hence the new `ThreadLocalHeap::ensureNurseryRoom`.
- **Array wrappers** (`SubTree`, `Leaf`) are never written. A new one is made when the node inside is copied.
- **Dictionaries** follow elm/core's `insertHelp` and `balance` exactly, but make each node writable first and then change it. `RBEmpty`, `Red` and `Black` are null-cons words. A new node gets the reserved constructor number `0xFFFF`.
- **Every write in place** calls `scopes::noteWrite` first (step 3).

The functions are `eco_token_array_set_{v,i,f,c}`, `eco_token_array_push_{v,i,f,c}` and `eco_token_dict_insert_{v,i,c}{v,i,f,c}`, where the letters are the kinds of the key and value or element: boxed, Int, Float, Char. Float keys are not supported, and the pass leaves such dictionaries alone.

### Compiler: `EcoOwnerTokens`

It replaces calls of the specializations of `Array.set`, `Array.push` and `Dict.insert`, known by name (`Array_set_$_<digits>`), and calls `eco_token_share` wherever a second reference may arise. Nothing is done when a reference ends.

1. **Tracked values** are results of updates, and what they reach through block arguments, region results, known calls and returns. A value read out of a heap object is not tracked: whatever is stored loses its token first, so that value has none.
2. **Classes.** Values that are moved into one another (a loop's argument, start value and yields) form a class. It is owned if one of its values is consumed or is made by a call. Otherwise it is borrowed.
3. **Uses** are `Consume` (updated, returned, passed to an owned parameter), `Borrow`, `Escape` (stored, passed to unknown code) or `Interior` (a pointer is read out of it).
4. **Sharing.** Share an owned value before an `Escape`, an `Interior` use, or a `Consume` that is not the last use on its path. Share a borrowed one before an `Escape` or `Interior` use.
5. **Special cases:**
   - Folds count as calls. A tracked accumulator makes the fold's function own its last parameter.
   - elm/core's readers (`Array.get`, `Dict.foldl` and so on, by name) only borrow their last argument.
   - The return of a top-level constant's thunk (`eco.caf_memo`) is an escape, because the memo keeps a reference.
   - A function that closures refer to gets a wrapper, `<name>$shared`, which shares its tracked results.
6. **Tidying first.** Projections out of `eco.make.tuple*` are forwarded, and a loop variable that is dead on exit yields Empty there. Otherwise a value would seem to be used twice.

## Step 3: scopes (HEAP_112)

### Runtime: `allocator/Scopes.{hpp,cpp}`

At its end, a scope sets the nursery's bump pointer back to where it was at its start. The state is `eco_scope_state { begin, written, breaks }`. Nothing is set back if:
- `breaks` has changed, or
- an object older than the scope was written in place (`written < begin`).

These hooks keep the state right. Each is needed:

| Hook | Called from |
|---|---|
| `noteNurseryMoved()` | the start of each minor collection, and `NurserySpace::initializeFromConfig` |
| `noteKept()` | `eco_string_flat`, when it puts a string in its cache |
| `eco_scope_constant()` | the entry of each top-level constant's thunk (the pass adds the call) |
| `noteWrite(p)` | each write in place of step 2 |
| `noteOutsideObject()` | the allocation of a large object outside the nursery |

`eco_scope_end_slow` also replaces, in the objects still on the object stack, references into the freed range by an embedded constant. Some of those objects may be dead and still be scanned. `Scheduler::drain` asserts that no scope is open.

### Compiler: `EcoScopes`, and `expandScopes` in `EcoBackend.cpp`

A **call** gets a scope if all of these hold:
- Its callee may allocate without bound (`amountOf` gives None, Bounded or Unbounded).
- Each result is a number, or an embedded constant on every path.
- The callee reaches no kernel function with effects (`kernelIsPure` is a list of allowed prefixes).
- The callee leaves nothing on a scratch stack, and is not in the caller's own cycle of calls.

An iteration of an **`scf.while`** gets one if what it passes on was there before the iteration or is an embedded constant, and its body writes to no builder or span that it did not make itself.

**Recursive callers.** A scope keeps five words across the call. In a recursive function they enlarged every frame, from 32 to 80 bytes in one test, and cut the depth it could reach by 2.5 times. So if the caller is in a cycle, the scoped call moves to a function of its own, `<caller>$scope<n>`, and `expandScopes` marks that `noinline`.

**Expansion.** Until `expandScopes`, begin and end are ordinary calls that may collect, so no capacity check or allocation group spans one. Do not mark them `eco.gc_leaf`. `expandScopes` makes them loads and stores, and calls `eco_scope_end_slow` only if the bump pointer moved. This is the `np` of `markunp`: calling the runtime for scopes with nothing to free made some programs 1.6 to 2.7 times slower. The bump pointer is held as an `i64`, so that RS4GC does not take it for a reference.

## Step 4: the object stack (HEAP_111)

The design follows "Heapless Functional Programming" (`design_docs/heapless/`), without its fourth part, which puts the object a loop passes along on the stack. That part made some loops 2 to 3 times slower.

### Runtime: `allocator/ObjectStack.{hpp,cpp}`

- One reservation of 16 GiB below `HPOINTER_ADDRESS_LIMIT`, with a 64 KiB guard at its end. Compiled code never tests for the end; the pass places no object over 4,096 bytes.
- Objects have their heap layout, so nothing that reads them changes. `isInHeap` is false for them.
- The scanner `object-stack` reports their child slots as roots. A minor collection skips 16 KiB chunks that held nothing young when last scanned. The first object of a chunk is marked by a header word that no new object has (`color` and `age` both 3). **This needs every word of a new object to be written before the next collection**, so a closure's unused slots must be zeroed (`EcoToLLVMClosures.cpp`).
- A walk over all roots for a mark must skip nothing: `ObjectStack::ScanAll` in `ThreadLocalHeap.cpp`.
- Three places must accept such addresses: the assertion in `Allocator::wrapCheck`, the `ECO_HEAP_VALIDATE` check in `NurserySpace.cpp`, and `toPtr` in `ExportHelpers.hpp` for words with tag bits set.

### Compiler: `EcoStackObjects`

The analysis follows *items* `(value, path)`, where a path is a sequence of at most 4 fields, captures, list heads or tails. Deeper paths become `kAny`. **Any op that `follow` does not know is an escape.** The facts are nodes of a graph, computed on demand from "nothing escapes" down to the greatest solution:

- `Param(f, i, path)`: what `f` does with an object in its argument.
- `Site(op)`: whether the object may be on the stack.
- `Call(op, k, path)`: whether the caller keeps what comes back in result `k`.
- `Ret(f, k, path)`: whether every caller of `f` does. It is false for a function that is public, addressed or `eco.caf_memo`.

What qualifies:
1. An object stored in, or captured by, an object that is on the stack itself.
2. An object returned to a caller that keeps it. The callee leaves it on the stack. If only some callers qualify, the callee is cloned as `<name>$stack`: at most 5,000 clones, 400 ops each, 6 rounds. A recursion is not unrolled by cloning.
3. A list built in a loop, if the loop only ever makes it longer (`grows`, `keepsAll`). Otherwise dead cells would pile up.

**Segments.** Each object has a run of ops in one block from its allocation to its last use. Segments that overlap are merged, so that they nest. The stack pointer is saved before each and restored after it. A segment around something that is left to the caller cannot be freed early, so it is dropped; in a loop its objects would pile up, so they are banned and the analysis runs again.

**Lowering.** Allocations are marked `eco.on_stack`. `EcoGCPrepare` leaves them out of its groups. `emitObjectAlloc` (`EcoToLLVMInternal.h`) replaces `emitInlineAllocWithHeader` at every construct site and emits the marker `__eco_object_stack_alloc`. `EcoStackObjectsLower` turns the markers into loads and stores of `eco_object_stack.ptr`. `main` first calls `eco_object_stack_init`.

**Always declare `__eco_object_stack_save` when an object was placed**, even if no segment uses it. `EcoToLLVM` freezes its declarations and goes by this one. Without it, a program whose only stack objects are in functions that nothing calls stops the back end (52 tests).

## Order of work

1. Step 0, on its own.
2. `MemoryPasses`, the two environment variables and the four empty passes, all off.
3. Scopes' runtime half before tokens: tokens call `noteWrite` and use `minor_epoch`.
4. `lists`, then `tokens`, then `stack`, then `scopes`. After each, use `ECO_MEMORY_PASSES=<name>` to test it alone.
5. Compare the counts below, then turn all four on.

Counts from `ECO_MEMORY_REPORT=1`, as a check on a new implementation. They will differ somewhat with another front end:

| | Benchmarks | Compiler |
|---|---|---|
| lists: joined | 360 | 2,508 |
| tokens: updates / shares | 116 / 514 | 1,319 / 4,651 |
| scopes: calls (outlined) / loops / constants | 497 (0) / 19 / 246 | 1,026 (155) / 41 / 1,686 |
| stack: placed / clones | 6,350 / 1,415 | 48,470 / 5,000 |

## Testing

The benchmarks and the self-compile are not enough: they missed three bugs that the gates found (order of callbacks, the undeclared marker, frame size).

- **Gate B (`run-aot-e2e`) matters most.** The JIT suite of `check` and `full` never runs these passes. It needs about 22 GB of disk.
- `run-eco-run-tests` compares recursion depth between a native executable and `eco run`.
- The bootstrap, with its fixed points, and a cold self-compile whose output must be identical.
- The benchmarks also with a 1 MB nursery, which collects far more often.
- New test: `test/elm/src/ListFusedCallbackOrderTest.elm`, each kind of joined pair with one logging callback.

Files that the gates require to change with this work:
- `design_docs/invariants.csv` (HEAP_110 to HEAP_112) and `docs/options.md`.
- `EcoRunCacheEnv.def`: `ECO_MEMORY_REPORT` as BYPASS.
- `test/jvm/manifest.tsv`, regenerated with `jvm_corpus.py manifest`.
- The kernel licence audit, for `ExportHelpers.hpp` and `Scheduler.cpp`.
- `test/tla/`: an audit entry in `M1-snapshot-mark/AUDIT.md`, the pin and the census of `externalRoots`. No model changes: the new scanner is one more external root.

Known failures that are not from this work: `LocalMutualRecursionUnboundTest`, `LocalMutualRecursionWrongFunctionTest`, `TestHtmlEventMapPrimitiveHandlerTest`.

## Merging with the incremental compilation work

The likely conflicts are `EcoPipeline.{h,cpp}`, `EcoNativeDriver.cpp`, `eco-boot.cpp` and `EcoBackend.cpp`. The nine new files should move over as they are.

All four passes need the whole program in one module. `EcoOwnerTokens`, `EcoScopes` and `EcoStackObjects` read facts across calls, and `EcoStackObjects` also clones across them. So an executable that is compiled in parts, or from cached machine code, must leave them off, all or none:
- `tokens` in only part of a program is wrong, not just slower: code without the pass does not share a value before it keeps a second reference.
- `stack` needs to see every caller of a function that leaves objects on the stack.

`EcoListFusion` alone looks only at wrappers and could work per part, if their bodies are present.

## What was tried and left out

- **Reference counts instead of tokens:** 16 to 21% slower on the self-compile.
- **Tokens kept in the fields of records** (`fieldsd`): faster benchmarks, but 13 to 29% slower on the self-compile.
- **Reusing dead cells for new objects of the same size, and copying a small result out of a scope:** slower on both.
- **An arena for each update of the Elm architecture:** correct, but no faster with the normal nursery.
- **Other nursery sizes:** already well tuned.
