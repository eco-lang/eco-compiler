// zlib takes the size of its input as a 32-bit number, so a caller that casts the size of a larger buffer to it loses
// all but the size modulo 2^32, with no error. The compression code of eco/system avoids this by feeding its input to
// zlib in slices, as ZlibFeed.hpp describes. A fault in how the slices after the first are fed would show only with an
// input larger than one slice, which ordinary tests do not use. These tests are the "zlib" area of
// `eco-system-core-test`.
//
// Normally a slice may be as large as 1 GiB. `testZlibSlicedFeeding` therefore uses a test hook to cut slices to 7
// bytes, so that 200,000 bytes of generated text take the paths for many slices. `testDeflaterOver4GiB` leaves the
// slice size alone and compresses a buffer of zero bytes that really is larger than 4 GiB.
//
// What the tests establish:
//
//   * `testZlibSlicedFeeding`: with 7-byte slices, text compressed by a gzip codec and decompressed by another comes
//     back unchanged; a gzip stream followed by junk is refused; and a message compressed by the WebSocket `Deflater`
//     inflates back to the same text. It exists only in builds with `ECO_TEST_HOOKS`; in others it is left out without
//     a message.
//   * `testDeflaterOver4GiB`: a `Deflater` message of 4 GiB + 4096 zero bytes inflates back to that many zero bytes. It
//     runs only if the environment variable `ECO_CORE_SLOW_TESTS` is "1", and otherwise prints that it is skipped.
//
// Among what is not tested: a codec given more than 4 GiB; the zlib and raw deflate formats of the codecs; the
// WebSocket `Inflater`; and that the 7-byte setting takes effect. Code that ignored it and cast the size would still
// pass `testZlibSlicedFeeding`, so only the slow test detects a size cut to 32 bits, and only in the `Deflater`.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Stream/StreamCodec.hpp"
#include "eco-system/Stream/ZlibFeed.hpp"
#include "eco-system/WebSocket/WsDeflate.hpp"

#include <zlib.h>

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

#include <sys/mman.h>

namespace {

/// Checks that `Deflater::message` compresses all of a message of 4 GiB + 4096 zero bytes: its output inflates, without
/// an error from zlib, to that number of bytes, all zero. If the size were cut to 32 bits, only 4096 would come back.
///
/// Does nothing but print that it is skipped unless `ECO_CORE_SLOW_TESTS` is "1", because it is slow: it deflates and
/// inflates the whole 4 GiB. The inflated bytes are checked and counted a buffer at a time, not kept.
void testDeflaterOver4GiB() {
    std::printf("zlib/deflater-message-over-4-gib\n");
    const char* slow = std::getenv("ECO_CORE_SLOW_TESTS");
    if (!slow || std::string(slow) != "1") {
        std::printf("  skipped: set ECO_CORE_SLOW_TESTS=1 to run it\n");
        return;
    }
    const size_t n = (size_t{1} << 32) + 4096;
    // Only ever read, so Linux normally backs it with shared pages of zeros and it takes up almost no memory.
    void* mem = mmap(nullptr, n, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK_MSG(mem != MAP_FAILED, "mmap of 4 GiB + 4096 failed");
    if (mem == MAP_FAILED) return;

    std::string out;
    Eco::System::ws::Deflater d(15, true);
    const bool deflated = d.message(static_cast<const char*>(mem), n, out);
    munmap(mem, n);
    CHECK_MSG(deflated, "Deflater::message failed");
    if (!deflated) return;
    out.append("\x00\x00\xff\xff", 4);   // the tail that `message` leaves out

    z_stream z{};
    CHECK(inflateInit2(&z, -15) == Z_OK);
    z.next_in = reinterpret_cast<Bytef*>(out.data());
    z.avail_in = static_cast<uInt>(out.size());   // a few MB, so the cast loses nothing
    std::vector<unsigned char> buf(1 << 20);
    uint64_t produced = 0;
    bool allZero = true;
    int r = Z_OK;
    for (;;) {
        z.next_out = buf.data();
        z.avail_out = static_cast<uInt>(buf.size());
        r = inflate(&z, Z_SYNC_FLUSH);
        size_t got = buf.size() - z.avail_out;
        for (size_t i = 0; i < got && allZero; i++) allZero = buf[i] == 0;
        produced += got;
        if (r != Z_OK || (z.avail_in == 0 && got == 0)) break;
    }
    inflateEnd(&z);
    CHECK_MSG(r == Z_OK || r == Z_BUF_ERROR || r == Z_STREAM_END,
              "inflate of the Deflater output failed: " + std::to_string(r));
    CHECK_MSG(allZero, "inflated bytes are not all zero");
    CHECK_MSG(produced == n, "ZLIB-01: deflated " + std::to_string(n) + " bytes (" +
                                 std::to_string(out.size()) + " compressed), inflated back " +
                                 std::to_string(produced));
}

#if ECO_TEST_HOOKS
/// Returns `n` bytes of text, the same on every call: words from "word0" to "word96" in a pseudo-random order, each
/// followed by a space. The text is cut to `n` bytes, which may be in the middle of a word.
std::string zlib01Text(size_t n) {
    std::string s;
    s.reserve(n);
    uint32_t x = 12345;
    while (s.size() < n) {
        x = x * 1103515245u + 12345u;
        s += "word" + std::to_string((x >> 16) % 97) + ' ';
    }
    s.resize(n);
    return s;
}

/// Inflates the raw deflate data `in`, which must be smaller than 4 GiB, and returns the output.
///
/// Sets `ok` to false if zlib cannot set up the stream or reports an error, and to true otherwise. After an error the
/// result is whatever was inflated before it. Data that is cut short is not an error: `ok` is true and the result is
/// what could be inflated.
std::string zlib01RawInflate(const std::string& in, bool& ok) {
    z_stream z{};
    ok = inflateInit2(&z, -15) == Z_OK;
    if (!ok) return {};
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    std::string out;
    std::vector<unsigned char> buf(1 << 16);
    int r = Z_OK;
    for (;;) {
        z.next_out = buf.data();
        z.avail_out = static_cast<uInt>(buf.size());
        r = inflate(&z, Z_SYNC_FLUSH);
        size_t got = buf.size() - z.avail_out;
        out.append(reinterpret_cast<const char*>(buf.data()), got);
        if (r != Z_OK || (z.avail_in == 0 && got == 0)) break;
    }
    inflateEnd(&z);
    ok = r == Z_OK || r == Z_BUF_ERROR || r == Z_STREAM_END;
    return out;
}

/// Checks the paths that feed zlib many slices, with the slice size set to 7 bytes, on 200,000 bytes of text.
///
/// A gzip codec compresses the text, fed to it in four chunks, and a second one decompresses the result, fed to it as
/// one chunk. Neither may report an error, and the text must come back unchanged. A third codec, fed the same gzip data
/// followed by "junk", must fail with the message for data after the end of the stream. Last, `Deflater::message`
/// compresses the text as one message, and zlib itself must inflate that back to the same text.
///
/// The slice size is shared by the whole process, and is set back to its default at the end.
void testZlibSlicedFeeding() {
    std::printf("zlib/input-fed-in-7-byte-slices\n");
    using namespace Eco::System;
    const std::string text = zlib01Text(200000);
    zlibSliceForTest().store(7);

    std::string gz;
    {
        CodecPtr c = newZlibCodec(/*compress=*/true, kCodecGzip);
        std::vector<std::string> outs;
        std::string err;
        for (size_t off = 0; off < text.size() && err.empty(); off += 50000)
            err = codecTransform(*c, text.substr(off, 50000), std::u16string(), outs);
        if (err.empty()) err = codecFlush(*c, outs);
        CHECK_MSG(err.empty(), "ZLIB-01: sliced compress failed: " + err);
        for (auto& o : outs) gz += o;
    }
    std::string back;
    {
        CodecPtr c = newZlibCodec(/*compress=*/false, kCodecGzip);
        std::vector<std::string> outs;
        std::string err = codecTransform(*c, gz, std::u16string(), outs);
        if (err.empty()) err = codecFlush(*c, outs);
        CHECK_MSG(err.empty(), "ZLIB-01: sliced decompress failed: " + err);
        for (auto& o : outs) back += o;
    }
    CHECK_MSG(back == text, "ZLIB-01: Codec round trip in 7-byte slices gave " + std::to_string(back.size()) +
                                " of " + std::to_string(text.size()) + " bytes");
    // Depending on the length of `gz`, the junk starts in the slice that ends the gzip data or in the one after it.
    {
        CodecPtr c = newZlibCodec(/*compress=*/false, kCodecGzip);
        std::vector<std::string> outs;
        std::string err = codecTransform(*c, gz + "junk", std::u16string(), outs);
        CHECK_MSG(err == "Junk found after end of compressed data.",
                  "ZLIB-01: trailing junk in a later slice gave \"" + err + "\"");
    }

    std::string wire;
    ws::Deflater d(15, true);
    CHECK(d.message(text.data(), text.size(), wire));
    wire.append("\x00\x00\xff\xff", 4);   // the tail that `message` leaves out
    bool ok = false;
    const std::string inflated = zlib01RawInflate(wire, ok);
    CHECK_MSG(ok && inflated == text, "ZLIB-01: Deflater in 7-byte slices round-tripped " +
                                          std::to_string(inflated.size()) + " of " + std::to_string(text.size()));

    zlibSliceForTest().store(0);
}
#endif

}  // namespace

void runZlibTests() {
#if ECO_TEST_HOOKS
    testZlibSlicedFeeding();
#endif
    testDeflaterOver4GiB();
}

void registerZlibScenarios() {}
