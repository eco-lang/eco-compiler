//===- ClassFile.cpp - JVM class-file writer --------------------------------===//
//
// A constant is built directly in its serialized form, a tag byte and then its
// contents, all numbers big-endian. Those bytes are both what the file will hold
// and the key by which a repeated constant is found. A constant that refers to
// others contains their indices, so its parts are requested first, and equal
// parts make equal bytes.
//
//===----------------------------------------------------------------------===//

#include "ClassFile.h"

#include <bit>
#include <cstring>

namespace eco::jvm {

namespace {

// The tag bytes, each of which starts one kind of constant.
constexpr u8 Tag_Utf8 = 1;                ///< Text in modified UTF-8.
constexpr u8 Tag_Integer = 3;             ///< A 32-bit integer.
constexpr u8 Tag_Float = 4;               ///< A 32-bit floating-point number.
constexpr u8 Tag_Long = 5;                ///< A 64-bit integer.
constexpr u8 Tag_Double = 6;              ///< A 64-bit floating-point number.
constexpr u8 Tag_Class = 7;               ///< A class, interface or array type.
constexpr u8 Tag_String = 8;              ///< A Java string constant.
constexpr u8 Tag_Fieldref = 9;            ///< A field of a class or an interface.
constexpr u8 Tag_Methodref = 10;          ///< A method of a class.
constexpr u8 Tag_InterfaceMethodref = 11; ///< A method of an interface.
constexpr u8 Tag_NameAndType = 12;        ///< The name and descriptor of a member.
constexpr u8 Tag_MethodHandle = 15;       ///< A member and what to do with it.
constexpr u8 Tag_MethodType = 16;         ///< A method descriptor.

/// Appends the low 8 bits of `v` to `s`.
void put1(std::string &s, u32 v) { s.push_back(static_cast<char>(v & 0xFF)); }
/// Appends the low 16 bits of `v` to `s`, high byte first.
void put2(std::string &s, u32 v) {
    put1(s, v >> 8);
    put1(s, v);
}
/// Appends the 32 bits of `v` to `s`, high byte first.
void put4(std::string &s, u32 v) {
    put2(s, v >> 16);
    put2(s, v);
}

/// Appends the low 8 bits of `v` to `b`.
void put1(std::vector<u8> &b, u32 v) { b.push_back(static_cast<u8>(v & 0xFF)); }
/// Appends the low 16 bits of `v` to `b`, high byte first.
void put2(std::vector<u8> &b, u32 v) {
    put1(b, v >> 8);
    put1(b, v);
}
/// Appends the 32 bits of `v` to `b`, high byte first.
void put4(std::vector<u8> &b, u32 v) {
    put2(b, v >> 16);
    put2(b, v);
}

/// Decodes the code point that starts at `text[i]` and moves `i` past it. `i` must be less than `text.size()`.
///
/// Returns -1 and leaves `i` alone on a truncated sequence, a bad first or continuation byte, an overlong form or a
/// value above U+10FFFF. An encoded surrogate is accepted.
i32 decodeOne(std::string_view text, size_t &i) {
    u8 b0 = static_cast<u8>(text[i]);
    if (b0 < 0x80) {
        i += 1;
        return b0;
    }
    int n;
    u32 cp;
    u32 min;
    if ((b0 & 0xE0) == 0xC0) {
        n = 1;
        cp = b0 & 0x1F;
        min = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
        n = 2;
        cp = b0 & 0x0F;
        min = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
        n = 3;
        cp = b0 & 0x07;
        min = 0x10000;
    } else {
        return -1;
    }
    if (i + n >= text.size()) {
        return -1;
    }
    for (int k = 1; k <= n; k++) {
        u8 b = static_cast<u8>(text[i + k]);
        if ((b & 0xC0) != 0x80) {
            return -1;
        }
        cp = (cp << 6) | (b & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF) {
        return -1;
    }
    i += n + 1;
    return static_cast<i32>(cp);
}

/// Appends one UTF-16 code unit to `out` in modified UTF-8. `unit` must be at most 0xFFFF.
void encodeUnit(std::string &out, u32 unit) {
    if (unit != 0 && unit < 0x80) {
        out.push_back(static_cast<char>(unit));
    } else if (unit < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (unit >> 6)));
        out.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (unit >> 12)));
        out.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
    }
}

/// Returns the number of bytes `encodeUnit` appends for `unit`.
size_t unitLength(u32 unit) {
    if (unit != 0 && unit < 0x80) {
        return 1;
    }
    return unit < 0x800 ? 2 : 3;
}

/// Parses the field type that starts at `d[i]` and moves `i` past it. Returns `std::nullopt` if there is none or it is
/// malformed, and `i` may then have moved.
std::optional<DescType> parseOneType(std::string_view d, size_t &i) {
    if (i >= d.size()) {
        return std::nullopt;
    }
    size_t start = i;
    switch (d[i]) {
    case 'Z':
    case 'B':
    case 'C':
    case 'S':
    case 'I':
        i++;
        return DescType{JType::Int, ""};
    case 'J':
        i++;
        return DescType{JType::Long, ""};
    case 'F':
        i++;
        return DescType{JType::Float, ""};
    case 'D':
        i++;
        return DescType{JType::Double, ""};
    case 'L': {
        size_t semi = d.find(';', i);
        if (semi == std::string_view::npos || semi == i + 1) {
            return std::nullopt;
        }
        std::string_view name = d.substr(i + 1, semi - i - 1);
        if (name.find_first_of(".[") != std::string_view::npos) {
            return std::nullopt;
        }
        i = semi + 1;
        return DescType{JType::Ref, std::string(name)};
    }
    case '[': {
        size_t dims = 0;
        while (i < d.size() && d[i] == '[') {
            i++;
            dims++;
        }
        if (dims > 255) {
            return std::nullopt;
        }
        auto elem = parseOneType(d, i);
        if (!elem) {
            return std::nullopt;
        }
        return DescType{JType::Ref, std::string(d.substr(start, i - start))};
    }
    default:
        return std::nullopt;
    }
}

} // namespace

// ========== Types and descriptors ==========

u32 slotWidth(JType t) {
    switch (t) {
    case JType::Long:
    case JType::Double:
        return 2;
    case JType::Void:
        return 0;
    default:
        return 1;
    }
}

char typeLetter(JType t) {
    switch (t) {
    case JType::Int:
        return 'I';
    case JType::Long:
        return 'J';
    case JType::Float:
        return 'F';
    case JType::Double:
        return 'D';
    case JType::Ref:
        return 'A';
    case JType::Void:
        return 'V';
    }
    return '?';
}

Result<MethodSig> parseMethodDescriptor(std::string_view d) {
    auto bad = [&]() { return Error{"malformed method descriptor '" + std::string(d) + "'"}; };
    if (d.empty() || d[0] != '(') {
        return bad();
    }
    MethodSig sig;
    size_t i = 1;
    while (i < d.size() && d[i] != ')') {
        auto t = parseOneType(d, i);
        if (!t) {
            return bad();
        }
        sig.param_slots += slotWidth(t->type);
        sig.params.push_back(std::move(*t));
    }
    if (i >= d.size()) {
        return bad();
    }
    i++;
    if (i < d.size() && d[i] == 'V') {
        i++;
        sig.result = DescType{JType::Void, ""};
    } else {
        auto t = parseOneType(d, i);
        if (!t) {
            return bad();
        }
        sig.result = std::move(*t);
    }
    if (i != d.size() || sig.param_slots > 255) {
        return bad();
    }
    return sig;
}

Result<DescType> parseFieldDescriptor(std::string_view d) {
    size_t i = 0;
    auto t = parseOneType(d, i);
    if (!t || i != d.size()) {
        return Error{"malformed field descriptor '" + std::string(d) + "'"};
    }
    return std::move(*t);
}

// ========== Modified UTF-8 ==========

Result<std::string> toModifiedUtf8(std::string_view utf8) {
    std::string out;
    out.reserve(utf8.size());
    size_t i = 0;
    while (i < utf8.size()) {
        i32 cp = decodeOne(utf8, i);
        if (cp < 0) {
            return Error{"invalid UTF-8 at byte " + std::to_string(i)};
        }
        u32 c = static_cast<u32>(cp);
        if (c >= 0x10000) {
            c -= 0x10000;
            encodeUnit(out, 0xD800 + (c >> 10));
            encodeUnit(out, 0xDC00 + (c & 0x3FF));
        } else {
            encodeUnit(out, c);
        }
    }
    return out;
}

std::optional<size_t> modifiedUtf8Length(std::string_view utf8) {
    size_t n = 0;
    size_t i = 0;
    while (i < utf8.size()) {
        i32 cp = decodeOne(utf8, i);
        if (cp < 0) {
            return std::nullopt;
        }
        n += cp >= 0x10000 ? 6 : unitLength(static_cast<u32>(cp));
    }
    return n;
}

// ========== Constant pool ==========

void ConstantPool::fail(std::string message) {
    if (!error_) {
        error_ = Error{std::move(message)};
    }
}

u16 ConstantPool::intern(std::string &&entry, u32 width) {
    if (error_) {
        return 0;
    }
    auto it = index.find(entry);
    if (it != index.end()) {
        return it->second;
    }
    if (next_index + width > MaxCount) {
        fail("constant pool overflow: more than " + std::to_string(MaxCount - 1) +
             " entries (split the class)");
        return 0;
    }
    u16 idx = static_cast<u16>(next_index);
    next_index += width;
    data.insert(data.end(), entry.begin(), entry.end());
    index.emplace(std::move(entry), idx);
    return idx;
}

u16 ConstantPool::utf8(std::string_view text) {
    if (error_) {
        return 0;
    }
    auto m = toModifiedUtf8(text);
    if (!m) {
        fail("constant string is not valid UTF-8: " + m.error().message);
        return 0;
    }
    if (m->size() > 65535) {
        fail("constant string of " + std::to_string(m->size()) +
             " bytes (modified UTF-8) exceeds the CONSTANT_Utf8 limit of 65535");
        return 0;
    }
    std::string e;
    put1(e, Tag_Utf8);
    put2(e, static_cast<u32>(m->size()));
    e += *m;
    return intern(std::move(e), 1);
}

u16 ConstantPool::integer(i32 value) {
    std::string e;
    put1(e, Tag_Integer);
    put4(e, static_cast<u32>(value));
    return intern(std::move(e), 1);
}

u16 ConstantPool::floatConst(float value) {
    std::string e;
    put1(e, Tag_Float);
    put4(e, std::bit_cast<u32>(value));
    return intern(std::move(e), 1);
}

u16 ConstantPool::longConst(i64 value) {
    std::string e;
    put1(e, Tag_Long);
    u64 bits = static_cast<u64>(value);
    put4(e, static_cast<u32>(bits >> 32));
    put4(e, static_cast<u32>(bits));
    return intern(std::move(e), 2);
}

u16 ConstantPool::doubleConst(double value) {
    std::string e;
    put1(e, Tag_Double);
    u64 bits = std::bit_cast<u64>(value);
    put4(e, static_cast<u32>(bits >> 32));
    put4(e, static_cast<u32>(bits));
    return intern(std::move(e), 2);
}

u16 ConstantPool::classRef(std::string_view internal_name) {
    u16 n = utf8(internal_name);
    std::string e;
    put1(e, Tag_Class);
    put2(e, n);
    return intern(std::move(e), 1);
}

u16 ConstantPool::string(std::string_view text) {
    u16 n = utf8(text);
    std::string e;
    put1(e, Tag_String);
    put2(e, n);
    return intern(std::move(e), 1);
}

u16 ConstantPool::nameAndType(std::string_view name, std::string_view descriptor) {
    u16 n = utf8(name);
    u16 d = utf8(descriptor);
    std::string e;
    put1(e, Tag_NameAndType);
    put2(e, n);
    put2(e, d);
    return intern(std::move(e), 1);
}

namespace {
/// Returns the serialized form of a reference to a member: `tag`, then the indices of its owner and of its name and
/// type.
std::string memberEntry(u8 tag, u16 cls, u16 nat) {
    std::string e;
    put1(e, tag);
    put2(e, cls);
    put2(e, nat);
    return e;
}
} // namespace

u16 ConstantPool::fieldRef(std::string_view owner, std::string_view name, std::string_view descriptor) {
    u16 c = classRef(owner);
    u16 nt = nameAndType(name, descriptor);
    return intern(memberEntry(Tag_Fieldref, c, nt), 1);
}

u16 ConstantPool::methodRef(std::string_view owner, std::string_view name, std::string_view descriptor) {
    u16 c = classRef(owner);
    u16 nt = nameAndType(name, descriptor);
    return intern(memberEntry(Tag_Methodref, c, nt), 1);
}

u16 ConstantPool::interfaceMethodRef(std::string_view owner, std::string_view name, std::string_view descriptor) {
    u16 c = classRef(owner);
    u16 nt = nameAndType(name, descriptor);
    return intern(memberEntry(Tag_InterfaceMethodref, c, nt), 1);
}

u16 ConstantPool::methodHandle(RefKind kind, std::string_view owner, std::string_view name,
                               std::string_view descriptor, bool is_interface) {
    u16 ref;
    switch (kind) {
    case RefKind::GetField:
    case RefKind::GetStatic:
    case RefKind::PutField:
    case RefKind::PutStatic:
        ref = fieldRef(owner, name, descriptor);
        break;
    case RefKind::InvokeInterface:
        ref = interfaceMethodRef(owner, name, descriptor);
        break;
    default:
        ref = is_interface ? interfaceMethodRef(owner, name, descriptor) : methodRef(owner, name, descriptor);
        break;
    }
    std::string e;
    put1(e, Tag_MethodHandle);
    put1(e, static_cast<u32>(kind));
    put2(e, ref);
    return intern(std::move(e), 1);
}

u16 ConstantPool::methodType(std::string_view descriptor) {
    u16 d = utf8(descriptor);
    std::string e;
    put1(e, Tag_MethodType);
    put2(e, d);
    return intern(std::move(e), 1);
}

// ========== Class writer ==========

ClassWriter::ClassWriter(std::string_view this_class, std::string_view super_class, u16 access, u16 major,
                         u16 minor)
    : this_name(this_class), super_name(super_class), access(access), major(major), minor(minor) {
    this_index = cp.classRef(this_class);
    super_index = super_class.empty() ? 0 : cp.classRef(super_class);
}

std::string ClassWriter::where() const { return "class " + this_name; }

void ClassWriter::addInterface(std::string_view internal_name) {
    interfaces.push_back(cp.classRef(internal_name));
}

Status ClassWriter::addField(u16 field_access, std::string_view name, std::string_view descriptor) {
    if (auto d = parseFieldDescriptor(descriptor); !d) {
        return Error{where() + ": field " + std::string(name) + ": " + d.error().message};
    }
    if (fields.size() >= 65535) {
        return Error{where() + ": more than 65535 fields (split the class)"};
    }
    std::string key = "f " + std::string(name) + " " + std::string(descriptor);
    if (!member_keys.insert(key).second) {
        return Error{where() + ": duplicate field " + std::string(name) + " " + std::string(descriptor)};
    }
    fields.push_back(FieldInfo{field_access, cp.utf8(name), cp.utf8(descriptor)});
    return Status();
}

Status ClassWriter::addMethod(MethodInfo method) {
    if (methods.size() >= 65535) {
        return Error{where() + ": more than 65535 methods (split the class)"};
    }
    std::string key = "m " + method.name + " " + method.descriptor;
    if (!member_keys.insert(key).second) {
        return Error{where() + ": duplicate method " + method.name + method.descriptor};
    }
    methods.push_back(std::move(method));
    return Status();
}

Status ClassWriter::addAbstractMethod(u16 method_access, std::string_view name, std::string_view descriptor) {
    if (auto s = parseMethodDescriptor(descriptor); !s) {
        return Error{where() + ": method " + std::string(name) + ": " + s.error().message};
    }
    MethodInfo m;
    m.access = method_access;
    m.name = std::string(name);
    m.descriptor = std::string(descriptor);
    return addMethod(std::move(m));
}

void ClassWriter::setSourceFile(std::string_view file_name) { source_file = cp.utf8(file_name); }

Result<std::vector<u8>> ClassWriter::finish() {
    // Every name the serialization needs goes into the pool before the pool is written.
    std::vector<std::pair<u16, u16>> method_names;
    method_names.reserve(methods.size());
    for (const MethodInfo &m : methods) {
        method_names.emplace_back(cp.utf8(m.name), cp.utf8(m.descriptor));
    }
    u16 source_attr = source_file ? cp.utf8("SourceFile") : 0;
    if (cp.hasError()) {
        return Error{where() + ": " + cp.error()->message};
    }

    std::vector<u8> out;
    put4(out, 0xCAFEBABE);
    put2(out, minor);
    put2(out, major);
    put2(out, cp.count());
    out.insert(out.end(), cp.bytes().begin(), cp.bytes().end());
    put2(out, access);
    put2(out, this_index);
    put2(out, super_index);
    put2(out, static_cast<u32>(interfaces.size()));
    for (u16 i : interfaces) {
        put2(out, i);
    }
    put2(out, static_cast<u32>(fields.size()));
    for (const FieldInfo &f : fields) {
        put2(out, f.access);
        put2(out, f.name);
        put2(out, f.descriptor);
        put2(out, 0);
    }
    put2(out, static_cast<u32>(methods.size()));
    for (size_t i = 0; i < methods.size(); i++) {
        const MethodInfo &m = methods[i];
        put2(out, m.access);
        put2(out, method_names[i].first);
        put2(out, method_names[i].second);
        put2(out, m.attributes_count);
        out.insert(out.end(), m.attributes.begin(), m.attributes.end());
    }
    if (source_file) {
        put2(out, 1);
        put2(out, source_attr);
        put4(out, 2);
        put2(out, *source_file);
    } else {
        put2(out, 0);
    }
    return out;
}

} // namespace eco::jvm
