//===- PortRuntime.cpp - Native Elm ports runtime ---------------------------===//
//
// The effect managers here depend on the values generated code puts in a port's effect leaves (PORT_002):
//   outgoing `port foo : payload -> Cmd msg`:
//     foo p  ==>  Fx_Leaf{home="foo", value = p}        (the payload itself, boxed)
//   incoming `port bar : (payload -> msg) -> Sub msg`:
//     bar tagger  ==>  Fx_Leaf{home="bar", value = tagger}
//
// Manager maps:
//   outgoing cmdMap = \taggers value -> value          (taggers dropped)
//   incoming subMap = \f g -> (\v -> f (g v))          (composition)
//
// Each manager's onEffects captures its port's handle, the PortInfo*, as an unboxed Int (PORT_011), so dispatch
// never looks a port up by name.
//
//===----------------------------------------------------------------------===//

#include "PortRuntime.hpp"
#include "../embed/EcoValue.hpp"
#include "../../include/eco/eco_embed.h"
#include "PlatformRuntime.hpp"
#include "Scheduler.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootSet.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/SnapshotSpace.hpp"
#include "allocator/DirectStore.hpp"
#include "allocator/ExternalBody.hpp"
#include "allocator/StackUnwindCapture.hpp"
#include "allocator/ThreadLocalHeap.hpp"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

using namespace Elm;
using namespace Elm::alloc;

namespace Elm::Platform {

namespace {

[[noreturn]] void portCrash(const std::string& message);

// Returns the 64-bit word that stores `h`.
inline uint64_t encodeHP(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

// Returns the HPointer stored in the word `val`; the inverse of encodeHP.
inline HPointer decodeHP(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

// Returns the address of the heap object `h`, or null if `h` is an embedded constant.
inline void* resolveHP(HPointer h) {
    if (h.ptr_ind != 0) return nullptr;
    return Allocator::resolveFast(h);
}

// Appends the elements of the list `list` to `elems`, first to last, each in its own kind: an outgoing port's Int,
// Float or Char payload stays raw (HEAP_046, PORT_002; no box, REP_BOX_001). Does not allocate on the Elm heap.
void gatherList(HPointer list, Elm::alloc::RootedElems& elems) {
    Elm::alloc::RootedListCursor cursor(list);
    Elm::Unboxable head;
    u8 kind;
    while (cursor.read(head, kind)) {
        elems.push(head, kind);
        cursor.advance();
    }
}

// Appends the closures of the list `list` (an incoming port's taggers, never primitives) to `slots`, first to last.
// Does not allocate on the Elm heap.
void gatherList(HPointer list, Elm::alloc::RootedSlots& slots) {
    Elm::alloc::RootedListCursor cursor(list);
    Elm::Unboxable head;
    u8 kind;
    while (cursor.read(head, kind)) {
        if (kind != 0) portCrash("an incoming port's tagger list holds a primitive");
        slots.push(head.p);
        cursor.advance();
    }
}

// Sets `p.kind` from its flags, after its type. Requires `portsMutex_`.
void publishKind(PortInfo& p) {
    p.kind.store(!p.registered ? kPortUnregistered : (p.incoming ? kPortIn : kPortOut), std::memory_order_release);
}

// The printed type `t`, for refusals.
std::string typeText(uint32_t t) {
    std::string s = embedapi::typePrint(t);
    return s.empty() ? std::string("a value") : s;
}

// Set while deliverOutgoing calls subscribers on the eco thread, the one place an emit may write straight into the
// heap (PORT_010).
thread_local bool t_inHostCallback = false;
// The scope in which the eco thread calls subscribers: marks the thread as in a host callback and in a delivery,
// and forbids collections (HEAP_083).
class HostCallbackScope {
public:
    HostCallbackScope() : saved_(t_inHostCallback) { t_inHostCallback = true; }
    ~HostCallbackScope() { t_inHostCallback = saved_; }
    HostCallbackScope(const HostCallbackScope&) = delete;
    HostCallbackScope& operator=(const HostCallbackScope&) = delete;
private:
    bool saved_;
    NoCollectScope noCollect_;
    // Borrowed cursors made in the callback record this delivery's id.
    embedapi::DeliveryScope delivery_;
};

// Returns the port handle an onEffects closure captured as an unboxed Int.
inline PortInfo* capturedPort(void* arg) {
    return reinterpret_cast<PortInfo*>(arg);
}

// ---------------------------------------------------------------------------
// Port effect-manager evaluator closures
// ---------------------------------------------------------------------------

// Evaluates a port manager's init: returns a task that succeeds with the Empty constant, the state of every port
// manager.
void* portInitEvaluator(void* args[]) {
    (void)args;
    HPointer task = Scheduler::instance().taskSucceed(listNil());
    return reinterpret_cast<void*>(encodeHP(task));
}

// Evaluates a port manager's onSelfMsg (router, selfMsg, state): returns a task that succeeds with the state
// unchanged. Ports send no self messages.
void* portOnSelfMsgEvaluator(void* args[]) {
    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = Scheduler::instance().taskSucceed(decodeHP(stateEnc));
    return reinterpret_cast<void*>(encodeHP(task));
}

// Evaluates an outgoing port manager's onEffects: passes each command's payload to deliverOutgoing, last first,
// then returns a task that succeeds with the state unchanged. Last first because Elm 0.19.1 hands a manager a
// batch's commands in reverse (PORT_005): its port delivers `Cmd.batch [ out 1, out 2 ]` as 2, then 1.
// Slot layout (1 capture + 4 call args):
//   args[0] = the port's handle (captured unboxed Int)
//   args[1] = router (unused)
//   args[2] = cmdList: each element is a payload, an Int, Float or Char unboxed with its kind (HEAP_046)
//   args[3] = subList (unused; outgoing ports have no subscriptions)
//   args[4] = state
void* portOutgoingOnEffectsEvaluator(void* args[]) {
    PortInfo* port = capturedPort(args[0]);
    HPointer cmdList = decodeHP(reinterpret_cast<uint64_t>(args[2]));
    HPointer state = decodeHP(reinterpret_cast<uint64_t>(args[4]));

    // The payloads sit in a rooted sequence, each in its own kind; each delivery reads its element again for each
    // subscriber.
    Elm::StackRootGuard loopGuard(&state);
    Elm::alloc::RootedElems values;
    gatherList(cmdList, values);
    for (size_t i = values.size(); i > 0; --i) {
        PortRuntime::instance().deliverOutgoing(port, values, i - 1);
    }

    HPointer task = Scheduler::instance().taskSucceed(state);
    return reinterpret_cast<void*>(encodeHP(task));
}

// Evaluates an incoming port manager's onEffects: makes subList the port's
// subscriptions with setIncomingSubs, then returns a task that succeeds with
// the state unchanged.
// Slot layout (1 capture + 4 call args):
//   args[0] = the port's handle (captured unboxed Int)
//   args[1] = router (unused)
//   args[2] = cmdList (unused; incoming ports have no commands)
//   args[3] = subList — current composed taggers (one per active Sub)
//   args[4] = state
void* portIncomingOnEffectsEvaluator(void* args[]) {
    PortInfo* port = capturedPort(args[0]);
    HPointer subList = decodeHP(reinterpret_cast<uint64_t>(args[3]));
    HPointer state = decodeHP(reinterpret_cast<uint64_t>(args[4]));

    PortRuntime::instance().setIncomingSubs(port, subList);

    HPointer task = Scheduler::instance().taskSucceed(state);
    return reinterpret_cast<void*>(encodeHP(task));
}

// Evaluates an outgoing port's cmdMap (taggers, value): returns `value`. A
// port command produces no message, so mapping it changes nothing.
void* outgoingPortMapEvaluator(void* args[]) {
    return args[1];
}

// Evaluates a composed tagger: with captures f and g and argument v
// (args[0], args[1], args[2]), returns f (g v).
void* portComposedTaggerEvaluator(void* args[]) {
    uint64_t fEnc = reinterpret_cast<uint64_t>(args[0]);
    uint64_t gEnc = reinterpret_cast<uint64_t>(args[1]);
    uint64_t vEnc = reinterpret_cast<uint64_t>(args[2]);

    HPointer fHP = decodeHP(fEnc);
    Elm::StackRootGuard fRoot(&fHP);

    uint64_t innerEnc =
        eco_apply_closure(HPtr::fromBits(gEnc), &vEnc, 1).toBits();
    HPointer innerHP = decodeHP(innerEnc);
    Elm::StackRootGuard innerRoot(&innerHP);

    uint64_t innerArg = encodeHP(innerHP);
    uint64_t resultEnc =
        eco_apply_closure(HPtr::fromBits(encodeHP(fHP)), &innerArg, 1)
            .toBits();
    return reinterpret_cast<void*>(resultEnc);
}

// Evaluates an incoming port's subMap (f, g): returns a new closure that
// computes f (g v) for its argument v.
void* incomingPortMapEvaluator(void* args[]) {
    HPointer f = decodeHP(reinterpret_cast<uint64_t>(args[0]));
    HPointer g = decodeHP(reinterpret_cast<uint64_t>(args[1]));
    Elm::StackRootGuard guard(&f, &g);

    HPointer composed = allocClosure(portComposedTaggerEvaluator, 3);
    Elm::StackRootGuard composedRoot(&composed);
    void* clPtr = resolveHP(composed);
    if (clPtr) {
        closureCapture(clPtr, boxed(f), true);
        clPtr = resolveHP(composed);
        closureCapture(clPtr, boxed(g), true);
    }
    return reinterpret_cast<void*>(encodeHP(composed));
}

// Builds the effect-manager closures for `port`, incoming or outgoing. The map a port kind does not use (cmdMap for
// an incoming port, subMap for an outgoing one) is the Empty constant. Allocates, so it may collect.
PlatformRuntime::ManagerInfo buildPortManager(PortInfo* port, bool incoming) {
    HPointer initCl = listNil();
    HPointer onEffectsCl = listNil();
    HPointer onSelfMsgCl = listNil();
    HPointer mapCl = listNil();
    Elm::StackRootGuard guard(
        { &initCl, &onEffectsCl, &onSelfMsgCl, &mapCl });

    initCl = allocClosure(portInitEvaluator, 0);
    onSelfMsgCl = allocClosure(portOnSelfMsgEvaluator, 3);

    // onEffects: 1 captured slot (the port's handle) + 4 call args.
    onEffectsCl = allocClosure(incoming ? portIncomingOnEffectsEvaluator : portOutgoingOnEffectsEvaluator, 5);
    if (void* clPtr = resolveHP(onEffectsCl)) {
        closureCapture(clPtr, unboxedInt(static_cast<i64>(reinterpret_cast<intptr_t>(port))),
                       Elm::PK_Int);
    }

    mapCl = allocClosure(incoming ? incomingPortMapEvaluator
                                  : outgoingPortMapEvaluator,
                         2);

    PlatformRuntime::ManagerInfo info;
    info.init = encodeHP(initCl);
    info.onEffects = encodeHP(onEffectsCl);
    info.onSelfMsg = encodeHP(onSelfMsgCl);
    info.cmdMap = incoming ? encodeHP(listNil()) : encodeHP(mapCl);
    info.subMap = incoming ? encodeHP(mapCl) : encodeHP(listNil());
    // An outgoing port's cmdMap is `outgoingPortMapEvaluator`, the identity: a mapped Int, Float or Char command is
    // gathered raw without calling it (PORT_002).
    info.cmdMapIsIdentity = !incoming;
    return info;
}

// Prints `message` to stderr and aborts the process.
[[noreturn]] void portCrash(const std::string& message) {
    std::fprintf(stderr, "eco ports: %s\n", message.c_str());
    std::fflush(stderr);
    std::abort();
}

// Calls a lent bytes payload's release function, if it has one, once: at `fire`, or when it goes out of scope.
struct ReleaseOnExit {
    EcoPortRelease release;
    void* ctx;
    void fire() {
        if (release) release(ctx);
        release = nullptr;
    }
    ~ReleaseOnExit() { fire(); }
};

// Drops an owned value's reference, if it holds one, once: at `fire`, or when it goes out of scope.
struct UnrefOnExit {
    snapshot::Snapshot* value;
    void fire() {
        if (value) snapshot::unref(value);
        value = nullptr;
    }
    ~UnrefOnExit() { fire(); }
};

// The release function of the buffers an emit fills off the heap.
void freeRelease(void* p) {
    std::free(p);
}

// Returns whether a Bytes value of `length` bytes takes the large form (HEAP_026), as `alloc::allocByteBuffer`
// decides.
bool isLargeLength(size_t length) {
    const size_t total = (sizeof(ByteBuffer) + length + 7) & ~static_cast<size_t>(7);
    return total >= Allocator::instance().getLargeObjectThreshold();
}

}  // namespace

// ---------------------------------------------------------------------------
// PortRuntime
// ---------------------------------------------------------------------------

PortRuntime& PortRuntime::instance() {
    // Leaked on purpose, so that it outlives any static destructor or thread that might still use it at exit.
    static PortRuntime* runtime = new PortRuntime();
    return *runtime;
}

PortRuntime::PortRuntime() = default;

PortInfo& PortRuntime::entryLocked(const std::string& name) {
    PortInfo& p = ports_[name];
    if (p.name.empty()) p.name = name;
    return p;
}

void PortRuntime::ensureExternalReleases() {
    // The eco thread only. The releases a collection or a builder call queues run on the event loop's next pass,
    // outside every pause, callback and lock, and at a stop.
    static bool installed = false;
    if (installed) return;
    installed = true;
    Scheduler::instance().registerAsyncSource([]() { ext::runQueued(); }, []() { return ext::hasQueued(); });
    Scheduler::instance().addStopHook([]() { ext::runQueued(); });
}

void PortRuntime::ensureRuntimeHooks() {
    ensureExternalReleases();
    // Called only on the eco thread, so plain members suffice.
    if (!hooksInstalled_) {
        hooksInstalled_ = true;
        Scheduler::instance().registerAsyncSource(
            []() { PortRuntime::instance().drainPendingSends(); },
            []() { return PortRuntime::instance().hasPendingSends(); });
        Scheduler::instance().addStopHook(&PortRuntime::dropPendingAtStop);
    }

    // The slow form gives the thread a heap if it has none, which may start the first generation.
    RootSet& roots = Allocator::instance().getRootSetSlow();
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (scannerGeneration_ == gen) return;
    if (scannerGeneration_ != 0) {
        // A heap reset (tests only): the tagger lists are values of the dead heap, and the ports and the payloads
        // they kept belong to the program that made them. A port keeps its host subscribers, its handle and its
        // place in the registration order, and may be registered again. Queued payloads are skipped by the drain
        // (generation and type checks).
        std::vector<snapshot::Snapshot*> dropped;
        {
            std::lock_guard<std::mutex> lock(portsMutex_);
            for (auto& [name, info] : ports_) {
                (void)name;
                info.registered = false;
                info.subs = 0;
                for (snapshot::Snapshot* s : info.buffered) dropped.push_back(s);
                info.buffered.clear();
                publishKind(info);
            }
        }
        for (snapshot::Snapshot* s : dropped) snapshot::unref(s);
    }
    scannerGeneration_ = gen;
    roots.addExternalRootScanner(
        [this](RootSet::EvacuateFn evacuate) {
            {
                std::lock_guard<std::mutex> lock(portsMutex_);
                for (auto& [name, info] : ports_) {
                    (void)name;
                    if (info.subs) evacuate(info.subs);
                }
            }
            // The direct builders' stacks (step 8.7); this runs on the eco thread inside the pause, where they are.
            dyn::ScannedStack::forEachWord([&](uint64_t& word) { evacuate(word); });
            // Not nested in portsMutex_ (PORT_010).
            std::lock_guard<std::mutex> lock(pendingMutex_);
            const uint64_t g = Allocator::instance().heapGeneration();
            for (PendingSend& item : pendingSends_) {
                if (item.kind == PendingSend::Kind::Heap && item.heapKind == 0 && item.generation == g)
                    evacuate(item.heap);
            }
        }, "port-runtime");
}

void PortRuntime::noteRegistered(const std::string& name) {
    for (const std::string& n : registrationOrder_) {
        if (n == name) return;
    }
    registrationOrder_.push_back(name);
}

void PortRuntime::registerPort(const std::string& name, bool incoming, uint32_t typeId) {
    ensureRuntimeHooks();
    reopenQueue();

    // The port name is the effect-manager registry key, so a port named like another manager would replace it.
    // This check also catches a second registration of the same port, whose manager is already registered.
    if (PlatformRuntime::instance().hasManager(name)) {
        portCrash("port name '" + name + "' collides with an existing effect manager");
    }

    PortInfo* port = get(name.c_str());
    PlatformRuntime::ManagerInfo info = buildPortManager(port, incoming);

    {
        std::lock_guard<std::mutex> lock(portsMutex_);
        PortInfo& p = *port;
        if (p.registered) {
            portCrash("duplicate port name '" + name + "' (port names must be unique per program)");
        }
        p.registered = true;
        p.incoming = incoming;
        p.graph = tg::graph();
        p.typeId.store(typeId, std::memory_order_release);
        publishKind(p);
        noteRegistered(name);
    }

    PlatformRuntime::instance().registerManager(name, info);
}

void PortRuntime::registerIncoming(const std::string& name, uint32_t typeId) { registerPort(name, true, typeId); }

void PortRuntime::registerOutgoing(const std::string& name, uint32_t typeId) { registerPort(name, false, typeId); }

void PortRuntime::setIncomingSubs(PortInfo* port, HPointer subsList) {
    ensureRuntimeHooks();   // the word stored below needs this generation's scanner
    std::lock_guard<std::mutex> lock(portsMutex_);
    if (!port || !port->incoming) return;
    port->subs = encodeHP(subsList);
}

void PortRuntime::deliverOutgoing(PortInfo* port, const HPointer& value) {
    // `value` is the caller's slot (rooted, or a constant on a thread with no heap); nothing is pushed here.
    PayloadRef ref;
    ref.boxed = &value;
    deliverOutgoingRef(port, ref);
}

void PortRuntime::deliverOutgoing(PortInfo* port, const Elm::alloc::RootedElems& vals, size_t i) {
    PayloadRef ref;
    ref.elems = &vals;
    ref.index = i;
    deliverOutgoingRef(port, ref);
}

namespace {
// The payload `p` as a slot of port type `type`, read now (a boxed value may have moved).
inline tg::Slot slotOf(const PortRuntime::PayloadRef& p, uint32_t type) {
    if (!p.elems) return tg::Slot{hpBits(*p.boxed), 0, type};
    const Unboxable u = p.elems->get(p.index);
    uint64_t bits;
    std::memcpy(&bits, &u, sizeof bits);
    return tg::Slot{bits, p.elems->kind(p.index), type};
}
}  // namespace

void PortRuntime::deliverOutgoingRef(PortInfo* port, PayloadRef payload) {
    // Declared first, so that the references it holds, and any `destroy` they run, go after the callback scope
    // below has ended.
    std::vector<std::shared_ptr<PortSink>> sinksCopy;
    const uint32_t type = typeOf(port);
    {
        std::lock_guard<std::mutex> lock(portsMutex_);
        if (port->sinks.empty()) {
            if (!port->everSubscribed) {
                // Kept as an owned value: the heap value may move once this returns. Buffering stops after the
                // first subscriber, so a port whose subscribers have all left does not grow without bound. An Int,
                // Float or Char is retained raw with its kind.
                std::string err;
                snapshot::Snapshot* s = snapshot::retain(slotOf(payload, type), &err);
                if (s) {
                    port->buffered.push_back(s);
                } else {
                    std::fprintf(stderr, "eco ports: a payload sent on '%s' before its first subscriber was dropped: %s\n",
                                 port->name.c_str(), err.c_str());
                }
            }
            return;
        }
        sinksCopy = port->sinks;
    }
    // Called outside the lock, because a callback may call back into this registry, through the transition frame
    // (HEAP_083, HEAP_096). Each subscriber gets a cursor made from the rooted element, which a collection in an
    // earlier subscriber's direct build may have moved: the element is read again for each one, never passed by
    // value.
    for (const auto& sink : sinksCopy) callHostWithBoundary(*sink, port, payload, type);
}

// The transition frame (HEAP_096, plans/native-port-values.md step 8.2). Not inlined and not a tail call, so its
// frame is live for the whole callback; the context captured in it is where a collection inside the callback (a
// direct-builder call) starts its stack walk, below the host's frames, which may have no unwind information.
__attribute__((noinline)) void PortRuntime::callHostWithBoundary(PortSink& sink, PortInfo* port, PayloadRef payload,
                                                                 uint32_t type) {
    StackUnwind::Context ctx{StackUnwind::NoCapture{}};
    StackUnwind::captureHere(ctx);
    ThreadLocalHeap* heap = Allocator::instance().getCurrentThreadHeap();
    if (heap == nullptr) {
        // A thread with no heap (tests): nothing can collect, there is no root stack for a handle table, and so no
        // direct builder; the callback gets its cursor and nothing else.
        HostCallbackScope scope;
        const embedapi::Rep cursor = embedapi::borrowed(slotOf(payload, type));
        sink.cb(reinterpret_cast<const eco_value*>(&cursor), sink.user);
        return;
    }
    // Only the outermost is recorded: a walk from it covers every frame below an inner one too. Tests only: with
    // ECO_TEST_NO_HOST_BOUNDARY=1 the stack walk ignores it (it still lets direct builds collect), the negative
    // control of PortDirectBuildNoCfiTest.
    static const bool walkIgnoresBoundary = [] {
        const char* e = std::getenv("ECO_TEST_NO_HOST_BOUNDARY");
        return e != nullptr && e[0] == '1';
    }();
    heap->test_walk_ignores_boundary_ = walkIgnoresBoundary;
    const bool outermost = heap->hostBoundary() == nullptr;
    if (outermost) heap->setHostBoundary(&ctx);
    {
        // The handle table, payload first, rooted for the call. The payload is read from its rooted element here,
        // after the context capture, and again for the cursor.
        embedapi::DeliveryFrame frame(port, slotOf(payload, type));
        HostCallbackScope scope;
        const int savedAllowed = heap->allowedDepth();
        heap->setAllowedDepth(heap->noCollectDepth());
        {
            const embedapi::Rep cursor = embedapi::borrowed(slotOf(payload, type));
            sink.cb(reinterpret_cast<const eco_value*>(&cursor), sink.user);
        }
        frame.expireBuilders();
        heap->setAllowedDepth(savedAllowed);
    }
    if (outermost) heap->setHostBoundary(nullptr);
    asm volatile("" ::: "memory");
}

bool PortRuntime::hasPendingSends() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    return !pendingSends_.empty();
}

void PortRuntime::drainPendingSends() {
    if (testCollectAtDrain_.exchange(false)) {
        uint64_t before = 0;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            for (const PendingSend& item : pendingSends_) {
                if (item.kind == PendingSend::Kind::Heap && item.heapKind == 0) {
                    before = item.heap;
                    break;
                }
            }
        }
        Allocator::instance().minorGC();
        Allocator::instance().majorGC();
        uint64_t after = 0;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            for (const PendingSend& item : pendingSends_) {
                if (item.kind == PendingSend::Kind::Heap && item.heapKind == 0) {
                    after = item.heap;
                    break;
                }
            }
        }
        if (before == 0 || before == after) {
            portCrash("port test: queued heap value did not move");
        }
    }

    // Only what is queued now: an item queued while these run waits for the next call, so that a port ping-pong
    // cannot keep the event loop here.
    size_t budget;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        budget = pendingSends_.size();
    }
    while (budget-- > 0) {
        PendingSend item;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            if (pendingSends_.empty()) return;
            item = std::move(pendingSends_.front());
            pendingSends_.pop_front();
        }
        PortInfo* port = item.port;

        HoldRelease release(item.hold);
        // A lent buffer goes back to the host, and an owned value is dropped, however this item ends.
        ReleaseOnExit lent{item.release, item.ctx};
        UnrefOnExit owned{item.value};

        uint64_t subsEnc = 0;
        uint32_t portType;
        const EcoTypeGraph* portGraph;
        {
            std::lock_guard<std::mutex> lock(portsMutex_);
            // A port not registered in this heap generation is dropped.
            if (!port->registered || !port->incoming) continue;
            subsEnc = port->subs;
            portType = typeOf(port);
            portGraph = port->graph;
        }
        if (item.kind == PendingSend::Kind::Heap && item.generation != Allocator::instance().heapGeneration())
            continue;
        // A value made for another program's types (a test heap reset in between) is dropped, as are lent or
        // copied bytes for a port that is no longer of type Bytes. A Heap item (an emit's, a direct build's) is of
        // the port's type and is covered by the generation check.
        if (item.kind == PendingSend::Kind::Value &&
            (item.value->graph != portGraph || item.value->root.type != portType))
            continue;
        if (item.kind == PendingSend::Kind::Bytes && embedapi::typeKind(portType) != ECO_BYTES) continue;

        HPointer subs = (subsEnc == 0) ? listNil() : decodeHP(subsEnc);
        // The payload in its own kind (REP_BOX_001): `payloadHP` holds it, rooted, when it is boxed; a raw Int,
        // Float or Char is in `payload` alone and is never rooted.
        HPointer payloadHP = listNil();
        KSlot payload = boxedSlot(listNil());
        Elm::StackRootGuard guard({ &subs, &payloadHP });

        if (item.kind == PendingSend::Kind::Heap) {
            // The value an emit or a direct build made (PORT_010), raw with its kind when it is an Int, Float or
            // Char. It left the scanner's view when it was popped, and is rooted from here on when boxed; nothing
            // has allocated since.
            payload = KSlot{item.heap, item.heapKind};
            if (payload.kind == 0) payloadHP = decodeHP(item.heap);
        } else if (item.kind == PendingSend::Kind::Bytes) {
            if (item.release && isLargeLength(item.length)) {
                // A large lent buffer is not copied: the Bytes value reads it in place, and the release comes when
                // the program no longer holds it (HEAP_097).
                ext::Buffer* buf = ext::make(item.data, item.length, item.release, item.ctx, /*hostLent=*/true);
                lent.release = nullptr;
                payloadHP = Allocator::instance().allocExternalLarge(false, buf, item.data, item.length);
            } else {
                // The one copy of an incoming buffer.
                const uint8_t* data = item.release ? item.data : item.copy.data();
                payloadHP = allocByteBuffer(data, item.length);
                lent.fire();
            }
        } else {
            // An owned value, copied into the heap. May collect; `subs` and `payloadHP` are rooted.
            tg::Slot s = snapshot::materialize(*item.value);
            owned.fire();
            payload = KSlot{s.bits, static_cast<uint8_t>(s.kind)};
            if (payload.kind == 0) payloadHP = unboxableOf(payload).p;
        }

        // The taggers last first, as Elm 0.19.1 applies a batch's subscriptions to one port (PORT_005). Each gets
        // the payload in its own kind; a tagger whose slot is boxed boxes it (its ABI), and a primitive message
        // is boxed for `deliverToApp`, whose contract is an HPointer.
        Elm::alloc::RootedSlots taggers;
        gatherList(subs, taggers);
        for (size_t i = taggers.size(); i > 0; --i) {
            const KSlot arg[1] = {payload.kind == 0 ? boxedSlot(payloadHP) : payload};
            HPointer msg = callClosureBoxed(taggers[i - 1], arg, 1);
            Elm::StackRootGuard msgGuard(&msg);
            PlatformRuntime::instance().deliverToApp(msg);
        }
    }
    // What was queued meanwhile is processed on the event loop's next turn.
    if (hasPendingSends()) Scheduler::instance().notifyWorkAvailableFromAsync();
}

int PortRuntime::queuedHeapKindForTest() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    for (auto it = pendingSends_.rbegin(); it != pendingSends_.rend(); ++it) {
        if (it->kind == PendingSend::Kind::Heap) return it->heapKind;
    }
    return -1;
}

HPointer PortRuntime::takeQueuedHeapForTest() {
    PendingSend item;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        for (auto it = pendingSends_.rbegin(); it != pendingSends_.rend(); ++it) {
            if (it->kind == PendingSend::Kind::Heap) {
                item = std::move(*it);
                pendingSends_.erase(std::next(it).base());
                break;
            }
        }
    }
    if (item.kind != PendingSend::Kind::Heap) return listNil();
    HoldRelease release(item.hold);
    if (item.heapKind != 0) {
        Unboxable u;
        std::memcpy(&u, &item.heap, sizeof u);
        return Elm::alloc::boxElement(u, item.heapKind);   // this test accessor's contract is an HPointer
    }
    return decodeHP(item.heap);
}

void PortRuntime::reopenQueue() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    stopped_ = false;
}

void PortRuntime::dropPendingAtStop() {
    PortRuntime& self = instance();
    std::deque<PendingSend> dropped;
    {
        // From here on nothing is queued (enqueueSend), so nothing can be left behind unreleased.
        std::lock_guard<std::mutex> lock(self.pendingMutex_);
        self.stopped_ = true;
        dropped.swap(self.pendingSends_);
    }
    for (PendingSend& item : dropped) {
        HoldRelease release(item.hold);
        ReleaseOnExit lent{item.release, item.ctx};
        UnrefOnExit owned{item.value};
    }
}

std::string& PortRuntime::lastError() {
    thread_local std::string message;
    return message;
}

PortInfo* PortRuntime::get(const char* name) {
    if (name == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(portsMutex_);
    return &entryLocked(name);
}

int PortRuntime::kindOf(const PortInfo* port) {
    return port ? port->kind.load(std::memory_order_acquire) : -1;
}

uint32_t PortRuntime::typeOf(const PortInfo* port) {
    return port ? port->typeId.load(std::memory_order_acquire) : 0xFFFFFFFFu;
}

bool PortRuntime::isBytesIn(const PortInfo* port) {
    return kindOf(port) == kPortIn && embedapi::typeKind(typeOf(port)) == ECO_BYTES;
}

PortRuntime::SendResult PortRuntime::sendValue(PortInfo* port, snapshot::Snapshot* value) {
    UnrefOnExit owned{value};
    if (port == nullptr || value == nullptr || kindOf(port) != kPortIn) return SendResult::NotAPort;
    const uint32_t type = typeOf(port);
    const EcoTypeGraph* graph;
    {
        std::lock_guard<std::mutex> lock(portsMutex_);
        graph = port->graph;
    }
    // Checked here, on the sending thread, so that a host learns of a wrong value from this call (PORT_009). A
    // builder already checked every part; an owned value from elsewhere is checked by its type.
    if (value->root.type != type || value->graph != graph) {
        lastError() = std::string("Trying to send an unexpected type of value through port `") + port->name +
                      "`:\nExpecting " + typeText(type) + ", not " + typeText(value->root.type);
        return SendResult::Rejected;
    }
    PendingSend item;
    item.kind = PendingSend::Kind::Value;
    item.port = port;
    item.value = value;
    if (!enqueueSend(item)) return SendResult::NotAPort;
    owned.value = nullptr;   // queued
    return SendResult::Queued;
}

PortRuntime::SendResult PortRuntime::sendBuilder(PortInfo* port, eco_builder* b) {
    if (b == nullptr) return SendResult::NotAPort;
    if (embedapi::builderIsDirect(b)) return sendDirect(port, b);
    if (port == nullptr || kindOf(port) != kPortIn) {
        embedapi::builderFree(b);
        return SendResult::NotAPort;
    }
    if (const int status = embedapi::builderStatus(b); status != 0) {
        lastError() = std::string("Trying to send an unexpected type of value through port `") + port->name +
                      "`:\n" + embedapi::builderError(b);
        embedapi::builderFree(b);
        // A builder made for a port that was not then a registered incoming port says so.
        return status == ECO_BUILD_NOT_A_PORT ? SendResult::NotAPort : SendResult::Rejected;
    }
    eco_owned_value* o = embedapi::builderFinish(b);
    if (o == nullptr) {
        lastError() = std::string("Trying to send an unexpected type of value through port `") + port->name +
                      "`:\n" + lastError();
        return SendResult::Rejected;
    }
    return sendValue(port, reinterpret_cast<snapshot::Snapshot*>(o));
}

PortRuntime::SendResult PortRuntime::sendDirect(PortInfo* port, eco_builder* b) {
    struct Free {
        eco_builder* b;
        ~Free() { embedapi::builderFree(b); }
    } freeOnExit{b};
    auto refuse = [&](const std::string& why) {
        lastError() = std::string("Trying to send an unexpected type of value through port `") +
                      (port ? port->name : std::string("?")) + "`:\n" + why;
        return SendResult::Rejected;
    };
    if (port == nullptr || kindOf(port) != kPortIn) return SendResult::NotAPort;
    if (embedapi::builderPort(b) != port) {
        embedapi::lastErrorText() = "eco: a direct builder is sent to its own port";
        return refuse("a direct builder is sent to the port it was made for (ECO_BUILD_WRONG_PORT)");
    }
    // Finished in its delivery, where collections are allowed: the value, in the heap, queued as an emit's is; an
    // Int, Float or Char root raw with its kind (no box, REP_BOX_001).
    tg::Slot root{};
    if (embedapi::finishDirectSlot(b, &root) != 0) return refuse(embedapi::builderError(b));
    PendingSend item;
    item.kind = PendingSend::Kind::Heap;
    item.port = port;
    item.heap = root.bits;
    item.heapKind = static_cast<uint8_t>(root.kind);
    item.generation = Allocator::instance().heapGeneration();
    if (!enqueueSend(item)) return SendResult::NotAPort;
    return SendResult::Queued;
}

bool PortRuntime::sendBuffer(PortInfo* port, const uint8_t* data, size_t length, EcoPortRelease release,
                             void* ctx) {
    if (port == nullptr || (data == nullptr && length != 0)) return false;
    if (!isBytesIn(port)) return false;
    PendingSend item;
    item.kind = PendingSend::Kind::Bytes;
    item.port = port;
    item.length = length;
    if (release) {
        item.data = data;
        item.release = release;
        item.ctx = ctx;
    } else {
        item.copy.assign(data, data + length);
    }
    return enqueueSend(item);
}

int PortRuntime::emit(PortInfo* port, size_t capacity, EcoBytesFill fill, void* user) {
    if (port == nullptr || fill == nullptr || capacity > UINT32_MAX) return kEmitNotAPort;
    if (t_inHostFill) return kEmitNested;
    if (!isBytesIn(port)) return kEmitNotAPort;

    // The bytes to queue off the heap: a malloc'd buffer of at least `n` bytes,
    // which `sendBuffer` lends and the eco thread copies in.
    auto queueOffHeap = [&](uint8_t* buf, size_t n, bool fellBack) -> int {
        if (!sendBuffer(port, buf, n, &freeRelease, buf)) {
            // Only when the program stopped, or (tests only) its heap was reset, since the check above.
            std::free(buf);
            return kEmitNotAPort;
        }
        (fellBack ? emitStats_.fallback : emitStats_.offHeap).fetch_add(1, std::memory_order_relaxed);
        return kEmitQueued;
    };

    bool fellBack = false;
    // The thread-local is set only on the eco thread; the heap check is a backstop for a delivery made on a
    // thread with no heap (tests), where only the off-heap path is possible.
    if (t_inHostCallback && Allocator::instance().getCurrentThreadHeap() != nullptr) {
        // The direct path (PORT_010): the bytes are written into a new Bytes
        // value allocated without collecting, and nothing collects until the
        // value is queued, so it stays where it is.
        const bool forced = testForceOffHeap_.load();
        NoCollectBytes blank{hpFromBits(0), nullptr};
        if (capacity > 0 && !forced) {
            blank = Allocator::instance().tryAllocByteBufferNoCollect(capacity);
        }
        if (!forced && (capacity == 0 || blank.bytes != nullptr)) {
            size_t n;
            {
                HostFillScope filling;
                n = fill(blank.bytes, capacity, user);
            }
            if (n == kFillCancel) return kEmitCancelled;
            if (n > capacity) {
#if ECO_HEAP_VALIDATE
                portCrash("a fill function reported " + std::to_string(n) + " bytes written into " +
                          std::to_string(capacity) + " on port '" + port->name + "'");
#endif
                return kEmitOverrun;
            }

            // The form allocByteBuffer(n) would give the value.
            HPointer value = emptyBytes();
            if (n == capacity && n > 0) {
                value = blank.hp;
            } else if (n > 0) {
                if (isLargeLength(capacity) && isLargeLength(n) && 2 * n >= capacity) {
                    // A large header's size is only the logical length; the
                    // header has not survived a collection, so it may change.
                    static_cast<LargeByteHeader*>(Allocator::resolveFast(blank.hp))
                        ->header.size = static_cast<u32>(n);
                    value = blank.hp;
                    emitStats_.shrunk.fetch_add(1, std::memory_order_relaxed);
                } else {
                    NoCollectBytes exact = Allocator::instance().tryAllocByteBufferNoCollect(n);
                    if (exact.bytes == nullptr) {
                        uint8_t* buf = static_cast<uint8_t*>(std::malloc(n));
                        if (!buf) return kEmitNoMemory;
                        std::memcpy(buf, blank.bytes, n);
                        return queueOffHeap(buf, n, /*fellBack=*/true);
                    }
                    std::memcpy(exact.bytes, blank.bytes, n);
                    value = exact.hp;
                }
            }

            PendingSend item;
            item.kind = PendingSend::Kind::Heap;
            item.port = port;
            item.heap = encodeHP(value);
            item.generation = Allocator::instance().heapGeneration();
            // Refused only once the program has stopped; the value is then garbage.
            if (!enqueueSend(item)) return kEmitNotAPort;
            emitStats_.direct.fetch_add(1, std::memory_order_relaxed);
            return kEmitQueued;
        }
        fellBack = true;
    }

    // The off-heap path.
    uint8_t* buf = static_cast<uint8_t*>(std::malloc(capacity > 0 ? capacity : 1));
    if (!buf) return kEmitNoMemory;
    size_t n;
    {
        HostFillScope filling;
        n = fill(capacity > 0 ? buf : nullptr, capacity, user);
    }
    if (n == kFillCancel) {
        std::free(buf);
        return kEmitCancelled;
    }
    if (n > capacity) {
        std::free(buf);
#if ECO_HEAP_VALIDATE
        portCrash("a fill function reported " + std::to_string(n) + " bytes written into " +
                  std::to_string(capacity) + " on port '" + port->name + "'");
#endif
        return kEmitOverrun;
    }
    return queueOffHeap(buf, n, fellBack);
}

bool PortRuntime::enqueueSend(PendingSend& item) {
    // Acquired before the item is queued, so the event loop never sees an empty queue and no hold while a send is
    // in flight.
    HoldToken hold = Scheduler::instance().acquireHold(HoldKind::Port, "port.in");
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (!stopped_) {
            item.hold = hold;
            pendingSends_.push_back(std::move(item));
            queued = true;
        }
    }
    if (!queued) {
        // Refused: the program has stopped (dropPendingAtStop). Nothing was queued, and `item`'s resources stay
        // with the caller.
        Scheduler::instance().releaseHold(hold);
        return false;
    }
    Scheduler::instance().notifyWorkAvailableFromAsync();
    return true;
}

bool PortRuntime::subscribe(PortInfo* port, EcoValueCallback cb, void* user, EcoDestroyFn destroy) {
    if (port == nullptr || cb == nullptr) return false;
    auto sink = std::make_shared<PortSink>();
    sink->cb = cb;
    sink->user = user;
    // The subscription is installed only when the buffer is found empty. Until then deliveries on the eco thread
    // keep appending to the buffer, so this loop hands them over too, in order, and the eco thread does not call cb
    // while the flush runs. A flush is no delivery: `cb` gets owned cursors, on this thread.
    while (true) {
        std::vector<snapshot::Snapshot*> batch;
        {
            std::lock_guard<std::mutex> lock(portsMutex_);
            PortInfo& info = *port;
            if (info.registered && info.incoming) return false;
            if (info.everSubscribed || info.buffered.empty()) {
                sink->destroy = destroy;
                info.sinks.push_back(std::move(sink));
                info.everSubscribed = true;
                return true;
            }
            batch.swap(info.buffered);
        }
        for (snapshot::Snapshot* s : batch) {
            const embedapi::Rep cursor = embedapi::rootOf(s);
            cb(reinterpret_cast<const eco_value*>(&cursor), user);
            snapshot::unref(s);
        }
    }
}

bool PortRuntime::unsubscribe(PortInfo* port, EcoValueCallback cb, void* user) {
    if (port == nullptr) return false;
    // Dropped after the lock, so that its `destroy` runs with no lock held.
    std::shared_ptr<PortSink> victim;
    {
        std::lock_guard<std::mutex> lock(portsMutex_);
        auto& sinks = port->sinks;
        for (auto it = sinks.begin(); it != sinks.end(); ++it) {
            if ((*it)->cb == cb && (*it)->user == user) {
                victim = std::move(*it);
                sinks.erase(it);
                break;
            }
        }
    }
    return victim != nullptr;
}

int PortRuntime::portCount() {
    std::lock_guard<std::mutex> lock(portsMutex_);
    return static_cast<int>(registrationOrder_.size());
}

const char* PortRuntime::portName(int i) {
    std::lock_guard<std::mutex> lock(portsMutex_);
    if (i < 0 || i >= static_cast<int>(registrationOrder_.size())) {
        return nullptr;
    }
    // Valid for the rest of the process: registrations are never removed and the deque does not move its elements
    // as it grows.
    return registrationOrder_[static_cast<size_t>(i)].c_str();
}

int PortRuntime::isIncoming(const char* name) {
    if (name == nullptr) return -1;
    std::lock_guard<std::mutex> lock(portsMutex_);
    auto it = ports_.find(name);
    if (it == ports_.end() || !it->second.registered) return -1;
    return it->second.incoming ? 1 : 0;
}

}  // namespace Elm::Platform

// ---------------------------------------------------------------------------
// C ABI
// ---------------------------------------------------------------------------
//
// The port functions of eco_embed.h are written once, in eco_port_api.inc, and compiled twice: weak here, for
// programs that link this file without embed/eco_embed.cpp (the JIT test binary), and strong in eco_embed.cpp,
// whose symbols a shared-library link can export while EcoRuntimeStatic's are hidden (--exclude-libs). On Windows
// only this copy exists, not weak.
#if defined(_WIN32)
#define ECO_API_LINKAGE
#else
#define ECO_API_LINKAGE __attribute__((weak))
#endif
#include "eco_port_api.inc"

// The embedding library's copy reads the program's constant instead (eco_embed.cpp), which is known before start.
extern "C" ECO_API_LINKAGE uint32_t eco_flags_type(void) { return Elm::Platform::PlatformRuntime::flagsType(); }
#undef ECO_API_LINKAGE
