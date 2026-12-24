// An Elm program exchanges values with its host, the program it is embedded in, through ports, and this component is
// where those values pass between the host's threads and the *eco thread*, the one thread that runs Elm code.
//
// A port is declared in Elm source and has a name. An outgoing port sends values from the program to the host, and an
// incoming port delivers values from the host to the program as messages. A value sent on a port is a *payload*. Each
// port has one payload type, given by its id in the program's type graph. To the rest of the platform each port is an
// effect manager of its own, registered with `PlatformRuntime` under the bare port name, so a port may not share its
// name with another port or with any other effect manager. Port commands and subscriptions are therefore gathered and
// dispatched like other effects, and this component supplies the closures a port's manager is made of.
//
// Three facts shape the rest.
//
// The first is that a host may call in from any thread, while only the eco thread may touch the Elm heap. So a host
// reads an Elm value only through a cursor (`embed/EcoValue.hpp`). While the eco thread is handing it an outgoing
// payload, which is a *delivery*, the cursor is *borrowed*: it reads the heap in place, during that call only.
// Otherwise it reads an *owned* value, a copy outside the heap (`allocator/SnapshotSpace.hpp`). In the other direction,
// a payload from a host waits in a queue until the eco thread applies the port's subscriptions to it, first taking it
// into the heap unless it is there already or is a raw Int, Float or Char. An incoming payload that finds no
// subscriptions is dropped.
//
// The second is that the collector finds roots by walking the stack, and may be unable to walk across a host's frames.
// So no collection may start during a delivery. The exception is a call of a direct builder, which writes a value
// straight into the heap: a collection it needs starts its stack walk at the code that called the host.
//
// The third is that the collector may move an Elm value. This component reports to it as roots the heap values it keeps
// between calls: each incoming port's list of taggers, the functions by which its subscriptions turn a payload into a
// message, and the queued payloads that are already in the heap.
//
// A port is known by name only until it is looked up. Its registry entry, `eco_port`, is its handle. Entries are never
// erased and do not move, so a handle is valid for the rest of the process, and a host may get one before the port is
// registered.
//
// A subscriber is a host callback attached to an outgoing port. Payloads sent before a port has ever had a subscriber
// are kept as owned values, where a copy can be made, and handed in order to the first one, on the thread that
// subscribes. If two threads subscribe at once they may be split between the two. Once a port has had a subscriber, a
// payload sent while it has none is dropped.
//
// A port whose payload type is `Bytes` has two more ways in. The host can lend a buffer, which a large payload is read
// from in place, or it can *emit*: supply a function that fills the payload, which inside a delivery writes straight
// into the heap when the memory can be had without a collection.
//
// The C functions at the end are the form in which a host calls the host API here.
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

/// A host function that receives a payload sent on an outgoing port. It has the signature of `eco_value_callback` in
/// `eco/eco_embed.h`.
///
/// `payload` is a cursor at the payload, valid only during the call, and `user` is the pointer given to `subscribe`.
/// The function runs on the eco thread, with a borrowed cursor, while the port's commands are dispatched. For payloads
/// kept from before the port's first subscriber it runs on the subscribing thread, with a cursor at an owned value. No
/// lock of this component is held, so it may call the host API. It must not throw: the steps that follow its call, such
/// as clearing the heap's host boundary after a delivery, would be skipped.
using EcoValueCallback = void (*)(const eco_value* payload, void* user);

/// A host function that takes back a buffer lent to `PortRuntime::sendBuffer`, called with the `ctx` given there.
/// `sendBuffer` says when.
using EcoPortRelease = void (*)(void* ctx);

/// A host function that disposes of a subscriber's `user` pointer, as `eco_destroy_fn` in `eco/eco_embed.h`. It is
/// called once, when no delivery can reach the subscriber any more, on the thread that unsubscribed it, or on the eco
/// thread if a delivery was still using the subscriber then.
using EcoDestroyFn = void (*)(void* user);

/// A host function that writes at most `capacity` bytes to `out` and returns how many it wrote, or `kFillCancel` to
/// send nothing. It has the signature of `eco_bytes_fill` in `eco/eco_embed.h`. It is called during
/// `PortRuntime::emit`, on the same thread, with the `user` given there. `out` is valid only during the call, and may
/// be null when `capacity` is 0.
using EcoBytesFill = size_t (*)(uint8_t* out, size_t capacity, void* user);

/// The number a fill function returns to send nothing, the same as `ECO_FILL_CANCEL`.
constexpr size_t kFillCancel = static_cast<size_t>(-1);

/// The kind of a port as the host API reports it. The values are those of `ECO_PORT_*` in `eco/eco_embed.h`, so they
/// must not be renumbered.
enum PortKindCode : int {
    kPortUnregistered = 0,
    kPortIn = 1,
    kPortOut = 2,
};

/// The result of `PortRuntime::emit`. The values are those of `ECO_EMIT_*` in `eco/eco_embed.h`, so they must not be
/// renumbered.
enum EmitCode : int {
    kEmitQueued = 0,
    kEmitNotAPort = 1,   ///< Also a null fill, a capacity of 4 GiB or more, or a program that has stopped.
    kEmitCancelled = 2,  ///< The fill function returned `kFillCancel`.
    kEmitOverrun = 3,    ///< The fill function returned more than the capacity.
    kEmitNested = 4,     ///< Called from inside a fill function or a String segment callback.
    kEmitNoMemory = 5,   ///< A buffer outside the heap could not be allocated.
};

struct PortSink;

}  // namespace Elm::Platform

/// A port's registry entry, whose address is the port's handle.
///
/// The first call of `PortRuntime::get` with a port's name makes its entry. Registration makes that call too. An entry
/// is never destroyed or moved, so a pointer to one is valid for the rest of the process.
/// `PortRuntime::portsMutex_` guards the reading and writing of every member but `name`, `kind` and `typeId`.
struct eco_port {
    std::string name;  ///< Set when the entry is made, and not changed after.
    /// The port's `PortKindCode`. Registration stores it after `typeId`, with release order, so a thread that loads a
    /// registered kind with acquire order also sees the type. The two can therefore be read without the mutex. A heap
    /// reset (tests only) sets it back to `kPortUnregistered`.
    std::atomic<int> kind{Elm::Platform::kPortUnregistered};
    /// The id of the payload type, or 0xFFFFFFFF until the port is first registered. See `kind`.
    std::atomic<uint32_t> typeId{0xFFFFFFFFu};
    const Elm::EcoTypeGraph* graph = nullptr;  ///< The graph `typeId` belongs to. Not owned; null until registration.
    bool registered = false;
    bool incoming = false;
    uint64_t subs = 0;  ///< The tagger list, as an encoded `HPointer` the collector updates; 0 for none.
    std::vector<std::shared_ptr<Elm::Platform::PortSink>> sinks;  ///< An outgoing port's subscribers, in order.
    std::vector<Elm::snapshot::Snapshot*> buffered;               ///< Kept payloads, one reference each.
    bool everSubscribed = false;  ///< Once set, no payload is kept in `buffered` any more.
};

namespace Elm::Platform {

/// The name this component uses for a port's registry entry.
using PortInfo = ::eco_port;

/// One subscriber of an outgoing port.
///
/// It is shared by the port and by each delivery that may still call it, and its destructor passes `user` to `destroy`.
/// So `destroy` runs when the subscriber has been removed and the last such delivery has let go of it. It must not be
/// copied, which would run `destroy` twice.
struct PortSink {
    /// Called with each payload.
    EcoValueCallback cb = nullptr;
    void* user = nullptr;            ///< The host's, not used here; may be null.
    EcoDestroyFn destroy = nullptr;  ///< May be null. Set only once the subscription is made.
    ~PortSink() {
        if (destroy) destroy(user);
    }
};

/// The process's registry of ports, and the queue through which payloads from the host reach the eco thread.
///
/// There is one, which `instance` returns. The functions of the first group, apart from `hasPendingSends`, are for the
/// eco thread. The kernel functions, the ports' effect managers and the scheduler call that group. Those of the host
/// API may be called from any thread. A port stays registered for the rest of the process or, in tests, until a heap
/// reset.
class PortRuntime {
public:
    /// Returns the process's `PortRuntime`, making it on first use. It is never destroyed. May be called from any
    /// thread.
    static PortRuntime& instance();

    // ---- For kernel functions, port effect managers and the scheduler ----

    /// Registers `name` as an incoming port whose payloads have the type `typeId` of the type graph in use now, and
    /// registers the port's effect manager with `PlatformRuntime`. May collect.
    ///
    /// Prints a message to `stderr` and aborts the process if an effect manager, another port's included, is already
    /// registered as `name`. If an earlier stop closed the queue of incoming payloads, this opens it again.
    void registerIncoming(const std::string& name, uint32_t typeId);
    /// Registers `name` as an outgoing port, in the way `registerIncoming` registers an incoming one.
    void registerOutgoing(const std::string& name, uint32_t typeId);

    /// Makes `subsList`, a list of taggers, the subscriptions of the incoming port `port`, in place of any earlier
    /// list. Each tagger turns a payload into a message for the program. The list is kept, and reported to the
    /// collector as a root. Does nothing if `port` is null or not an incoming port.
    void setIncomingSubs(PortInfo* port, HPointer subsList);

    /// Sends the payload `value` on the outgoing port `port`, which must not be null: calls each subscriber in
    /// subscription order, with a borrowed cursor at it. If the port has never had a subscriber, it keeps an owned copy
    /// instead, or drops the payload with a message on `stderr` if no copy can be made. Otherwise, with no subscriber,
    /// it drops the payload.
    ///
    /// `value` must be a root, or a constant, because it is read again for each subscriber: a direct builder used by an
    /// earlier one may have collected. No other collection may start in a subscriber, and one that does aborts the
    /// process.
    ///
    /// The subscribers are called with no lock of this component held. The list of them is taken before the first call,
    /// so one that is unsubscribed meanwhile, by another subscriber or on another thread, may still be called once
    /// more. Its `destroy` waits for this function to finish with it.
    void deliverOutgoing(PortInfo* port, const HPointer& value);
    /// Sends element `i` of `vals` on `port`, as the other overload sends a value. An Int, Float or Char is sent, and
    /// kept, raw.
    void deliverOutgoing(PortInfo* port, const Elm::alloc::RootedElems& vals, size_t i);
    /// The place an outgoing payload is read from, each time it is needed.
    ///
    /// It is element `index` of `elems`, in that element's own kind, or, if `elems` is null, the heap word at `*boxed`.
    /// It owns and roots nothing, and what it points at must outlive it.
    struct PayloadRef {
        const Elm::alloc::RootedElems* elems = nullptr;
        size_t index = 0;
        const HPointer* boxed = nullptr;
    };

    /// Delivers the payloads that are queued when it is called, oldest first. For each, it makes the payload's heap
    /// value, unless the payload has one already or is a raw Int, Float or Char, applies the port's taggers to the
    /// payload, last subscription first, as Elm 0.19.1 does, and passes each message to
    /// `PlatformRuntime::deliverToApp`. Runs Elm code, so it may collect.
    ///
    /// A payload queued meanwhile waits for the next call, for which the event loop is woken. So a program and a host
    /// that keep answering each other cannot keep the event loop in here. Each payload's hold is released once the
    /// payload has been delivered or dropped. One is dropped if its port has no subscriptions, and may be if a heap
    /// reset (tests only) came between.
    void drainPendingSends();
    /// Returns whether a payload is queued. May be called from any thread. Does not call the scheduler, so the
    /// scheduler may call it with its lock held.
    bool hasPendingSends();

    // ---- The host API, for any thread ----
    //
    // The sends, `sendValue` to `emit`, take the scheduler's lock. They must not be called where it may already be
    // held: in the scheduler's activity hook, or in an async source's `ready` predicate.

    /// Returns the handle of the port named `name`, or null if `name` is null. The port need not be registered: a name
    /// that is new here gets an entry. The handle is valid for the rest of the process.
    PortInfo* get(const char* name);
    /// Returns the `PortKindCode` of `port`, or -1 if `port` is null. Takes no lock.
    static int kindOf(const PortInfo* port);
    /// Returns the payload type id of `port`, or 0xFFFFFFFF if `port` is null or has not been registered yet. Takes no
    /// lock.
    static uint32_t typeOf(const PortInfo* port);

    /// What became of a payload given to `sendValue` or `sendBuilder`.
    enum class SendResult {
        Queued,      ///< It is queued for the eco thread.
        /// An argument is null, the port is not a registered incoming one, or the program has stopped. Also a builder
        /// that `eco_builder_for_port` made already failed, because its port was not a registered incoming one then.
        NotAPort,
        Rejected,    ///< The value is not one the port takes; `lastError` has the reason.
    };

    /// Queues the owned value `value` for the incoming port `port` and wakes the event loop, which delivers it as
    /// `drainPendingSends` describes. Takes over the caller's reference on `value`, whatever the result.
    ///
    /// A value whose type is not the port's payload type is refused here, on the calling thread, so that the host
    /// learns of it from this call. A queued payload has a `HoldKind::Port` hold, taken before it is queued, so the
    /// event loop does not end for want of work while one waits. A requested stop still ends it, and a payload that is
    /// queued then is dropped.
    SendResult sendValue(PortInfo* port, snapshot::Snapshot* value);

    /// Sends the value built by `b` on `port`, and frees `b`, whatever the result.
    ///
    /// The value of a snapshot builder is sent as `sendValue` sends one. That of a direct builder is already an
    /// `HPointer`, or a raw Int, Float or Char, and is queued as it is. A direct builder must be sent within its
    /// delivery and to the port it was made for, or it is rejected. So is a builder that has failed or is not finished,
    /// except that one which `eco_builder_for_port` made already failed, because its port was not a registered incoming
    /// one, gives `NotAPort`.
    SendResult sendBuilder(PortInfo* port, eco_builder* b);

    /// Returns the calling thread's text for its last recorded failure, empty if there has been none. A rejected send
    /// records one, and so do a read of a value, a build and a set of flags that fail. A send that gives `NotAPort`
    /// need not, and a success does not clear the text.
    ///
    /// Each thread has its own. The reference is valid until the thread ends, and the text until the thread's next
    /// failure.
    static std::string& lastError();

    /// Queues the `length` bytes at `data` for the incoming port `port`, whose payload type is `Bytes`, and wakes the
    /// event loop. `length` must be less than 4 GiB, which is not checked.
    ///
    /// If `release` is null, the bytes are copied before this returns. Otherwise the buffer is lent: `data` must stay
    /// valid and unchanged until `release(ctx)` is called, which happens at most once. A payload below the size of a
    /// large object (8 KiB by default) is copied when it is delivered, and released then, on the eco thread. The Bytes
    /// value of a larger one reads the buffer in place, and the release comes when nothing holds the value any more, on
    /// the thread that `allocator/ExternalBody.hpp` describes. A payload discarded because the program stopped, or
    /// because a heap reset (tests only) came between, is released then, on the eco thread. One that finds no
    /// subscriptions is released as a delivered one is.
    ///
    /// Returns false, having queued nothing and without calling `release`, if `port` is null or not a registered
    /// incoming port of type `Bytes`, if `data` is null and `length` is not 0, or if the program has stopped.
    bool sendBuffer(PortInfo* port, const uint8_t* data, size_t length, EcoPortRelease release, void* ctx);

    /// Has `fill`, called with `user`, write at most `capacity` bytes, and queues them for the incoming port `port`,
    /// whose payload type is `Bytes`. Returns an `EmitCode`.
    ///
    /// If this is called on the eco thread during a delivery, `fill` writes into a new Bytes value in the heap. That
    /// value is queued or, after a short fill, perhaps a copy of the bytes written. Otherwise, or if the heap cannot
    /// supply the memory without a collection, `fill` writes into a buffer from `malloc`, which is queued as
    /// `sendBuffer` queues a lent one.
    ///
    /// `fill` is called at most once, and not at all if the arguments or the port are refused, if the emit is nested,
    /// or if there is no memory for the buffer it would write into. After a short fill `kEmitNoMemory` is still
    /// possible, if there is no memory for the copy. Whether the program has stopped is checked only after `fill` has
    /// returned, and the bytes are then lost. In a build with `ECO_HEAP_VALIDATE`, a fill that reports more than
    /// `capacity` bytes aborts the process.
    int emit(PortInfo* port, size_t capacity, EcoBytesFill fill, void* user);

    /// Subscribes `cb`, called with `user`, to the payloads sent on the outgoing port `port`. Returns false if `port`
    /// or `cb` is null or `port` is a registered incoming port, and true otherwise.
    ///
    /// `port` need not be registered yet, so a host may subscribe before the program starts. If the port has never had
    /// a subscriber, this first calls `cb` on the calling thread with each payload kept so far, in order, and the
    /// subscription takes effect once none is left. Subscribing the same `cb` and `user` twice makes two subscriptions.
    ///
    /// `user` is kept, may be null, and must stay valid until the subscription has been removed and no delivery is
    /// using it. `destroy`, if not null, is called with `user` at that point, once, with no lock of this component
    /// held. It is not called if this returns false.
    bool subscribe(PortInfo* port, EcoValueCallback cb, void* user, EcoDestroyFn destroy);
    /// Removes the oldest subscription of `cb` with `user` from the outgoing port `port`, and returns whether there was
    /// one. Returns false if `port` is null.
    ///
    /// `cb` may still be called once more by a delivery that has already begun, on another thread or, if this is called
    /// from a subscriber, on this one. The subscription's `destroy` runs before this returns, unless a delivery that
    /// has already begun still refers to the subscriber, as when a subscriber removes itself during a delivery. It then
    /// runs when the last such delivery ends.
    bool unsubscribe(PortInfo* port, EcoValueCallback cb, void* user);

    // Introspection. A port counts once it has been registered. A name known only from `get` does not.

    /// Returns how many ports have been registered in this process, those a heap reset (tests only) has unregistered
    /// included.
    int portCount();
    /// Returns the name of the `i`th port registered, counting from 0, or null if `i` is out of range. The string is
    /// valid for the rest of the process.
    const char* portName(int i);
    /// Returns 1 if `name` is a registered incoming port, 0 if it is a registered outgoing port, and -1 if it is
    /// neither or is null.
    int isIncoming(const char* name);

    // ---- For tests, though present in every build ----

    /// Counts of the payloads that `emit` has queued, by the way each was made.
    struct EmitStats {
        std::atomic<uint64_t> direct{0};    ///< Written into the heap, in a delivery.
        std::atomic<uint64_t> offHeap{0};   ///< Written off the heap, outside a delivery or on a thread with no heap.
        std::atomic<uint64_t> fallback{0};  ///< In a delivery, but off the heap, which could not supply the bytes.
        /// Direct emits that kept a large value and reduced its length, whether or not it was then queued.
        std::atomic<uint64_t> shrunk{0};
    };
    /// Returns the counts, which go on changing. The reference is valid for the rest of the process.
    const EmitStats& emitStats() const { return emitStats_; }
    /// Turns on or off, for emits made in a delivery, acting as if the heap could not supply their bytes, so that they
    /// are written off the heap.
    void setEmitForceOffHeapForTest(bool on) { testForceOffHeap_.store(on); }
    /// Removes the newest queued payload of kind `Heap` (see `PendingSend`), releases its hold, and returns its value,
    /// or the Empty constant if there is none. A raw Int, Float or Char is boxed, which may collect. The result is not
    /// rooted, so it may be stale after the next call that may collect. Eco thread only.
    HPointer takeQueuedHeapForTest();
    /// Returns the slot kind of the newest queued payload of kind `Heap` (0 boxed, 1 Int, 2 Float, 3 Char), or -1 if
    /// there is none.
    int queuedHeapKindForTest();
    /// Turns on or off a check at the next `drainPendingSends`: it first runs a minor and a major collection, and
    /// aborts the process unless the oldest queued payload that is a boxed heap value has moved, or if there is none. A
    /// move shows that the collector was told of the value.
    void setCollectAtNextDrainForTest(bool on) { testCollectAtDrain_.store(on); }

private:
    /// Creates an empty registry. Called only by `instance`.
    PortRuntime();

    /// Sends `payload` on `port`. The body of both forms of `deliverOutgoing`, which state the contract.
    void deliverOutgoingRef(PortInfo* port, PayloadRef payload);
    /// Calls `sink` with a borrowed cursor at `payload`, whose type is `type`, as one delivery on `port`.
    ///
    /// Around the call it records this function's own frame as the heap's host boundary, the point where the stack walk
    /// of a collection in the callback starts, unless an outer call has recorded one. It allows direct builders to
    /// collect, and those made in the callback expire when it returns. On a thread with no heap the callback gets only
    /// its cursor.
    void callHostWithBoundary(PortSink& sink, PortInfo* port, PayloadRef payload, uint32_t type);
    /// Finishes the direct builder `b`, queues its value for `port`, and frees `b`, whatever the result. `b` must not
    /// be null. `port` may be.
    SendResult sendDirect(PortInfo* port, eco_builder* b);

    /// Registers `name` as an incoming port if `incoming`, else as an outgoing one. The body of the two registrations.
    void registerPort(const std::string& name, bool incoming, uint32_t typeId);
public:
    /// Arranges, once in the process, for the queued releases of lent memory (`ext::runQueued`) to run on each pass of
    /// the event loop, and when the loop ends because a stop was requested. Eco thread only.
    static void ensureExternalReleases();
private:
    /// Prepares what registrations and tagger lists rely on. Eco thread only.
    ///
    /// The first call makes `drainPendingSends` an async source of the scheduler and `dropPendingAtStop` a stop hook.
    /// The first call in each heap generation registers the root scanner, because a heap reset (tests only) discards
    /// the old one with its root set. After such a reset it also marks every port unregistered and drops the tagger
    /// lists and kept payloads, which belonged to the program that is gone. Subscribers stay.
    void ensureRuntimeHooks();
    /// Appends `name` to `registrationOrder_`, unless it is there already, as it is for a port registered again after a
    /// heap reset. The caller must hold `portsMutex_`.
    void noteRegistered(const std::string& name);
    /// Returns the registry entry of `name`, making it if there is none. The caller must hold `portsMutex_`. The
    /// reference is valid for the rest of the process.
    PortInfo& entryLocked(const std::string& name);
    /// Closes the queue, so that later sends are refused, and drops every payload in it, giving up each one's lent
    /// buffer, owned value and hold. It is a stop hook of the scheduler.
    static void dropPendingAtStop();

    /// Guards `ports_`, `registrationOrder_`, and every member of an `eco_port` but `name`, `kind` and `typeId`. The
    /// root scanner takes it, so the eco thread must not hold it across an allocation in the Elm heap.
    std::mutex portsMutex_;
    /// The registry, by port name. Entries are never erased, and an `unordered_map` does not move its elements, so the
    /// address of one is a lasting handle.
    std::unordered_map<std::string, PortInfo> ports_;
    /// The names of the ports registered, in order. A deque does not move its elements as it grows at the end, so the
    /// strings `portName` returns stay valid.
    std::deque<std::string> registrationOrder_;

    /// Guards `pendingSends_` and `stopped_`. The root scanner takes it, so the eco thread must not hold it across an
    /// allocation in the Elm heap. The scheduler calls `hasPendingSends`, which takes it, with its own lock held, so
    /// nothing may call the scheduler while holding it. It is never held together with `portsMutex_`.
    std::mutex pendingMutex_;
    /// One payload from the host, waiting for the eco thread, with the hold it owns until it has been delivered or
    /// dropped.
    ///
    /// `kind` says which of the other members count. A `Value` is an owned value, on which `value` is one reference.
    /// `Bytes` are lent (`data`, `length`, and `release` with its `ctx`) or, if `release` is null, held in `copy`. A
    /// `Heap` payload is a value that an emit or a direct builder made in heap generation `generation`: `heap`, of kind
    /// `heapKind`. Destroying the struct does not release the hold, the reference or the lent buffer: whoever takes one
    /// off the queue must.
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
        uint64_t heap = 0;     ///< An encoded `HPointer`, a root while queued, or the bits of a raw value.
        uint8_t heapKind = 0;  ///< The slot kind of `heap`: 0 for an `HPointer`, 1 Int, 2 Float, 3 Char.
        uint64_t generation = 0;
    };
    /// The queue, oldest first. Guarded by `pendingMutex_`.
    std::deque<PendingSend> pendingSends_;
    /// Takes a hold for `item`, queues it, moving from it, and wakes the event loop. Returns true, or false if the
    /// program has stopped, when nothing is queued and the caller keeps what `item` refers to. May be called from any
    /// thread that does not hold the scheduler's lock.
    bool enqueueSend(PendingSend& item);
    /// Whether a stop has closed the queue. While it is set nothing is queued, so no payload can be left there with its
    /// buffer unreleased. Guarded by `pendingMutex_`.
    bool stopped_ = false;
    /// Lets payloads be queued again, for a program that is registering its ports.
    void reopenQueue();
    /// Returns whether `port` is a registered incoming port of payload type `Bytes`. `port` may be null.
    static bool isBytesIn(const PortInfo* port);

    bool hooksInstalled_ = false;  ///< Whether the scheduler has the async source and stop hook. Eco thread only.
    /// The heap generation whose root set has the scanner, or 0 before the first. Eco thread only.
    uint64_t scannerGeneration_ = 0;

    /// See `emitStats`.
    EmitStats emitStats_;
    std::atomic<bool> testForceOffHeap_{false};    ///< See `setEmitForceOffHeapForTest`.
    std::atomic<bool> testCollectAtDrain_{false};  ///< See `setCollectAtNextDrainForTest`.
};

}  // namespace Elm::Platform

// The port functions of the C API, whose contracts are in `eco/eco_embed.h`. Most are thin wrappers over the
// `PortRuntime` function of the same purpose. The definitions here (`eco_port_api.inc`) are weak, so that those in
// `embed/eco_embed.cpp` are used where both are linked, except on Windows, where these are the only ones.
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
