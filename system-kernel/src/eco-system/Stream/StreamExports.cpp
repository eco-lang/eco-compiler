//===- StreamExports.cpp - C exports of Eco.Kernel.Stream -----------------===//
//
// Compiled Elm code reaches the stream kernels of eco/system by C symbol name, and this file defines those symbols, one
// or more for each function of `Eco.Kernel.Stream`. Except for the two text conversions at the end, the work itself is
// done elsewhere, on the stream table that StreamTable.hpp describes.
//
// A stream operation is a Task, so calling an export does nothing to any stream. The export packs its arguments into
// one *payload* and returns a Task bound to a *body*, a function declared in StreamTable.hpp, which receives the
// payload each time the Task runs. An export that uses `makeAsyncBinding` or `makeAsyncBindingRaw` has a body that may
// park the task until the stream can answer. Only `utf8ToString` and `stringToUtf8`, at the end, are not Tasks: they
// are pure, and return their value at once.
//
// The body reads the payload by position, so the two must agree on its shape:
//   identity                tuple2( Int readCap, Int writeCap )                    mask 0x5
//   custom                  tuple2( tuple2( fn, state ),                           mask kind << 2
//                                   tuple2( Int readCap, Int writeCap ) )          mask 0x5; the outer mask is 0
//   textEncoder,
//   textDecoder             ()
//   compressor,
//   decompressor            raw Int algorithm
//   pipeThrough             tuple2( Int transformation, Int readable )             mask 0x5
//   pipeTo                  tuple2( Int writable, Int readable )                   mask 0x5
//   read, readChunk,
//   closeWritable           raw Int id
//   carryLine               tuple2( Int atEnd, Int id ), atEnd 0 or 1              mask 0x5
//   carryAppend             tuple2( Bytes, Int id )                                mask 0x4
//   write, enqueue          tuple2( value, Int id )                                mask kind | 0x4
//   cancelReadable,
//   cancelWritable          tuple2( String reason, Int id )                        mask 0x4
// The mask gives the slot kind of each member in 2 bits, the first member lowest: 0 a heap word, 1 a raw Int, 2 a raw
// Float, 3 a raw Char. `kind` is the slot kind of the state or value. A "raw Int" payload is the integer itself, not a
// reference to a boxed one.
//
// `custom`, `write` and `enqueue` take a value of any Elm type, and so have four symbols each. The compiler calls the
// one with the suffix `_Int`, `_Float` or `_Char` when the value has that type at the call, and passes it raw. The
// plain symbol takes a heap word. The value keeps its kind in the payload and is not boxed.
//
// A stream is named by its id, the `int64_t` key of its pair in the stream table. In the Elm types below, `SErr` is the
// failure `( Int kind, String reason )`.
//
// Each export runs inside `ECO_KERNEL_GUARD`, so a C++ exception thrown while it packs its arguments ends the process
// instead of unwinding into Elm frames. That guard does not cover the body, which runs later under its own.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "eco-system/Stream/StreamTable.hpp"

#include <cstring>
#include <string>

using namespace Eco::System;

extern "C" {

/// Returns a Task that creates an Identity pair and succeeds with its id. `readCap` and `writeCap` are its capacities,
/// counted in values, and one below 1 is raised to 1. Elm type: identity : Int -> Int -> Task Never Int.
uint64_t Eco_Kernel_Stream_identity(int64_t readCap, int64_t writeCap) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::unboxedInt(readCap),
                                         alloc::unboxedInt(writeCap), 0x5);
        return enc(makeBinding<streamIdentityBody>(payload));
    )
}

/// Returns a Task that creates a Custom pair over the Elm closure `action`, starting from `state`, and succeeds with
/// its id. `readCap` and `writeCap` are its capacities, counted in values; a `readCap` below 0 is raised to 0, and a
/// `writeCap` below 1 to 1. This symbol takes a `state` that is a heap word.
/// Elm type: custom : (s -> a -> ( Int, s, ( List b, String ) )) -> s -> Int -> Int -> Task Never Int.
uint64_t Eco_Kernel_Stream_custom(uint64_t action, uint64_t state, int64_t readCap,
                                  int64_t writeCap) {
    ECO_KERNEL_GUARD(
        HPointer fn = dec(action);
        HPointer st = dec(state);
        HPointer fs = alloc::listNil();
        HPointer caps = alloc::listNil();
        Elm::StackRootGuard g(&fn, &st, &fs, &caps);
        fs = alloc::tuple2(alloc::boxed(fn), alloc::boxed(st), 0);
        caps = alloc::tuple2(alloc::unboxedInt(readCap), alloc::unboxedInt(writeCap), 0x5);
        HPointer payload = alloc::tuple2(alloc::boxed(fs), alloc::boxed(caps), 0);
        return enc(makeBinding<streamCustomBody>(payload));
    )
}

/// Returns the Task of `custom` for a first state that is a raw Int, Float or Char. `kind` is its slot kind, 1 to 3.
/// The pair starts with the state in that kind.
static uint64_t customRaw(uint64_t action, Unboxable state, u64 kind, int64_t readCap, int64_t writeCap) {
    HPointer fn = dec(action);
    HPointer fs = alloc::listNil();
    HPointer caps = alloc::listNil();
    Elm::StackRootGuard g(&fn, &fs, &caps);
    fs = alloc::tuple2(alloc::boxed(fn), state, kind << 2);
    caps = alloc::tuple2(alloc::unboxedInt(readCap), alloc::unboxedInt(writeCap), 0x5);
    HPointer payload = alloc::tuple2(alloc::boxed(fs), alloc::boxed(caps), 0);
    return enc(makeBinding<streamCustomBody>(payload));
}

/// Does what `Eco_Kernel_Stream_custom` does, for a first state that is an Int.
uint64_t Eco_Kernel_Stream_custom_Int(uint64_t action, int64_t state, int64_t readCap, int64_t writeCap) {
    ECO_KERNEL_GUARD(return customRaw(action, alloc::unboxedInt(state), 1, readCap, writeCap);)
}

/// Does what `Eco_Kernel_Stream_custom` does, for a first state that is a Float.
uint64_t Eco_Kernel_Stream_custom_Float(uint64_t action, double state, int64_t readCap, int64_t writeCap) {
    ECO_KERNEL_GUARD(return customRaw(action, alloc::unboxedFloat(state), 2, readCap, writeCap);)
}

/// Does what `Eco_Kernel_Stream_custom` does, for a first state that is a Char, whose code point is the low 32 bits of
/// `state`. The high bits are ignored.
uint64_t Eco_Kernel_Stream_custom_Char(uint64_t action, uint64_t state, int64_t readCap, int64_t writeCap) {
    ECO_KERNEL_GUARD(
        return customRaw(action, alloc::unboxedChar(static_cast<uint32_t>(state & 0xFFFFFFFFu)), 3, readCap, writeCap);
    )
}

/// Returns a Task that creates a Codec pair encoding Strings as UTF-8 Bytes and succeeds with its id.
/// Elm type: textEncoder : Task Never Int.
uint64_t Eco_Kernel_Stream_textEncoder() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<streamTextEncoderBody>(alloc::unit()));
    )
}

/// Returns a Task that creates a Codec pair decoding UTF-8 Bytes into Strings and succeeds with its id.
/// Elm type: textDecoder : Task Never Int.
uint64_t Eco_Kernel_Stream_textDecoder() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<streamTextDecoderBody>(alloc::unit()));
    )
}

/// Returns a Task that creates a compressing Codec pair and succeeds with its id. `algorithm` names the format, as for
/// `newZlibCodec`: 0 gzip, 1 deflate in the zlib format, 2 raw deflate.
/// Elm type: compressor : Int -> Task Never Int.
uint64_t Eco_Kernel_Stream_compressor(int64_t algorithm) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<streamCompressorBody>(static_cast<uint64_t>(algorithm), Elm::PK_Int));
    )
}

/// Returns a Task that creates a decompressing Codec pair and succeeds with its id. `algorithm` is numbered as for
/// `Eco_Kernel_Stream_compressor`. Elm type: decompressor : Int -> Task Never Int.
uint64_t Eco_Kernel_Stream_decompressor(int64_t algorithm) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<streamDecompressorBody>(static_cast<uint64_t>(algorithm), Elm::PK_Int));
    )
}

/// Returns a Task that starts a pipe from the readable side of `readable` into the writable side of `transformation`.
/// It succeeds once the pipe has started, and the pipe's outcome is not reported.
/// Elm type: pipeThrough : Int -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_pipeThrough(int64_t transformation, int64_t readable) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::unboxedInt(transformation),
                                         alloc::unboxedInt(readable), 0x5);
        return enc(makeBinding<streamPipeThroughBody>(payload));
    )
}

/// Returns a Task that pipes the readable side of `readable` into the writable side of `writable`. It succeeds once the
/// pipe has finished, and fails if the pipe fails or if either of those sides is already in use.
/// Elm type: pipeTo : Int -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_pipeTo(int64_t writable, int64_t readable) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::unboxedInt(writable),
                                         alloc::unboxedInt(readable), 0x5);
        return enc(makeAsyncBinding<streamPipeToBody>(payload));
    )
}

/// Returns a Task that reads the next value of stream `id`. Bytes that `Stream.readLine` has read but not handed out,
/// the *carry*, come first, all of them as one value. Elm type: read : Int -> Task SErr a.
uint64_t Eco_Kernel_Stream_read(int64_t id) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<streamReadBody>(static_cast<uint64_t>(id), Elm::PK_Int));
    )
}

/// Returns a Task that reads the next value of stream `id` and leaves the `Stream.readLine` carry where it is.
/// Elm type: readChunk : Int -> Task SErr Bytes.
uint64_t Eco_Kernel_Stream_readChunk(int64_t id) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<streamReadChunkBody>(static_cast<uint64_t>(id), Elm::PK_Int));
    )
}

/// Returns a Task that takes the next line, without its line ending, from the `Stream.readLine` carry of stream `id`.
/// When no newline is left, it gives the rest of the carry if `atEnd` is True, and `Nothing` if it is False or the
/// carry is empty. `atEnd` is the word of the True or the False constant.
/// Elm type: carryLine : Bool -> Int -> Task Never (Maybe Bytes).
uint64_t Eco_Kernel_Stream_carryLine(uint64_t atEnd, int64_t id) {
    ECO_KERNEL_GUARD(
        int64_t end = Export::decodeBoxedBool(atEnd) ? 1 : 0;
        HPointer payload = alloc::tuple2(alloc::unboxedInt(end), alloc::unboxedInt(id), 0x5);
        return enc(makeBinding<streamCarryLineBody>(payload));
    )
}

/// Returns a Task that appends `bytes` to the `Stream.readLine` carry of stream `id`, or drops them if there is no
/// such stream. Elm type: carryAppend : Bytes -> Int -> Task Never ().
uint64_t Eco_Kernel_Stream_carryAppend(uint64_t bytes, int64_t id) {
    ECO_KERNEL_GUARD(
        HPointer b = dec(bytes);
        Elm::StackRootGuard g(&b);
        HPointer payload = alloc::tuple2(alloc::boxed(b), alloc::unboxedInt(id), 0x4);
        return enc(makeBinding<streamCarryAppendBody>(payload));
    )
}

/// Returns a Task that writes `value` to stream `id` and succeeds once the value has been passed on: transformed by an
/// in-memory pair, or written by a channel. This symbol takes a `value` that is a heap word.
/// Elm type: write : a -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_write(uint64_t value, int64_t id) {
    ECO_KERNEL_GUARD(
        HPointer v = dec(value);
        Elm::StackRootGuard g(&v);
        HPointer payload = alloc::tuple2(alloc::boxed(v), alloc::unboxedInt(id), 0x4);
        return enc(makeAsyncBinding<streamWriteBody>(payload));
    )
}

/// Returns a Task that writes `value` to stream `id` and succeeds once the value has been accepted: queued by an
/// in-memory pair, which may have to wait for room, or requested of a channel. This symbol takes a `value` that is a
/// heap word.
/// Elm type: enqueue : a -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_enqueue(uint64_t value, int64_t id) {
    ECO_KERNEL_GUARD(
        HPointer v = dec(value);
        Elm::StackRootGuard g(&v);
        HPointer payload = alloc::tuple2(alloc::boxed(v), alloc::unboxedInt(id), 0x4);
        return enc(makeAsyncBinding<streamEnqueueBody>(payload));
    )
}

/// Returns the Task of `write`, or of `enqueue` if `enqueue` is true, for a value `v` that is a raw Int, Float or
/// Char. `kindMask` is its slot kind, 1 to 3. The value stays raw in the payload and in the queues of an in-memory
/// pair.
static uint64_t writeRaw(Unboxable v, u64 kindMask, int64_t id, bool enqueue) {
    HPointer payload = alloc::tuple2(v, alloc::unboxedInt(id), kindMask | 0x4);
    return enqueue ? enc(makeAsyncBinding<streamEnqueueBody>(payload)) : enc(makeAsyncBinding<streamWriteBody>(payload));
}

/// Does what `Eco_Kernel_Stream_write` does, for a value that is an Int.
uint64_t Eco_Kernel_Stream_write_Int(int64_t value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedInt(value), 1, id, false);)
}

/// Does what `Eco_Kernel_Stream_write` does, for a value that is a Float.
uint64_t Eco_Kernel_Stream_write_Float(double value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedFloat(value), 2, id, false);)
}

/// Does what `Eco_Kernel_Stream_write` does, for a value that is a Char, whose code point is the low 32 bits of
/// `value`. The high bits are ignored.
uint64_t Eco_Kernel_Stream_write_Char(uint64_t value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedChar(static_cast<uint32_t>(value & 0xFFFFFFFFu)), 3, id, false);)
}

/// Does what `Eco_Kernel_Stream_enqueue` does, for a value that is an Int.
uint64_t Eco_Kernel_Stream_enqueue_Int(int64_t value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedInt(value), 1, id, true);)
}

/// Does what `Eco_Kernel_Stream_enqueue` does, for a value that is a Float.
uint64_t Eco_Kernel_Stream_enqueue_Float(double value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedFloat(value), 2, id, true);)
}

/// Does what `Eco_Kernel_Stream_enqueue` does, for a value that is a Char, whose code point is the low 32 bits of
/// `value`. The high bits are ignored.
uint64_t Eco_Kernel_Stream_enqueue_Char(uint64_t value, int64_t id) {
    ECO_KERNEL_GUARD(return writeRaw(alloc::unboxedChar(static_cast<uint32_t>(value & 0xFFFFFFFFu)), 3, id, true);)
}

/// Returns a Task that closes the writable side of stream `id` and succeeds once its queued writes are through and the
/// close is done. Elm type: closeWritable : Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_closeWritable(int64_t id) {
    ECO_KERNEL_GUARD(
        return enc(makeAsyncBindingRaw<streamCloseWritableBody>(static_cast<uint64_t>(id), Elm::PK_Int));
    )
}

/// Returns a Task that cancels the readable side of stream `id` with `reason`.
/// Elm type: cancelReadable : String -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_cancelReadable(uint64_t reason, int64_t id) {
    ECO_KERNEL_GUARD(
        HPointer r = dec(reason);
        Elm::StackRootGuard g(&r);
        HPointer payload = alloc::tuple2(alloc::boxed(r), alloc::unboxedInt(id), 0x4);
        return enc(makeBinding<streamCancelReadableBody>(payload));
    )
}

/// Returns a Task that cancels the writable side of stream `id` with `reason`.
/// Elm type: cancelWritable : String -> Int -> Task SErr ().
uint64_t Eco_Kernel_Stream_cancelWritable(uint64_t reason, int64_t id) {
    ECO_KERNEL_GUARD(
        HPointer r = dec(reason);
        Elm::StackRootGuard g(&r);
        HPointer payload = alloc::tuple2(alloc::boxed(r), alloc::unboxedInt(id), 0x4);
        return enc(makeBinding<streamCancelWritableBody>(payload));
    )
}

/// Returns `Just` the String whose UTF-8 is `bytes`, or `Nothing` if `bytes` is not well-formed UTF-8, as
/// `isValidUtf8` decides. Elm type: utf8ToString : Bytes -> Maybe String.
uint64_t Eco_Kernel_Stream_utf8ToString(uint64_t bytes) {
    ECO_KERNEL_GUARD(
        std::string data = toStdBytes(dec(bytes));   // copy out before allocating
        if (!isValidUtf8(data)) return enc(alloc::nothing());
        HPointer s = alloc::allocStringFromUTF8(data);
        return enc(alloc::just(alloc::boxed(s), true));   // fresh: `just` roots it
    )
}

/// Returns the UTF-8 encoding of the String `str` as Bytes. A lone surrogate in `str` becomes three bytes that are not
/// valid UTF-8. Elm type: stringToUtf8 : String -> Bytes.
uint64_t Eco_Kernel_Stream_stringToUtf8(uint64_t str) {
    ECO_KERNEL_GUARD(
        std::string data = toStdString(dec(str));
        if (data.empty()) return enc(alloc::emptyBytes());
        alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(data.size());
        std::memcpy(bb.bytes, data.data(), data.size());   // no allocation since bb
        return enc(bb.hp);
    )
}

} // extern "C"
