#include "String.hpp"
#include "allocator/StringOps.hpp"
#include "allocator/Allocator.hpp"

#include <cassert>

namespace Elm::Kernel::String {

// ============================================================================
// Length
// ============================================================================

i64 length(void* str) {
    return StringOps::length(str);
}

// ============================================================================
// Concatenation
// ============================================================================

HPointer append(void* a, void* b) {
    return StringOps::append(a, b);
}

HPointer join(void* sep, HPointer stringList) {
    return StringOps::join(sep, stringList);
}

// ============================================================================
// Character Operations
// ============================================================================

HPointer cons(u32 c, void* str) {
    return StringOps::cons(c, str);
}

HPointer uncons(void* str) {
    return StringOps::uncons(str);
}

/// Returns the Char in the list element `v`, whose slot kind is `kind`: the raw Char in `v` if `kind` is not 0, and
/// otherwise the value of the `ElmChar` that `v` refers to. In that case `v` must refer to one, which is not checked.
/// Not a GC point.
static u32 elemChar(Allocator& allocator, Elm::Unboxable v, u8 kind) {
    if (kind != 0) return v.c;
    void* charObj = Allocator::resolveFast(v.p);
    return static_cast<ElmChar*>(charObj)->value;
}

HPointer fromList(HPointer chars) {
    // The list is walked twice. The first walk counts the units of the result, and the second writes the Chars
    // straight into storage that is allocated between the two.
    auto& allocator = Allocator::instance();

    // `count` is in UTF-16 units. `acc` is the bitwise OR of the Chars, so it is below 0x80 exactly when they all are.
    size_t count = 0;
    u32 acc = 0;
    for (alloc::ListCursor c(chars); !c.done(); c.next()) {
        u32 cp = elemChar(allocator, c.current(), c.currentKind());
        acc |= cp;
        count += StringOps::codePointUnits(cp);
    }
    if (count == 0) return alloc::emptyString();

    if (acc < 0x80 && allocator.getConfig().utf8_strings_enabled) {
        StringOps::AsciiOut out;
        {
            Elm::StackRootGuard guard(&chars);
            out = StringOps::allocAsciiOut(count);
        }
        size_t idx = 0;
        for (alloc::ListCursor c(chars); !c.done(); c.next()) {
            out.dst[idx++] =
                static_cast<u8>(elemChar(allocator, c.current(), c.currentKind()));
        }
        return StringOps::finishAsciiOut(out);
    }

    // Only the allocation can collect. The loop that fills the String has no GC point, so `out` need not be rooted.
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&chars);
        out = alloc::allocStringBlank(count);
    }
    size_t idx = 0;
    for (alloc::ListCursor c(chars); !c.done(); c.next()) {
        idx += StringOps::encodeCodePoint(
            elemChar(allocator, c.current(), c.currentKind()), out.chars + idx);
    }
    return out.hp;
}

// ============================================================================
// Higher-Order Operations
// ============================================================================

HPointer map(CharMapper func, void* str) {
    return StringOps::map(func, str);
}

HPointer filter(CharPredicate pred, void* str) {
    return StringOps::filter(pred, str);
}

bool any(CharPredicate pred, void* str) {
    return StringOps::any(pred, str);
}

bool all(CharPredicate pred, void* str) {
    return StringOps::all(pred, str);
}

// ============================================================================
// Slicing
// ============================================================================

HPointer slice(i64 start, i64 end, void* str) {
    return StringOps::slice(str, start, end);
}

// ============================================================================
// Splitting
// ============================================================================

HPointer split(void* sep, void* str) {
    return StringOps::split(sep, str);
}

HPointer lines(void* str) {
    if (!str) {
        return alloc::cons(alloc::boxed(alloc::emptyString()), alloc::listNil(), true);
    }
    // The bytes of a UTF-8 form are ASCII, so each is one UTF-16 unit, and a byte index is also an index for `slice`.
    if (StringOps::isUtf8(str) &&
        Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        auto pr = StringOps::utf8Bytes(str);
        const u8* d = pr.first;
        size_t len = pr.second;
        if (len == 0) {
            return alloc::cons(alloc::boxed(alloc::emptyString()), alloc::listNil(), true);
        }
        struct LineRange { size_t start; size_t len; };
        std::vector<LineRange> ranges;
        size_t start = 0;
        for (size_t i = 0; i < len; ++i) {
            bool eol = false;
            size_t skip = 0;
            if (d[i] == '\r') { eol = true; skip = (i + 1 < len && d[i + 1] == '\n') ? 2 : 1; }
            else if (d[i] == '\n') { eol = true; skip = 1; }
            if (eol) { ranges.push_back({start, i - start}); start = i + skip; i = start - 1; }
        }
        ranges.push_back({start, len - start});
        std::vector<HPointer> parts(ranges.size(), alloc::listNil());
        HPointer srcHp = allocator.wrap(str);
        auto& rs = allocator.getRootSet();
        size_t saved = rs.stackRangePoint();
        // The mask makes every slot a root, those past the 64th too. A slot that is not filled yet holds the Empty
        // constant, which a collection skips.
        rs.pushStackRootRange(parts.data(), parts.size(), ~0ULL);
        rs.pushStackRootRange(&srcHp, 1, ~0ULL);
        for (size_t i = 0; i < ranges.size(); ++i) {
            parts[i] = StringOps::slice(Allocator::resolveFast(srcHp),
                                        static_cast<i64>(ranges[i].start),
                                        static_cast<i64>(ranges[i].start + ranges[i].len));
        }
        rs.restoreStackRangePoint(saved);
        return alloc::listFromPointers(parts);
    }
    auto snapshot = StringOps::toStdU16String(str);
    size_t len = snapshot.size();

    if (len == 0) {
        return alloc::cons(alloc::boxed(alloc::emptyString()), alloc::listNil(), true);
    }

    // The copy is in C++ memory, so this address stays good across the allocations below.
    const u16* strData = reinterpret_cast<const u16*>(snapshot.data());

    // Phase 1 finds the lines. Phase 2 makes a String of each.
    struct LineRange { size_t start; size_t len; };
    std::vector<LineRange> ranges;
    size_t start = 0;

    for (size_t i = 0; i < len; ++i) {
        bool is_line_end = false;
        size_t skip = 0;

        if (strData[i] == '\r') {
            is_line_end = true;
            if (i + 1 < len && strData[i + 1] == '\n') {
                skip = 2;
            } else {
                skip = 1;
            }
        } else if (strData[i] == '\n') {
            is_line_end = true;
            skip = 1;
        }

        if (is_line_end) {
            ranges.push_back({start, i - start});
            start = i + skip;
            i = start - 1;
        }
    }
    ranges.push_back({start, len - start});

    std::vector<HPointer> parts(ranges.size(), alloc::listNil());
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    // The mask makes every slot a root, those past the 64th too. A slot that is not filled yet holds the Empty
    // constant, which a collection skips.
    rs.pushStackRootRange(parts.data(), parts.size(), ~0ULL);

    for (size_t i = 0; i < ranges.size(); ++i) {
        parts[i] = alloc::allocString(strData + ranges[i].start, ranges[i].len);
    }

    rs.restoreStackRangePoint(saved);
    return alloc::listFromPointers(parts);
}

HPointer words(void* str) {
    // The result is that of `str.trim().split(/\s+/g)` in JavaScript, which is how elm/core defines `String.words`.
    HPointer trimmed = StringOps::trim(str);

    if (StringOps::isEmpty(trimmed)) {
        std::vector<HPointer> one{alloc::emptyString()};
        return alloc::listFromPointers(one);
    }

    auto& allocator = Allocator::instance();

    // As in `lines`, a byte index into a UTF-8 form is also an index for `slice`.
    if (StringOps::isUtf8(Allocator::resolveFast(trimmed)) &&
        allocator.getConfig().utf8_strings_enabled) {
        HPointer trimmedHp = trimmed;
        auto pr = StringOps::utf8Bytes(Allocator::resolveFast(trimmedHp));
        const u8* d = pr.first;
        size_t len = pr.second;
        struct WordRange { size_t start; size_t len; };
        std::vector<WordRange> ranges;
        size_t start = 0;
        bool in_word = false;
        for (size_t i = 0; i <= len; ++i) {
            bool ws = (i == len) || StringOps::isJsWhitespace(d[i]);
            if (ws) {
                if (in_word) { ranges.push_back({start, i - start}); in_word = false; }
            } else if (!in_word) {
                start = i;
                in_word = true;
            }
        }
        // `trimmed` is not empty, and `trim` uses `isJsWhitespace` too, so its first unit starts a word.
        assert(!ranges.empty() && "String::words: a non-empty trimmed String has a word");
        std::vector<HPointer> parts(ranges.size(), alloc::listNil());
        auto& rs = allocator.getRootSet();
        size_t saved = rs.stackRangePoint();
        // The mask makes every slot a root, those past the 64th too. A slot that is not filled yet holds the Empty
        // constant, which a collection skips.
        rs.pushStackRootRange(parts.data(), parts.size(), ~0ULL);
        rs.pushStackRootRange(&trimmedHp, 1, ~0ULL);
        for (size_t i = 0; i < ranges.size(); ++i) {
            parts[i] = StringOps::slice(Allocator::resolveFast(trimmedHp),
                                        static_cast<i64>(ranges[i].start),
                                        static_cast<i64>(ranges[i].start + ranges[i].len));
        }
        rs.restoreStackRangePoint(saved);
        return alloc::listFromPointers(parts);
    }

    void* trimmedObj = Allocator::resolveFast(trimmed);
    auto snapshot = StringOps::toStdU16String(trimmedObj);
    size_t len = snapshot.size();

    const u16* strData = reinterpret_cast<const u16*>(snapshot.data());

    // Phase 1 finds the words. Phase 2 makes a String of each.
    struct WordRange { size_t start; size_t len; };
    std::vector<WordRange> ranges;
    size_t start = 0;
    bool in_word = false;

    for (size_t i = 0; i <= len; ++i) {
        bool is_whitespace = (i == len) || StringOps::isJsWhitespace(strData[i]);

        if (is_whitespace) {
            if (in_word) {
                ranges.push_back({start, i - start});
                in_word = false;
            }
        } else {
            if (!in_word) {
                start = i;
                in_word = true;
            }
        }
    }

    // There is a word, for the reason given in the UTF-8 branch.
    assert(!ranges.empty() && "String::words: a non-empty trimmed String has a word");

    std::vector<HPointer> parts(ranges.size(), alloc::listNil());
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    // The mask makes every slot a root, those past the 64th too. A slot that is not filled yet holds the Empty
    // constant, which a collection skips.
    rs.pushStackRootRange(parts.data(), parts.size(), ~0ULL);

    for (size_t i = 0; i < ranges.size(); ++i) {
        parts[i] = alloc::allocString(strData + ranges[i].start, ranges[i].len);
    }

    rs.restoreStackRangePoint(saved);
    return alloc::listFromPointers(parts);
}

// ============================================================================
// Transformation
// ============================================================================

HPointer reverse(void* str) {
    return StringOps::reverse(str);
}

HPointer toUpper(void* str) {
    return StringOps::toUpper(str);
}

HPointer toLower(void* str) {
    return StringOps::toLower(str);
}

HPointer trim(void* str) {
    return StringOps::trim(str);
}

HPointer trimLeft(void* str) {
    return StringOps::trimLeft(str);
}

HPointer trimRight(void* str) {
    return StringOps::trimRight(str);
}

// ============================================================================
// Searching
// ============================================================================

bool startsWith(void* prefix, void* str) {
    return StringOps::startsWith(prefix, str);
}

bool endsWith(void* suffix, void* str) {
    return StringOps::endsWith(suffix, str);
}

bool contains(void* needle, void* haystack) {
    return StringOps::contains(needle, haystack);
}

HPointer indexes(void* needle, void* haystack) {
    return StringOps::indexes(needle, haystack);
}

// ============================================================================
// Conversion
// ============================================================================

HPointer toInt(void* str) {
    return StringOps::toInt(str);
}

HPointer toFloat(void* str) {
    return StringOps::toFloat(str);
}

HPointer fromNumber(void* n) {
    if (!n) return alloc::emptyString();
    Header* hdr = static_cast<Header*>(n);
    if (hdr->tag == Tag_Int) {
        ElmInt* i = static_cast<ElmInt*>(n);
        return StringOps::fromInt(i->value);
    } else if (hdr->tag == Tag_Float) {
        ElmFloat* f = static_cast<ElmFloat*>(n);
        return StringOps::fromFloat(f->value);
    }
    return alloc::emptyString();
}

} // namespace Elm::Kernel::String
