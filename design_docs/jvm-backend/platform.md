# JVM platform: scheduler, services, managers, ports

How a kernel author writes asynchronous kernels, effect managers and port hosts for the JVM
backend. The code is `jvm/kernel/src/eco/kernel/platform/` (scheduler, tasks, managers, ports) and
`jvm/kernel/src/eco/kernel/io/` (handles); the program entry is `jvm/runtime/src/eco/runtime/EcoMain.java`.
Each class ports the native runtime (`runtime/src/platform/`) and cites the C++ it copies; the
theory is `design_docs/theory/runtime/scheduler-and-services.md`. Owner: plans/jvm-phase2-02-platform.md.

The public API listed here is frozen: additions are fine, changes go through the master plan.

## 1. Threads (E4)

- **The eco thread** runs the Elm program: `EcoMain` starts it (`eco-main`, large stack) and
  `Platform.worker` runs the event loop on it. It is the only thread that touches Elm values
  (lists, records, Customs, closures), processes, the run queue, timers, managers and ports.
  Nothing in the scheduler is synchronised except what is listed as "any thread" below.
- **Service threads** are virtual threads started by `EventLoop.runOnService` (or by a kernel
  itself). They do blocking I/O on plain Java data and hand the result back to the eco thread
  with `EventLoop.post`. They may build immutable leaf values (`String`, `Long`, `Double`,
  `Boolean`, `Empty.INSTANCE`), never Elm structures.
- Callable from any thread: `EventLoop.post`, `EventLoop.wake`, `EventLoop.acquireHold`,
  `Hold.release`, `EventLoop.requestStop`, `ServiceCall.cancel`, `Tasks.Completion.*`,
  `Ports.send`, `Ports.names/exists/isIncoming/typeId/lastError/unsubscribe`,
  `HandleTable.*`, `EcoMain.addExitHook`.

## 2. The event loop and liveness

`EventLoop.runEventLoop()` is `Scheduler::runEventLoop` (Scheduler.cpp:705-786). Each pass:

1. drain the run queue (step every queued process until none is runnable);
2. return if a stop was requested (`requestStop`), running the stop hooks;
3. `processReadyAsync` (Scheduler.cpp:844-863): fire every due timer, earliest deadline first
   (equal deadlines in scheduling order, TimerService.cpp); then run the runnables `post`ed so far,
   in posting order; then call every registered async source's `drain`, in registration order;
4. if anything is runnable or posted, go round; else if **no hold is live** and no async source
   is `ready`, ask the quiescence listeners (each in registration order; if any delivered, go
   round) and otherwise **return**; else sleep until the next timer deadline, a `post`, a
   `Hold.release` or a `wake`.

So the program stays alive exactly while a hold is live (LIVE_001..006). What holds natively,
and so here:

| Hold | Taken by | Released |
|---|---|---|
| pending `Process.sleep` / `EventLoop.schedule` timer (TASK) | `schedule` | after the resume ran, or on `withdraw` (kill) |
| callback timer (SUBSCRIPTION) | `scheduleCallback` | after the callback ran, or on `withdraw` |
| parked async Task (TASK) | `Tasks.binding` / `Tasks.blocking` per step | after the completion resumed the process, or on kill |
| service work (ITEM) | `runOnService` | after `onEcoThread`/`onError` ran, or on `cancel` |
| queued port payload (PORT) | `Ports.send` | after its messages were delivered |
| anything else a kernel keeps open: a server, a watcher, a child process, a stdin reader | the kernel, `acquireHold(kind, why)` | by the kernel when it closes |

An open incoming-port subscription holds nothing: a program with ports exits when it is
quiescent, as the native embed host stops it at idle (test/aot_port_host.cpp).

### Exit

- Normal end: `Platform.worker` returns when the loop returns; `main` returns; `EcoMain` flushes
  `System.out` then `System.err`, runs the exit hooks (latest first), flushes again and halts with
  the recorded exit code (`EcoMain.setExitCode`, default 0): `eco_entry.cpp:100-170` +
  `eco_terminate_process` (RuntimeExports.cpp:3202).
- An exit kernel (`System.exit code`, eco/kernel's exit) calls `EcoMain.exit(code)`: records the
  code and terminates **at once, whatever holds are outstanding** (timers, service threads, open
  servers are abandoned), with the same flush order and exit hooks (System.cpp:284-296:
  `eco_set_exit_code`, `fflush(nullptr)`, `std::exit`). It never returns: `throw EcoMain.exit(c);`.
- `System.setExitCode` only records the code (`EcoMain.setExitCode`).
- A crash (`Debug.todo`, `Rt.crash`): exit 1. A port registration error: `eco ports: ...` on
  stderr, exit 134 (native `abort`). A Java exception escaping a kernel: exit 3, stack trace on
  stderr (a runtime defect). Stack overflow: exit 2.
- An unhandled Task failure is not an exit: the process just finishes, after
  `[eco-runtime] unhandled top-level Task.fail (no surrounding Task.onError) — failure value dropped`
  on stderr (stdout flushed first; SCHED_002, Scheduler.cpp:1015-1019).
- `EcoMain.addExitHook(Runnable)`: restore a terminal mode, delete a temp file. Must not run Elm code.

## 3. Holds and posting

```java
EventLoop.Hold h = EventLoop.acquireHold("http server");          // kind ITEM
EventLoop.Hold h2 = EventLoop.acquireHold(EventLoop.HoldKind.HOST, "embedder");
h.release();          // idempotent; any thread; wakes the loop
EventLoop.post(() -> { /* eco thread, next pass */ });            // any thread; wakes the loop
```

`post` keeps the loop alive until the runnable has run, but between "I will post later" and the
post, the code must hold a hold, or the loop may exit first. The usual shape:

```java
EventLoop.Hold hold = EventLoop.acquireHold("reader");
Thread.ofVirtual().start(() -> {
    String line = readLine();                       // blocking, plain data only
    EventLoop.post(() -> {
        try { deliver(line); } finally { hold.release(); }   // release AFTER delivering
    });
});
```

`EventLoop.runOnService(work, onEcoThread, onError)` is exactly that, and returns a
`ServiceCall` whose `cancel()` interrupts the thread, drops the result and releases the hold. A
null `onError` rethrows the exception on the eco thread (internal error, exit 3).

Further hooks: `registerAsyncSource(Runnable drain, BooleanSupplier ready)` (a kernel queue
drained every pass; `ready` reports work that holds no hold, such as a received signal),
`addQuiescenceListener(BooleanSupplier)` (for `System.onEmptyEventLoop`: return true if it
delivered), `requestStop()` + `addStopHook(Runnable)`, `isEcoThread()`, `wake()`.

## 4. Tasks

A kernel returning `Task x a` returns a `Task` (Binding) built with `Tasks`; nothing runs when it
is built, and the work starts again each time the Task is stepped.

```java
Tasks.succeed(v); Tasks.fail(e);                       // plain results
Tasks.sync(() -> Tasks.succeed(System.currentTimeMillis()));   // Time.now-style, runs when stepped
```

**A blocking file read returning a Task** (`readFile : String -> Task Error String`):

```java
public static Object readFile(Object path) {
    String p = Rt.str(path);                                         // eco thread: unwrap Elm data
    return Tasks.blocking(
        () -> Files.readString(Path.of(p)),                          // service thread: plain Java
        text -> Tasks.succeed(Rt.fromJavaString(text)),              // eco thread: build Elm value
        err -> Tasks.fail(ioError(err)));                            // eco thread: Task.fail
}
```

Killing the process (`Process.kill`) interrupts the service thread and drops its result.

**A callback-style binding with kill** (`Tasks.binding`): `start` runs on the eco thread each time
the Task is stepped, under a TASK hold; complete the `Completion` from any thread; return the kill
action (or null). The first completion wins; one after a kill is ignored; the hold is released
after the process resumed.

```java
public static Object sleepThenAnswer(double ms) {
    return Tasks.binding(done -> {
        EventLoop.Timer t = EventLoop.scheduleCallback(ms, () -> done.succeed(42L));
        return () -> EventLoop.withdraw(t);                          // on kill: cancel the timer
    });
}
// from another thread:
return Tasks.binding(done -> {
    Future<?> f = executor.submit(() -> done.completeWith(() -> Tasks.succeed(buildElmList())));
    return () -> f.cancel(true);
});
```

`done.succeed/fail/complete(task)` take plain data when called off the eco thread;
`done.completeWith(Supplier<Task>)` builds the Task on the eco thread.

Low level (as phase 1): `Task.binding(Binding)` where `Binding.start(Resume)` returns a kill
`Runnable`; `Resume.resume(Task)` only enqueues. `EventLoop.schedule(ms, resume)` parks a resume
on a timer (Process.sleep); `EventLoop.kill(ElmProcess)` is `Process.kill`'s body.

### Timers

`EventLoop.scheduleCallback(ms, Runnable)` / `EventLoop.schedule(ms, Resume)` return a `Timer`;
`EventLoop.withdraw(timer)` cancels one not yet fired. Pass Elm delays through
`EventLoop.sanitizeDelayMs` first (NaN, infinite or beyond 2^31-1 ms is 1 ms; 0 and negative fire at
the next pass), as `TimerService::sanitizeDelayMs`. All timers share one deadline order.

## 5. Effect managers

Every effect manager is Java (natively every one is C++; the compiler never emits an Elm
`effect module`'s `onEffects`, RA-kernels.md §3). The compiler turns `Time.every 1000 Tick` into
`Platform.leaf("Time", <MySub value>)`; a manager is registered under that home string.

```java
public interface Manager {
    default Task init();                                              // succeed []
    Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state);
    default Task onSelfMsg(Router router, Object msg, Object state);  // succeed state
    default boolean hasCmdMap(); default Object cmdMap(Object tagger, Object cmd);
    default boolean hasSubMap(); default Object subMap(Object tagger, Object sub);
}
Managers.register(String home, Manager m);          // eco thread, before Platform.worker runs
Managers.registerBuiltin("Time"|"Http", Supplier<Manager>);   // elm/time, elm/http only
```

Rules (PlatformRuntime.cpp):
- `onEffects` is called **on every dispatch, for every manager, with empty lists too**. The lists
  are in bag order with the program's `Cmd.map`/`Sub.map` taggers applied: through `cmdMap`/`subMap`
  if the manager has one (`tagger` is then one closure applying all taggers, innermost first),
  else by applying the taggers to the leaf value directly.
- Natively a manager handles a batch's commands **last first** (Elm 0.19.1 hands them reversed,
  PORT_005): iterate `cmds` from the end, as `TaskManager` and the port managers do.
- The returned Task must succeed with the new state without parking: it is spawned and the run
  queue drained at once (LIVE_004). Spawn real work (`EventLoop.rawSpawn(task)`) or start
  services; do not wait in `onEffects`.
- `router.sendToApp(msg)` runs the program's update cycle **now** (update, store model,
  `subscriptions model`, dispatch — queued behind a dispatch already running);
  `router.sendToSelf(msg)` mails the manager's self-process (handled by `onSelfMsg` when the queue
  reaches it); `router.sendToAppTask(msg)` / `sendToSelfTask(msg)` are the Task forms
  (`Platform.sendToApp/sendToSelf`).
- `subscriptions` is re-evaluated after `init` and after every update (`workerSendToAppEvaluator`,
  PlatformRuntime.cpp:760-805), and the new subscription list goes to every manager with that
  update's commands in one dispatch.

**Dispatch order.** Natively the manager table is a libstdc++ `unordered_map`; `setupEffects`
iterates it, and each dispatch iterates a scratch map filled in that order. `NativeHashOrder`
simulates both orders exactly (verified against the real container on random key sets of up to 40
keys), so managers run in the native order and `Debug.log` lines from several managers interleave as
natively. Native registration order is: Time, Http, Task (EffectManagerRegistry.cpp:13-22, before
`main`), then the program's ports and eco/system managers in `@__eco_register_ports` order. The
built-in homes are always in the simulated table, whether or not their Java manager is loaded.
`Managers.registerBuiltin` from the static initialiser of `eco.kernel.elm.Time` /
`eco.kernel.elm.Http` (the classes `Effects.BUILTIN_PROVIDERS` loads at worker start) puts the Time
and Http managers in their native place.

**A Java effect manager with commands and subscriptions** (sketch of a "Clock" manager: command
`Ping msg`, subscription `OnTick tagger`):

```java
final class ClockManager implements Manager {
    private List<Object> tickTaggers = List.of();
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        for (int i = cmds.size() - 1; i >= 0; i--) {                 // last first (PORT_005)
            Object msg = ((Custom) cmds.get(i)).fields[0];            // Ping msg
            router.sendToApp(msg);
        }
        List<Object> ts = new ArrayList<>();
        for (Object s : subs) ts.add(((Custom) s).fields[0]);        // OnTick tagger
        tickTaggers = ts;
        return Task.succeed(state);
    }
    public Task onSelfMsg(Router router, Object msg, Object state) {
        for (Object t : tickTaggers) router.sendToApp(Closure.apply1(t, msg));
        return Task.succeed(state);
    }
    public boolean hasCmdMap() { return true; }
    public Object cmdMap(Object f, Object cmd) {                       // Ping msg -> Ping (f msg)
        return new Custom(0, new Object[] {Closure.apply1(f, ((Custom) cmd).fields[0])});
    }
    public boolean hasSubMap() { return true; }
    public Object subMap(Object f, Object sub) {                       // OnTick t -> OnTick (f << t)
        Object t = ((Custom) sub).fields[0];
        return new Custom(0, new Object[] {Closure.ofFn1(v -> Closure.apply1(f, Closure.apply1(t, v)))});
    }
}
// registration kernel called from @__eco_register_ports:
public static Object registerManager_Clock() { Managers.register("Clock", new ClockManager()); return Empty.INSTANCE; }
```

### Subscriptions: `KeyedSubs`, and a timer subscription like `Time.every`

`KeyedSubs<K,S>` groups a manager's subscription list by key and diffs it against what runs:
`start` for a new key, `update` for a survivor (new taggers), `stop` for a dropped one.

```java
final class EveryManager implements Manager {
    private Router router;
    private final KeyedSubs<Double, EventLoop.Timer[]> every = new KeyedSubs<>(
        sub -> { double ms = (Double) ((Custom) sub).fields[0];      // Every interval tagger
                 return Double.isNaN(ms) ? null : ms + 0.0; },        // -0 folded to +0, NaN skipped
        new KeyedSubs.Handler<>() {
            public EventLoop.Timer[] start(Double ms, List<Object> subs) {
                EventLoop.Timer[] cell = new EventLoop.Timer[1];
                tick(ms, cell);
                return cell;
            }
            public void stop(Double ms, EventLoop.Timer[] cell) { EventLoop.withdraw(cell[0]); }
        });
    private void tick(double ms, EventLoop.Timer[] cell) {
        cell[0] = EventLoop.scheduleCallback(Math.max(1, EventLoop.sanitizeDelayMs(ms)), () -> {
            Object now = posixNow();
            for (Object sub : every.subs(ms)) router.sendToApp(Closure.apply1(((Custom) sub).fields[1], now));
            if (every.get(ms) == cell) tick(ms, cell);               // still subscribed: next tick
        });
    }
    public Task onEffects(Router r, List<Object> cmds, List<Object> subs, Object state) {
        router = r; every.sync(subs); return Task.succeed(state);
    }
}
```

Each pending tick holds a SUBSCRIPTION hold, so the program stays alive while subscribed and
exits once `subscriptions` returns `Sub.none` (the stop withdraws the timer and its hold).

## 6. Ports

The compiler's `@__eco_register_ports` calls `Elm_Kernel_Platform_registerIncomingPort(name, typeId)`
and `registerOutgoingPort(name, typeId)` (`(Object, long) -> Object`) for each port, before
`Platform.worker`. Each port becomes its own manager keyed by its name; a name already used by a
manager (including Time, Http, Task) or another port ends the program: `eco ports: port name 'X'
collides with an existing effect manager` / `duplicate port name 'X' (port names must be unique per
program)`, exit 134 (PortRuntime.cpp:383-395).

- Outgoing `port out : a -> Cmd msg`: `out v` is `Platform.leaf("out", v)`; the manager hands a
  batch's payloads to the port's listeners **last first**. Payloads sent before the first
  subscription are kept and given to the first subscriber when it subscribes; after that, a
  payload with no subscriber is dropped.
- Incoming `port inp : (a -> msg) -> Sub msg`: the manager keeps the current taggers. A host's
  `Ports.send` queues the payload under a PORT hold; an async source delivers it on the eco
  thread: each tagger, last first, applied to the payload, each message straight to the program
  (`Effects.deliverToApp`). Only payloads queued when the drain starts are delivered in one pass.
- Values cross as the program's own values (D4 representation) with the port's type id, as
  natively (no codec). `PortJson` converts a value to JSON and back by the type table when a host
  needs it (the echo bounce between ports of different types), with the JS-target error text.

`PortJson` ports test/support/EcoJsonDriver.hpp: `toJson(value, typeId)` (compact JSON; custom
types as `{"$":"Ctor","a":[...]}`, Dict as `[[k,v],...]`, Set/Array as arrays, Char as a one-char
string, Float by shortest `%.17g`), `fromJson(json, typeId, portName)` and
`flagsFromJson(json, typeId)` throwing `PortJson.DecodeError` whose message is the whole refusal
(`Trying to send an unexpected type of value through port `p`:` / `Problem with the value at
json.f[0]:` ... `Expecting a STRING`), and `typeText(typeId)` (`tg::appendTypeName`). Json.Value
payloads go through a `PortJson.JsonBridge` (`encode(value) -> text`, `decode(text) -> value`) that
the elm/json kernel installs with `PortJson.setJsonBridge` from its static initialiser; without it
a Json.Value renders as `null`. Not yet on the JVM: `fromJson` of Dict, Set and Array (refused),
Dynamic and Bytes.

### The host API

```java
public interface PortHost { void attach(); }        // eco thread, before init, once per program
// selected by: java -Deco.port.host=<fully.qualified.Class> ...  (public no-arg constructor)
Ports.names(); Ports.exists(n); Ports.isIncoming(n); Ports.typeId(n);
Ports.subscribe(String outgoing, (value, typeId) -> ...);   // listener on the eco thread
Ports.unsubscribe(String outgoing, listener);
int Ports.send(String incoming, Object value);              // any thread; SEND_QUEUED / SEND_NOT_A_PORT
int Ports.send(String incoming, Object value, long typeId); // + SEND_REJECTED if typeId differs
Ports.lastError();                                          // the refusal text, per thread
Ports.setHost(PortHost) / Ports.reset()                     // self-tests
```

**An echo host** (the harness bounce, ElmE2ETestBase.hpp / test/aot_port_host.cpp):

```java
package hosts;
public final class EchoHost implements PortHost {
    public void attach() {
        Ports.subscribe("echoOut", (value, type) -> {
            long want = Ports.typeId("echoIn");
            Object v = value;
            if (type != want) {                                   // types differ: through JSON
                try { v = PortJson.fromJson(PortJson.toJson(value, type), want, "echoIn"); }
                catch (PortJson.DecodeError e) { System.err.println(e.getMessage()); throw EcoMain.exit(1); }
            }
            Ports.send("echoIn", v);
        });
    }
}
```

The program needs no hold for the host: the payload sent back from the listener holds a PORT hold
until delivered. A host that will send later from another thread must hold a `HoldKind.HOST` hold
until it has.

## 7. Off-heap state: `eco.kernel.io`

- `Ref<T>`: a mutable cell an Elm value can carry (MVar, stream, handle objects); prints as
  `<internals>`; eco thread only.
- `HandleTable<T>`: ids (Int) to Java objects, counting up from 1 (or a given first id), never
  reused in a run; thread-safe. For kernels whose Elm side holds an `Int` handle.

## 8. Self-tests

`jvm/test/kernel/PlatformTest.java` (scheduler semantics), `jvm/test/kernel/PlatformServicesTest.java`
(holds, exit, cross-thread post under load, service errors, kill of a blocked task, manager
dispatch order, subscription diffing, port round trips through an in-test echo host).
