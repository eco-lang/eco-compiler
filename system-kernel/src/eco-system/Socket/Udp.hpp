//===- Udp.hpp - UDP sockets on the IoReactor -----------------------------===//
//
// Elm programs exchange datagrams, messages that each travel in one piece, through the module `Socket.Udp`. This
// component does that work for native code: it has the sockets, the record of the tasks that wait on them, and the
// step functions of the Tasks. The C functions that compiled Elm code calls are in UdpExports.cpp, and the
// `onMessage` subscriptions are kept by the effect manager, `UdpManager`.
//
// A UDP socket is used from two threads. Once bound, the socket itself belongs to the reactor thread (`IoReactor`),
// where a `UdpHandler` owns its fd, reads it, writes it and changes its multicast membership. What Elm code can see
// belongs to the eco thread, the thread that runs the Elm scheduler: the table of sockets, the tasks waiting on them,
// and the datagrams nobody has taken yet. The eco thread reaches a handler only by submitting commands to the reactor,
// and a handler answers only by posting `SocketEvent`s, which the socket event drain passes to the functions
// registered for them on the eco thread. Neither carries a reference to the Elm heap.
//
// Receiving is driven by demand. A handler reads from its socket only while it is unlimited or has credit. It is
// *unlimited* while the socket has `onMessage` subscribers, and it keeps a *credit*, a count of the datagrams wanted
// besides. A *parked receive*, a `Socket.Udp.receive` task that is waiting for a datagram, adds one to the credit when
// it parks, and takes one back if it is killed. Each datagram read and passed on uses up one, if there is any. With
// neither credit nor subscribers the handler stops reading, so datagrams that arrive stay in the operating system's
// buffer.
//
// Delivery happens on the eco thread. A datagram that arrives there is appended to the socket's *held FIFO*, which is
// then served from the front. Each datagram goes to the oldest parked receive, or, when none is parked, to every
// `onMessage` tagger of the socket. It stays held while there is neither, as when the receive it was read for has been
// killed meanwhile. The FIFO keeps at most `kMaxHeldDatagrams` datagrams and drops the oldest beyond that. A receive
// that starts while datagrams are held takes the oldest at once.
//
// Sends and multicast membership changes are commands to the handler, which reports the end of each with one `OpDone`
// event. `SocketTables` handles that event and completes the task. Datagrams go out in the order the sends reached the
// handler: one that finds the socket's send buffer full waits, and those after it wait behind it.
//
// A hold is what keeps the program running while something can still happen (Liveness.hpp has the rule). An open
// socket has none of its own, and neither does a held datagram. A bind, a parked receive, a send and a membership
// change each have one, named by the resume token of the waiting task, until the task is completed or, for a receive,
// killed. An open socket named by an `onMessage` subscription has one more, its subscription hold.
//
// The table belongs to one heap generation (`currentHeapGeneration`) and contains no Elm heap values. The first call of
// `udpTables` after the generation has changed submits a close for every handler of the old heap and empties the table.
// The old holds need no release, because the scheduler voids them when it first sees the new heap, and the socket event
// drain drops the events that the old handlers still post.
//
// Where the reactor could not start, which includes Windows, a bind fails with ENOSYS, so no socket is ever opened.
// The other operations then find no socket: they fail with ECANCELED, except a close, which succeeds.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_UDP_HPP
#define ECO_SYSTEM_SOCKET_UDP_HPP

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SocketUtil.hpp"
#include "eco-system/Socket/SocketEvents.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Eco::System {

// --- Reactor side --------------------------------------------------------------

/// The reactor's side of one bound UDP socket. It owns the fd, reads datagrams while it is unlimited or has credit,
/// sends in order, and changes multicast membership.
///
/// A handler must be held by `std::shared_ptr`, because `start` registers a shared reference to it with the reactor.
/// Apart from the constructor and the destructor, its member functions must be called on the reactor thread, which
/// other threads reach with `IoReactor::submit`. It reports results as `SocketEvent`s that carry the heap generation it
/// was made with: a `Datagram` for each datagram it reads and does not drop, an `OpDone` for each send and membership
/// change, and one `UdpClosed` when it closes. Once closed it reads nothing more, and fails every later send and
/// membership change with ECANCELED.
///
/// The handler owns its fd from construction until `close`, which closes it. The reactor keeps a registered handler
/// alive until then. A handler that is destroyed without having been closed, which is therefore one that was never
/// registered, closes the fd in its destructor and posts nothing. It cannot be copied or moved.
class UdpHandler final : public IoHandler {
public:
    /// The size of the receive buffer, in bytes. A longer datagram is dropped. `udpBindOn` also asks for socket send
    /// and receive buffers of at least this size.
    static constexpr size_t kMaxDatagram = 65536;
    /// How long, in milliseconds, the handler stops reading after an unexpected `recvmsg` error, or after the reactor
    /// failed to change what it watches the fd for. It then tries again.
    static constexpr int64_t kBackoffMs = 100;

    /// Creates the handler of `fd`, a bound, non-blocking datagram socket, which it owns from now on. Nothing is read
    /// until `start`.
    ///
    /// `socketId` identifies the socket in the `Datagram` and `UdpClosed` events, `gen` is the heap generation that
    /// every event carries, and `isV6` says whether `fd` is an IPv6 socket.
    UdpHandler(int fd, int64_t socketId, uint64_t gen, bool isV6);
    ~UdpHandler() override;

    // --- Reactor thread (submit) ------------------------------------------------
    /// Registers the handler with the reactor, which keeps a reference to it until `close`, and watches the fd for
    /// reading if it is unlimited or has credit, and for writing if a send is queued. Does nothing if the handler is
    /// closed or already registered.
    void start();
    /// Adds `n`, which may be negative, to the credit, the number of datagrams to read while not unlimited. A credit
    /// that would fall below 0 becomes 0. Does nothing once closed.
    void addCredit(int64_t n);
    /// Turns unlimited receiving on or off. While it is on, the handler reads whatever the credit is. Does nothing
    /// once closed.
    void setUnlimited(bool on);
    /// Sends `data` as one datagram to `address` and `port`, after the sends already queued, and posts one `OpDone`
    /// for `token` when the operating system has accepted it or the send has failed. Success says nothing about
    /// arrival.
    ///
    /// On an IPv6 socket an IPv4 destination is replaced by its IPv4-mapped address, ::ffff:a.b.c.d. On an IPv4 socket
    /// an IPv6 destination fails with EAFNOSUPPORT. An `address` that is not an IP address, or a `port` outside 0 to
    /// 65535, fails with EINVAL. These two failures are reported at once, ahead of sends still queued. A failure's
    /// message is "send <CODE> <address>:<port>".
    void send(uint64_t token, std::string address, int64_t port, std::string data);
    /// Joins (`join` true) or leaves the multicast group `group`, and posts one `OpDone` for `token`. It does not wait
    /// for queued sends.
    ///
    /// `iface` chooses the network interface. It must be empty or an address of the same family as `group`. An address
    /// of the other family fails with EINVAL, as does a `group` that is not an IP address. For IPv4 `iface` is the
    /// interface's address, and an empty one leaves the choice to the operating system. For IPv6 only its scope counts,
    /// the part after the '%', which gives the interface index, or 0 if there is none. An empty `iface` then means the
    /// scope of `group`. A failure's message is "addMembership <CODE>" or "dropMembership <CODE>".
    void membership(uint64_t token, bool join, std::string group, std::string iface);
    /// Closes the socket: fails every queued send with ECANCELED, removes the handler from the reactor, closes the fd
    /// and posts `UdpClosed`. Does nothing if the handler is already closed.
    void close();

    void onReady(bool readable, bool writable, bool errorOrHangup) override;
    void onTimer() override;
    void onCloseAll() override;

    UdpHandler(const UdpHandler&) = delete;
    UdpHandler& operator=(const UdpHandler&) = delete;

private:
    /// One datagram waiting for the socket to accept it.
    struct SendReq {
        uint64_t token;
        SockAddr to;
        std::string data;
        std::string what;   ///< The destination as "address:port", for the error message.
    };

    /// Returns whether the handler should read now: it is open, is not backing off, and has credit or is unlimited.
    bool canReceive() const;
    /// Asks the reactor to watch the fd for reading if `canReceive`, and for writing if a send is queued. If that
    /// fails, stops reading for `kBackoffMs`, after which `onTimer` asks again. Does nothing if the handler is closed
    /// or not registered.
    void updateInterest();
    /// Reads datagrams while `canReceive`, until the socket has none ready, and posts a `Datagram` for each that fits
    /// the buffer. An unexpected error stops reading for `kBackoffMs`. The caller must call `updateInterest`
    /// afterwards.
    void receiveLoop();
    /// Sends the queued datagrams in order until the queue is empty or the socket's send buffer is full, and posts an
    /// `OpDone` for each that was sent or failed. The caller must call `updateInterest` afterwards.
    void serviceSends();
    /// Posts the `OpDone` for `token`: success when the errno `err` is 0, and otherwise a failure with the message
    /// "<syscall> <CODE>", followed by " <what>" when `what` is not empty. `syscall` must not be null.
    void postOpDone(uint64_t token, int err, const char* syscall, const std::string& what);

    int fd_;   ///< -1 once closed.
    const int64_t socketId_;
    const uint64_t gen_;
    const bool isV6_;

    // Reactor thread only.
    int64_t credit_ = 0;
    bool unlimited_ = false;
    bool backoff_ = false;   ///< Reading is paused until the backoff timer fires.
    bool closed_ = false;
    std::deque<SendReq> sendQ_;
    std::vector<char> buf_;
};

// --- Bind ---------------------------------------------------------------

/// The outcome of a bind: the bound socket and its address, or why the bind failed.
///
/// It is made to be carried from a pool worker to the eco thread, and may be dropped on the way without leaking the
/// socket: it owns `fd` while that is not -1, and its destructor closes it. Code that takes the fd over must set `fd`
/// to -1. A result can be moved, which hands the fd over and leaves -1 behind, but not copied.
struct UdpBindResult {
    int fd = -1;                 ///< The bound socket, or -1 after a failure or once taken over.
    bool isV6 = false;           ///< Whether `fd` is an IPv6 socket.
    SockEndpoint bound;          ///< The address the socket is bound to.
    std::string code, message;   ///< The failure. An empty `code` means success.

    UdpBindResult() = default;
    /// Takes over the socket of `o`, leaving `o.fd` at -1.
    UdpBindResult(UdpBindResult&& o) noexcept;
    /// Closes the socket this result owns, if any, and takes over that of `o`, leaving `o.fd` at -1. Assigning a
    /// result to itself changes nothing.
    UdpBindResult& operator=(UdpBindResult&& o) noexcept;
    UdpBindResult(const UdpBindResult&) = delete;
    UdpBindResult& operator=(const UdpBindResult&) = delete;
    ~UdpBindResult();
};

/// Creates a non-blocking, close-on-exec datagram socket of the family of `address`, and binds it to `address` and
/// `port`. It uses no Elm heap value, so it may run on a pool worker.
///
/// `reuseAddress` sets SO_REUSEADDR, and SO_REUSEPORT too on macOS. `broadcast` sets SO_BROADCAST. On an IPv6 socket
/// IPV6_V6ONLY is set to `ipv6Only`. If the socket's send or receive buffer is smaller than `UdpHandler::kMaxDatagram`
/// bytes, it asks for that size. A failure to set SO_BROADCAST fails the bind. A failure to set any of the others is
/// ignored.
///
/// The `bound` address is read back from the socket, which gives the port chosen when `port` is 0. If it cannot be
/// read, `address` and `port` are returned as they are. A failure's message is "bind <CODE> <address>:<port>". An
/// `address` that is not an IP address, or a `port` outside 0 to 65535, fails with EINVAL. On Windows the function
/// always fails with the code ENOTSUP and a message saying that sockets are not supported.
UdpBindResult udpBindOn(const std::string& address, int64_t port, bool reuseAddress,
                        bool broadcast, bool ipv6Only);

// --- Eco-thread table -------------------------------------------------------------

/// The eco thread's record of one UDP socket and of the work waiting on it.
struct UdpEntry {
    std::shared_ptr<UdpHandler> handler;   ///< Not null in an entry that is in the table.
    SockEndpoint bound;
    /// The resume tokens of the parked receives, oldest first. Each also names the hold of its task.
    std::deque<uint64_t> parkedReceives;
    /// The `Datagram` events nobody has taken yet, oldest first: the held FIFO.
    std::deque<SocketEvent> held;
    /// The subscription hold, or `kNoHold` if there is none.
    HoldToken subHold = kNoHold;
    bool subscribed = false;               ///< Whether the handler was last told to be unlimited.
    bool closed = false;                   ///< `udpCloseBody` has run. `UdpClosed` then removes the entry.
};

/// The most datagrams a socket's held FIFO keeps. When another arrives, the oldest is dropped. It bounds the memory
/// that datagrams nobody takes can use.
constexpr size_t kMaxHeldDatagrams = 64;

/// The UDP sockets of one heap generation, by socket id. A closed socket stays in it until its `UdpClosed` arrives.
struct UdpTables {
    std::unordered_map<int64_t, UdpEntry> sockets;
    int64_t nextId = 1;   ///< The id for the next socket. A heap reset does not restart it, so no id is reused.
    uint64_t gen = 0;     ///< The heap generation the table belongs to.
    bool init = false;    ///< False until the first use sets `gen`.
};

/// Returns the table of the current heap generation. If the generation has changed since the last call, it first
/// submits a close for each old socket and empties the table. There is one table, which is never destroyed, so the
/// reference stays valid. Eco thread only.
UdpTables& udpTables();
/// Returns the entry of socket `id`, which may be closed, or null if there is none. The pointer is valid until the
/// entry is erased or the table is emptied. Running Elm code, the scheduler or the socket event drain can do either, so
/// look the entry up again afterwards. Eco thread only.
UdpEntry* findUdp(int64_t id);

/// Sets up the delivery of socket events: `Datagram` and `UdpClosed` to this component, and, through
/// `ensureSocketTables`, `OpDone` to `SocketTables`. Must be called before a handler can post an event. Calling it
/// again changes nothing. Eco thread only.
void ensureUdpTables();

/// Brings every socket in line with the current `onMessage` subscriptions, as `udpManagerHasSubscribers` reports them.
/// It takes or releases each socket's subscription hold, and turns unlimited receiving on or off in the handler of each
/// open socket that has gained its first subscriber or lost its last. The hold of a closed socket is released.
///
/// It calls no tagger. When a subscribed socket has held datagrams, it asks the socket event drain to deliver them on
/// its next pass. Eco thread only.
void udpTablesSyncSubscriptions();

/// Withdraws the parked receive with resume token `token` and takes back its credit, and returns whether it was still
/// parked. It is the `CancelFn` of a receive's kill handle: after true the kill handle releases the receive's hold,
/// and after false whoever took the receive off the queue does. Eco thread only.
bool cancelParkedReceive(uint64_t token);

// --- Kernel bodies --------------------------------------------------

// The step functions of the Tasks that the exports in UdpExports.cpp return. Each is called on the eco thread when its
// Task runs. `captured` is what the export stored in the Task: a heap value whose layout is agreed by hand between the
// export and the body, or, for the functions that take a `uint64_t`, the socket id itself as a raw Int. A function that
// takes `resume` completes the Task by passing a finished Task to that closure, at once or later, and returns the kill
// handle, `()` where a kill cancels nothing. An exception in one of these functions fails the Task with the code EIO,
// if it is not completed yet, or is fatal in `udpCloseBody`, whose Task cannot fail.

/// Binds a socket with `udpBindOn` on a pool worker, and on success adds it to the table and succeeds with
/// `( socketId, ( address, port ) )`, the bound address. Fails with ENOSYS if the reactor did not start. A bind has no
/// kill handle, so once started it runs to its end.
HPointer udpBindBody(HPointer captured, HPointer resume);
/// Sends one datagram as `UdpHandler::send` describes, and completes when the handler reports the send done. Fails with
/// ECANCELED if the socket is closed or unknown.
HPointer udpSendBody(HPointer captured, HPointer resume);
/// Succeeds with the socket's oldest held datagram, as `( data, ( fromAddress, fromPort ) )`, or parks until one
/// arrives and returns a kill handle that withdraws the receive. Fails with ECANCELED if the socket is closed or
/// unknown, or closes while the receive is parked.
HPointer udpReceiveBody(uint64_t captured, HPointer resume);
/// Closes the socket and succeeds. The parked receives fail with ECANCELED and the held datagrams are dropped at once.
/// The handler closes the fd later, on the reactor thread. A socket that is closed or unknown is left as it is.
HPointer udpCloseBody(uint64_t captured);
/// Joins or leaves a multicast group as `UdpHandler::membership` describes, and completes when the handler reports it
/// done. Fails with ECANCELED if the socket is closed or unknown.
HPointer udpMembershipBody(HPointer captured, HPointer resume);

// --- Manager hooks (UdpManager.cpp) ------------------------------------------------
/// Returns whether any `onMessage` subscription names socket `socketId`. Eco thread only.
bool udpManagerHasSubscribers(int64_t socketId);
/// Calls every `onMessage` tagger of socket `socketId` with the datagram `dgramT`, the Elm value
/// `( data, ( fromAddress, fromPort ) )`, and sends each resulting message to the application. The scheduler runs after
/// each, so Elm code can change the table and the subscriptions. The taggers called are those subscribed when the call
/// began. `dgramT` must be rooted by the caller. Eco thread only.
void udpManagerDeliver(int64_t socketId, HPointer& dgramT);

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_UDP_HPP
