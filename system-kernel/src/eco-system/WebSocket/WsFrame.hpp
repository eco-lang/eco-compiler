//===- WsFrame.hpp - WebSocket frame codec (pure) -------------------------===//
//
// Both ends of a WebSocket connection exchange messages, but what travels is a stream of bytes. This component
// is the translation between the two: received bytes into messages, and messages into bytes to send. It does no
// IO and touches no Elm heap, so it can be driven and tested with plain strings.
//
// The byte stream is a sequence of frames. Each frame has a 2- to 14-byte header (a FIN bit, three reserved bits
// RSV1 to RSV3, a 4-bit opcode, a mask bit, a 7-, 16- or 64-bit payload length and, if masked, a 4-byte mask key)
// followed by its payload. A *data message* (text or binary) is one frame, or a first frame followed by
// continuation frames, the last of which has FIN set. *Control frames* (Close, Ping, Pong) are never fragmented,
// carry at most 125 bytes, and may arrive between the fragments of a data message. Frames sent by a client are
// masked: each payload byte is XORed with the mask key, cycling through its four bytes. Frames sent by a server
// are not. The permessage-deflate extension compresses messages, and sets RSV1 on the first frame of each
// compressed one.
//
// Most of the component is `WsDecoder`, the receiving side. Input arrives split anywhere, so the decoder
// keeps its place between calls, and it reports what it finds to a `WsDecoder::Sink`. It does not trust its
// input: a header is checked as soon as it is complete, before any of the frame's payload is taken. The
// checks cover reserved opcodes, RSV bits, the masking direction, the length and FIN of control frames, a
// 64-bit length with its top bit set, a continuation with no message in progress, and a new data frame inside
// a message. The message size limit is checked at the same point, but not for every message; the constructor
// of `WsDecoder` says which. A length that is not in its shortest encoding is accepted. The first violation
// found stops the decoder for good. Its *fail code* describes the violation with a close code, the number
// that a Close frame can carry to say why the connection ends: 1002 for a protocol error, 1007 for invalid
// data, 1009 for a message that is too big.
//
// The sending side needs no state: `frameHeader`, `applyMask` and `encodeFrame` build frames. Both sides share the
// rules for a Close frame's payload (`closePayload`, `parseClose`, the close codes) and for UTF-8, which text
// messages and close reasons must be (`Utf8Validator`, `validUtf8`), including where text can be cut without
// splitting a character (`truncateUtf8`, `utf8CompletePrefix`).
//
// Where a function here takes a pointer to `n` bytes, the pointer may be null if `n` is 0.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_FRAME_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_FRAME_HPP

#include <cstddef>
#include <cstdint>
#include <string>

namespace Eco::System {

namespace ws {

/// The opcode of a frame that continues the data message in progress.
constexpr uint8_t kOpContinuation = 0x0;
/// The opcode of the first frame of a text message, whose payload must be UTF-8.
constexpr uint8_t kOpText = 0x1;
/// The opcode of the first frame of a binary message.
constexpr uint8_t kOpBinary = 0x2;
/// The opcode of a Close frame. Opcodes 0x8 and above are control frames.
constexpr uint8_t kOpClose = 0x8;
/// The opcode of a Ping frame.
constexpr uint8_t kOpPing = 0x9;
/// The opcode of a Pong frame.
constexpr uint8_t kOpPong = 0xA;

/// The largest payload, in bytes, a control frame may carry.
constexpr size_t kMaxControlPayload = 125;

// Close codes.

/// The close code for a normal closure.
constexpr int kCloseNormal = 1000;
/// The close code for an endpoint going away.
constexpr int kCloseGoingAway = 1001;
/// The close code for a protocol violation.
constexpr int kCloseProtocolError = 1002;
/// The code that stands for a Close frame with no code. `closeCodeSendable` rejects it.
constexpr int kCloseNoStatus = 1005;
/// The code that stands for a connection ended without a Close frame. `closeCodeSendable` rejects it.
constexpr int kCloseAbnormal = 1006;
/// The close code for data inconsistent with its type, such as a text message that is not UTF-8.
constexpr int kCloseInvalidData = 1007;
/// The close code for a message larger than the receiver accepts.
constexpr int kCloseMessageTooBig = 1009;
/// The close code for an unexpected condition in the endpoint.
constexpr int kCloseInternalError = 1011;

/// Returns whether `code` may appear in a received Close frame: 1000-1003, 1007-1014 or 3000-4999.
bool closeCodeValidOnReceipt(int code);
/// Returns whether `code` may be sent in a Close frame. The set is the one `closeCodeValidOnReceipt` accepts.
inline bool closeCodeSendable(int code) { return closeCodeValidOnReceipt(code); }

/// A strict UTF-8 check over input that arrives in pieces.
///
/// Strict means overlong encodings, surrogates (U+D800 to U+DFFF) and code points above U+10FFFF are
/// rejected. The validator remembers how much of an unfinished character it has seen, so a character may be
/// split across calls to `feed`. Once it has seen an invalid byte it stays failed until `reset`. A
/// default-constructed validator is at the start of the input.
class Utf8Validator {
public:
    /// Checks the next `n` bytes at `p`, and returns false if they, or any earlier input, contain an invalid
    /// byte. Checking stops at the first invalid byte. A true result does not mean the input is complete.
    bool feed(const unsigned char* p, size_t n);
    /// Returns whether the input so far is valid and ends on a character boundary.
    bool complete() const { return need_ == 0 && !failed_; }
    /// Returns whether an invalid byte has been seen since construction or the last `reset`.
    bool failed() const { return failed_; }
    /// Returns the validator to the start of a new input.
    void reset() { need_ = 0; lo_ = 0x80; hi_ = 0xBF; failed_ = false; }

private:
    int need_ = 0;                          ///< Continuation bytes still expected.
    unsigned char lo_ = 0x80, hi_ = 0xBF;   ///< Range allowed for the next continuation byte.
    bool failed_ = false;
};

/// Returns whether `s` is valid, strict UTF-8 that does not end inside a character.
bool validUtf8(const std::string& s);

/// Returns the longest prefix of `s` that is at most `limit` bytes and ends on a UTF-8 character boundary.
///
/// `s` must be valid UTF-8. The cut is found by stepping back over continuation bytes, with no other check.
std::string truncateUtf8(const std::string& s, size_t limit);

/// Returns the header of a frame with the given FIN bit, opcode and RSV1 bit and a payload of `payloadLen`
/// bytes, using the shortest length encoding.
///
/// `mask` is null for an unmasked frame, or points to the 4-byte mask key, which is written into the header
/// and must be applied to the payload with `applyMask` from offset 0. The arguments are not checked against the
/// frame rules, and only the low four bits of `opcode` are used.
std::string frameHeader(bool fin, uint8_t opcode, bool rsv1, uint64_t payloadLen,
                        const unsigned char* mask);

/// XORs the `n` bytes at `data` in place with the mask key `mask`, as if `data` began `offset` bytes into
/// the payload. Applying the same key again at the same offset restores the bytes. `mask` must
/// not be null unless `n` is 0.
void applyMask(char* data, size_t n, const unsigned char mask[4], size_t offset);

/// Returns a complete frame with RSV1 clear: the header and the `n` bytes at `payload`, masked with the
/// 4-byte key at `mask` unless `mask` is null.
std::string encodeFrame(bool fin, uint8_t opcode, const char* payload, size_t n,
                        const unsigned char* mask);
/// Returns a complete frame as the overload without `rsv1` does, with RSV1 set when `rsv1` is true. RSV1
/// marks the first frame of a compressed message.
std::string encodeFrame(bool fin, uint8_t opcode, bool rsv1, const char* payload, size_t n,
                        const unsigned char* mask);

/// Returns the length of the longest prefix of the `n` bytes at `s` that does not end inside a UTF-8
/// character.
///
/// The bytes must be valid UTF-8 apart from possibly ending inside a character. Only the last character is
/// examined.
size_t utf8CompletePrefix(const char* s, size_t n);

/// Returns the payload of a Close frame: empty if `code` is 0, and otherwise `code` as two big-endian bytes
/// followed by `reason`, cut at a character boundary so that the payload fits in a control frame. `code` is not
/// checked, and `reason` must be valid UTF-8.
std::string closePayload(int code, const std::string& reason);

/// Parses the payload of a received Close frame, and returns whether it is valid.
///
/// On success `code` and `reason` are written (an empty payload gives `kCloseNoStatus` and an empty reason)
/// and the fail outputs are untouched. On failure `failCode` is `kCloseProtocolError` for a one-byte payload
/// or a code `closeCodeValidOnReceipt` rejects, or `kCloseInvalidData` for a reason that is not UTF-8;
/// `failText` says which, and `code` and `reason` are untouched.
bool parseClose(const std::string& payload, int& code, std::string& reason, int& failCode,
                std::string& failText);

// --- The decoder ---------------------------------------------------------------

/// An incremental parser of a received WebSocket byte stream, in one direction of one connection.
///
/// Bytes go in through `feed` in pieces of any size, and the sink is called for each complete control frame.
/// What it is told about data messages depends on the mode:
///
/// - In *Whole mode*, the default, the decoder reassembles each message and delivers it with `onMessage`. It
///   checks a text message's UTF-8 as the bytes arrive, so a bad byte fails it even before the frame is complete.
/// - In *raw data mode* (`setRawData`) it neither assembles messages nor checks UTF-8. It reports the start of
///   each message, its unmasked payload bytes as they arrive, and its end. This suits messages that are streamed
///   or compressed.
/// - While *discarding* (`setDiscardData`), which can be switched on in either mode, it still checks the headers
///   of data frames against the rules of the protocol, so that it stays in step with the stream, but it does not
///   check the message size, skips the payload, and reports nothing about data messages.
///
/// A header that breaks a rule of the protocol fails the decoder. So does a message over the size limit, or invalid
/// UTF-8 in a text message, where the decoder checks for it: the constructor says when the size is checked, and
/// UTF-8 is checked in Whole mode while not discarding. When the decoder fails, `failed` becomes true, `failCode`
/// and `failText` say why, and every later `feed` consumes nothing.
///
/// A moved-from decoder may only be assigned to or destroyed.
class WsDecoder {
public:
    /// The receiver of what a `WsDecoder` decodes.
    ///
    /// The decoder calls it from inside `feed`. An implementation may call `stop` or `setDiscardData` on the
    /// decoder, and must neither call its `feed` nor destroy it.
    struct Sink {
        virtual ~Sink() = default;
        /// Receives a complete data message in Whole mode. `opcode` is `kOpText` or `kOpBinary`, and a text
        /// payload has been checked to be UTF-8.
        virtual void onMessage(uint8_t opcode, std::string&& payload) = 0;
        /// Receives a control frame: `opcode` is `kOpClose`, `kOpPing` or `kOpPong`, and `payload` is unmasked
        /// and at most 125 bytes. A Close payload has not been parsed. Called in every mode.
        virtual void onControl(uint8_t opcode, std::string&& payload) = 0;
        /// Receives, in raw data mode, the start of a data message whose first frame header has been checked.
        /// `opcode` is `kOpText` or `kOpBinary`, and `compressed` is whether that frame had RSV1 set. The
        /// default does nothing.
        virtual void onDataStart(uint8_t /*opcode*/, bool /*compressed*/) {}
        /// Receives, in raw data mode, the next `n` unmasked payload bytes of the current message. `data` is
        /// valid only during the call. The bytes of a text message have not been checked to be UTF-8. The
        /// default does nothing.
        virtual void onDataChunk(const char* /*data*/, size_t /*n*/) {}
        /// Receives, in raw data mode, the end of the current message, after the last payload byte of its FIN
        /// frame. A message that has started never gets this call if the decoder fails before then, or if
        /// discarding is on when the message ends. The default does nothing.
        virtual void onDataEnd() {}
    };

    /// Creates a decoder in Whole mode at the start of a stream.
    ///
    /// `expectMasked` is true on the server side, where every received frame must be masked, and false on the
    /// client side, where none may be. `maxMessage` is the largest total payload, in bytes, of a data message;
    /// it is checked in Whole mode and for uncompressed messages in raw data mode, and not while discarding. The
    /// size of a compressed message in raw data mode is left to the caller to limit. A `maxMessage` of 0 is not
    /// "no limit": it lets only empty messages pass the check.
    ///
    /// In Whole mode, unless discarding, room for a data frame's payload is reserved from the length in its header,
    /// before the payload arrives. `maxMessage` is what limits how much a peer can cause to be reserved. If the
    /// reservation fails, `feed` throws, and the decoder must not be fed again.
    WsDecoder(bool expectMasked, uint64_t maxMessage)
        : expectMasked_(expectMasked), maxMessage_(maxMessage) {}

    /// Parses the `n` bytes at `data`, calling `sink` with what they contain, and returns how many bytes were
    /// consumed.
    ///
    /// That is all `n` unless the decoder fails, has failed already, or the sink calls `stop`. After a stop the
    /// unconsumed bytes must be fed again to continue. The input may end anywhere, even inside a header, and the
    /// next call continues from there. `sink` is used only during the call.
    size_t feed(const char* data, size_t n, Sink& sink);

    /// Asks the `feed` in progress to return once the current frame is finished or the input runs out. It is for
    /// use in a sink callback. Outside `feed` it has no effect, because each `feed` starts unstopped.
    void stop() { stopped_ = true; }

    /// Turns raw data mode on or off. It must be set before the first `feed`.
    void setRawData(bool on) { raw_ = on; }
    /// Allows RSV1 on the first frame of a data message, marking it compressed. RSV1 on a continuation or
    /// control frame, or on any frame while this is off, fails the decoder with `kCloseProtocolError`.
    ///
    /// Use it with raw data mode. Whole mode does not tell the sink that a message is compressed, and checks the
    /// compressed bytes of a text message as UTF-8.
    void setAllowRsv1(bool on) { allowRsv1_ = on; }

    /// Turns discarding on or off. While on, data frame headers are checked but their payload is skipped,
    /// without size or UTF-8 checks, and no data message callback is made. Control frames are still delivered.
    ///
    /// Turning it on drops the message in progress, and frees the bytes of one being assembled in Whole mode.
    /// Turn it off only while `inMessage` is false; otherwise the rest of the current message is handled as if
    /// nothing were missing from it.
    void setDiscardData(bool on);
    /// Returns whether discarding is on.
    bool discardingData() const { return discard_; }

    /// Returns whether the decoder has failed.
    bool failed() const { return failCode_ != 0; }
    /// Returns the close code of the failure, or 0 if the decoder has not failed.
    int failCode() const { return failCode_; }
    /// Returns a description of the failure, or an empty string if the decoder has not failed. The reference is
    /// valid as long as the decoder is.
    const std::string& failText() const { return failText_; }

    /// Returns the payload length so far of the data message in progress, or 0 between messages. It is summed
    /// from the frame headers accepted, so it can include bytes that have not arrived.
    uint64_t messageBytes() const { return msgSize_; }
    /// Returns whether a data message has started and its FIN frame has not yet been completed.
    bool inMessage() const { return inMessage_; }

private:
    /// Records `code` and `text` as the failure unless one is already recorded, and returns false.
    bool fail(int code, const char* text);
    /// Decodes and checks the complete header in `hdr_` and sets up the frame and message state; returns
    /// false after recording a failure.
    bool startFrame();

    // Configuration.
    bool expectMasked_;
    uint64_t maxMessage_;
    bool raw_ = false;
    bool allowRsv1_ = false;

    // Header accumulation (2 to 14 bytes).
    unsigned char hdr_[14] = {};
    size_t hdrHave_ = 0;
    bool inPayload_ = false;

    // The current frame.
    bool fin_ = false;
    uint8_t opcode_ = 0;
    bool masked_ = false;
    unsigned char mask_[4] = {};
    uint64_t remaining_ = 0;
    uint64_t maskOffset_ = 0;
    bool frameIsControl_ = false;
    std::string control_;           ///< Unmasked control payload so far.

    // The data message.
    bool inMessage_ = false;
    bool msgCompressed_ = false;    ///< RSV1 was set on the message's first frame.
    std::string scratch_;           ///< Raw mode: the unmasked copy of a masked chunk passed to `onDataChunk`.
    uint8_t msgOpcode_ = 0;
    uint64_t msgSize_ = 0;          ///< Payload lengths in the current message's headers, summed; 0 between messages.
    std::string message_;
    Utf8Validator utf8_;

    bool discard_ = false;
    bool stopped_ = false;
    int failCode_ = 0;
    std::string failText_;
};

} // namespace ws

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_FRAME_HPP
