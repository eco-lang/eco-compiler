# JVM runtime state holders (phase 4, sub-plan 08)

Runtime state that may hold an Int, Float or Char keeps it raw with its kind, as natively ("Runtime
state that may hold a primitive … is a word plus a kind", `design_docs/theory/value-representation.md`;
HEAP_046, PLAT_MSG_001). On the JVM that is a `long` (an Int, a Float's raw bits, a Char's code point)
beside a kind (`Shapes.KIND_*`) and an `Object` for every other value. Nothing below boxes; the census
(`jvm/tools/boxcensus`) and the `-- BOXES:` tests measure it.

Kinds are learnt from values, never from a closure by reflection (master's ruling): a kernel calls the
typed entry of the kinds it holds (G8), and a closure's *result* kind is `Closure.resultKind` (native's
closure result kind), which the platform needs for taggers.

| Holder | JVM representation | Native counterpart |
|---|---|---|
| A value in flight (message, model, port payload, MVar content) | `eco.kernel.platform.KSlot`: mutable `kind`, `ref`, `bits`; `applyTo(f)` calls `call_J_O`/`call_D_O`/`call_C_O`/`call1` by the value's kind, `applyTo2(f, w)` the `XY_O` entry of both kinds, `mapBy(f)` the entry `call_<arg>_<f.resultKind>` and stores the result back | `KSlot` (`runtime/src/platform/ClosureCall.hpp`), `callClosureK` |
| Task payload (`Succeed`/`Fail`) | `Task.kind` + `Task.bits` (primitive) or `Task.ref`; `Scheduler.succeed_Int/_Float/_Char`, `fail_*` build it raw; `Task.succeed(Object)` normalises a Long/Double/ElmChar to its kind; the scheduler applies the next `andThen`/`onError` callback by the result's kind (`Task.applyResult`: four call sites in `EventLoop.run`, each monomorphic in the entry it calls); `Task.value()` boxes for consumers whose contract is an Object (manager states, self-tests) | a Task keeps the kind of its value field (HEAP_089, `allocTask`) |
| Kernel continuations that receive a task result (Task manager's `sendToApp`, `Cmd.map`'s `succeed (tagger v)`, Http's success handler) | `TaskManager.SlotCallback`: overrides `call1`, `call_J_O`, `call_D_O`, `call_C_O` and hands a `KSlot` on | `setClosureParamKind` on the runtime-built continuation |
| The model | `Effects.model`, a `KSlot`: read from slot 0 of the `(model, cmd)` pair by its kind (`setFrom`), passed to `subscriptions` by `applyTo` and to `update` by `msg.applyTo2(update, model)` | `modelStorage_` + `modelKind_` (HEAP_045) |
| Messages | `Router.sendToApp(KSlot)`, `Effects.deliverToApp(KSlot)`; taggers applied by `KSlot.mapBy`; tagger chains (`Cmd.map`/`Sub.map`, port `subMap`, Time `subMap`, io managers) are `KSlot.compose` / `Effects.TaggerChain`, closures implementing `KSlot.SlotFn` that map a slot in place, each tagger in its own kinds | `sendToApp(router, KSlot)`, `composeTaggers` (PLAT_MSG_001) |
| Flags | `Flags.makeSlot`: a top-level Int/Float/Char flag raw; composite flags built through `SlotRow` (records, tuples, constructors, `Just`, Dict nodes with keys sorted in their kinds) and typed `cons` | `makeFlags` into a slot (plans/primitive-boxing-elimination.md step 5) |
| Port payloads | an outgoing leaf of a primitive (`Platform.leaf_Int/_Float/_Char`) is `CustomOJ/OD/OC` with the payload raw; the gatherer hands it to the port manager as a `KSlot`; a listener gets it through `PortListener.onInt/onFloat/onChar` (defaults box for `onValue`, the boxed host contract); incoming `Ports.sendInt/sendFloat/sendChar` queue a `KSlot`; `PortJson` parses numbers as `JNum` (no `Long`/`Double`), builds composites through `SlotRow` and writes typed slots straight to JSON | port values (PORT_008): a host reads and builds values in their kinds |
| MVar contents and parked putters | `MVar.Slot.value` and `Waiter.pending` are `KSlot`s; readers and takers are resumed with `KSlot.succeed()`, a Task of the value's kind; ids by `Task.succeedJ` | the MVar table holds raw values with their kind (HEAP_046) |
| Stream queues | `PendingWrite.value`, `readQ` and a custom transform's state are `KSlot`s; reads complete with a Task of that kind; custom actions through `applyTo2`, mapped sources through `mapBy` | stream queues raw with their kind (HEAP_046) |
| Kernel-built aggregates of run-time kinds | `eco.runtime.SlotRow` + `Shapes.record/custom/tuple(SlotRow)`: the layout's typed constructor (registered class, else the fixed small class) adapted once per layout to `(tag, Object[], long[])`; the boxed factory only for a layout no class exists for | HEAP_046: kernel-built aggregates match the static layout |
| Hashed (`Hash.Hashed` wrapper) | `Hashed` fields `hash`, `kind`, `ref`, `bits`; `FNV.hashed_Int/_Float/_Char` store the value raw (a boxed Long/Double/ElmChar is normalised); equality by hash, kind, value; the twins `FNV.value$O_J/D/C` read it raw; the boxed root `FNV.value` boxes only for a primitive (its ABI) | ElmHashed: the value field's slot kind in `header.unboxed` (HEAP_089) |
| Dynamic | constructor `0xFFFA` with slot 1 in the payload's kind (`Shapes.customJJ/JD/JC`, `customJO` for a boxed payload); `dynamic.Walker.Slot` is (ref, type, kind, bits); `AutoDecode` keeps parallel ref/bits/kind stacks and builds through `SlotRow` | HEAP_092 |
| Printing a raw value | `Printer.toStringTypedSlotRaw(kind, bits, typeId)`, `dbgTextRaw`; typed list heads, shape fields and Dict entries are read by kind | `print_typed_value` / `print_unboxable_slot` |
| A 3+-argument callback's arguments (Json `map3..map8`) | read by kind, boxed only in `eco.runtime.ApplyArgs.boxJ/D/C` (census K3, allow-listed) | no counterpart: native has typed entries of any arity |
| List keys of `List.sortBy` | the key kind is the callback's `resultKind`; keys in a `long[]`/`double[]`/`int[]` | `kernelSortBy` with the callback's result kind |

Each `KSlot` or `SlotRow` is an allocation where natively a slot is two words on the stack or in an
object; it is not a box (it holds any kind and is never an Elm value), and it replaces at least one box.
