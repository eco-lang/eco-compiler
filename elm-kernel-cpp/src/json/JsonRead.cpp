//===- JsonRead.cpp - Read-only view of Json.Value heap forms ---------------===//
//
// Every walk here holds raw addresses from `Export::toPtr` and `Allocator::resolve` while it reads.
// They stay valid only because nothing in this file allocates on the Elm heap or calls Elm, so no
// collection can run in the middle of a walk. A change that allocates must re-derive them.
//
//===----------------------------------------------------------------------===//

#include "JsonRead.hpp"
#include "../ExportHelpers.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/JsonMapping.hpp"
#include "allocator/StringOps.hpp"

#include <algorithm>

namespace Elm::Kernel::JsonRead {

namespace {

// Appends the `n` ASCII characters at `s` to `out`, one UTF-16 unit each.
void appendAscii(std::u16string& out, const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) out.push_back(static_cast<char16_t>(s[i]));
}

// Appends to `out` the node `n` as `Array.prototype.join` renders an element, where `depth` is the nesting
// depth of the array that holds it; an array nested deeper than 256 renders as nothing. A JSON view is read
// through the Json.Auto mapping's nodes (JsonMapping.hpp), plain forms alike.
void appendJs(const json::Node& n, std::u16string& out, int depth) {
    switch (n.kind) {
        case json::NodeKind::Null:
        case json::NodeKind::Other:
            return;   // join renders null as the empty string
        case json::NodeKind::Bool:
            if (n.boolean) appendAscii(out, "true", 4);
            else appendAscii(out, "false", 5);
            return;
        case json::NodeKind::Int:
        case json::NodeKind::Float: {
            char buf[32];
            size_t k = StringOps::formatFloatShortest(
                n.kind == json::NodeKind::Int ? static_cast<double>(n.integer) : n.number, buf);
            appendAscii(out, buf, k);
            return;
        }
        case json::NodeKind::String:
            json::appendUnits(n.str, out);
            return;
        case json::NodeKind::Array: {
            if (depth > 256) return;
            json::Cursor c(n);
            json::Node child;
            bool first = true;
            while (c.next(nullptr, &child)) {
                if (!first) out.push_back(u',');
                first = false;
                appendJs(child, out, depth + 1);
            }
            return;
        }
        case json::NodeKind::Object:
            appendAscii(out, "[object Object]", 15);
            return;
    }
}

} // namespace

View view(uint64_t valueBits) {
    View v;
    v.bits = valueBits;
    const Custom* c = nullptr;
    switch (json::classify(valueBits, &c)) {
        case json::Kind::Bool:
            v.kind = Kind::Bool;
            v.boolean = alloc::boolValue(hpFromBits(valueBits));
            return v;
        case json::Kind::Int:
            v.kind = Kind::Number;
            v.number = static_cast<double>(json::intOf(valueBits));
            return v;
        case json::Kind::Float:
            v.kind = Kind::Number;
            v.number = json::floatOf(valueBits);
            return v;
        case json::Kind::String:
            v.kind = Kind::String;
            v.string = json::stringObj(valueBits);
            return v;
        case json::Kind::Array:
            v.kind = Kind::Array;
            return v;
        case json::Kind::Object:
            v.kind = Kind::Object;
            return v;
        case json::Kind::View:
            // A JSON view (Json.Auto) is an array or object (HEAP_093); `jsToString` reads its elements.
            v.kind = json::nodeOfWord(valueBits).kind == json::NodeKind::Object ? Kind::Object : Kind::Array;
            return v;
        case json::Kind::Null:
        case json::Kind::Builder:
        case json::Kind::Other:
            return v;
    }
    return v;
}

void arrayElements(const View& array, std::vector<uint64_t>& out) {
    if (array.kind != Kind::Array) return;
    const Custom* c = nullptr;
    if (json::classify(array.bits, &c) != json::Kind::Array) return;
    const u32 n = json::arrayLength(c);
    out.reserve(out.size() + n);
    for (u32 i = 0; i < n; ++i) out.push_back(json::arrayAt(c, i));
}

bool jsToString(uint64_t valueBits, std::u16string& out) {
    const json::Node n = json::nodeOfWord(valueBits);
    if (n.kind == json::NodeKind::String) {
        out.clear();
        json::appendUnits(n.str, out);
        return true;
    }
    if (n.kind == json::NodeKind::Array) {
        out.clear();
        appendJs(n, out, 1);
        return true;
    }
    return false;
}

} // namespace Elm::Kernel::JsonRead
