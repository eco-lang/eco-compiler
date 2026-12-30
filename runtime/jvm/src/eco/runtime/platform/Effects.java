package eco.runtime.platform;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;

import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * The platform runtime: effect bags, the manager table, effect dispatch and {@code Platform.worker}
 * start-up (runtime/src/platform/PlatformRuntime.cpp; scheduler-and-services.md "Effect managers").
 *
 * <p>Effect bags are the native Customs ({@code FxBagTag}, HeapHelpers.hpp): {@code Fx_Leaf home value}
 * (constructor 0), {@code Fx_Node [bags]} (1) and {@code Fx_Map tagger bag} (2).
 *
 * <p>Dispatch is synchronous and complete, as natively (LIVE_004): batches queue and are handled one
 * at a time; gathering hands every leaf to its manager with the taggers applied; then every
 * manager's {@code onEffects} runs, even with empty lists, its task is spawned, the whole run queue
 * is drained, and the manager's new state is read back.
 */
public final class Effects {
    private Effects() {}

    /** Constructor of an effect-bag leaf, node and map (FxBagTag). */
    public static final int FX_LEAF = 0;
    public static final int FX_NODE = 1;
    public static final int FX_MAP = 2;

    /** A registered manager and its runtime state. */
    private static final class Entry {
        final Manager manager;
        Router router;
        Object state = Empty.INSTANCE;

        Entry(Manager manager) {
            this.manager = manager;
        }
    }

    private static final Map<String, Entry> managers = new LinkedHashMap<>();
    /** The native iteration order of {@code managers_} (setupEffects), see {@link NativeHashOrder}. */
    private static NativeHashOrder managerOrder = new NativeHashOrder();
    /** The native {@code effectsScratch_}, cleared and refilled by every dispatch (dispatchEffects). */
    private static NativeHashOrder scratchOrder = new NativeHashOrder();
    private static final ArrayDeque<Object[]> effectsQueue = new ArrayDeque<>();
    private static boolean effectsActive;
    /** The model, a slot (HEAP_045: an Int, Float or Char model is held raw). */
    private static final KSlot model = new KSlot().set(Empty.INSTANCE);
    /**
     * The program's delivery function (the native {@code sendToAppClosure_}), set by {@link #setupEffects}:
     * takes the message as a slot, in its own kind (PLAT_MSG_001). It reads the slot before returning and
     * keeps no reference to it.
     */
    private static java.util.function.Consumer<KSlot> deliver;

    /**
     * The managers the native runtime registers for every program before {@code main}, in its order
     * (eco_register_all_effect_managers, elm-kernel/src/EffectManagerRegistry.cpp:13-22). Their
     * homes are always in the native table, so they are always in the simulated order, whether or not
     * the JVM program loads their Java manager.
     */
    public static final List<String> BUILTIN_ORDER = List.of("Time", "Http", TaskManager.HOME, "Random");

    /**
     * The classes whose static initialisers declare the built-in managers other than Task
     * ({@link Managers#registerBuiltin}); loaded by name at program start, skipped when absent.
     */
    static final List<String> BUILTIN_PROVIDERS =
            List.of("eco.kernel.elm.Time", "eco.kernel.elm.Http", "eco.kernel.elm.random.RandomManager");

    private static final Map<String, java.util.function.Supplier<Manager>> builtinFactories =
            new java.util.concurrent.ConcurrentHashMap<>();
    private static boolean builtinsRegistered;

    /** Forgets every manager, queued batch and the model (self-tests). Declared built-ins are kept. */
    public static void reset() {
        managers.clear();
        managerOrder = new NativeHashOrder();
        scratchOrder = new NativeHashOrder();
        builtinsRegistered = false;
        effectsQueue.clear();
        effectsActive = false;
        model.set(Empty.INSTANCE);
        deliver = null;
    }

    /**
     * {@code PlatformRuntime::registerManager} (PlatformRuntime.cpp:219): a later registration of the
     * same home replaces the manager and keeps its place. The built-in managers are registered first,
     * as natively they are registered before {@code main} runs.
     */
    public static void registerManager(String home, Manager manager) {
        registerCoreManagers();
        put(home, manager);
    }

    private static void put(String home, Manager manager) {
        managers.put(home, new Entry(manager));
        managerOrder.insert(home);
    }

    /**
     * Whether {@code home} names a manager natively registered: a registered one or a built-in home
     * (the port-name collision check, PortRuntime.cpp:383).
     */
    static boolean hasManagerOrBuiltinHome(String home) {
        registerCoreManagers();
        return managers.containsKey(home) || BUILTIN_ORDER.contains(home);
    }

    /** Whether a manager is registered for {@code home}. */
    public static boolean hasManager(String home) {
        return managers.containsKey(home);
    }

    /** {@link Managers#registerBuiltin}: records the factory; registered by {@link #registerCoreManagers}. */
    static void declareBuiltin(String home, java.util.function.Supplier<Manager> factory) {
        if (!BUILTIN_ORDER.contains(home)) {
            throw new IllegalArgumentException("not a built-in manager home: " + home);
        }
        builtinFactories.put(home, factory);
    }

    /**
     * {@code eco_register_all_effect_managers}: once per program, loads the built-in providers and
     * registers Time, Http, Task and Random in native order (a home whose Java manager does not exist still
     * takes its place in the simulated order).
     */
    public static void registerCoreManagers() {
        if (builtinsRegistered) {
            return;
        }
        builtinsRegistered = true;
        for (String cls : BUILTIN_PROVIDERS) {
            try {
                Class.forName(cls, true, Effects.class.getClassLoader());
            } catch (ClassNotFoundException e) {
                // Not ported yet, or not linked: the home keeps its place, with no manager.
            }
        }
        builtinFactories.putIfAbsent(TaskManager.HOME, TaskManager::new);
        for (String home : BUILTIN_ORDER) {
            java.util.function.Supplier<Manager> f = builtinFactories.get(home);
            if (f != null && !managers.containsKey(home)) {
                put(home, f.get());
            } else {
                managerOrder.insert(home);
            }
        }
    }

    // --- Bags --------------------------------------------------------------------------------------

    /** {@code Platform.batch}. */
    public static Object batch(Object bags) {
        return Shapes.custom(FX_NODE, bags);
    }

    /** {@code Platform.map}. */
    public static Object map(Object tagger, Object bag) {
        return Shapes.custom(FX_MAP, tagger, bag);
    }

    /** {@code Platform.leaf}. */
    public static Object leaf(Object home, Object value) {
        return Shapes.custom(FX_LEAF, home, value);
    }

    // --- Worker ------------------------------------------------------------------------------------

    /**
     * {@code PlatformRuntime::initWorker}: makes the flags, calls {@code init}, sets up every manager,
     * dispatches the initial effects, then runs the event loop until the program is quiescent.
     * {@code impl} is the record {@code { init, subscriptions, update }} in canonical slot order
     * (fields by name, all boxed): 0 init, 1 subscriptions, 2 update. Returns {@code {}} (Empty).
     *
     * <p>The flags, the model and every message are slots (PLAT_MSG_001, HEAP_045): {@code init} is
     * called through the entry of the flags' kind, the model is read from slot 0 of the {@code (model,
     * cmd)} pair by its kind and kept raw, {@code update} through the entry of the message's and model's
     * kinds and {@code subscriptions} through the model's (G8).
     */
    public static Object initWorker(Object impl) {
        registerCoreManagers();
        EventLoop.bindEcoThread();
        Ports.attachHost();
        Record f = (Record) impl;
        Object init = f.get(0);
        Object subscriptions = f.get(1);
        Object update = f.get(2);

        KSlot flags = Flags.makeSlot(new KSlot());
        Tuple2 initPair = (Tuple2) flags.applyTo(init);
        model.setFrom(initPair, 0);
        Object cmd0 = initPair.get(1);

        // workerSendToAppEvaluator: update, store the model, subscriptions, queue the effects.
        java.util.function.Consumer<KSlot> sendToApp = msg -> {
            Tuple2 pair = (Tuple2) msg.applyTo2(update, model);
            model.setFrom(pair, 0);
            Object newCmd = pair.get(1);
            Object newSubs = model.applyTo(subscriptions);
            enqueueEffects(newCmd, newSubs);
        };

        setupEffects(sendToApp);

        Object subs0 = model.applyTo(subscriptions);
        enqueueEffects(cmd0, subs0);

        EventLoop.runEventLoop();
        return Empty.INSTANCE;
    }

    /** The current model, boxed (tests). */
    public static Object model() {
        return model.boxed();
    }

    /**
     * {@code PlatformRuntime::setupEffects}: for each manager, in registration order, spawns its
     * self-process (a Receive), builds its router, runs its {@code init} task in a process of its own,
     * drains, and keeps the state it succeeded with.
     */
    static void setupEffects(java.util.function.Consumer<KSlot> sendToApp) {
        deliver = sendToApp;
        for (String home : managerOrder.order()) {
            Entry entry = managers.get(home);
            if (entry == null) {
                continue;
            }
            Manager m = entry.manager;
            ElmProcess self = EventLoop.rawSpawn(Task.receive(SUCCEED_UNIT));
            entry.router = new Router(sendToApp, self);
            EventLoop.registerSelfProcess(self, msg -> handleSelfMsg(home, msg));
            Task initTask = m.init();
            entry.state = Empty.INSTANCE;
            if (initTask != null) {
                ElmProcess p = EventLoop.rawSpawn(initTask);
                EventLoop.drain();
                if (!p.isLive() && p.root() != null && p.root().ctor == Task.SUCCEED) {
                    entry.state = p.root().value();
                }
            }
        }
    }

    /** {@code PlatformRuntime::enqueueEffects}: queues a batch; dispatches queued batches unless a dispatch is already running. */
    public static void enqueueEffects(Object cmdBag, Object subBag) {
        effectsQueue.addLast(new Object[] {cmdBag, subBag});
        if (effectsActive) {
            return;
        }
        effectsActive = true;
        try {
            Object[] batch;
            while ((batch = effectsQueue.pollFirst()) != null) {
                dispatchEffects(batch[0], batch[1]);
            }
        } finally {
            effectsActive = false;
        }
    }

    private static final class Gathered {
        final List<Object> cmds = new ArrayList<>();
        final List<Object> subs = new ArrayList<>();
    }

    /** {@code PlatformRuntime::dispatchEffects}. */
    private static void dispatchEffects(Object cmdBag, Object subBag) {
        // The scratch table is filled in manager-table order and iterated in its own order
        // (PlatformRuntime.cpp:411-427): both are the native unordered_map orders.
        Map<String, Gathered> scratch = new LinkedHashMap<>();
        scratchOrder.clear();
        List<String> homes = managerOrder.order();
        for (String home : homes) {
            scratchOrder.insert(home);
        }
        for (String home : scratchOrder.order()) {
            if (managers.containsKey(home)) {
                scratch.put(home, new Gathered());
            }
        }
        gatherEffects(true, cmdBag, scratch);
        gatherEffects(false, subBag, scratch);

        for (Map.Entry<String, Gathered> ge : scratch.entrySet()) {
            Entry entry = managers.get(ge.getKey());
            if (entry == null) {
                continue;
            }
            Gathered g = ge.getValue();
            Task t = entry.manager.onEffects(entry.router, g.cmds, g.subs, entry.state);
            ElmProcess p = EventLoop.rawSpawn(t);
            EventLoop.drain();
            if (!p.isLive() && p.root() != null && p.root().ctor == Task.SUCCEED) {
                entry.state = p.root().value();
            }
        }
    }

    private record Pending(Object bag, Object taggers) {}

    /**
     * {@code unknownManager} (PlatformRuntime.cpp): writes the native message where {@code eco_output_text} writes and
     * ends the process with status 1, because an effect belongs to a manager that is not registered. Never returns.
     */
    private static Error unknownManager(String home) {
        DebugOutput.write("This program uses the effect manager " + home
                + ", which this version of eco does not support.\n");
        throw EcoMain.terminate(1);
    }

    /**
     * {@code PlatformRuntime::gatherEffects}: walks {@code bag} with an explicit worklist (no
     * recursion per nesting level), visiting leaves in order; an {@code Fx_Map} conses its tagger on
     * the taggers list, so the list holds the innermost tagger first. A leaf whose home has no manager
     * ends the program ({@link #unknownManager}).
     */
    private static void gatherEffects(boolean isCmd, Object bag, Map<String, Gathered> scratch) {
        ArrayDeque<Pending> stack = new ArrayDeque<>();
        stack.push(new Pending(bag, Empty.INSTANCE));
        while (!stack.isEmpty()) {
            Pending item = stack.pop();
            if (!(item.bag() instanceof Custom node)) {
                continue;
            }
            Object taggers = item.taggers();
            switch (node.tag()) {
                case FX_LEAF -> {
                    Object h = node.get(0);
                    String home = Rt.isStr(h) ? Rt.str(h) : "";

                    Gathered g = scratch.get(home);
                    if (g == null) {
                        throw unknownManager(home);
                    }
                    // A port leaf of an Int, Float or Char (Platform.leaf_Int/_Float/_Char) holds its
                    // payload raw: it is handed to the port's manager as a slot, never boxed.
                    Object value = node.kind(1) == Shapes.KIND_BOXED ? node.get(1) : new KSlot().setFrom(node, 1);
                    Object effect;
                    if (taggers == Empty.INSTANCE) {
                        effect = value;
                    } else {
                        Manager m = managers.get(home).manager;
                        boolean hasMap = isCmd ? m.hasCmdMap() : m.hasSubMap();
                        if (!hasMap) {
                            effect = applyTaggers(taggers, value);
                        } else {
                            Object applyFn = applyTaggersClosure(taggers);
                            effect = isCmd ? m.cmdMap(applyFn, value) : m.subMap(applyFn, value);
                        }
                    }
                    (isCmd ? g.cmds : g.subs).add(effect);
                }
                case FX_NODE -> {
                    ArrayList<Object> children = new ArrayList<>();
                    for (Object l = node.get(0); l instanceof Cons c; l = c.tail()) {
                        children.add(c.head());
                    }
                    for (int i = children.size() - 1; i >= 0; i--) {
                        stack.push(new Pending(children.get(i), taggers));
                    }
                }
                case FX_MAP -> stack.push(new Pending(node.get(1), Shapes.cons(node.get(0), taggers)));
                default -> {
                    // Not a bag: ignored, as natively.
                }
            }
        }
    }

    /** {@code PlatformRuntime::applyTaggers}: applies the taggers, innermost first. */
    static Object applyTaggers(Object taggers, Object value) {
        if (value instanceof KSlot slot) {
            for (Object l = taggers; l instanceof Cons c; l = c.tail()) {
                slot.mapBy(c.head());
            }
            return slot;
        }
        Object result = value;
        for (Object l = taggers; l instanceof Cons c; l = c.tail()) {
            result = ((Closure) c.head()).call1(result);
        }
        return result;
    }

    private static Object applyTaggersClosure(Object taggers) {
        // The taggers list holds the innermost first; the composition's result is the outermost's.
        Object outer = null;
        for (Object l = taggers; l instanceof Cons c; l = c.tail()) {
            outer = c.head();
        }
        return new TaggerChain(taggers, outer == null ? Closure.KIND_BOXED : ((Closure) outer).resultKind);
    }

    /** {@code applyTaggers} as a closure that maps a slot in place, each tagger in its own kinds (PLAT_MSG_001). */
    private static final class TaggerChain extends Closure.Of1 implements KSlot.SlotFn {
        private final Object taggers;

        TaggerChain(Object taggers, int resultKind) {
            super(resultKind);
            this.taggers = taggers;
        }

        @Override
        public void applyIn(KSlot v) {
            for (Object l = taggers; l instanceof Cons c; l = c.tail()) {
                v.mapBy(c.head());
            }
        }

        @Override
        public Object call1(Object v) {
            return applyTaggers(taggers, v);
        }
    }

    /** {@code \_ -> succeed ()}: a manager's self process body. */
    private static final Closure SUCCEED_UNIT = new Closure.Of1() {
        @Override
        public Object call1(Object msg) {
            return Task.succeed(Empty.INSTANCE);
        }
    };

    // --- Routing -----------------------------------------------------------------------------------

    /**
     * {@code PlatformRuntime::deliverToApp} (PlatformRuntime.cpp:658): runs the program's update cycle
     * for {@code msg} now (update, subscriptions, dispatch). Does nothing before the worker started.
     * Eco thread.
     */
    public static void deliverToApp(Object msg) {
        if (deliver != null) {
            deliver.accept(new KSlot().set(msg));
        }
    }

    /** {@link #deliverToApp} of a message in its own kind (PLAT_MSG_001). */
    public static void deliverToApp(KSlot msg) {
        if (deliver != null) {
            deliver.accept(msg);
        }
    }

    /** {@code PlatformRuntime::sendToApp}. */
    public static void sendToApp(Object router, Object msg) {
        ((Router) router).sendToApp(msg);
    }

    /** {@code PlatformRuntime::sendToSelf}: puts {@code msg} in the manager's self-process mailbox; succeeds with (). */
    public static Task sendToSelf(Object router, Object msg) {
        ElmProcess self = ((Router) router).self;
        if (self.isLive()) {
            EventLoop.rawSend(self, msg);
        }
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code PlatformRuntime::handleSelfMsg}: runs {@code onSelfMsg}, drains, and stores a changed state. */
    private static void handleSelfMsg(String home, Object msg) {
        Entry entry = managers.get(home);
        if (entry == null) {
            return;
        }
        Object state = entry.state;
        Task t = entry.manager.onSelfMsg(entry.router, msg, state);
        ElmProcess p = EventLoop.rawSpawn(t);
        EventLoop.drain();
        if (!p.isLive() && p.root() != null && p.root().ctor == Task.SUCCEED) {
            Object newState = p.root().value();
            // Only a changed state is written back: a sendToApp inside onSelfMsg may already have
            // updated the state through a nested dispatch.
            if (newState != state) {
                entry.state = newState;
            }
        }
    }
}
