//===- ClassFile.h - JVM class-file writer ----------------------------------===//
//
// A dependency-free writer for Java class files (JVMS, Java SE 27, chapter 4).
// It knows nothing about MLIR or Eco: the JVM lowering (plans/jvm-backend-05-
// lowering.md) drives it, and the JVM's own verifier checks what it writes.
//
// The pieces:
//
//   Status, Result<T>   error values. Nothing here aborts or throws on bad
//                       input; overflow of a JVM limit is an Error whose
//                       message names the class or method, so the caller can
//                       partition or report.
//   ConstantPool        de-duplicating constant pool. Errors are sticky: after
//                       an overflow every request returns index 0 and the
//                       error surfaces from ClassWriter::finish.
//   ClassWriter         one class: header, interfaces, fields, methods, the
//                       SourceFile attribute.
//   parseMethodDescriptor / parseFieldDescriptor
//                       descriptor syntax (JVMS 4.3) reduced to JType.
//
// Method bodies are built with CodeBuilder (CodeBuilder.h) and added with
// ClassWriter::addMethod. Jars are written with JarWriter (JarWriter.h).
// runtime/src/codegen/jvm/README.md describes the whole API.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_CLASSFILE_H
#define ECO_JVM_CLASSFILE_H

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eco::jvm {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

// ========== Errors ==========

/**
 * A recoverable failure with a human-readable message.
 *
 * Messages name the class and method involved where one is known, so a caller
 * can report them unchanged.
 */
struct Error {
    std::string message; // What went wrong, as a full sentence without a trailing period.
};

/**
 * Success, or an Error.
 */
class [[nodiscard]] Status {
public:
    // Success.
    Status() = default;
    // Failure with the given error.
    Status(Error e) : err(std::move(e)) {}

    // True on success.
    bool ok() const { return !err.has_value(); }
    // True on success.
    explicit operator bool() const { return ok(); }
    // The error. Precondition: !ok().
    const Error &error() const { return *err; }

private:
    std::optional<Error> err; // Set on failure.
};

/**
 * A value of type T, or an Error.
 */
template <typename T>
class [[nodiscard]] Result {
public:
    // Success with a value.
    Result(T value) : storage(std::in_place_index<0>, std::move(value)) {}
    // Failure with the given error.
    Result(Error e) : storage(std::in_place_index<1>, std::move(e)) {}

    // True on success.
    bool ok() const { return storage.index() == 0; }
    // True on success.
    explicit operator bool() const { return ok(); }
    // The value. Precondition: ok().
    T &value() { return std::get<0>(storage); }
    // The value. Precondition: ok().
    const T &value() const { return std::get<0>(storage); }
    // The value. Precondition: ok().
    T &operator*() { return value(); }
    // The value. Precondition: ok().
    T *operator->() { return &value(); }
    // The error. Precondition: !ok().
    const Error &error() const { return std::get<1>(storage); }
    // The outcome without the value.
    Status status() const { return ok() ? Status() : Status(error()); }

private:
    std::variant<T, Error> storage; // The value or the error.
};

// ========== Types and descriptors ==========

/**
 * The JVM computational type of a local, operand or descriptor element.
 *
 * Int covers the descriptor letters Z, B, C, S and I; Ref covers L...; and
 * arrays. Void appears only as a method's return type.
 */
enum class JType : u8 {
    Int,
    Long,
    Float,
    Double,
    Ref,
    Void,
};

// Number of local-variable slots (and operand-stack slots) a value of type t takes: 2 for Long
// and Double, 0 for Void, else 1.
u32 slotWidth(JType t);

// The JVMS mnemonic letter of t ('I', 'J', 'F', 'D', 'A', 'V'), for messages.
char typeLetter(JType t);

/**
 * One parameter or result of a method descriptor.
 */
struct DescType {
    JType type = JType::Void; // Computational type.
    std::string ref_class;    // For Ref: internal class name or array descriptor ("[J"); else empty.
};

/**
 * A parsed method descriptor.
 */
struct MethodSig {
    std::vector<DescType> params; // Parameters in order, without the receiver.
    DescType result;              // Return type; Void for V.
    u32 param_slots = 0;          // Slots the parameters take (receiver excluded).
};

// Parses a method descriptor such as "(IJ[Ljava/lang/Object;)V".
Result<MethodSig> parseMethodDescriptor(std::string_view descriptor);

// Parses a field descriptor such as "J" or "Ljava/lang/String;".
Result<DescType> parseFieldDescriptor(std::string_view descriptor);

// ========== Modified UTF-8 ==========

// Converts UTF-8 text to the JVM's modified UTF-8 (JVMS 4.4.7): U+0000 becomes C0 80 and every
// supplementary character becomes a surrogate pair, each half in three bytes. Encoded surrogates
// in the input (WTF-8) are accepted and kept, so an Elm string with a lone surrogate survives.
// Invalid UTF-8 is an error. No length limit is applied.
Result<std::string> toModifiedUtf8(std::string_view utf8);

// The number of bytes toModifiedUtf8 would produce, or nullopt on invalid UTF-8. A
// CONSTANT_Utf8 holds at most 65,535 such bytes; the lowering splits longer literals.
std::optional<size_t> modifiedUtf8Length(std::string_view utf8);

// ========== Access flags (JVMS tables 4.1-B, 4.5-A, 4.6-A) ==========

namespace Acc {
constexpr u16 Public = 0x0001;
constexpr u16 Private = 0x0002;
constexpr u16 Protected = 0x0004;
constexpr u16 Static = 0x0008;
constexpr u16 Final = 0x0010;
constexpr u16 Super = 0x0020;        // Classes.
constexpr u16 Synchronized = 0x0020; // Methods.
constexpr u16 Volatile = 0x0040;
constexpr u16 Bridge = 0x0040;
constexpr u16 Transient = 0x0080;
constexpr u16 Varargs = 0x0080;
constexpr u16 Native = 0x0100;
constexpr u16 Interface = 0x0200;
constexpr u16 Abstract = 0x0400;
constexpr u16 Strict = 0x0800;
constexpr u16 Synthetic = 0x1000;
constexpr u16 Annotation = 0x2000;
constexpr u16 Enum = 0x4000;
} // namespace Acc

// The class-file major version of Java SE 27.
constexpr u16 JavaSe27Major = 71;

// ========== Constant pool ==========

/**
 * The reference_kind of a CONSTANT_MethodHandle (JVMS table 5.4.3.5-A).
 */
enum class RefKind : u8 {
    GetField = 1,
    GetStatic = 2,
    PutField = 3,
    PutStatic = 4,
    InvokeVirtual = 5,
    InvokeStatic = 6,
    InvokeSpecial = 7,
    NewInvokeSpecial = 8,
    InvokeInterface = 9,
};

/**
 * A class's constant pool, de-duplicating every entry.
 *
 * Each request returns the entry's index, adding it only if it is new, so
 * asking twice is free. Long and Double entries take two indices. The pool
 * holds indices 1..65534 (constant_pool_count is a u2); a request that does
 * not fit records an error, returns 0 and leaves the pool unchanged, and every
 * later request also returns 0. ClassWriter::finish reports the error. Callers
 * that partition a program into classes watch slotsUsed().
 */
class ConstantPool {
public:
    // Largest usable index plus one: constant_pool_count can be at most 65535.
    static constexpr u32 MaxCount = 65535;

    // A CONSTANT_Utf8 holding text (UTF-8 in, modified UTF-8 stored).
    u16 utf8(std::string_view text);
    // A CONSTANT_Integer.
    u16 integer(i32 value);
    // A CONSTANT_Float, by bit pattern (so NaNs and -0.0 are kept distinct).
    u16 floatConst(float value);
    // A CONSTANT_Long.
    u16 longConst(i64 value);
    // A CONSTANT_Double, by bit pattern.
    u16 doubleConst(double value);
    // A CONSTANT_Class for an internal name ("java/lang/Object") or array descriptor ("[J").
    u16 classRef(std::string_view internal_name);
    // A CONSTANT_String with the given UTF-8 contents.
    u16 string(std::string_view text);
    // A CONSTANT_NameAndType.
    u16 nameAndType(std::string_view name, std::string_view descriptor);
    // A CONSTANT_Fieldref.
    u16 fieldRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    // A CONSTANT_Methodref.
    u16 methodRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    // A CONSTANT_InterfaceMethodref.
    u16 interfaceMethodRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    // A CONSTANT_MethodHandle. Field kinds reference a Fieldref; method kinds a Methodref, or an
    // InterfaceMethodref when is_interface (InvokeInterface always uses one).
    u16 methodHandle(RefKind kind, std::string_view owner, std::string_view name, std::string_view descriptor,
                     bool is_interface = false);
    // A CONSTANT_MethodType.
    u16 methodType(std::string_view descriptor);

    // Indices in use, counting both halves of Long and Double entries.
    u32 slotsUsed() const { return next_index - 1; }
    // Indices still free.
    u32 slotsFree() const { return MaxCount - next_index; }
    // True after any request failed.
    bool hasError() const { return error_.has_value(); }
    // The first failure, if any.
    const std::optional<Error> &error() const { return error_; }
    // The constant_pool_count field: one more than the largest index.
    u16 count() const { return static_cast<u16>(next_index); }
    // The serialized entries (without constant_pool_count).
    const std::vector<u8> &bytes() const { return data; }

private:
    u16 intern(std::string &&entry, u32 width);
    void fail(std::string message);

    std::vector<u8> data;                         // Serialized entries, in index order.
    std::unordered_map<std::string, u16> index;   // Serialized entry -> index.
    u32 next_index = 1;                           // Next free index.
    std::optional<Error> error_;                  // First failure; sticky.
};

// ========== Class writer ==========

/**
 * A finished method, ready to be added to its class.
 *
 * Produced by CodeBuilder::finish or ClassWriter::addAbstractMethod.
 */
struct MethodInfo {
    u16 access = 0;          // Access flags.
    std::string name;        // Method name.
    std::string descriptor;  // Method descriptor.
    u16 attributes_count = 0; // Number of attributes in `attributes`.
    std::vector<u8> attributes; // Serialized attributes (Code), constant-pool indices included.
    u32 code_length = 0;     // Bytes of bytecode (0 without Code), for statistics.
};

/**
 * Writes one class file.
 *
 * Usage: construct, add interfaces and fields, build each method with a
 * CodeBuilder over this writer and add the result with addMethod, then call
 * finish(). The class's constant pool is shared by all its methods.
 */
class ClassWriter {
public:
    // A class `this_class` (internal name, e.g. "eco/program/P0") extending `super_class`.
    ClassWriter(std::string_view this_class, std::string_view super_class = "java/lang/Object",
                u16 access = Acc::Public | Acc::Final | Acc::Super, u16 major = JavaSe27Major, u16 minor = 0);

    // The class's constant pool.
    ConstantPool &pool() { return cp; }
    // The internal name of the class.
    const std::string &thisClass() const { return this_name; }
    // The internal name of the superclass.
    const std::string &superClass() const { return super_name; }
    // The class-file major version.
    u16 majorVersion() const { return major; }

    // Declares that the class implements an interface (internal name).
    void addInterface(std::string_view internal_name);
    // Adds a field. Errors on a duplicate name+descriptor or more than 65,535 fields.
    Status addField(u16 access, std::string_view name, std::string_view descriptor);
    // Adds a finished method. Errors on a duplicate name+descriptor or more than 65,535 methods.
    Status addMethod(MethodInfo method);
    // Adds a method without a Code attribute (abstract or native).
    Status addAbstractMethod(u16 access, std::string_view name, std::string_view descriptor);
    // Sets the SourceFile attribute.
    void setSourceFile(std::string_view file_name);

    // Number of fields added so far.
    size_t fieldCount() const { return fields.size(); }
    // Number of methods added so far.
    size_t methodCount() const { return methods.size(); }

    // Serializes the class. Errors if the constant pool overflowed at any point.
    Result<std::vector<u8>> finish();

private:
    struct FieldInfo {
        u16 access;    // Access flags.
        u16 name;      // Utf8 index.
        u16 descriptor; // Utf8 index.
    };

    std::string where() const;

    ConstantPool cp;                 // The constant pool.
    std::string this_name;           // Internal name of this class.
    std::string super_name;          // Internal name of the superclass.
    u16 access;                      // Class access flags.
    u16 major;                       // Major version.
    u16 minor;                       // Minor version.
    u16 this_index;                  // CONSTANT_Class of this class.
    u16 super_index;                 // CONSTANT_Class of the superclass.
    std::vector<u16> interfaces;     // CONSTANT_Class indices.
    std::vector<FieldInfo> fields;   // Fields in declaration order.
    std::vector<MethodInfo> methods; // Methods in declaration order.
    std::set<std::string> member_keys; // "f name desc" / "m name desc", for duplicate detection.
    std::optional<u16> source_file;  // Utf8 index of the SourceFile, if set.
};

} // namespace eco::jvm

#endif // ECO_JVM_CLASSFILE_H
