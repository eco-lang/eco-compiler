//===- WsChannel.hpp - The channels of a WebSocket ------------------------===//
//
// Elm code reads and writes a WebSocket through streams, and a stream runs over a `ByteChannel`. This component is
// the four channels that connect those streams to a WebSocket's codec, `WsCore`.
//
// An open WebSocket is given to Elm as two streams, one to read and one to write. Each passes its values through an Elm
// function that converts between a message and its *tagged* form: a number, the tag, with the message's text or bytes.
//   * The readable runs over a `WsReadChannel`. A read is answered with one received message, tagged 1 for text or 2
//     for binary, with the end of the messages, or with a failure. In streamed mode (`WsConfig::streamed`) a message is
//     replaced by an announcement of it, tagged 3 (text) or 4 (binary), which carries, in decimal, the id of the stream
//     that delivers its content.
//   * The writable runs over a `WsWriteChannel`, which receives each message as a tagged write.
// These two channels are the WebSocket's *faces*. Destroying a face reports it to the WebSocket tables
// (`wsTablesFaceGone`), which do not erase an ended WebSocket while either of its faces remains.
//
// A message can also be received or sent in pieces, as a stream of its own. Each such stream has a channel that is
// not a face and is not counted by the tables:
//   * a `WsBodyChannel` carries the content, or *body*, of one received message;
//   * a `WsOutChannel` carries one outgoing message: each write is a piece of it, `close` completes it, and `shutdown`
//     abandons it.
//
// None of the channels does any WebSocket work itself. A request that makes no sense for its direction (a write on a
// readable, a read on a writable) is answered at once with `ENOTSUP`. Every other request is handed to the IoReactor
// thread as a command that holds only a `shared_ptr<WsCore>` and plain values, and so is a `shutdown`, unless `close`
// or `shutdown` was called on the channel before, in which case it does nothing. The channel may therefore be destroyed
// before its commands run. On that thread a command becomes a call on the core, which answers a request through the
// channel-results queue as `WsCore` describes for that call. What `IoReactor::submit` returns is not checked: a command
// that the reactor drops, or never runs because it has quiesced, leaves its request unanswered.
//
// Failure reasons are encoded by `websocketFailureReason`. It gives origin "websocket" to the reasons that
// `WsProtocol.hpp` lists under "Failing", and to any other that starts with "ERR_WS_". It treats the rest as
// `socketFailureReason` does.
//
// Every member function, destructors included, must be called on the eco thread (the thread that runs the Elm
// scheduler), as `ByteChannel` requires of its callers and `wsTablesFaceGone` and `wsTablesCloseStarted` require.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_CHANNEL_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_CHANNEL_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/WebSocket/WsProtocol.hpp"

#include <cstdint>
#include <memory>

namespace Eco::System {

/// The readable face of WebSocket `wsId`: its reads take the received messages, or in streamed mode their
/// announcements, in order.
///
/// Cancelling it (`shutdown`) cancels the WebSocket's readable as `WsCore::readShutdown` describes. Closing it does not
/// affect the WebSocket, and reads still pending go on waiting for their answers. Destroying it first cancels it if it
/// was neither closed nor shut down, then reports the face gone to the WebSocket tables.
class WsReadChannel final : public ByteChannel {
public:
    /// Creates the readable face of WebSocket `wsId`, served by `core`, which must not be null.
    WsReadChannel(std::shared_ptr<WsCore> core, int64_t wsId);
    ~WsReadChannel() override;

    /// Asks for the next received message, or in streamed mode its announcement, whatever `maxBytes` is.
    void requestRead(uint64_t token, size_t maxBytes) override;
    /// Answers at once with `ENOTSUP`: a readable cannot be written.
    void requestWrite(uint64_t token, std::string bytes) override;
    void close(uint64_t token) override;
    void shutdown() override;
    std::string encodeFailure(int err, const std::string& reason) const override {
        return websocketFailureReason(err, reason);
    }
    const char* failureOrigin() const override { return "websocket"; }

private:
    std::shared_ptr<WsCore> core_;
    int64_t wsId_;
    bool done_ = false; ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

/// The writable face of WebSocket `wsId`: each write sends one message.
///
/// Closing it sends a Close with code 1000 behind the data already queued, unless the WebSocket is already closing or
/// has ended (`WsCore::writeClose`). Cancelling it (`shutdown`) fails the connection with code 1011, with the same
/// exceptions (`WsCore::writeShutdown`). Both record in the WebSocket tables that a local close has started
/// (`wsTablesCloseStarted`), which keeps the program running until the WebSocket ends. Unlike the readable face,
/// destroying it does not cancel it: the destructor only reports the face gone to the tables.
class WsWriteChannel final : public ByteChannel {
public:
    /// Creates the writable face of WebSocket `wsId`, served by `core`, which must not be null.
    WsWriteChannel(std::shared_ptr<WsCore> core, int64_t wsId);
    ~WsWriteChannel() override;

    /// Answers at once with `ENOTSUP`: a writable cannot be read.
    void requestRead(uint64_t token, size_t maxBytes) override;
    /// Sends `bytes` as one binary message, as a tagged write with tag 2 does.
    void requestWrite(uint64_t token, std::string bytes) override;
    /// Sends `bytes` as one message: text when `tag` is 1, binary for any other `tag`. `text` has no
    /// effect. Unlike the default, no `tag` is refused.
    void requestWriteTagged(uint64_t token, int64_t tag, bool text, std::string bytes) override;
    void close(uint64_t token) override;
    void shutdown() override;
    std::string encodeFailure(int err, const std::string& reason) const override {
        return websocketFailureReason(err, reason);
    }
    const char* failureOrigin() const override { return "websocket"; }

private:
    std::shared_ptr<WsCore> core_;
    int64_t wsId_;
    bool done_ = false; ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

/// The body of the received streamed message numbered `seq` on a WebSocket, read piece by piece.
///
/// Cancelling it (`shutdown`) drops the rest of the message. Closing it does not: it is meant for a body that has been
/// read to its end. Destroying it does nothing beyond dropping its reference to the core.
///
/// Once the whole message has arrived, the WebSocket can decode nothing further until the body has been read to its end
/// or cancelled (`WsProtocol.hpp`, "Streamed receive", gives the exceptions). A body that is only closed or destroyed
/// before its end can therefore hold up what the peer sends after it, its Close included.
class WsBodyChannel final : public ByteChannel {
public:
    /// Creates the channel of body `seq`, served by `core`, which must not be null. `seq` is the number the core
    /// gave the body in its `BodyNeeded` event.
    WsBodyChannel(std::shared_ptr<WsCore> core, uint64_t seq);

    /// Asks for the next piece of the body, whatever `maxBytes` is.
    void requestRead(uint64_t token, size_t maxBytes) override;
    /// Answers at once with `ENOTSUP`: a received body cannot be written.
    void requestWrite(uint64_t token, std::string bytes) override;
    void close(uint64_t token) override;
    void shutdown() override;
    std::string encodeFailure(int err, const std::string& reason) const override {
        return websocketFailureReason(err, reason);
    }
    const char* failureOrigin() const override { return "websocket"; }

private:
    std::shared_ptr<WsCore> core_;
    uint64_t seq_;
    bool done_ = false; ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

/// One outgoing streamed message, numbered `seq` on a WebSocket, written piece by piece.
///
/// Each write sends the message's next piece, in one frame or more, or in none if it is empty. `close` sends the final
/// frame, and `shutdown` abandons the message as `WsCore::outAbort` describes, which can fail the connection.
/// Destroying the channel abandons the message if it was neither closed nor shut down, because everything queued behind
/// an unfinished message waits for it.
class WsOutChannel final : public ByteChannel {
public:
    /// Creates the channel of outgoing stream `seq`, served by `core`, which must not be null. The stream must be
    /// opened with `WsCore::openOutgoing` before the first request reaches the core; until then its writes and close
    /// fail.
    WsOutChannel(std::shared_ptr<WsCore> core, uint64_t seq);
    ~WsOutChannel() override;

    /// Answers at once with `ENOTSUP`: an outgoing message cannot be read.
    void requestRead(uint64_t token, size_t maxBytes) override;
    void requestWrite(uint64_t token, std::string bytes) override;
    void close(uint64_t token) override;
    void shutdown() override;
    std::string encodeFailure(int err, const std::string& reason) const override {
        return websocketFailureReason(err, reason);
    }
    const char* failureOrigin() const override { return "websocket"; }

private:
    std::shared_ptr<WsCore> core_;
    uint64_t seq_;
    bool done_ = false; ///< Whether `close` or `shutdown` has been called; `shutdown` does nothing once it is set.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_CHANNEL_HPP
