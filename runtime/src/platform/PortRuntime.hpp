// Elm ports let a program exchange values with the program that hosts it, and this component is the native
// runtime behind them (plans/native-port-values.md, PORT_*).
//
// An Elm port is declared in Elm source and has a name. An outgoing port sends values from the program to the
// host; an incoming port delivers values from the host to the program as messages. Each port is registered as its
// own effect manager with `PlatformRuntime`, keyed by the bare port name, so port names must be unique within a
// program and must not collide with any other effect manager. Port commands and subscriptions are therefore
// gathered and dispatched like any other effect, and this component supplies the closures that a port's manager
// is made of. A port is registered with the id of its payload type in the program's type graph.
//
// Two facts shape the rest. First, Elm code runs only on the eco thread, while a host may call in from any thread.
// So a host reaches an Elm value only through a cursor (embed/EcoValue.hpp): during a delivery, a *borrowed* cursor
// that reads the heap in place, valid for the call (HEAP_083); otherwise an *owned* value, a copy outside the heap
// (allocator/SnapshotSpace.hpp). A host gives a value as an owned value, which it built (a builder) or kept, and
// the eco thread copies it into the heap when it delivers it. Second, an incoming port keeps one Elm value between
// calls, the current list of taggers its subscriptions apply. The collector may move it, so this component reports
// it to the collector as a root.
//
// A port is named by a string only until it is resolved: its registry entry, `eco_port`, is its handle (PORT_011).
// Entries are never erased and do not move, so a handle stays valid for the life of the process, and every
// operation after registration, the port managers' included, works on the handle instead of the name.
//
// A subscriber is a host callback attached to an outgoing port. Payloads sent on an outgoing port before it has
// ever had a subscriber are kept as owned values and handed, in order, to the first subscriber on the thread that
// subscribes; two threads subscribing at once may split them. Once a port has had a subscriber, a payload sent
// while it has none is dropped.
//
// A port whose payload type is `Bytes` is an ordinary port with two fast paths for incoming payloads: a buffer the
// host lends (copied once into the heap), and an emit, whose fill function writes the bytes straight into a new
// heap Bytes when it is made inside an outgoing callback (PORT_010).
//
// The C functions at the end, `eco_port_*`, are the host-facing form of the host API here.
#ifndef ECO_PLATFORM_PORT_RUNTIME_HPP
#define ECO_PLATFORM_PORT_RUNTIME_HPP

#include "allocator/Heap.hpp"
#include "allocator/RootedSlots.hpp"
#include "platform/Liveness.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct eco_value;
struct eco_owned_value;
struct eco_builder;

namespace Elm {
struct EcoTypeGraph;
namespace snapshot {
struct Snapshot;
}
}  // namespace Elm

namespace Elm::Platform {

// A host function that receives the payloads sent on an outgoing port, the same signature as
// `eco_value_callback` in `eco/eco_embed.h`: a cursor at the payload, valid only during the call, and the `user`
// pointer it was subscribed with. It runs on the eco thread while the port's commands are dispatched (a delivery),
// or, for payloads kept before the port's first subscriber, on the thread that subscribed (with an owned cursor).
using EcoValueCallback = void (*)(const eco_value* payload, void* user);

// A host function that takes back a buffer it lent to `sendBuffer`, called with the `ctx` given there.
using EcoPortRelease = void (*)(void* ctx);

// A host function called once with a subscriber's `user` pointer when no delivery can reach the subscriber any
// more, the same signature as `eco_destroy_fn` in `eco/eco_embed.h`.
using EcoDestroyFn = void (*)(void* user);

// A host function that writes at most `capacity` bytes to `out` and returns how many it wrote, or `kFillCancel` to
// send nothing, the same signature as `eco_bytes_fill` in `eco/eco_embed.h`.
using EcoBytesFill = size_t (*)(uint8_t* out, size_t capacity, void* user);

// What a fill function returns to send nothing (`ECO_FILL_CANCEL`).
constexpr size_t kFillCancel = static_cast<size_t>(-1);

// A port's kind as the host API reports it, the `ECO_PORT_*` values of `eco/eco_embed.h`.
enum PortKindCode : int {
    kPortUnregistered = 0,
    kPortIn = 1,
    kPortOut = 2,
};

// The results of `PortRuntime::emit`, the `ECO_EMIT_*` values of `eco/eco_embed.h`.
enum EmitCode : int {
    kEmitQueued = 0,
    kEmitNotAPort = 1,
    kEmitCancelled = 2,
    kEmitOverrun = 3,
    kEmitNested = 4,
    kEmitNoMemory = 5,
};

struct PortSink;

}  // namespace Elm::Platform

// A port's registry entry, which is also its handle (PORT_011). It is made by the first `PortRuntime::get` or
// subscription that names the port, or by its registration, whichever comes first, and is never destroyed or
// moved. Every field but `name`, `kind` and `typeId` is guarded by `PortRuntime::portsMutex_`.
struct eco_port {
    std::string name;  // Set when the entry is made; never changes.
    // The port's PortKindCode and payload type id: stored, release, `typeId` before `kind`, whenever the port is
    // registered; loaded, acquire, by the handle operations, which therefore check a port without the mutex.
    std::atomic<int> kind{Elm::Platform::kPortUnregistered};
    std::atomic<uint32_t> typeId{0xFFFFFFFFu};
    const Elm::EcoTypeGraph* graph = nullptr;  // The graph `typeId` belongs to.
    bool registered = false;
    bool incoming = false;
    uint64_t subs = 0;  // Encoded HPointer of the tagger list; 0 until the first `setIncomingSubs`.
    std::vector<std::shared_ptr<Elm::Platform::PortSink>> sinks;  // Subscribers of an outgoing port.
    std::vector<Elm::snapshot::Snapshot*> buffered;               // Payloads sent before the first subscriber.
    bool everSubscribed = false;  // Set by the first subscription; buffering stops from then on.
};

namespace Elm::Platform {

using PortInfo = ::eco_port;

/**
 * One subscriber of an outgoing port: its callback and `user` pointer, and the function that is called with
 * `user` when the subscriber can no longer be reached. Subscribers are held by `shared_ptr`, and a delivery holds
 * its own references while it calls them, so the last reference, and with it `destroy`, goes only after any
 * delivery in progress has returned.
 */
struct PortSink {
    EcoValueCallback cb = nullptr;
    void* user = nullptr;
    EcoDestroyFn destroy = nullptr;  // Set once the subscription has been made.
    ~PortSink() {
        if (destroy) destroy(user);
    }
};

/**
 * The single per-process registry of ports, through which the eco thread and host threads exchange port payloads.
 *
 * The first group of functions is called on the eco thread by the kernel functions and port effect managers. The
 * host API may be called from any thread. Registrations are never removed, so once a port is registered it stays
 * registered for the rest of the process (or, in tests, until a heap reset).
 */
class PortRuntime {
public:
    // Returns the single `PortRuntime`, creating it on first use. It is never destroyed.
    static PortRuntime& instance();

    // ---- eco-thread API (kernel exports / port effect managers) ----

    // Registers `name` as an incoming (or outgoing) port whose payloads have the type `typeId` of the registered
    // type graph, and registers its effect manager with `PlatformRuntime`. Allocates, so it may collect.
    //
    // Prints a message to `stderr` and aborts the process if an effect manager, including another port, is already
    // registered as `name`. The first registration also installs the root scanner, the scheduler async source and
    // the stop hook this component relies on.
    void registerIncoming(const std::string& name, uint32_t typeId);
    void registerOutgoing(const std::string& name, uint32_t typeId);

    // Makes `subsList`, a list of taggers, the subscriptions of the incoming port `port`, replacing any earlier
    // list. Each tagger turns a payload into a message for the program. Does nothing if `port` is not an incoming
    // port.
    void setIncomingSubs(PortInfo* port, HPointer subsList);

    // Sends the payload `value` on the outgoing port `port`: calls each of its subscribers with a borrowed cursor
    // at it, keeps an owned copy if the port has never had a subscriber, and drops it otherwise. `value` is a
    // rooted slot (it is read again for each subscriber).
    //
    // The subscribers are called on the eco thread without this registry's locks held and with no collection
    // allowed (HEAP_083). A subscriber removed by another thread during the call may still be called once after it
    // has been unsubscribed; its `destroy` waits for that call.
    void deliverOutgoing(PortInfo* port, const HPointer& value);
    // As above, for element `i` of `vals`, in its own kind: an Int, Float or Char payload is delivered and buffered
    // raw (PORT_002). The element is read again for each subscriber, never held by value.
    void deliverOutgoing(PortInfo* port, const Elm::alloc::RootedElems& vals, size_t i);
    // An outgoing payload, read where it is kept each time it is needed (a collection may move it): element
    // `index` of `elems` in its own kind, or, with no `elems`, the caller's boxed slot `*boxed`. Roots nothing.
    struct PayloadRef {
        const Elm::alloc::RootedElems* elems = nullptr;
        size_t index = 0;
        const HPointer* boxed = nullptr;
    };

    // Processes the payloads queued when it starts, oldest first, on the eco thread: makes each payload's heap
    // value (copying an owned value or a lent buffer in, or taking the Bytes value an emit built), applies each of
    // the port's taggers to it, and delivers each message to the program with `PlatformRuntime::deliverToApp`.
    // Releases each payload's hold once it has been processed. Payloads queued meanwhile wait for the next call,
    // which the event loop is woken for. Runs Elm code, so it may collect.
    void drainPendingSends();
    // Returns whether any payload is queued. May be called from any thread.
    bool hasPendingSends();

    // ---- host API (any thread) ----

    // Returns the handle of the port named `name`, making its registry entry if no registration or subscription
    // has named it yet, or null if `name` is null. The handle stays valid for the rest of the process (PORT_011).
    PortInfo* get(const char* name);
    // Returns the PortKindCode of `port`, or -1 if it is null. Does not lock.
    static int kindOf(const PortInfo* port);
    // Returns the payload type id of `port`, or 0xFFFFFFFF before it registers. Does not lock.
    static uint32_t typeOf(const PortInfo* port);

    // What a send did with a payload: the `0`/`1`/`2` results of `eco_port_send_value`.
    enum class SendResult {
        Queued,      // queued for the eco thread
        NotAPort,    // a null argument, the port is not a registered incoming port, or the program has stopped
        Rejected,    // the value is not of the port's payload type; see `lastError`
    };

    // Queues the owned value `value` for the incoming port `port` and wakes the event loop, which copies it into
    // the heap later on the eco thread as `drainPendingSends` describes. Takes the caller's reference in every case.
    // A value of another type than the port's payload type is refused, with the reason in `lastError`.
    //
    // Each queued payload holds a `HoldKind::Port` hold from before it is queued until it has been processed, so
    // the event loop does not finish while it waits.
    SendResult sendValue(PortInfo* port, snapshot::Snapshot* value);

    // Finishes the builder `b` and sends its value, as `sendValue`. Frees the builder in every case; a builder that
    // fails is refused, with its error in `lastError`.
    SendResult sendBuilder(PortInfo* port, eco_builder* b);

    // The message of the last refusal on the calling thread: a send that was refused, flags `eco_app_start`
    // refused, a value read or a build that failed. Each thread has its own; it is overwritten by the next refusal
    // there.
    static std::string& lastError();

    // Queues the `length` bytes at `data` for the incoming port `port`, whose payload type is `Bytes`, and wakes
    // the event loop. Returns false, and queues nothing, if `port` is null, `data` is null with a nonzero `length`,
    // or `port` is not a registered incoming port of payload type `Bytes`.
    //
    // With a `release` function the buffer is lent, not copied: the caller keeps `data` valid and unchanged until
    // the eco thread calls `release(ctx)`, once, after copying the bytes into the Elm heap or dropping them, at the
    // latest when the program stops. With a null `release` the bytes are copied before this returns. When this
    // returns false, `release` is not called.
    bool sendBuffer(PortInfo* port, const uint8_t* data, size_t length, EcoPortRelease release, void* ctx);

    // Has `fill` write at most `capacity` bytes and queues them for the incoming port `port`, whose payload type is
    // `Bytes`, as `eco_port_emit` describes (PORT_010). Returns an `EmitCode`.
    //
    // Inside an outgoing callback on the eco thread the bytes are written straight into a new Bytes value,
    // allocated without collecting, and the value is queued; when it cannot be allocated without collecting, and
    // everywhere else, they are written into a malloc'd buffer that the eco thread copies in, as a lent
    // `sendBuffer` payload.
    int emit(PortInfo* port, size_t capacity, EcoBytesFill fill, void* user);

    // Subscribes `cb`, called with `user`, to the payloads sent on the outgoing port `port`. Returns false if
    // `port` or `cb` is null or `port` is a registered incoming port, and true otherwise.
    //
    // `port` need not be registered yet: a host may subscribe before the program registers its ports. If the port
    // has never had a subscriber, this first calls `cb` with the payloads kept so far, in order, as owned values,
    // on the calling thread, before the subscription takes effect. Subscribing the same `cb` and `user` twice makes
    // two subscriptions.
    //
    // `destroy`, if not null, is called with `user` exactly once, after the subscription has been removed and no
    // delivery can call `cb` again, with no lock of this registry held; it is not called when this returns false.
    bool subscribe(PortInfo* port, EcoValueCallback cb, void* user, EcoDestroyFn destroy);
    // Removes one subscription of `cb` with `user` from the outgoing port `port`, and returns whether there was
    // one. `cb` may still be called once more if a delivery is in progress on another thread; its `destroy` runs
    // after that call.
    bool unsubscribe(PortInfo* port, EcoValueCallback cb, void* user);

    // Introspection. A port counts once its registration has run; a name known only from a subscription or `get`
    // does not.

    // Returns the number of registered ports.
    int portCount();
    // Returns the name of the `i`th port registered, counting from 0, or a null pointer if `i` is out of range.
    // The string stays valid for the rest of the process.
    const char* portName(int i);
    // Returns 1 if `name` is a registered incoming port, 0 if it is a registered outgoing port, and -1 if it is
    // neither or is null.
    int isIncoming(const char* name);

    // ---- tests only ----

    // How the emits so far were made: written into the heap inside a callback, written off the heap outside one,
    // or off the heap inside one because the heap could not supply the bytes without collecting.
    struct EmitStats {
        std::atomic<uint64_t> direct{0};
        std::atomic<uint64_t> offHeap{0};
        std::atomic<uint64_t> fallback{0};
        std::atomic<uint64_t> shrunk{0};  // Direct emits whose short fill kept the large value, shrunk in place.
    };
    const EmitStats& emitStats() const { return emitStats_; }
    // Makes emits inside a callback act as if the heap could not supply their bytes, so that they fall back.
    void setEmitForceOffHeapForTest(bool on) { testForceOffHeap_.store(on); }
    // Removes the newest queued Heap payload (an emit's or a direct build's) and returns its value, or the Empty
    // constant when there is none, releasing its hold. The value is unrooted: root it before allocating.
    HPointer takeQueuedHeapForTest();
    // Tests only: the slot kind of the newest queued Heap item (0 boxed, 1 Int, 2 Float, 3 Char), or -1 when
    // none is queued. Leaves the queue as it is.
    int queuedHeapKindForTest();
    // Makes the next `drainPendingSends` run a minor and a major collection before it processes anything, and
    // abort unless the first queued value an emit built has moved, which shows the root scanner reports it.
    void setCollectAtNextDrainForTest(bool on) { testCollectAtDrain_.store(on); }

private:
    // Creates an empty registry; used only by `instance`.
    PortRuntime();

    // Calls `sink` with a cursor at the payload `value` (a rooted slot) of type `type`, through the transition frame
    // (HEAP_096): captures this frame's context and records it as the thread's host boundary when no outer one is,
    // makes the delivery's handle table and id, opens the callback scope with direct-builder calls allowed to
    // collect at its depth, and, when the sink returns, expires the direct builders made in it.
    void deliverOutgoingRef(PortInfo* port, PayloadRef payload);
    void callHostWithBoundary(PortSink& sink, PortInfo* port, PayloadRef payload, uint32_t type);
    // Sends the direct builder `b`'s value, finished in the heap, as a Heap payload; frees `b` in every case.
    SendResult sendDirect(PortInfo* port, eco_builder* b);

    // Registers `name` (incoming or not) with the type `typeId`; the body of the two registrations.
    void registerPort(const std::string& name, bool incoming, uint32_t typeId);
public:
    // Installs, once, the scheduler async source and stop hook that run external bodies' queued releases
    // (ExternalBody.hpp, HEAP_097). Called when ports or flags first appear; on the eco thread.
    static void ensureExternalReleases();
private:
    // Installs, once, the scheduler async source made of `drainPendingSends` and `hasPendingSends` and the stop
    // hook `dropPendingAtStop`, and, once per heap generation, the root scanner that reports every port's tagger
    // list, and every queued value an emit built, to the collector. A heap reset (tests only) loses the scanner
    // with the old root set; the first call after it drops every port's tagger list and kept payloads, which belong
    // to the dead program, and marks every port unregistered, so that the next program can register it again. Not
    // synchronised: it must be called on the eco thread.
    void ensureRuntimeHooks();
    // Appends `name` to `registrationOrder_` unless it is already there (a port registered again after a heap
    // reset). Requires `portsMutex_`.
    void noteRegistered(const std::string& name);
    // Returns the registry entry of `name`, making it if needed. Requires `portsMutex_`.
    PortInfo& entryLocked(const std::string& name);
    // Drops every queued payload, handing back lent buffers, dropping owned values and releasing holds; the
    // scheduler's stop hook.
    static void dropPendingAtStop();

    // Guards ports_, registrationOrder_ and every PortInfo field but `name`, `kind` and `typeId`. The collector's
    // root scanner takes this mutex, so the eco thread must not hold it across an allocation.
    std::mutex portsMutex_;
    // The registry. Entries are never erased, and an unordered_map does not move its elements, so a PortInfo* is a
    // stable handle.
    std::unordered_map<std::string, PortInfo> ports_;
    // Port names in registration order. A deque, so that growing it moves no element and portName can return
    // c_str() pointers that stay valid.
    std::deque<std::string> registrationOrder_;

    // Guards pendingSends_. Never held across an allocation or together with portsMutex_.
    std::mutex pendingMutex_;
    /**
     * One payload queued by a send or an emit, with the HoldKind::Port hold it owns until drainPendingSends has
     * processed it. A Value payload is an owned value (one reference, `value`). A Bytes payload is either lent
     * (`data`, `length`, and the `release` that hands it back) or copied into `copy`. A Heap payload is the value
     * an emit or a direct build made, in heap generation `generation`: `heap` is an encoded HPointer when
     * `heapKind` is 0, reported by the root scanner while it is queued, and otherwise a raw Int, Float or Char
     * (`heapKind` 1 to 3, a direct build's primitive root), which no scanner sees.
     */
    struct PendingSend {
        enum class Kind : uint8_t { Value, Bytes, Heap };
        Kind kind = Kind::Value;
        PortInfo* port = nullptr;
        HoldToken hold = kNoHold;
        snapshot::Snapshot* value = nullptr;
        const uint8_t* data = nullptr;
        size_t length = 0;
        EcoPortRelease release = nullptr;
        void* ctx = nullptr;
        std::vector<uint8_t> copy;
        uint64_t heap = 0;
        uint8_t heapKind = 0;
        uint64_t generation = 0;
    };
    std::deque<PendingSend> pendingSends_;
    // Takes a `HoldKind::Port` hold for `item`, queues it and wakes the event loop, and returns true; or, once the
    // program has stopped, queues nothing and returns false, leaving `item`'s resources with the caller.
    bool enqueueSend(PendingSend& item);
    // Set by `dropPendingAtStop` and cleared by the next registration, under `pendingMutex_`: while set, nothing
    // more is queued, so nothing is left queued with its buffer unreleased after the program has stopped.
    bool stopped_ = false;
    // Clears `stopped_`: a program is registering its ports.
    void reopenQueue();
    // Whether `port` is a registered incoming port of payload type `Bytes`.
    static bool isBytesIn(const PortInfo* port);

    bool hooksInstalled_ = false;  // Set by ensureRuntimeHooks; read and written on the eco thread only.
    // The heap generation whose root set has the scanner; 0 before the first. Eco thread only.
    uint64_t scannerGeneration_ = 0;

    EmitStats emitStats_;
    std::atomic<bool> testForceOffHeap_{false};
    std::atomic<bool> testCollectAtDrain_{false};
};

}  // namespace Elm::Platform

// The host-facing C functions declared in eco/eco_embed.h, each a thin wrapper over the PortRuntime function of the
// same purpose (eco_port_api.inc). The definitions in PortRuntime.cpp are weak on non-Windows targets, so the ones in
// embed/eco_embed.cpp take precedence wherever both are linked.
extern "C" {
const char* eco_last_error(void);
int eco_port_count(void);
const char* eco_port_name(int i);
int eco_port_is_incoming(const char* port);
eco_port* eco_port_get(const char* name);
int eco_port_kind(const eco_port* port);
const char* eco_port_get_name(const eco_port* port);
uint32_t eco_port_type(const eco_port* port);
int eco_port_subscribe_value(eco_port* port, Elm::Platform::EcoValueCallback cb, void* user,
                             Elm::Platform::EcoDestroyFn destroy);
int eco_port_unsubscribe_value(eco_port* port, Elm::Platform::EcoValueCallback cb, void* user);
int eco_port_send_value(eco_port* port, eco_owned_value* value);
int eco_port_send_builder(eco_port* port, eco_builder* b);
int eco_port_send_buffer(eco_port* port, const uint8_t* data, size_t length, Elm::Platform::EcoPortRelease release,
                         void* ctx);
int eco_port_emit(eco_port* port, size_t capacity, Elm::Platform::EcoBytesFill fill, void* user);
eco_builder* eco_builder_for_port(const eco_port* port);
eco_builder* eco_builder_new_direct(const eco_port* port);
}

#endif  // ECO_PLATFORM_PORT_RUNTIME_HPP
