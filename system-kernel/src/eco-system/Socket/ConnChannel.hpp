//===- ConnChannel.hpp - The two stream faces of a connection -------------===//
//
// Elm code reads and writes a `Socket.Connection` through ordinary streams, and these reach the connection through
// `ByteChannel`s. Each stream serves one direction, but a connection is one socket with two. This component gives a
// connection's `Conn` two channels, its *faces*: the read face, behind the connection's readable stream, and the
// write face, behind its writable stream.
//
// A face does no I/O. Streams run on the eco thread (the thread that runs the Elm scheduler), while a `Conn` does its
// work on the reactor thread, so a face passes each request for its own direction to the `Conn` as a command, by
// `IoReactor::submit`. The command holds a `shared_ptr` to the `Conn` and plain values, never the face or anything
// from the Elm heap, so a face may be destroyed while its commands are still queued. `FaceProtocol` decides what a
// request does to the connection and how it is answered. Once another protocol has taken the `Conn` over, the `Conn`
// answers with ECANCELED instead, and ignores a shutdown.
//
// A face does not check that `submit` accepted the command. If the reactor never started, the command is dropped and
// the request is never answered, so use faces only when `IoReactor::ok` returns true.
//
// `close` ends a face's direction in an orderly way: the write face half-closes the connection after the writes already
// queued, and the read face stops reading. `shutdown` abandons the direction, failing the reads or writes still queued.
// A face destroyed before either is shut down first. Every destroyed face also reports itself to
// `socketTablesFaceGone`, which erases the connection's `ConnEntry` when its second face has gone.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_CONN_CHANNEL_HPP
#define ECO_SYSTEM_SOCKET_CONN_CHANNEL_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Socket/Conn.hpp"

#include <cstdint>
#include <memory>

namespace Eco::System {

/// The read face of a connection: a `ByteChannel` that reads from one `Conn` and cannot write.
///
/// It shares ownership of the `Conn`. Destroying the face shuts it down if neither `close` nor `shutdown` has been
/// called, and then reports it gone to the socket tables. Like any `ByteChannel`, it must be constructed, used and
/// destroyed on the eco thread.
class ConnReadFace final : public ByteChannel {
public:
    /// Creates the read face of `conn`, the connection the socket tables know as `connId`. `conn` must not be null.
    ConnReadFace(std::shared_ptr<Conn> conn, int64_t connId);
    ~ConnReadFace() override;

    void requestRead(uint64_t token, size_t maxBytes) override;
    /// Answers at once with ENOTSUP: the read face cannot be written.
    void requestWrite(uint64_t token, std::string bytes) override;
    /// Stops reading, by `Conn::reqCloseRead`. Reads still queued fail with ECANCELED, and input already read but not
    /// yet delivered is dropped.
    void close(uint64_t token) override;
    /// Abandons reading, by `Conn::readFaceShutdown`: reads still queued fail with ECANCELED. The socket's read side
    /// is not shut down (no `SHUT_RD`). Does nothing after `close` or an earlier `shutdown`.
    void shutdown() override;
    /// Encodes the failure with `socketFailureReason`, which gives a TLS failure the origin "tls" instead of "socket".
    std::string encodeFailure(int err, const std::string& reason) const override {
        return socketFailureReason(err, reason);
    }
    /// Returns "socket". This class's `encodeFailure` does not use it.
    const char* failureOrigin() const override { return "socket"; }

private:
    std::shared_ptr<Conn> conn_;
    int64_t connId_;      ///< The connection's id in the socket tables, reported when the face is destroyed.
    bool done_ = false;   ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

/// The write face of a connection: a `ByteChannel` that writes to one `Conn` and cannot read.
///
/// It shares ownership of the `Conn`. Destroying the face shuts it down if neither `close` nor `shutdown` has been
/// called, and then reports it gone to the socket tables. Like any `ByteChannel`, it must be constructed, used and
/// destroyed on the eco thread.
class ConnWriteFace final : public ByteChannel {
public:
    /// Creates the write face of `conn`, the connection the socket tables know as `connId`. `conn` must not be null.
    ConnWriteFace(std::shared_ptr<Conn> conn, int64_t connId);
    ~ConnWriteFace() override;

    /// Answers at once with ENOTSUP: the write face cannot be read.
    void requestRead(uint64_t token, size_t maxBytes) override;
    void requestWrite(uint64_t token, std::string bytes) override;
    /// Half-closes the connection after the writes already queued, by `Conn::reqCloseWrite`.
    void close(uint64_t token) override;
    /// Abandons writing, by `Conn::writeFaceShutdown`: writes still queued fail with ECANCELED, and a FIN is requested
    /// if the connection is open and its write direction has not ended. Does nothing after `close` or an earlier
    /// `shutdown`.
    void shutdown() override;
    /// Encodes the failure with `socketFailureReason`, which gives a TLS failure the origin "tls" instead of "socket".
    std::string encodeFailure(int err, const std::string& reason) const override {
        return socketFailureReason(err, reason);
    }
    /// Returns "socket". This class's `encodeFailure` does not use it.
    const char* failureOrigin() const override { return "socket"; }

private:
    std::shared_ptr<Conn> conn_;
    int64_t connId_;      ///< The connection's id in the socket tables, reported when the face is destroyed.
    bool done_ = false;   ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_CONN_CHANNEL_HPP
