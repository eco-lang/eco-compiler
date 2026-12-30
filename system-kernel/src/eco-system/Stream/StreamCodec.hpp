//===- StreamCodec.hpp - Codec state of Codec-kind stream pairs -----------===//
//
// A codec stream turns each chunk written into it into zero or more chunks to be read out: it compresses,
// decompresses, or converts text to or from UTF-8. A chunk can end anywhere, in the middle of a character for
// example, so such a conversion must remember something from one chunk to the next. This component is that memory,
// called a codec here, and the engines that advance it. It knows nothing of streams.
//
// A codec is one of four kinds:
//
//   * A compressor and a decompressor use zlib, in one of three formats: `kCodecGzip`, `kCodecDeflate` (the zlib
//     format) or `kCodecDeflateRaw`. Each of their output chunks is at most 64 KiB. Decompression fails on input
//     that zlib finds to be invalid, on input that needs a preset dictionary, and on any data after the end of the
//     compressed stream. A second gzip member, as in two gzip files joined together, is such data. Raw deflate data
//     has no checksum, so a corrupted input can decompress to wrong data without an error.
//   * A text encoder turns UTF-16 code units into UTF-8 bytes. A high surrogate at the end of a chunk is carried into
//     the next one, and a surrogate with no partner becomes U+FFFD, the replacement character.
//   * A text decoder turns bytes that should be UTF-8 into text, held as well-formed UTF-8. It is lenient, in the
//     manner of the WHATWG UTF-8 decoder, and does not fail on bad input. A byte that does not fit where it stands
//     becomes U+FFFD, and so does a character cut short, as one U+FFFD for all of its bytes. A character split
//     between chunks is completed from the next chunk, and a byte order mark at the very start is dropped.
//
// Because a chunk can end partway through something, every codec has a final step, the flush, to be run once no more
// input will come. It ends a compressor's stream, checks that a decompressor has reached the end of its own, and turns
// a carried surrogate or an unfinished UTF-8 sequence into U+FFFD.
//
// Everything here works on ordinary C++ strings and never touches the Elm heap, so inputs must be copied out of the
// heap before a call, and heap values built from the outputs after it. No engine appends an empty output chunk.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_STREAM_STREAM_CODEC_HPP
#define ECO_SYSTEM_STREAM_STREAM_CODEC_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Eco::System {

/// One codec: its kind and whatever it carries from one chunk to the next.
///
/// The type is opaque here. A codec is made by `newZlibCodec`, `newTextEncoder` or `newTextDecoder`, and used only
/// through the functions below. A codec for compression or decompression also holds a zlib stream, which is released
/// when the codec is destroyed. Nothing in a codec is synchronised, so one codec must not be used from two threads at
/// once.
struct CodecState;

/// The deleter of a `CodecPtr`. It lets a `CodecPtr` be destroyed where `CodecState` is an incomplete type.
struct CodecDeleter {
    /// Destroys `c`, which must be null or have come from one of the `new*` functions below, and releases any zlib
    /// stream it holds. Null does nothing.
    void operator()(CodecState* c) const;
};

/// Sole ownership of a codec. Moving a `CodecPtr` leaves the codec at the same address, so a reference to the codec
/// stays valid until the codec is destroyed.
using CodecPtr = std::unique_ptr<CodecState, CodecDeleter>;

/// The `algorithm` value of `newZlibCodec` for the gzip format.
constexpr int kCodecGzip = 0;
/// The `algorithm` value of `newZlibCodec` for the zlib format.
constexpr int kCodecDeflate = 1;
/// The `algorithm` value of `newZlibCodec` for raw deflate data, with neither header nor checksum.
constexpr int kCodecDeflateRaw = 2;

/// Creates a compressor (`compress` true) or a decompressor for the format that `algorithm` names. Any value other than
/// `kCodecGzip` and `kCodecDeflate` is taken as `kCodecDeflateRaw`. A decompressor does not detect the format of its
/// input: one for gzip, for example, accepts only gzip data.
///
/// Compression uses zlib's default level. Throws `std::runtime_error` if zlib cannot set up the stream.
CodecPtr newZlibCodec(bool compress, int algorithm);
/// Creates a text encoder, which turns UTF-16 code units into UTF-8 bytes.
CodecPtr newTextEncoder();
/// Creates a text decoder, which turns UTF-8 bytes into text, replacing what is not valid UTF-8 with U+FFFD.
CodecPtr newTextDecoder();

/// Returns whether `c` takes its input as UTF-16 code units (a text encoder) rather than as bytes (every other kind).
bool codecTakesString(const CodecState& c);
/// Returns whether `c`'s outputs are text (a text decoder, whose output strings hold UTF-8) rather than bytes (every
/// other kind).
bool codecMakesString(const CodecState& c);

/// Feeds one input chunk to `c` and appends any outputs it produces to `out`.
///
/// A text encoder reads `units` and ignores `bytes`; every other kind reads `bytes` and ignores `units`. An empty chunk
/// produces no output. No chunk may be fed to `c` after `codecFlush`.
///
/// Returns an empty string on success, or otherwise the reason for the failure. Only a compressor or a decompressor
/// reports one. Once it has, every later call to it, `codecFlush` included, returns "The compression stream has
/// failed.". A call that fails may already have appended outputs, which stay in `out`. What zlib wrote in the step that
/// failed, up to 64 KiB, is dropped.
std::string codecTransform(CodecState& c, const std::string& bytes,
                           const std::u16string& units,
                           std::vector<std::string>& out);

/// Runs `c`'s final step, the flush, and appends any last outputs to `out`. Call it once, after the last chunk.
///
/// A compressor writes the end of its compressed stream, which makes a complete stream even if it was fed nothing. A
/// decompressor produces nothing, and fails if it has not seen the end of the compressed stream, so one that was fed
/// nothing fails too. A text encoder turns a carried high surrogate into U+FFFD, and a text decoder does the same with
/// an unfinished UTF-8 sequence.
///
/// Returns an empty string on success, or otherwise the reason for the failure, as `codecTransform` does.
std::string codecFlush(CodecState& c, std::vector<std::string>& out);

} // namespace Eco::System

#endif // ECO_SYSTEM_STREAM_STREAM_CODEC_HPP
