//===- FaceProtocol.hpp - The stream faces as a Conn protocol -------------===//
//
// The Elm program reads and writes a `Socket.Connection` through two streams, while the connection is one socket that
// also ends, fails and closes. This component relates the two: it turns what the streams ask for into IO on the
// connection, and what happens on the connection into their answers.
//
// Each stream has a byte channel, called a face: the read face (`ConnReadFace`) and the write face (`ConnWriteFace`).
// A face request reaches the connection's `Conn` on the reactor thread, and the `Conn` passes it to its current
// protocol if that is a `FaceProtocol`. Each read, write or close is then answered with one `ChannelResult`.
//
// The two directions end separately, and most of the rules here say what a request gets once its direction has ended.
//
//   * Reading ends at the end of input, at a read error, when the read face is closed or shut down, or when the
//     connection is aborted. Until then a read waits in a queue for input. The `Conn` is asked for input only while
//     reads are queued. Input beyond the `maxBytes` of the read it answers is buffered for the reads that follow. When
//     the read face is closed or shut down early, no SHUT_RD is sent, and input not yet read from the connection is
//     left for `Conn::closeGraceful` to discard.
//   * Writing ends when the write face has closed or been shut down, when the `Conn` records a write error, or when
//     the connection is aborted. Until then, while the connection is open and no close of the write face is pending, a
//     write is passed to `Conn::write`, and a close of the write face to `Conn::shutdownWrite`, which ends the write
//     direction after the queued writes.
//
// A late request, one whose direction has ended or whose connection is not open, is answered at once:
//
//   * A late read gets the bytes still buffered, if there are any. Otherwise it gets `eof` if the end of input was
//     seen, else the read error if there was one, else ECANCELED with the reason "socket closed".
//   * A late write or close of the write face gets the write error that the `Conn` recorded. If there is none, or the
//     connection was aborted, it gets ECANCELED with the reason "socket closed". One made while a close of the write
//     face is pending is answered in the same way.
//   * A close of the read face always succeeds.
//
// When both directions have ended and every request has been answered, the protocol closes the connection with
// `Conn::closeGraceful`, which may take `Conn::kFaceDrainMs`.
//
// Another protocol may take the connection over, with `Conn::setProtocol`, only while `idle` returns true.
// `takeBuffered` gives the bytes that must go along.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_FACE_PROTOCOL_HPP
#define ECO_SYSTEM_SOCKET_FACE_PROTOCOL_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Socket/Conn.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

namespace Eco::System {

/// The protocol that serves the two faces of a `Socket.Connection`, and the first protocol of every `Conn`.
///
/// It serves one connection, its owner, and the `Conn` given to each function must be that one. Its functions, apart
/// from the constructor and the destructor, must be called on the reactor thread. The callbacks it gives to
/// `Conn::write` and `Conn::shutdownWrite` refer to it and to the `Conn`. After a hand-off it must therefore live until
/// they have run, which `Conn::setProtocol` sees to.
class FaceProtocol final : public ConnProtocol {
public:
    /// Creates a protocol with no requests queued and both directions open.
    FaceProtocol() = default;

    // Face requests. Each `req` function is answered with one `ChannelResult` for `channelId` and `token`, through
    // `postChannelResult`, possibly before it returns. The two shutdowns get no result of their own, but make those of
    // the requests they cut off be posted.

    /// Asks for the next bytes of input, at most `maxBytes` of them, or 1 if `maxBytes` is 0. Buffered bytes are served
    /// first, and a late read is answered as the file comment says.
    void reqRead(Conn& c, uint64_t channelId, uint64_t token, size_t maxBytes);
    /// Writes `bytes` after the earlier writes. The result gives their number once the transport has accepted them all,
    /// or the error. If the connection fails, that is its write error, with the reason "write <CODE>". A late write is
    /// answered as the file comment says.
    void reqWrite(Conn& c, uint64_t channelId, uint64_t token, std::string bytes);
    /// Closes the write face: ends the write direction after the queued writes, with a FIN, and for TLS a close_notify
    /// before it. The answer comes when that is done or has failed. If the connection is aborted meanwhile, the close
    /// succeeds. A late close is answered as the file comment says.
    void reqCloseWrite(Conn& c, uint64_t channelId, uint64_t token);
    /// Closes the read face, which always succeeds. If reading had not ended, it ends now, and the queued reads fail
    /// with ECANCELED and an empty reason. Buffered bytes are dropped.
    void reqCloseRead(Conn& c, uint64_t channelId, uint64_t token);
    /// Ends reading, for a read face that is cancelled or dropped. The queued reads fail with ECANCELED and an empty
    /// reason. Buffered bytes are dropped.
    void readFaceShutdown(Conn& c);
    /// Ends writing, for a write face that is cancelled or dropped. The queued writes and a pending close fail with
    /// ECANCELED and an empty reason. If the connection is still open and its write direction has not ended, that
    /// direction is then ended with a FIN, whose failure is not reported.
    void writeFaceShutdown(Conn& c);

    /// Returns whether every request has been answered: no read is queued, no write is in flight and no close is
    /// pending. Another protocol must take over only then. A read left queued would never be answered, and the end of a
    /// write or close could still make this protocol close the connection.
    bool idle() const { return readReqs_.empty() && writesInFlight_ == 0 && !closePending_; }
    /// Returns the bytes read but not yet delivered to a read, and forgets them.
    std::string takeBuffered();

    /// Answers the oldest queued read with `bytes`, and buffers what exceeds its `maxBytes` for the reads that follow.
    /// With no read queued, all of `bytes` is buffered.
    void onData(Conn& c, std::string_view bytes) override;
    /// Ends reading and answers every queued read with `eof`. Closes the connection if nothing else is left to do.
    void onEof(Conn& c) override;
    /// For a read error, ends reading and fails every queued read with `err` and the reason `code`. For a write error
    /// there is nothing to answer, because the `done` callbacks report it to the writes and to a pending close. Either
    /// way, closes the connection if nothing else is left to do.
    void onError(Conn& c, int err, const std::string& code) override;
    /// Ends both directions. The queued reads and writes fail with ECANCELED and the reason "socket closed", a pending
    /// close succeeds, and buffered bytes are dropped.
    void onCloseAll(Conn& c) override;
    /// Returns whether a read is queued and reading has not ended.
    bool wantsRead() const override { return !readDone_ && !readReqs_.empty(); }

    FaceProtocol(const FaceProtocol&) = delete;
    FaceProtocol& operator=(const FaceProtocol&) = delete;

private:
    /// A read that waits for input.
    struct ReadReq {
        uint64_t channelId;
        uint64_t token;
        size_t max;   ///< The most bytes it accepts; 0 counts as 1.
    };

    /// Answers queued reads from `buffered_`, oldest first, until there are no more reads or no more bytes.
    void serveBuffered();
    /// Fails every queued read with `err` and `reason`.
    void failReads(int err, const std::string& reason);
    /// Answers a write of `size` bytes, which the `Conn` has finished with the result `err`: 0 or an errno.
    void writeDone(Conn& c, uint64_t channelId, uint64_t token, size_t size, int err);
    /// Answers the pending close of the write face, which the `Conn` has finished with the result `err`: 0 or an errno.
    /// Does nothing if no close is pending.
    void closeDone(Conn& c, int err);
    /// Returns whether the write direction has ended, for the write face or for the `Conn`.
    bool writeOver(const Conn& c) const { return writeFaceDone_ || c.writeEnded(); }
    /// Closes the connection with `Conn::closeGraceful` if both directions have ended and every request has been
    /// answered. Does nothing while `cancelling_`.
    void checkDone(Conn& c);

    std::deque<ReadReq> readReqs_;
    std::string buffered_;          ///< Input not yet delivered. It is empty whenever reads are left queued.
    bool readDone_ = false;         ///< Reading has ended, for any of the reasons in the file comment.
    bool writeFaceDone_ = false;    ///< The write face is closed or shut down, or the connection was aborted.
    size_t writesInFlight_ = 0;     ///< Writes given to the `Conn` and not yet answered.
    bool closePending_ = false;     ///< A close of the write face, `closeToken_` of `closeChannel_`, is unanswered.
    uint64_t closeChannel_ = 0, closeToken_ = 0;
    bool cancelling_ = false;       ///< Inside the `cancelWrites` call of `writeFaceShutdown` or `onCloseAll`.
    std::string cancelReason_;      ///< The reason that writes fail with while `cancelling_`.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_FACE_PROTOCOL_HPP
