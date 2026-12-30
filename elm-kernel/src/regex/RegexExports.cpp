//===- RegexExports.cpp - C-linkage exports for Regex module --------------===//
//
// The kernel functions of elm/regex, built on the vendored SRELL library, a header-only engine with an interface
// modelled on `std::regex`. `KernelExports.h` gives the contract of each function; this comment gives the ideas they
// share.
//
// A compiled pattern is a C++ object and cannot live on the Elm heap. An Elm `Regex` is therefore a small heap object
// that holds the pattern's id in a process-wide side table, and means nothing in another process. Patterns are
// interned: the same pattern with the same options has one table entry and one id, so the table grows with the number
// of distinct patterns and not with the number of compilations. Entries are never removed, so a compiled pattern
// outlives every Elm value that names it, and the collector has nothing to do with the table.
//
// The text of patterns and subjects is read as UTF-16 code units, as JavaScript reads it for a regex without the `u`
// flag. A character above U+FFFF is two units, so `.` matches it twice, one surrogate at a time, and a lone surrogate
// is a character like any other. SRELL's own UTF-16 regex joins surrogate pairs, so the engine is instantiated with
// `UnitTraits`, which does not. Each function that matches copies the subject into a `std::u16string` and searches the
// copy, so a position in it is the UTF-16 index that a `Match` reports, and no collection moves the text during a
// search.
//
// SRELL does not follow JavaScript without the `u` flag in everything. Among the differences:
//
// - Its syntax is stricter. Escaping a character that has no need of it is mostly an error, as in `\-` outside a
//   character class, and so is an unpaired `]` or `}`. JavaScript takes the character literally in these cases.
// - Two adjacent escapes that form a surrogate pair, as in `\uD83D\uDE00`, are read as one character above U+FFFF. No
//   unit of a subject equals it, so they do not match that character there. The character itself, written in the
//   pattern outside a character class, does match.
// - Ignoring case uses Unicode simple case folding, where JavaScript compares upper-case forms and never takes a
//   non-ASCII unit for an ASCII one. U+017F and U+212A, for example, match `s` and `k` here.
// - After an empty match, the iterator first looks for a non-empty match at the same position, and moves on by one unit
//   only if there is none. JavaScript's `replace` moves on at once.
//
// SRELL reports a pattern that it cannot compile, or a search that exhausts its limit on backtracking, by throwing
// `srell::regex_error`. Each exported function that compiles or matches catches it and returns an ordinary value.
// A word that does not name a known `Regex` gets the same answer as a failed search. No other exception is caught, so
// one thrown by the function that `Regex.replace` calls propagates.
//
// Building the results allocates on the Elm heap, and `Regex.replace` calls Elm code, so heap words that are needed
// afterwards are rooted, as `HeapHelpers.hpp` requires. That includes the subject's own word wherever a failure
// part-way returns it.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/KernelMaybe.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "../../vendor/srell.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::alloc;

namespace {

/// The constructor tag of an Elm `Regex` value, whose fields are the side-table id and then the `caseInsensitive` and
/// `multiline` options as 0 or 1, all three raw Ints. It is not one of the tags reserved from `CTOR_RESERVED_MIN` up.
static constexpr u16 CTOR_REGEX = 0xFF00;

/// SRELL traits that read each `charT` as one character. The `utf_traits` that `srell::regex_traits` gives for
/// `char16_t` would join a surrogate pair into one code point.
template <class charT>
struct UnitTraits : public srell::regex_traits<charT> {
    typedef srell::re_detail::utf_traits_core<charT> utf_traits;
};

/// A pattern compiled to match UTF-16 code units one at a time.
using UnitRegex = srell::basic_regex<char16_t, UnitTraits<char16_t>>;
/// A position in the C++ copy of a subject. It is good only while that copy exists and is not changed.
using U16Iter = std::u16string::const_iterator;
/// An iterator over the successive matches of a `UnitRegex` in a subject. A default-constructed one is the end.
/// It refers to the regex and the subject, which must both outlive it.
using UnitIterator = srell::regex_iterator<U16Iter, char16_t, UnitTraits<char16_t>>;
/// The result of one search, empty if nothing matched. Submatch 0 is the whole match, and the capture groups follow.
/// The submatches are ranges of the subject, and stay good only while the subject does.
using UnitMatch = srell::match_results<U16Iter>;

/// The next side-table id to hand out. Ids start at 1 and are never reused. Like the tables, it is read and written
/// without synchronisation, so only the one thread that runs Elm code may use it.
static int64_t s_nextRegexId = 1;
/// Returns the side table, from id to compiled pattern. Entries are allocated with `new` and never removed or freed,
/// so a pointer found in it stays good until the process ends. The table is unsynchronised.
static std::unordered_map<int64_t, UnitRegex*>& regexTable() {
    static std::unordered_map<int64_t, UnitRegex*> table;
    return table;
}

/// Returns the intern table, from the `internKey` of a pattern and its options to its id in `regexTable`. A pattern
/// that does not compile is not entered. The table lives as long as the process and is unsynchronised.
static std::unordered_map<std::u16string, int64_t>& internTable() {
    static std::unordered_map<std::u16string, int64_t> table;
    return table;
}

/// Returns the intern table's key for `pattern` with the given options: one unit holding the two options as bits, and
/// then the pattern's units. As the prefix has a fixed length, different options never give the same key.
static std::u16string internKey(const std::u16string& pattern, bool caseInsensitive, bool multiline) {
    std::u16string key;
    key.reserve(pattern.size() + 1);
    key.push_back(static_cast<char16_t>((caseInsensitive ? 1 : 0) | (multiline ? 2 : 0)));
    key.append(pattern);
    return key;
}

/// Adds `re`, which must have been allocated with `new`, to the side table and returns its new id. The table keeps
/// `re` until the process ends.
static int64_t registerRegex(UnitRegex* re) {
    int64_t id = s_nextRegexId++;
    regexTable()[id] = re;
    return id;
}

/// Returns the side-table id of `pattern` with the given options, compiling and entering it if it is not interned yet.
/// Throws `srell::regex_error`, and enters nothing, if the pattern does not compile. Does not allocate on the Elm
/// heap.
static int64_t internRegex(const std::u16string& pattern, bool caseInsensitive, bool multiline) {
    std::u16string key = internKey(pattern, caseInsensitive, multiline);
    auto& interned = internTable();
    auto it = interned.find(key);
    if (it != interned.end()) return it->second;

    srell::regex_constants::syntax_option_type flags = srell::regex_constants::ECMAScript;
    if (caseInsensitive) {
        flags |= srell::regex_constants::icase;
    }
    if (multiline) {
        flags |= srell::regex_constants::multiline;
    }
    UnitRegex* re = new UnitRegex(pattern.data(), pattern.size(), flags);
    int64_t id = registerRegex(re);
    interned.emplace(std::move(key), id);
    return id;
}

/// Returns a new Elm `Regex` value for side-table entry `id`. The options must be those the entry was compiled with,
/// so that equal entries give equal values. A GC point.
static HPointer regexValue(int64_t id, bool caseInsensitive, bool multiline) {
    std::vector<Unboxable> values(3);
    values[0].i = id;
    values[1].i = caseInsensitive ? 1 : 0;
    values[2].i = multiline ? 1 : 0;
    // Slot kind 1, a raw Int, for each of the three fields, at 2 bits a field.
    return custom(CTOR_REGEX, values, 0x15);
}

/// Returns a copy of the UTF-16 units of the Elm String `strEnc`, whatever its heap form. `""` gives an empty copy, and
/// so does any other word that `toPtr` turns into null. Does not allocate on the Elm heap.
std::u16string elmStringToU16(uint64_t strEnc) {
    HPointer hp = Export::decode(strEnc);
    if (Elm::alloc::isEmptyString(hp)) return {};

    void* ptr = Export::toPtr(strEnc);
    if (!ptr) return {};
    return Elm::StringOps::toStdU16String(ptr);
}

/// Returns a new Elm String with exactly the units of `s`, lone surrogates included. Unless it is empty, it is stored
/// as UTF-16, even when all the units are ASCII. A GC point unless `s` is empty.
HPointer u16ToElmString(const std::u16string& s) {
    return allocString(s);
}

/// Returns a new Elm String with the `n` units at `p`, which must not point into the Elm heap, because they are read
/// after a GC point. A GC point unless `n` is 0.
///
/// If `n` is 0, the result is the Empty constant. When the units are all ASCII and UTF-8 Strings are enabled, it is in
/// a UTF-8 form, so that appending it to another UTF-8 String need not widen either. Otherwise it is UTF-16.
HPointer unitsToElmString(const char16_t* p, size_t n) {
    if (n == 0) return emptyString();
    if (Allocator::instance().getConfig().utf8_strings_enabled) {
        char16_t acc = 0;
        for (size_t i = 0; i < n; ++i) acc |= p[i];
        if (acc < 0x80) {
            StringOps::AsciiOut out = StringOps::allocAsciiOut(n);
            for (size_t i = 0; i < n; ++i) out.dst[i] = static_cast<u8>(p[i]);
            return StringOps::finishAsciiOut(out);
        }
    }
    return allocString(reinterpret_cast<const u16*>(p), n);
}

/// Appends the units of the Elm String `strEnc`, whatever its heap form, to `out`. A word that `toPtr` turns into null,
/// such as that of `""`, adds nothing. Does not allocate on the Elm heap.
void appendStringUnits(std::u16string& out, uint64_t strEnc) {
    void* ptr = Export::toPtr(strEnc);
    if (!ptr) return;
    StringOps::forEachSegmentEx(
        ptr,
        [&](const u16* p, u32 k) { out.append(reinterpret_cast<const char16_t*>(p), k); },
        [&](const u8* p, u32 k) {
            const size_t at = out.size();
            out.resize(at + k);
            for (u32 i = 0; i < k; ++i) out[at + i] = static_cast<char16_t>(p[i]);
        });
}

/// Returns the compiled pattern that the Elm `Regex` value `regexEnc` names. The pointer stays good until the process
/// ends.
///
/// Returns null if the word has no object behind it, if the object's constructor tag is not `CTOR_REGEX`, or if its id
/// is not in the side table. That the object is a `Custom` is not checked, so the caller must make sure of it.
UnitRegex* getCompiledRegex(uint64_t regexEnc) {
    void* ptr = Export::toPtr(regexEnc);
    if (!ptr) return nullptr;

    Custom* c = static_cast<Custom*>(ptr);
    if (c->ctor != CTOR_REGEX) return nullptr;

    int64_t id = c->values[0].i;
    auto& table = regexTable();
    auto it = table.find(id);
    if (it == table.end()) return nullptr;
    return it->second;
}

/// The capture groups of one match, in order: whether each took part in the match, and the units it captured, which are
/// empty if it did not. The text is a copy, independent of the subject.
using Submatches = std::vector<std::pair<bool, std::u16string>>;

/// Returns the capture groups of `match`, leaving out submatch 0, which is the whole match.
Submatches submatchesOf(const UnitMatch& match) {
    Submatches out;
    for (size_t i = 1; i < match.size(); ++i) {
        if (match[i].matched) {
            out.push_back({true, match[i].str()});
        } else {
            out.push_back({false, std::u16string()});
        }
    }
    return out;
}

/// Returns a new Elm `Regex.Match` record,
/// `{ match : String, index : Int, number : Int, submatches : List (Maybe String) }`.
///
/// `match` is the `matchLen` units at `matchUnits`, which must not point into the Elm heap, because they are read after
/// a GC point. A group that took no part in the match becomes `Nothing`, and one that captured no text becomes
/// `Just ""`. A GC point.
HPointer createMatch(const char16_t* matchUnits, size_t matchLen, int64_t index, int64_t number,
                     const Submatches& submatches) {
    // The list is held across the GC points below. The String is not: nothing allocates on the Elm heap between its
    // making and the copy that `record` takes, so its guard is not needed.
    HPointer submatchList = listNil();
    HPointer matchStrHP = listNil();
    Elm::StackRootGuard guards(&submatchList, &matchStrHP);

    // Last to first, because `cons` adds at the front.
    for (auto it = submatches.rbegin(); it != submatches.rend(); ++it) {
        HPointer submatchValue;
        if (it->first) {
            submatchValue = shortJust(u16ToElmString(it->second));
        } else {
            submatchValue = shortNothing();
        }
        // `cons` roots its own arguments, so `submatchValue` needs no guard.
        submatchList = cons(boxed(submatchValue), submatchList, true);
    }

    matchStrHP = unitsToElmString(matchUnits, matchLen);

    // The slots follow the compiler's layout for the record type: unboxed fields first, then boxed ones, each group in
    // order of name. The mask gives slots 0 and 1 kind 1, a raw Int, and leaves slots 2 and 3 boxed.
    //
    // The buffer is reused by later calls on this thread. `record` copies it before it allocates, and nothing between
    // the writes here and that copy runs Elm code, so a nested regex call never finds the buffer in use.
    static thread_local std::vector<Unboxable> fields(4);
    fields[0].i = index;
    fields[1].i = number;
    fields[2].p = matchStrHP;
    fields[3].p = submatchList;

    u64 unboxedMask = 0b0101;

    // `record` roots its own copy of the boxed fields. The buffer is not a root, so its two heap words, which may be
    // stale by now, are cleared afterwards.
    HPointer result = record(fields, unboxedMask);
    fields[2].i = 0;
    fields[3].i = 0;
    return result;
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_Regex_never() {
    // The pattern is an empty negative lookahead, which fails at every position. It is compiled on the first call, or
    // found already interned. Should SRELL reject it, the result is Nothing, which is not a Regex.
    try {
        static const int64_t id = internRegex(u"(?!)", false, false);
        return HPtr::fromBits(Export::encode(regexValue(id, false, false)));
    } catch (const srell::regex_error&) {
        return HPtr::fromBits(Export::encode(nothing()));  // ordinary Maybe: none, a stand-in for a Regex
    }
}

int64_t Elm_Kernel_Regex_infinity() {
    // The functions that take a count take it as an Int, so this is an Int too, and not the floating-point infinity
    // that JavaScript uses. On x86-64 and arm64 a `double` is returned in a different register from an `i64`, so a
    // caller of this signature would read garbage from one.
    return std::numeric_limits<int64_t>::max();
}

HPtr Elm_Kernel_Regex_fromStringWith(HPtr options, HPtr pattern) {
    // The two options are boxed Bools, in the order of their names. They are read before anything allocates.
    uint64_t optionsEnc = options.toBits();
    uint64_t patternEnc = pattern.toBits();

    void* optPtr = Export::toPtr(optionsEnc);
    if (!optPtr) {
        return HPtr::fromBits(Export::encode(nothing()));  // ordinary Maybe: Maybe Regex, a kernel-owned payload
    }

    Record* opts = static_cast<Record*>(optPtr);
    bool caseInsensitive = Export::decodeBoxedBool(Export::encode(opts->values[0].p));
    bool multiline = Export::decodeBoxedBool(Export::encode(opts->values[1].p));

    std::u16string patternU16 = elmStringToU16(patternEnc);

    int64_t id;
    try {
        id = internRegex(patternU16, caseInsensitive, multiline);
    } catch (const srell::regex_error&) {
        return HPtr::fromBits(Export::encode(nothing()));  // ordinary Maybe: Maybe Regex, a kernel-owned payload
    }

    HPointer regex = regexValue(id, caseInsensitive, multiline);
    HPointer result = just(boxed(regex), true);  // ordinary Maybe: Maybe Regex, a kernel-owned payload
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_Regex_contains(HPtr regex, HPtr str) {
    uint64_t regexEnc = regex.toBits();
    uint64_t strEnc = str.toBits();
    UnitRegex* re = getCompiledRegex(regexEnc);
    if (!re) {
        return HPtr::fromBits(Export::encodeBoxedBool(false));
    }

    std::u16string subject = elmStringToU16(strEnc);

    try {
        bool result = srell::regex_search(subject.cbegin(), subject.cend(), *re);
        return HPtr::fromBits(Export::encodeBoxedBool(result));
    } catch (const srell::regex_error&) {
        return HPtr::fromBits(Export::encodeBoxedBool(false));
    }
}

HPtr Elm_Kernel_Regex_findAtMost(int64_t n, HPtr regex, HPtr str) {
    uint64_t regexEnc = regex.toBits();
    uint64_t strEnc = str.toBits();

    if (n == 0) {
        return HPtr::fromBits(Export::encode(listNil()));
    }

    UnitRegex* re = getCompiledRegex(regexEnc);
    if (!re) {
        return HPtr::fromBits(Export::encode(listNil()));
    }

    std::u16string subject = elmStringToU16(strEnc);

    // The records built so far are held across the allocations of later ones. A `RootedSlots` roots any number of them
    // with one record on the range stack.
    Elm::alloc::RootedSlots matches;
    int64_t matchNum = 0;

    try {
        auto begin = UnitIterator(subject.cbegin(), subject.cend(), *re);
        auto end = UnitIterator();

        for (auto it = begin; it != end; ++it) {
            if (n > 0 && matchNum >= n) break;

            const UnitMatch& match = *it;
            const size_t matchStart = static_cast<size_t>(match.position());
            HPointer matchRecord = createMatch(subject.data() + matchStart, static_cast<size_t>(match.length()),
                                               static_cast<int64_t>(matchStart), matchNum + 1, submatchesOf(match));
            matches.push(matchRecord);
            ++matchNum;
        }
    } catch (const srell::regex_error&) {
        return HPtr::fromBits(Export::encode(listNil()));
    }

    HPointer result = listFromPointers(matches);
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_Regex_replaceAtMost(int64_t n, HPtr regex, HPtr closure, HPtr str) {
    uint64_t regexEnc = regex.toBits();

    UnitRegex* re = getCompiledRegex(regexEnc);
    if (!re) {
        return str;
    }

    if (n == 0) {
        return str;
    }

    // `createMatch` and the call of `closure` are GC points. The closure is needed again for each match, and the
    // subject if the engine fails part-way.
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer strHP = Export::decode(str.toBits());
    Elm::StackRootGuard roots(&closureHP, &strHP);
    std::u16string subject = elmStringToU16(str.toBits());

    std::u16string result;
    size_t lastEnd = 0;
    int64_t matchNum = 0;

    try {
        auto begin = UnitIterator(subject.cbegin(), subject.cend(), *re);
        auto end = UnitIterator();

        for (auto it = begin; it != end; ++it) {
            if (n > 0 && matchNum >= n) break;

            const UnitMatch& match = *it;
            size_t matchStart = static_cast<size_t>(match.position());
            size_t matchLen = static_cast<size_t>(match.length());

            result.append(subject, lastEnd, matchStart - lastEnd);

            HPointer matchRecord = createMatch(subject.data() + matchStart, matchLen,
                                               static_cast<int64_t>(matchStart), matchNum + 1, submatchesOf(match));

            // `eco_apply_closure` roots the argument, and the record is not used after the call, so this guard is not
            // needed.
            Elm::StackRootGuard matchRoot(&matchRecord);
            HPtr cl = HPtr::fromBits(Export::encode(closureHP));
            uint64_t matchEnc = Export::encode(matchRecord);
            uint64_t replacementEnc =
                eco_apply_closure(cl, &matchEnc, 1).toBits();

            // No GC point lies between the call and this read, so the replacement needs no root.
            appendStringUnits(result, replacementEnc);

            lastEnd = matchStart + matchLen;
            ++matchNum;
        }

        result.append(subject, lastEnd, std::u16string::npos);

    } catch (const srell::regex_error&) {
        // `strHP` and not `str`, which a collection in the loop may have made stale.
        return HPtr::fromBits(Export::encode(strHP));
    }

    HPointer resultStr = unitsToElmString(result.data(), result.size());
    return HPtr::fromBits(Export::encode(resultStr));
}

HPtr Elm_Kernel_Regex_splitAtMost(int64_t n, HPtr regex, HPtr str) {
    uint64_t regexEnc = regex.toBits();
    uint64_t strEnc = str.toBits();

    UnitRegex* re = getCompiledRegex(regexEnc);
    if (!re) {
        HPointer strHP = Export::decode(strEnc);
        return HPtr::fromBits(Export::encode(cons(boxed(strHP), listNil(), true)));
    }

    std::u16string subject = elmStringToU16(strEnc);

    if (n == 0 || subject.empty()) {
        HPointer elmStr = Export::decode(strEnc);
        return HPtr::fromBits(Export::encode(cons(boxed(elmStr), listNil(), true)));
    }

    // The parts are held across the allocations of later ones, and the subject is needed if the engine fails part-way.
    HPointer strHP = Export::decode(strEnc);
    Elm::StackRootGuard strRoot(&strHP);
    Elm::alloc::RootedSlots parts;
    size_t lastEnd = 0;
    int64_t splitCount = 0;

    try {
        auto begin = UnitIterator(subject.cbegin(), subject.cend(), *re);
        auto end = UnitIterator();

        for (auto it = begin; it != end; ++it) {
            if (n > 0 && splitCount >= n) break;

            const UnitMatch& match = *it;
            size_t matchStart = static_cast<size_t>(match.position());
            size_t matchLen = static_cast<size_t>(match.length());

            parts.push(u16ToElmString(subject.substr(lastEnd, matchStart - lastEnd)));

            lastEnd = matchStart + matchLen;
            ++splitCount;
        }

        parts.push(u16ToElmString(subject.substr(lastEnd)));

    } catch (const srell::regex_error&) {
        // `strHP` and not `str`, which a collection in the loop may have made stale.
        return HPtr::fromBits(Export::encode(cons(boxed(strHP), listNil(), true)));
    }

    HPointer result = listFromPointers(parts);
    return HPtr::fromBits(Export::encode(result));
}

} // extern "C"
