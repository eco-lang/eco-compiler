//===- StringExports.cpp - C-linkage exports for String module -------------===//
//
// Defines the C entry points of elm/core's `String` kernel, which `KernelExports.h` declares and describes.
//
// Most of them only turn argument words into addresses, call the function of the same name in `String.hpp`, and turn
// the result back into a word. The addresses are taken just before the call, with nothing between that can collect.
//
// `map`, `filter`, `any`, `all`, `foldl` and `foldr` have their loops here, because they call an Elm closure for each
// Char. Two facts shape those loops.
//
// - A closure call is a *GC point*: it may run a collection, which can move the String, the closure and the
//   accumulator. So a loop reads the Chars from a copy in C++ memory, a `CharSnapshot`, and keeps the closure and a
//   boxed accumulator in roots. It needs no root for the String.
// - A closure has a *slot kind* for each argument and for its result: 0 for an `HPointer` word, 1 for a raw Int, 2 for
//   a raw Float and 3 for a raw Char. A loop calls the closure through a `DirectCall`, which reads these kinds only
//   once, if `DirectCall::ok` is true and the kinds the loop tests are the ones it needs. Otherwise it takes the
//   general path, through `eco_apply_closure_eval` or `eco_apply_closure_typed`, which inspect the closure at each
//   call.
//
// A Char is one code point. The loops take a valid surrogate pair as one Char, and a surrogate that is not part of one
// as a Char of its own.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "../DirectCall.hpp"
#include "String.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include <cassert>
#include <cstring>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;

extern "C" {

// This must not collect: the compiler's table of kernel facts records that it allocates nothing on the Elm heap.
int64_t Elm_Kernel_String_length(HPtr str) {
    uint64_t str_bits = str.toBits();
    HPointer h = Export::decode(str_bits);
    if (Elm::alloc::isEmptyString(h)) {
        return 0;
    }
    void* ptr = Export::toPtr(str_bits);
    assert(ptr && "Elm_Kernel_String_length: unexpected null pointer");
    return String::length(ptr);
}

HPtr Elm_Kernel_String_append(HPtr a, HPtr b) {
    HPointer result = String::append(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_join(HPtr sep, HPtr stringList) {
    HPointer result = String::join(Export::toPtr(sep.toBits()), Export::decode(stringList.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

// The mask discards the upper half of the argument register, which native code leaves unspecified for a Char.
HPtr Elm_Kernel_String_cons(uint64_t c_raw, HPtr str) {
    uint32_t c = static_cast<uint32_t>(c_raw & 0xFFFFFFFFu);
    HPointer result = String::cons(c, Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_uncons(HPtr str) {
    HPointer result = String::uncons(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_fromList(HPtr chars) {
    HPointer result = String::fromList(Export::decode(chars.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_slice(int64_t start, int64_t end, HPtr str) {
    HPointer result = String::slice(start, end, Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_split(HPtr sep, HPtr str) {
    HPointer result = String::split(Export::toPtr(sep.toBits()), Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_lines(HPtr str) {
    HPointer result = String::lines(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_words(HPtr str) {
    HPointer result = String::words(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_reverse(HPtr str) {
    HPointer result = String::reverse(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_toUpper(HPtr str) {
    HPointer result = String::toUpper(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_toLower(HPtr str) {
    HPointer result = String::toLower(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_trim(HPtr str) {
    HPointer result = String::trim(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_trimLeft(HPtr str) {
    HPointer result = String::trimLeft(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_trimRight(HPtr str) {
    HPointer result = String::trimRight(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_startsWith(HPtr prefix, HPtr str) {
    return HPtr::fromBits(Export::encodeBoxedBool(String::startsWith(Export::toPtr(prefix.toBits()), Export::toPtr(str.toBits()))));
}

HPtr Elm_Kernel_String_endsWith(HPtr suffix, HPtr str) {
    return HPtr::fromBits(Export::encodeBoxedBool(String::endsWith(Export::toPtr(suffix.toBits()), Export::toPtr(str.toBits()))));
}

// This must not collect, for the reason given at `Elm_Kernel_String_length`. `startsWith` and `endsWith` may.
HPtr Elm_Kernel_String_contains(HPtr needle, HPtr haystack) {
    return HPtr::fromBits(Export::encodeBoxedBool(String::contains(Export::toPtr(needle.toBits()), Export::toPtr(haystack.toBits()))));
}

HPtr Elm_Kernel_String_indexes(HPtr needle, HPtr haystack) {
    HPointer result = String::indexes(Export::toPtr(needle.toBits()), Export::toPtr(haystack.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_toInt(HPtr str) {
    HPointer result = String::toInt(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_toFloat(HPtr str) {
    HPointer result = String::toFloat(Export::toPtr(str.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_fromNumber(HPtr n) {
    uint64_t n_bits = n.toBits();
    void* ptr = Export::toPtr(n_bits);
    HPointer result = String::fromNumber(ptr);
    return HPtr::fromBits(Export::encode(result));
}

// This function and the three below it format through `StringOps::fromInt` or `StringOps::fromFloat`, as
// `String::fromNumber` does, so a number has the same text whichever of them formats it.
HPtr Elm_Kernel_String_fromNumber_Int(int64_t n) {
    HPointer result = Elm::StringOps::fromInt(n);
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_String_fromNumber_Float(double n) {
    HPointer result = Elm::StringOps::fromFloat(n);
    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_string_from_int(int64_t n) {
    HPointer result = Elm::StringOps::fromInt(n);
    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_string_from_double(double f) {
    HPointer result = Elm::StringOps::fromFloat(f);
    return HPtr::fromBits(Export::encode(result));
}

//===----------------------------------------------------------------------===//
// Higher-order String functions (closure-based)
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Closure-calling helpers.
//
// The three `call...` functions make one call on the general path. A closure may take its arguments all at once or in
// stages, and the `eco_apply_closure_*` functions handle both. A call may collect, and does not correct the words it
// was given. So a caller that needs the closure or a boxed accumulator again must root it, and encode it again from the
// root for the next call.
//===----------------------------------------------------------------------===//

/// The argument kinds of a call with one raw Char, which the apply function compares with those of the closure's slots.
/// For a boxed slot it makes a box, which aborts the process unless boxes are allowed (`BoxPolicy.hpp`). The first
/// argument of `makeEvalParamLayout`, the result kind, is not read.
static constexpr auto kLayoutChar1     = Elm::makeEvalParamLayout<1>(0, {3});      // (Char)
/// The argument kinds of a call with a raw Char, treated as in `kLayoutChar1`, followed by a boxed value, which is
/// unboxed for a raw slot.
static constexpr auto kLayoutCharBoxed = Elm::makeEvalParamLayout<2>(0, {3, 0});   // (Char, a)

/// Returns the Char that the closure `closure_hptr` returns for the Char `c`. A GC point.
///
/// The closure must return its Char raw. One that returns it boxed aborts the process.
static uint32_t callCharToCharClosure(HPtr closure_hptr, uint32_t c) {
    const auto* layout = Elm::asLayout(&kLayoutChar1);
    int64_t args[1] = { static_cast<int64_t>(c) };
    uint32_t result = 0;
    eco_apply_closure_eval(closure_hptr, args, 1, layout, &result, /*desired_kind=*/3);
    return result;
}

/// Returns whether the closure `closure_hptr` returns True for the Char `c`. The closure must return a Bool, which is
/// always the word of True or False and never raw. A GC point.
static bool callCharToBoolClosure(HPtr closure_hptr, uint32_t c) {
    const auto* layout = Elm::asLayout(&kLayoutChar1);
    int64_t args[1] = { static_cast<int64_t>(c) };
    HPtr result_hptr = eco_apply_closure_typed(closure_hptr, args, 1, layout);
    return Export::decodeBoxedBool(result_hptr.toBits());
}

/// Returns the word of the next accumulator, which the fold step `closure_hptr` returns for the Char `c` and the
/// accumulator word `acc`. A GC point, and the word returned is not rooted.
///
/// An accumulator is boxed on both sides of this call. If the step returns an Int, Float or Char raw, a box is made for
/// it, which aborts the process unless boxes are allowed (`BoxPolicy.hpp`).
static uint64_t callFoldClosure(HPtr closure_hptr, uint32_t c, uint64_t acc) {
    const auto* layout = Elm::asLayout(&kLayoutCharBoxed);
    int64_t args[2] = { static_cast<int64_t>(c), static_cast<int64_t>(acc) };
    return eco_apply_closure_typed(closure_hptr, args, 2, layout).toBits();
}

/// Returns whether `dc` can be used, its first argument is a raw Char, and its second argument has the kind of its
/// result. If so, writes that kind to `accKind`; otherwise leaves `accKind` unchanged.
///
/// `dc` must have been made for two arguments. When the result is true, each call's result already has the kind the
/// next call takes, so an accumulator of a raw kind stays raw between calls.
static bool foldCallFits(const Elm::DirectCall& dc, uint32_t& accKind) {
    if (!dc.ok() || dc.argKind(0) != 3 || dc.argKind(1) != dc.resultKind()) return false;
    accKind = dc.resultKind();
    return true;
}

/// Returns whether `dc` can be used and its first argument is a raw Char. It does not look at the result kind, which
/// a caller that needs a raw result must test.
static bool charCallFits(const Elm::DirectCall& dc) {
    return dc.ok() && dc.argKind(0) == 3;
}

/// A copy of the UTF-16 units of a String, in C++ memory.
///
/// The copy is made at construction and does not refer to the String afterwards, so a collection does not affect it.
/// It cannot be copied or moved. The units of a short String are copied without allocating C++ heap memory for the
/// copy.
class CharSnapshot {
public:
    /// Copies the units of the String at address `str`, which may have any form. Null, which stands for `""`, gives an
    /// empty copy. Never collects.
    ///
    /// The length in the String's header must be its true length. A rope of 2^32 units or more breaks this, and its
    /// units are then written past the end of the copy.
    explicit CharSnapshot(void* str) {
        if (!str) return;
        n_ = static_cast<Header*>(str)->size;
        u16* dst = inline_;
        if (n_ > kInline) {
            heap_.resize(n_);
            dst = heap_.data();
        }
        data_ = dst;
        if (Elm::StringOps::isUtf8(str)) {
            // The bytes are ASCII, so each is one unit.
            auto pr = Elm::StringOps::utf8Bytes(str);
            n_ = pr.second;
            for (size_t i = 0; i < n_; ++i) dst[i] = pr.first[i];
            return;
        }
        size_t at = 0;
        Elm::StringOps::forEachSegment(str, [&](const u16* p, u32 k) {
            std::memcpy(dst + at, p, k * sizeof(u16));
            at += k;
        });
        n_ = at;
    }
    CharSnapshot(const CharSnapshot&) = delete;
    CharSnapshot& operator=(const CharSnapshot&) = delete;

    /// Returns the address of the first unit. It is never null, and stays valid as long as this object.
    const u16* data() const { return data_; }
    /// Returns the number of units, which is not the number of Chars if there is a surrogate pair.
    size_t size() const { return n_; }
    /// Returns whether there are no units.
    bool empty() const { return n_ == 0; }

private:
    /// The most units that are kept in `inline_`. It adds twice this many bytes to the stack frame of each kernel that
    /// makes a `CharSnapshot`.
    static constexpr size_t kInline = 256;
    u16 inline_[kInline];
    std::vector<u16> heap_;      ///< Holds the units of a String longer than `kInline`, and is otherwise empty.
    const u16* data_ = inline_;  ///< The units, in `inline_` or in `heap_`.
    size_t n_ = 0;
};

/// Returns the word of the String of the UTF-16 units in `result`: the Empty constant if there are none, a UTF-8 form
/// if they are all ASCII and UTF-8 Strings are enabled, and otherwise a UTF-16 String. A GC point unless `result` is
/// empty. The word returned is not rooted.
///
/// `result` must hold at most `UINT32_MAX` units, which is not checked for a UTF-16 String.
static HPtr materializeString(const std::vector<u16>& result) {
    if (result.empty()) return HPtr::fromBits(Export::encode(Elm::alloc::emptyString()));
    u16 acc = 0;
    for (u16 c : result) acc |= c;
    if (acc < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
        Elm::StringOps::AsciiOut out = Elm::StringOps::allocAsciiOut(result.size());
        for (size_t i = 0; i < result.size(); ++i) out.dst[i] = static_cast<u8>(result[i]);
        return HPtr::fromBits(Export::encode(Elm::StringOps::finishAsciiOut(out)));
    }
    return HPtr::fromBits(
        Export::encode(Elm::alloc::allocString(result.data(), result.size())));
}

HPtr Elm_Kernel_String_map(HPtr closure, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) {
        return HPtr::fromBits(Export::encode(Elm::alloc::emptyString()));
    }

    HPointer closureHP = Export::decode(closure.toBits());
    Elm::StackRootGuard closureRoot(&closureHP);

    std::vector<u16> result;
    result.reserve(chars.size());
    const size_t n = chars.size();
    {
        Elm::DirectCall dc(&closureHP, 1);
        // A closure whose Elm result type is Char returns it raw. If this one does not, the general path calls it and
        // aborts on the boxed result.
        if (charCallFits(dc) && dc.resultKind() == 3) {
            for (size_t i = 0; i < n;) {
                uint64_t args[1] = { Elm::StringOps::nextCodePoint(chars.data(), n, i) };
                Elm::StringOps::appendCodePoint(result, static_cast<uint32_t>(dc.call(args)));
            }
            return materializeString(result);
        }
    }
    for (size_t i = 0; i < n;) {
        uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        Elm::StringOps::appendCodePoint(result, callCharToCharClosure(cl, c));
    }
    return materializeString(result);
}

HPtr Elm_Kernel_String_filter(HPtr closure, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) {
        return HPtr::fromBits(Export::encode(Elm::alloc::emptyString()));
    }

    HPointer closureHP = Export::decode(closure.toBits());
    Elm::StackRootGuard closureRoot(&closureHP);

    std::vector<u16> result;
    result.reserve(chars.size());
    const size_t n = chars.size();
    {
        Elm::DirectCall dc(&closureHP, 1);
        if (charCallFits(dc)) {
            for (size_t i = 0; i < n;) {
                // `start` marks the Char's own units, so a Char that is kept is copied and not encoded again.
                size_t start = i;
                uint64_t args[1] = { Elm::StringOps::nextCodePoint(chars.data(), n, i) };
                if (Export::decodeBoxedBool(dc.call(args)))
                    result.insert(result.end(), chars.data() + start, chars.data() + i);
            }
            return materializeString(result);
        }
    }
    for (size_t i = 0; i < n;) {
        size_t start = i;
        uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        if (callCharToBoolClosure(cl, c))
            result.insert(result.end(), chars.data() + start, chars.data() + i);
    }
    return materializeString(result);
}

HPtr Elm_Kernel_String_any(HPtr closure, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) {
        return HPtr::fromBits(Export::encodeBoxedBool(false));
    }

    HPointer closureHP = Export::decode(closure.toBits());
    Elm::StackRootGuard closureRoot(&closureHP);

    const size_t n = chars.size();
    {
        Elm::DirectCall dc(&closureHP, 1);
        if (charCallFits(dc)) {
            for (size_t i = 0; i < n;) {
                uint64_t args[1] = { Elm::StringOps::nextCodePoint(chars.data(), n, i) };
                if (Export::decodeBoxedBool(dc.call(args))) return HPtr::fromBits(Export::encodeBoxedBool(true));
            }
            return HPtr::fromBits(Export::encodeBoxedBool(false));
        }
    }
    for (size_t i = 0; i < n;) {
        uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        if (callCharToBoolClosure(cl, c)) {
            return HPtr::fromBits(Export::encodeBoxedBool(true));
        }
    }
    return HPtr::fromBits(Export::encodeBoxedBool(false));
}

HPtr Elm_Kernel_String_all(HPtr closure, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) {
        return HPtr::fromBits(Export::encodeBoxedBool(true));
    }

    HPointer closureHP = Export::decode(closure.toBits());
    Elm::StackRootGuard closureRoot(&closureHP);

    const size_t n = chars.size();
    {
        Elm::DirectCall dc(&closureHP, 1);
        if (charCallFits(dc)) {
            for (size_t i = 0; i < n;) {
                uint64_t args[1] = { Elm::StringOps::nextCodePoint(chars.data(), n, i) };
                if (!Export::decodeBoxedBool(dc.call(args))) return HPtr::fromBits(Export::encodeBoxedBool(false));
            }
            return HPtr::fromBits(Export::encodeBoxedBool(true));
        }
    }
    for (size_t i = 0; i < n;) {
        uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        if (!callCharToBoolClosure(cl, c)) {
            return HPtr::fromBits(Export::encodeBoxedBool(false));
        }
    }
    return HPtr::fromBits(Export::encodeBoxedBool(true));
}

HPtr Elm_Kernel_String_foldl(HPtr closure, HPtr acc, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) return acc;

    HPointer closureHP = Export::decode(closure.toBits());
    HPointer accHP     = Export::decode(acc.toBits());
    Elm::StackRootGuard loopRoots(&closureHP, &accHP);

    const size_t n = chars.size();
    {
        Elm::DirectCall dc(&closureHP, 2);
        uint32_t ak;
        if (foldCallFits(dc, ak)) {
            // A raw accumulator is carried in `a`. A boxed one is carried in the root `accHP`, because `a` is stale
            // after the next collection.
            uint64_t a = Elm::DirectCall::unbox(Export::encode(accHP), ak);
            for (size_t i = 0; i < n;) {
                uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
                uint64_t args[2] = { c, ak == 0 ? Export::encode(accHP) : a };
                a = dc.call(args);
                if (ak == 0) accHP = Export::decode(a);
            }
            if (ak != 0) return HPtr::fromBits(Elm::DirectCall::box(a, ak));
            return HPtr::fromBits(Export::encode(accHP));
        }
    }
    for (size_t i = 0; i < n;) {
        uint32_t c = Elm::StringOps::nextCodePoint(chars.data(), n, i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        uint64_t newAcc = callFoldClosure(cl, c, Export::encode(accHP));
        accHP = Export::decode(newAcc);
    }
    return HPtr::fromBits(Export::encode(accHP));
}

HPtr Elm_Kernel_String_foldr(HPtr closure, HPtr acc, HPtr str) {
    CharSnapshot chars(Export::toPtr(str.toBits()));
    if (chars.empty()) return acc;

    HPointer closureHP = Export::decode(closure.toBits());
    HPointer accHP     = Export::decode(acc.toBits());
    Elm::StackRootGuard loopRoots(&closureHP, &accHP);

    {
        Elm::DirectCall dc(&closureHP, 2);
        uint32_t ak;
        if (foldCallFits(dc, ak)) {
            // The accumulator is carried as in `foldl`.
            uint64_t a = Elm::DirectCall::unbox(Export::encode(accHP), ak);
            for (size_t i = chars.size(); i > 0;) {
                uint32_t c = Elm::StringOps::prevCodePoint(chars.data(), i);
                uint64_t args[2] = { c, ak == 0 ? Export::encode(accHP) : a };
                a = dc.call(args);
                if (ak == 0) accHP = Export::decode(a);
            }
            if (ak != 0) return HPtr::fromBits(Elm::DirectCall::box(a, ak));
            return HPtr::fromBits(Export::encode(accHP));
        }
    }
    for (size_t i = chars.size(); i > 0;) {
        uint32_t c = Elm::StringOps::prevCodePoint(chars.data(), i);
        HPtr cl = HPtr::fromBits(Export::encode(closureHP));
        uint64_t newAcc = callFoldClosure(cl, c, Export::encode(accHP));
        accHP = Export::decode(newAcc);
    }
    return HPtr::fromBits(Export::encode(accHP));
}

} // extern "C"
