// Compiled code holds `Just x` of some `Maybe` types as `x` itself, and `Nothing` as a word that no `x` can be. A kernel
// that builds or reads such a `Maybe` must agree with it, and the type system cannot tell the two forms apart: a wrong
// one gives wrong data in the program.
//
// The tests establish that:
//
// - `KernelMaybe.hpp` tells `Just ""`, whose word is the Empty constant, from `Nothing`, whose word is
//   `eco.constant.spare` at the highest level. In the ordinary form Empty is `Nothing`;
// - `Url.percentDecode` returns the decoded text itself, for the empty text too, and the short `Nothing` for bad input;
// - `Elm_Kernel_Bytes_decodeNullable` returns the decoder's value itself, and the word it is given for `Nothing` when the
//   decoder fails, where `Elm_Kernel_Bytes_decode` returns a `Just` object and the Empty constant.
//
// The programs in test/elm-regex, test/elm-url and test/elm-bytes whose names end in `FormsTest` test the kernels and
// compiled code together.

#include "KernelMaybeTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/BytesOps.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/KernelMaybe.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"

#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::alloc;
namespace Export = Elm::Kernel::Export;

namespace {

uint64_t bits(HPointer p) { return Elm::hpBits(p); }

/// Returns the text of the String `s`.
std::string textOf(HPointer s) { return StringOps::toStdString(Allocator::instance().resolve(s)); }

void testShortForm() {
    initAllocator();
    HPointer empty = emptyString();
    TEST_ASSERT(isNothing(empty));
    TEST_ASSERT(!isShortNothing(shortJust(empty)));
    TEST_ASSERT(shortPayload(shortJust(empty)).has_value());
    TEST_ASSERT(isShortNothing(shortNothing()));
    TEST_ASSERT(!shortPayload(shortNothing()).has_value());

    HPointer text = allocStringFromUTF8("a");
    TEST_ASSERT(bits(shortJust(text)) == bits(text));
    TEST_ASSERT(bits(*shortPayload(text)) == bits(text));
}

/// Returns the result of `Url.percentDecode` on `text`.
HPointer percentDecode(const std::string& text) {
    return Export::decode(Elm_Kernel_Url_percentDecode(HPtr::fromHPointer(allocStringFromUTF8(text))).toBits());
}

void testPercentDecode() {
    initAllocator();
    TEST_ASSERT(textOf(percentDecode("a%20b")) == "a b");
    TEST_ASSERT(bits(percentDecode("")) == bits(emptyString()));
    TEST_ASSERT(isShortNothing(percentDecode("%")));
    TEST_ASSERT(isShortNothing(percentDecode("%ff")));
}

/// Stands in for a decoder: returns the pair of the offset and a text, or fails if there are no bytes.
void* textDecoder(void* args[]) {
    HPtr bytes = HPtr::fromBits(reinterpret_cast<uint64_t>(args[0]));
    (void)Elm_Kernel_Bytes_read_u8(bytes, 0);
    HPointer text = allocStringFromUTF8("text");
    return reinterpret_cast<void*>(bits(tuple2(unboxedInt(1), boxed(text), 0x1)));
}

void testDecode() {
    initAllocator();
    HPointer closure = allocClosure(textDecoder, 2);
    setClosureParamKind(Allocator::instance().resolve(closure), 1, PK_Int);  // the offset
    HPtr decoder = HPtr::fromHPointer(closure);
    HPtr one = HPtr::fromHPointer(BytesOps::fromVector({7}));
    HPtr none = HPtr::fromHPointer(BytesOps::fromVector({}));
    HPtr word = HPtr::fromHPointer(Elm::hpFromBits(Elm::spareWordFor(NULL_CONS_MAX - 1)));

    HPointer nullable = Export::decode(Elm_Kernel_Bytes_decodeNullable(decoder, one, word).toBits());
    TEST_ASSERT(textOf(nullable) == "text");
    TEST_ASSERT(Elm_Kernel_Bytes_decodeNullable(decoder, none, word).toBits() == word.toBits());

    HPointer ordinary = Export::decode(Elm_Kernel_Bytes_decode(decoder, one).toBits());
    const Custom* just = static_cast<const Custom*>(Allocator::instance().resolve(ordinary));
    TEST_ASSERT(just->header.tag == Tag_Custom && just->ctor == 0);
    TEST_ASSERT(textOf(just->values[0].p) == "text");
    TEST_ASSERT(isNothing(Export::decode(Elm_Kernel_Bytes_decode(decoder, none).toBits())));
}

}  // namespace

void registerKernelMaybeTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("kernel-maybe/short-form", testShortForm));
    suite.add(Testing::TestCase("kernel-maybe/url-percent-decode", testPercentDecode));
    suite.add(Testing::TestCase("kernel-maybe/bytes-decode", testDecode));
}
