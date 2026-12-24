// A port's effect manager is built from ordinary closures, whose evaluators are in this file. They rely on what the
// generated code puts in a port's effect leaves (`Fx_Leaf`), where `home` is the port's name:
//
//   outgoing `port foo : payload -> Cmd msg`:         `foo p` is a leaf whose value is `p`, the payload itself
//   incoming `port bar : (payload -> msg) -> Sub msg`: `bar tagger` is a leaf whose value is `tagger`
//
// A manager's map function says what `Cmd.map` or `Sub.map` does to such a value. An outgoing port's `cmdMap` returns
// the payload unchanged, because a port command produces no message. An incoming port's `subMap` composes the new
// function with the tagger.
//
// An Int, Float or Char stays raw, with its slot kind beside it, from the leaf to the host's cursor and from the host's
// value to the tagger.
//
// Each manager's `onEffects` captures its port's handle as an unboxed Int, so dispatching an effect looks up no port by
// name.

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

/// Prints `message` to `stderr` and aborts the process.
[[noreturn]] void portCrash(const std::string& message);

/// Returns the 64-bit word that stores `h`.
inline uint64_t encodeHP(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

/// Returns the `HPointer` stored in the word `val`. The inverse of `encodeHP`.
inline HPointer decodeHP(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

/// Returns the address of the heap object `h`, or null if `h` is an embedded constant. The address is stale after a
/// collection.
inline void* resolveHP(HPointer h) {
    if (h.ptr_ind != 0) return nullptr;
    return Allocator::resolveFast(h);
}

/// Appends the elements of the list `list` to `elems`, first to last, each in its own kind, so that an Int, Float or
/// Char payload stays raw. Does not allocate on the Elm heap.
void gatherList(HPointer list, Elm::alloc::RootedElems& elems) {
    Elm::alloc::RootedListCursor cursor(list);
    Elm::Unboxable head;
    u8 kind;
    while (cursor.read(head, kind)) {
        elems.push(head, kind);
        cursor.advance();
    }
}

/// Appends the elements of `list`, an incoming port's list of taggers, to `slots`, first to last. Aborts the process if
/// one is a raw Int, Float or Char. Does not allocate on the Elm heap.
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

/// Sets `p.kind` from `p.registered` and `p.incoming`. The caller must hold `portsMutex_` and have stored `p.typeId`
/// already.
void publishKind(PortInfo& p) {
    p.kind.store(!p.registered ? kPortUnregistered : (p.incoming ? kPortIn : kPortOut), std::memory_order_release);
}

/// Returns the type `t` as text for a refusal message, or "a value" if it has none.
std::string typeText(uint32_t t) {
    std::string s = embedapi::typePrint(t);
    return s.empty() ? std::string("a value") : s;
}

/// Whether the calling thread is in a subscriber's callback made by a delivery, the one place where an emit may write
/// straight into the heap. `subscribe` does not set it for the calls it makes. Set it with `HostCallbackScope`.
thread_local bool t_inHostCallback = false;
/// A mark on the calling thread, from construction to destruction, that it is calling a subscriber in a delivery.
///
/// While it lasts `t_inHostCallback` is set, no collection may start unless an `AllowCollectScope` lifts the ban, and
/// the thread has a delivery id. Scopes nest, and an inner one keeps the outer delivery id. It must be destroyed on the
/// thread that made it, and cannot be copied or moved.
class HostCallbackScope {
public:
    /// Sets the mark, remembering its previous value.
    HostCallbackScope() : saved_(t_inHostCallback) { t_inHostCallback = true; }
    ~HostCallbackScope() { t_inHostCallback = saved_; }
    HostCallbackScope(const HostCallbackScope&) = delete;
    HostCallbackScope& operator=(const HostCallbackScope&) = delete;
private:
    bool saved_;
    NoCollectScope noCollect_;
    /// Gives borrowed cursors made in the callback the id by which they are refused once it is over.
    embedapi::DeliveryScope delivery_;
};

/// Returns the port whose handle an `onEffects` closure captured, as an unboxed Int, in the argument word `arg`.
inline PortInfo* capturedPort(void* arg) {
    return reinterpret_cast<PortInfo*>(arg);
}

// ---------------------------------------------------------------------------
// Port effect-manager evaluator closures
// ---------------------------------------------------------------------------

/// Evaluates a port manager's `init`: returns a task that succeeds with the Empty constant, which is the state of every
/// port manager.
void* portInitEvaluator(void* args[]) {
    (void)args;
    HPointer task = Scheduler::instance().taskSucceed(listNil());
    return reinterpret_cast<void*>(encodeHP(task));
}

/// Evaluates a port manager's `onSelfMsg` (router, message, state): returns a task that succeeds with the state
/// unchanged. Nothing here sends a port's manager such a message.
void* portOnSelfMsgEvaluator(void* args[]) {
    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = Scheduler::instance().taskSucceed(decodeHP(stateEnc));
    return reinterpret_cast<void*>(encodeHP(task));
}

/// Evaluates an outgoing port manager's `onEffects`: delivers each command's payload, then returns a task that succeeds
/// with the state unchanged.
///
/// The payloads are delivered last first, because that is the order Elm 0.19.1 gives: `Cmd.batch [ out 1, out 2 ]`
/// delivers 2, then 1. The list arrives here in the order of the batch.
///
/// The arguments, one captured and four from the call:
///   args[0] = the port's handle, an unboxed Int
///   args[1] = the router, not used
///   args[2] = the commands, a list of payloads, in which an Int, Float or Char is raw
///   args[3] = the subscriptions, not used
///   args[4] = the state
void* portOutgoingOnEffectsEvaluator(void* args[]) {
    PortInfo* port = capturedPort(args[0]);
    HPointer cmdList = decodeHP(reinterpret_cast<uint64_t>(args[2]));
    HPointer state = decodeHP(reinterpret_cast<uint64_t>(args[4]));

    // Rooted, because a direct builder used by a subscriber may collect.
    Elm::StackRootGuard loopGuard(&state);
    Elm::alloc::RootedElems values;
    gatherList(cmdList, values);
    for (size_t i = values.size(); i > 0; --i) {
        PortRuntime::instance().deliverOutgoing(port, values, i - 1);
    }

    HPointer task = Scheduler::instance().taskSucceed(state);
    return reinterpret_cast<void*>(encodeHP(task));
}

/// Evaluates an incoming port manager's `onEffects`: makes the subscriptions it is given the port's current ones, then
/// returns a task that succeeds with the state unchanged.
///
/// The arguments, one captured and four from the call:
///   args[0] = the port's handle, an unboxed Int
///   args[1] = the router, not used
///   args[2] = the commands, not used
///   args[3] = the subscriptions, a list with one tagger for each
///   args[4] = the state
void* portIncomingOnEffectsEvaluator(void* args[]) {
    PortInfo* port = capturedPort(args[0]);
    HPointer subList = decodeHP(reinterpret_cast<uint64_t>(args[3]));
    HPointer state = decodeHP(reinterpret_cast<uint64_t>(args[4]));

    PortRuntime::instance().setIncomingSubs(port, subList);

    HPointer task = Scheduler::instance().taskSucceed(state);
    return reinterpret_cast<void*>(encodeHP(task));
}

/// Evaluates an outgoing port's `cmdMap` (taggers, value): returns the value unchanged.
void* outgoingPortMapEvaluator(void* args[]) {
    return args[1];
}

/// Evaluates an incoming port's `subMap` (f, g): returns a new closure that computes `f (g v)` for its argument `v`. A
/// raw payload, message or value in between stays raw.
void* incomingPortMapEvaluator(void* args[]) {
    HPointer f = decodeHP(reinterpret_cast<uint64_t>(args[0]));
    HPointer g = decodeHP(reinterpret_cast<uint64_t>(args[1]));
    return reinterpret_cast<void*>(encodeHP(composeTaggers(f, g)));
}

/// Returns the closures of the effect manager for `port`, an incoming port if `incoming`. The map that such a port does
/// not use is the Empty constant. The words in the result are not rooted, so they are stale after the next call that
/// may collect. May collect.
PlatformRuntime::ManagerInfo buildPortManager(PortInfo* port, bool incoming) {
    HPointer initCl = listNil();
    HPointer onEffectsCl = listNil();
    HPointer onSelfMsgCl = listNil();
    HPointer mapCl = listNil();
    Elm::StackRootGuard guard(
        { &initCl, &onEffectsCl, &onSelfMsgCl, &mapCl });

    initCl = allocClosure(portInitEvaluator, 0);
    onSelfMsgCl = allocClosure(portOnSelfMsgEvaluator, 3);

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
    // Lets a mapped payload be gathered without a call, so that a raw one stays raw.
    info.cmdMapIsIdentity = !incoming;
    return info;
}

[[noreturn]] void portCrash(const std::string& message) {
    std::fprintf(stderr, "eco ports: %s\n", message.c_str());
    std::fflush(stderr);
    std::abort();
}

/// The duty to call a lent buffer's release function with `ctx`, once: at `fire`, or else on destruction. `release` is
/// null when there is nothing left to call, and setting it to null passes the duty on. It must not be copied.
struct ReleaseOnExit {
    EcoPortRelease release;
    void* ctx;
    /// Calls the release function now, if it is still to be called.
    void fire() {
        if (release) release(ctx);
        release = nullptr;
    }
    ~ReleaseOnExit() { fire(); }
};

/// The duty to drop one reference to an owned value, once: at `fire`, or else on destruction. `value` is null when
/// there is none to drop, and setting it to null passes the reference on. It must not be copied.
struct UnrefOnExit {
    snapshot::Snapshot* value;
    /// Drops the reference now, if it is still held.
    void fire() {
        if (value) snapshot::unref(value);
        value = nullptr;
    }
    ~UnrefOnExit() { fire(); }
};

/// Frees `p`, a buffer that an emit filled outside the heap. It is that buffer's release function.
void freeRelease(void* p) {
    std::free(p);
}

/// Returns whether a Bytes value of `length` bytes is a large one, with its bytes in a separate body. It must agree
/// with the test in `alloc::allocByteBuffer`.
bool isLargeLength(size_t length) {
    const size_t total = (sizeof(ByteBuffer) + length + 7) & ~static_cast<size_t>(7);
    return total >= Allocator::instance().getLargeObjectThreshold();
}

}  // namespace

// ---------------------------------------------------------------------------
// PortRuntime
// ---------------------------------------------------------------------------

PortRuntime& PortRuntime::instance() {
    // Never freed, so that it outlives any thread or static destructor that still uses it at exit.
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
    static bool installed = false;
    if (installed) return;
    installed = true;
    Scheduler::instance().registerAsyncSource([]() { ext::runQueued(); }, []() { return ext::hasQueued(); });
    Scheduler::instance().addStopHook([]() { ext::runQueued(); });
}

void PortRuntime::ensureRuntimeHooks() {
    ensureExternalReleases();
    if (!hooksInstalled_) {
        hooksInstalled_ = true;
        Scheduler::instance().registerAsyncSource(
            []() { PortRuntime::instance().drainPendingSends(); },
            []() { return PortRuntime::instance().hasPendingSends(); });
        Scheduler::instance().addStopHook(&PortRuntime::dropPendingAtStop);
    }

    // The slow form, because this may be the thread's first use of the heap, which makes the heap.
    RootSet& roots = Allocator::instance().getRootSetSlow();
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (scannerGeneration_ == gen) return;
    if (scannerGeneration_ != 0) {
        // The kept payloads and the lists belong to the program that is gone. Payloads still queued are left to
        // `drainPendingSends`, which drops every `Heap` payload from before the reset, and any other payload whose port
        // has not been registered again as an incoming one with a type it fits.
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
            // The values held by direct builders. Their stacks are in a list that belongs to the eco thread, which is
            // the thread this scanner runs on, and no root set reports them.
            dyn::ScannedStack::forEachWord([&](uint64_t& word) { evacuate(word); });
            // Taken after `portsMutex_` is released, as the two are never held together.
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

    // A manager of the same name would be replaced silently. This also finds a second registration of a port, whose
    // manager is there already.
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
    ensureRuntimeHooks();   // the list needs a root scanner in this heap generation
    std::lock_guard<std::mutex> lock(portsMutex_);
    if (!port || !port->incoming) return;
    port->subs = encodeHP(subsList);
}

void PortRuntime::deliverOutgoing(PortInfo* port, const HPointer& value) {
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
/// Returns the payload at `p`, whose type is `type`, as it is now. The result is not rooted, so a boxed one is stale
/// after a collection.
inline tg::Slot slotOf(const PortRuntime::PayloadRef& p, uint32_t type) {
    if (!p.elems) return tg::Slot{hpBits(*p.boxed), 0, type};
    const Unboxable u = p.elems->get(p.index);
    uint64_t bits;
    std::memcpy(&bits, &u, sizeof bits);
    return tg::Slot{bits, p.elems->kind(p.index), type};
}
}  // namespace

void PortRuntime::deliverOutgoingRef(PortInfo* port, PayloadRef payload) {
    // Declared first, so destroyed last: any `destroy` that dropping these references runs is called with the lock
    // released.
    std::vector<std::shared_ptr<PortSink>> sinksCopy;
    const uint32_t type = typeOf(port);
    {
        std::lock_guard<std::mutex> lock(portsMutex_);
        if (port->sinks.empty()) {
            if (!port->everSubscribed) {
                // Copied, because the heap value may move or die once this returns. Ending this at the first subscriber
                // keeps a port whose subscribers have all left from filling memory.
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
    for (const auto& sink : sinksCopy) callHostWithBoundary(*sink, port, payload, type);
}

// Must be neither inlined nor left by a tail call: the context captured here describes this function's frame, which
// must be live for as long as a collection in the callback may start its stack walk from it. The host's frames, which
// may have no unwind information, are then not walked.
__attribute__((noinline)) void PortRuntime::callHostWithBoundary(PortSink& sink, PortInfo* port, PayloadRef payload,
                                                                 uint32_t type) {
    StackUnwind::Context ctx{StackUnwind::NoCapture{}};
    StackUnwind::captureHere(ctx);
    ThreadLocalHeap* heap = Allocator::instance().getCurrentThreadHeap();
    if (heap == nullptr) {
        // Only in tests. With no heap there is nothing to collect and no root stack for the handle table of a
        // `DeliveryFrame`, so there are no pins or direct builders.
        HostCallbackScope scope;
        const embedapi::Rep cursor = embedapi::borrowed(slotOf(payload, type));
        sink.cb(reinterpret_cast<const eco_value*>(&cursor), sink.user);
        return;
    }
    // A walk from the outermost boundary leaves out every frame of an inner one too, so an inner call records none. For
    // tests, `ECO_TEST_NO_HOST_BOUNDARY=1` makes the walk ignore the boundary, while direct builders may still collect,
    // so that a test can show what the boundary is for.
    static const bool walkIgnoresBoundary = [] {
        const char* e = std::getenv("ECO_TEST_NO_HOST_BOUNDARY");
        return e != nullptr && e[0] == '1';
    }();
    heap->test_walk_ignores_boundary_ = walkIgnoresBoundary;
    const bool outermost = heap->hostBoundary() == nullptr;
    if (outermost) heap->setHostBoundary(&ctx);
    {
        // The payload is read here for the handle table, and again below for the cursor.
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
        // However this item ends, its value is dropped and its buffer released, unless a Bytes value has taken over
        // that release. Its hold is released last.
        ReleaseOnExit lent{item.release, item.ctx};
        UnrefOnExit owned{item.value};

        uint64_t subsEnc = 0;
        uint32_t portType;
        const EcoTypeGraph* portGraph;
        {
            std::lock_guard<std::mutex> lock(portsMutex_);
            // A heap reset (tests only) has unregistered the port.
            if (!port->registered || !port->incoming) continue;
            subsEnc = port->subs;
            portType = typeOf(port);
            portGraph = port->graph;
        }
        if (item.kind == PendingSend::Kind::Heap && item.generation != Allocator::instance().heapGeneration())
            continue;
        // The port may have been registered again, by another program with other types, since the payload was checked
        // (tests only). A `Heap` payload needs no such check, as its generation has been compared.
        if (item.kind == PendingSend::Kind::Value &&
            (item.value->graph != portGraph || item.value->root.type != portType))
            continue;
        if (item.kind == PendingSend::Kind::Bytes && embedapi::typeKind(portType) != ECO_BYTES) continue;

        HPointer subs = (subsEnc == 0) ? listNil() : decodeHP(subsEnc);
        // A boxed payload is in `payloadHP`, which is rooted. A raw one is in `payload` alone.
        HPointer payloadHP = listNil();
        KSlot payload = boxedSlot(listNil());
        Elm::StackRootGuard guard({ &subs, &payloadHP });

        if (item.kind == PendingSend::Kind::Heap) {
            // The scanner has not seen this value since it left the queue. Nothing has collected since then.
            payload = KSlot{item.heap, item.heapKind};
            if (payload.kind == 0) payloadHP = decodeHP(item.heap);
        } else if (item.kind == PendingSend::Kind::Bytes) {
            if (item.release && isLargeLength(item.length)) {
                // The value takes over the release: it reads the buffer in place.
                ext::Buffer* buf = ext::make(item.data, item.length, item.release, item.ctx, /*hostLent=*/true);
                lent.release = nullptr;
                payloadHP = Allocator::instance().allocExternalLarge(false, buf, item.data, item.length);
            } else {
                const uint8_t* data = item.release ? item.data : item.copy.data();
                payloadHP = allocByteBuffer(data, item.length);
                lent.fire();
            }
        } else {
            tg::Slot s = snapshot::materialize(*item.value);
            owned.fire();
            payload = KSlot{s.bits, static_cast<uint8_t>(s.kind)};
            if (payload.kind == 0) payloadHP = unboxableOf(payload).p;
        }

        // Last first, as Elm 0.19.1 applies a batch's subscriptions to one payload. The list is copied to `taggers`
        // first, so a message that changes the subscriptions does not affect this payload.
        Elm::alloc::RootedSlots taggers;
        gatherList(subs, taggers);
        for (size_t i = taggers.size(); i > 0; --i) {
            const KSlot arg[1] = {payload.kind == 0 ? boxedSlot(payloadHP) : payload};
            KSlot msg = callClosureK(taggers[i - 1], arg, 1);
            KSlotRoot msgRoot(msg);
            PlatformRuntime::instance().deliverToApp(msg);
        }
    }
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
        return Elm::alloc::boxElement(u, item.heapKind);   // the result has no room for a kind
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
    // The root's type is enough, because the parts of an owned value were checked against it when it was built or came
    // from the program. The graph is compared because the same id means another type in another program (tests only).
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
    owned.value = nullptr;   // the queue holds the reference now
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
        // The builder was made for a port that was not a registered incoming one at the time.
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

    // Queues the first `n` bytes of `buf`, a buffer from `malloc` that this takes over. `fellBack` says which count to
    // raise.
    auto queueOffHeap = [&](uint8_t* buf, size_t n, bool fellBack) -> int {
        if (!sendBuffer(port, buf, n, &freeRelease, buf)) {
            // The program has stopped, perhaps before this emit began, or, in tests, the heap was reset since the check
            // above.
            std::free(buf);
            return kEmitNotAPort;
        }
        (fellBack ? emitStats_.fallback : emitStats_.offHeap).fetch_add(1, std::memory_order_relaxed);
        return kEmitQueued;
    };

    bool fellBack = false;
    // A thread with no heap can be in a delivery only in tests.
    if (t_inHostCallback && Allocator::instance().getCurrentThreadHeap() != nullptr) {
        // Nothing collects from here until the value is queued, where the root scanner sees it, so it needs no root.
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

            // From here on the value gets the form, small or large, that `allocByteBuffer(n)` would give it.
            HPointer value = emptyBytes();
            if (n == capacity && n > 0) {
                value = blank.hp;
            } else if (n > 0) {
                if (isLargeLength(capacity) && isLargeLength(n) && 2 * n >= capacity) {
                    // The size in a large header is only the length of its body, not of the object, and this header has
                    // not been through a collection, so it may still change. A fill below half the capacity is copied,
                    // to give up the unused memory.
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
            // The value is then garbage.
            if (!enqueueSend(item)) return kEmitNotAPort;
            emitStats_.direct.fetch_add(1, std::memory_order_relaxed);
            return kEmitQueued;
        }
        fellBack = true;
    }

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
    // Before the item is queued, so that the event loop never finds a queue emptied and no hold while a send is under
    // way.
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
    // The subscription is made only when no kept payload is left. Until then, unless another subscription is made
    // first, a delivery on the eco thread keeps its payload for the next round here. So for this subscription `cb` gets
    // them in order and is not called on two threads at once. `subscribe` opens no delivery for these calls: unless it
    // is itself called inside one, collections are not held off, and an emit made in such a call goes off the heap.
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
    // Declared outside the lock, so that a `destroy` this runs is called with the lock released.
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
// The port functions of `eco_embed.h` are written once, in `eco_port_api.inc`, and compiled twice. This copy is for
// programs that link this file without `embed/eco_embed.cpp`, and is weak so that the one there is used if both are
// linked. The other copy exists because a shared library can export its symbols while those of the runtime's static
// library are hidden. On Windows this is the only copy, and is not weak.
#if defined(_WIN32)
/// The specifier of the C functions defined here and in `eco_port_api.inc`: none on Windows, where there is no other
/// copy of them.
#define ECO_API_LINKAGE
#else
/// The specifier of the C functions defined here and in `eco_port_api.inc`: weak, so that the copy in
/// `embed/eco_embed.cpp` is used if both are linked.
#define ECO_API_LINKAGE __attribute__((weak))
#endif
#include "eco_port_api.inc"

// Reads the type the program registered as it started. The copy in `embed/eco_embed.cpp` reads the program's
// `__eco_program_info`, and so knows the type before the start.
extern "C" ECO_API_LINKAGE uint32_t eco_flags_type(void) { return Elm::Platform::PlatformRuntime::flagsType(); }
#undef ECO_API_LINKAGE
