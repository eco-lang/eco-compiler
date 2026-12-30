// Tests of two checks in the Bytes kernel that keep it inside its buffers. A bad range that `Bytes.Decode` asks for
// has to fail the decode instead of reading outside the Bytes. An encoding too long for a Bytes value, whose length
// is held in 32 bits, has to stop the program: cut to 32 bits, its size would be too small, and a buffer of that size
// would be written past its end.
//
// The read test uses a Bytes value of 8 bytes. The size tests use a forged encoder. An encoder is a tree of heap
// objects that says what to write, and a sequence encoder stores the total width of its children, which the kernel
// trusts. The forged one claims a width of 2^32 + 8 and has no children, so the tests need no 4 GiB of data. Cut to
// 32 bits, that width would be 8.
//
// What the tests establish:
//
// - `Elm_Kernel_Bytes_read_bytes` returns for length 4 at offset 0. It throws `Elm::BytesDecodeFailure`, which
//   `Bytes.decode` turns into Nothing, for lengths -1, `INT64_MIN` and 9 at offset 0, and for length 1 at offset -1.
// - `elm_encoder_size`, given the forged encoder, ends the process with the message about the 4 GiB limit.
// - `Elm_Kernel_Bytes_encode` does the same.
//
// The two size tests fork, so they are not registered on Windows.
//
// Among what is not tested: what a successful read returns; a negative length at an offset that brings their sum back
// into range, which only the check of the sign refuses (the bounds check would refuse the negative lengths used
// here); and widths on either side of the limit, 2^32 - 1 and 2^32.

#include "BytesKernelTest.hpp"

#include "../ForkedChild.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/BytesOps.hpp"
#include "../../runtime/src/allocator/ElmBytesRuntime.h"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace Elm;

namespace {

/// Calls `read` and returns whether it throws `Elm::BytesDecodeFailure`. Any other exception passes through.
template <typename F>
bool throwsDecodeFailure(F&& read) {
    try {
        (void)read();
    } catch (const Elm::BytesDecodeFailure&) {
        return true;
    }
    return false;
}

/// Checks that a read inside an 8-byte value does not fail the decode, and that reads with a negative length, a
/// negative offset, or a length past the end do.
void testReadBytesRejectsNegativeLength() {
    initAllocator();
    std::vector<u8> data(8);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPtr bb = HPtr::fromHPointer(BytesOps::fromVector(data));

    TEST_ASSERT(!throwsDecodeFailure([&] { return Elm_Kernel_Bytes_read_bytes(4, bb, 0); }));
    TEST_ASSERT(throwsDecodeFailure([&] { return Elm_Kernel_Bytes_read_bytes(-1, bb, 0); }));
    TEST_ASSERT(throwsDecodeFailure([&] { return Elm_Kernel_Bytes_read_bytes(INT64_MIN, bb, 0); }));
    TEST_ASSERT(throwsDecodeFailure([&] { return Elm_Kernel_Bytes_read_bytes(1, bb, -1); }));
    TEST_ASSERT(throwsDecodeFailure([&] { return Elm_Kernel_Bytes_read_bytes(9, bb, 0); }));
}

// ---- The 4 GiB width limit -----------------------------------------------------------------------

/// The constructor index of a sequence encoder, whose field 0 is the total width, a raw Int, and whose field 1 is the
/// list of child encoders. It must equal `ENC_SEQ` in `BytesExports.cpp`, which the compiler does not check.
constexpr u32 kEncSeq = 8;

/// Returns a sequence encoder that claims a width of 2^32 + 8 and has no children.
///
/// It is a String encoder overwritten in place, because that also has two fields, a raw Int and a heap word. The
/// calling thread must have a heap. The result is not rooted, so it is good only until the next collection.
HPtr forgeWideSequenceEncoder() {
    const char16_t text[] = u"hi";
    HPtr enc = Elm_Kernel_Bytes_write_string(
        HPtr::fromHPointer(alloc::allocString(reinterpret_cast<const u16*>(text), 2)));
    Custom* node = static_cast<Custom*>(Allocator::instance().resolve(Kernel::Export::decode(enc.toBits())));
    TEST_ASSERT(node != nullptr && node->header.size == 2);
    const int64_t wide = (int64_t(1) << 32) + 8;
    node->ctor = kEncSeq;
    node->unboxed = 1;
    node->values[0].i = wide;
    node->values[1].p = alloc::listNil();
    return enc;
}

#if !defined(_WIN32)
/// Runs `call` on a forged wide encoder in a forked child, and fails the test unless the child ends other than by
/// exiting with 0 and its stderr has the Bytes kernel's message about an encoding of 2^32 + 8 bytes.
///
/// The child is not required to abort: with the message, any signal or non-zero exit passes. `what` names the call in
/// the failure text.
void checkWideEncoderRefused(const char* what, const std::function<void(HPtr)>& call) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&call]() -> int {
        initAllocator();
        call(forgeWideSequenceEncoder());
        std::fprintf(stderr, "returned\n");
        return 0;
    });
    const bool died = !(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0);
    const bool message = r.stderrText.find("an encoding of 4294967304 bytes exceeds the 4 GiB Bytes limit") !=
                         std::string::npos;
    if (!died || !message) {
        TEST_FAIL(std::string(what) + " on an encoder of width 2^32 + 8 did not die with the 4 GiB limit message; "
                  "stderr: " + r.stderrText);
    }
}

/// Checks that `elm_encoder_size` ends the process for the wide encoder. If it returns, the failure text shows the
/// size.
void testEncoderSizeRefusesWide() {
    checkWideEncoderRefused("elm_encoder_size", [](HPtr enc) {
        const u32 sz = elm_encoder_size(enc);
        std::fprintf(stderr, "elm_encoder_size returned %u\n", sz);
    });
}

/// Checks that `Elm_Kernel_Bytes_encode` ends the process for the wide encoder.
void testBytesEncodeRefusesWide() {
    // The allocator would refuse this size too, but with other words, so the message shows that the kernel's own
    // check stopped it.
    checkWideEncoderRefused("Elm_Kernel_Bytes_encode", [](HPtr enc) { (void)Elm_Kernel_Bytes_encode(enc); });
}
#endif

}  // namespace

void registerBytesKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("bytes-kernel/read-bytes-rejects-negative-length", testReadBytesRejectsNegativeLength));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("bytes-kernel/encoder-size-refuses-width-over-4-gib", testEncoderSizeRefusesWide));
    suite.add(Testing::TestCase("bytes-kernel/encode-refuses-width-over-4-gib", testBytesEncodeRefusesWide));
#endif
}
