//===- ClassFile.h - JVM class-file writer ----------------------------------===//
//
// Compiling to the JVM ends in class files, and this component turns names,
// descriptors and finished method bodies into the bytes of one class file. It
// needs only the C++ standard library, and it writes the format of the Java
// Virtual Machine Specification, Java SE 27.
//
// A class file names things in three notations that recur below:
//
//   internal name    a class name with slashes, such as `java/lang/Object`.
//   descriptor       the type of a field or method, such as `J` for a long or
//                    `(IJ)V` for a method that takes an int and a long and
//                    returns nothing.
//   modified UTF-8   the encoding of all text in the file. It differs from
//                    UTF-8 for U+0000 and for characters above U+FFFF.
//
// Almost everything in the file refers to text, classes and members by index
// into one table, the constant pool. `ConstantPool` hands those indices out, and
// the format limits it to 65,534 of them. `ClassWriter` holds the pool with the
// rest of the class and serializes the whole. Because a method body contains
// indices into the pool, it can be added only to the writer it was built for.
//
// Bad input and exceeded limits, where they are detected, are reported by return value and not by an exception. A
// function that returns a `Status` or a `Result` gives an `Error` in it. `modifiedUtf8Length` returns an empty
// optional instead. A failed pool request returns index 0, the pool keeps the first error, and `ClassWriter::finish`
// reports it, so a caller need not check each request.
//
// The checks cover invalid UTF-8, duplicate members and several of the format's
// size limits. In this component a descriptor is checked only by the two parse
// functions, `ClassWriter::addField` and `ClassWriter::addAbstractMethod`. Whether
// the class makes sense, for example whether the classes it names exist, is left
// to the JVM that loads it.
//
// There is no global state and no locking. Different threads may write different
// classes at the same time, but one writer must not be used by two at once.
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

// Short names for the fixed-width integers.
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

// ========== Errors ==========

/// A recoverable failure, described for a person to read.
///
/// By convention the message names the class or method involved where the code that reports the failure knows it.
struct Error {
    std::string message; ///< By convention, has no trailing period.
};

/// The outcome of an operation that returns nothing: success, or an `Error`.
///
/// A moved-from `Status` still says whether it was a success, but the message of a failure has been moved out.
class [[nodiscard]] Status {
public:
    /// Creates a success.
    Status() = default;
    /// Creates a failure. The conversion is implicit so that a function can `return Error{...}`.
    Status(Error e) : err(std::move(e)) {}

    /// Returns whether this is a success.
    bool ok() const { return !err.has_value(); }
    /// Returns whether this is a success, as `ok` does.
    explicit operator bool() const { return ok(); }
    /// Returns the error. This must be a failure; on a success the behaviour is undefined. The reference is valid
    /// until this object is assigned to or destroyed.
    const Error &error() const { return *err; }

private:
    std::optional<Error> err; ///< Empty on success.
};

/// The outcome of an operation that returns a `T`: the value, or an `Error`.
///
/// `T` must be movable and must not be `Error`, or the two constructors could not be told apart. A moved-from `Result`
/// still says whether it was a success, but what it holds has been moved from. References and pointers to the value or
/// the error are valid until the `Result` is assigned to or destroyed.
template <typename T>
class [[nodiscard]] Result {
public:
    /// Creates a success holding `value`. The conversion is implicit so that a function can return the value itself.
    Result(T value) : storage(std::in_place_index<0>, std::move(value)) {}
    /// Creates a failure. The conversion is implicit so that a function can `return Error{...}`.
    Result(Error e) : storage(std::in_place_index<1>, std::move(e)) {}

    /// Returns whether this is a success.
    bool ok() const { return storage.index() == 0; }
    /// Returns whether this is a success, as `ok` does.
    explicit operator bool() const { return ok(); }
    /// Returns the value. This must be a success; on a failure it throws `std::bad_variant_access`.
    T &value() { return std::get<0>(storage); }
    /// Returns the value. This must be a success; on a failure it throws `std::bad_variant_access`.
    const T &value() const { return std::get<0>(storage); }
    /// Returns the value, under the same conditions as `value`.
    T &operator*() { return value(); }
    /// Gives access to the members of the value, under the same conditions as `value`.
    T *operator->() { return &value(); }
    /// Returns the error. This must be a failure; on a success it throws `std::bad_variant_access`.
    const Error &error() const { return std::get<1>(storage); }
    /// Returns the outcome without the value, copying the error of a failure.
    Status status() const { return ok() ? Status() : Status(error()); }

private:
    std::variant<T, Error> storage;
};

// ========== Types and descriptors ==========

/// The kind of value a local variable, an operand or an element of a descriptor holds, as JVM instructions tell them
/// apart.
enum class JType : u8 {
    Int, ///< Also boolean, byte, char and short: the descriptor letters `Z`, `B`, `C`, `S` and `I`.
    Long,
    Float,
    Double,
    Ref,  ///< An object or an array.
    Void, ///< No value: the result of a method that returns nothing.
};

/// Returns how many slots a value of type `t` takes, as a local variable or on the operand stack: 2 for `Long` and
/// `Double`, 0 for `Void`, otherwise 1.
u32 slotWidth(JType t);

/// Returns a one-letter name of `t`: `I`, `J`, `F`, `D`, `A` or `V`. `A` stands for `Ref` and is not a descriptor
/// letter.
char typeLetter(JType t);

/// One type in a descriptor: a parameter or result of a method, or the type of a field.
struct DescType {
    JType type = JType::Void;
    /// For `Ref`, the internal name of the class, or the whole descriptor of an array, such as `[J`. Otherwise empty.
    std::string ref_class;
};

/// The parameters and result of a method, as its descriptor gives them. The receiver of an instance method is not in a
/// descriptor, so it is not counted here.
struct MethodSig {
    std::vector<DescType> params;
    DescType result;
    u32 param_slots = 0; ///< Slots all of `params` take together.
};

/// Parses a method descriptor such as `(IJ[Ljava/lang/Object;)V`.
///
/// Fails if `descriptor` is malformed or its parameters take more than 255 slots. The JVM's limit of 255 includes the
/// receiver, which this function cannot know about. An array type of more than 255 dimensions is malformed, and so is a
/// class name that is empty or contains `.` or `[`. Nothing else about a class name is checked.
Result<MethodSig> parseMethodDescriptor(std::string_view descriptor);

/// Parses a field descriptor such as `J` or `Ljava/lang/String;`. Fails if it is malformed, with class names checked as
/// `parseMethodDescriptor` does.
Result<DescType> parseFieldDescriptor(std::string_view descriptor);

// ========== Modified UTF-8 ==========

/// Converts UTF-8 text to modified UTF-8. U+0000 becomes the two bytes C0 80, and a character above U+FFFF becomes a
/// surrogate pair with each half in three bytes.
///
/// Surrogates that are already encoded in the input, which strict UTF-8 forbids, are accepted and kept, so text with a
/// lone surrogate survives. Any other invalid UTF-8 is an error that gives the offset of the bad sequence. The length
/// of the result is not limited, although one constant can hold only 65,535 bytes.
Result<std::string> toModifiedUtf8(std::string_view utf8);

/// Returns the number of bytes `toModifiedUtf8` would produce, or `std::nullopt` where it would fail. One constant can
/// hold at most 65,535 such bytes.
std::optional<size_t> modifiedUtf8Length(std::string_view utf8);

// ========== Access flags ==========

/// The access flags of the class-file format, to be combined with `|`. Classes, fields and methods share one set of
/// bits, and a few bits mean one thing on a method and another elsewhere.
namespace Acc {
constexpr u16 Public = 0x0001; ///< May be accessed from outside its package.
constexpr u16 Private = 0x0002; ///< Member flag: accessible only from its own class and nest.
constexpr u16 Protected = 0x0004; ///< Member flag: accessible from its package and from subclasses.
constexpr u16 Static = 0x0008; ///< Member flag: belongs to the class, not to an instance.
/// The class has no subclasses, the method no overrides, or the field no direct assignment outside initialization.
constexpr u16 Final = 0x0010;
/// Class flag, with the same value as `Synchronized`. JVMs since Java SE 8 ignore its value, but compilers are still
/// expected to set it.
constexpr u16 Super = 0x0020;
constexpr u16 Synchronized = 0x0020; ///< Method flag: a call holds a monitor.
constexpr u16 Volatile = 0x0040; ///< Field flag, with the same value as `Bridge`: the field must not be cached.
constexpr u16 Bridge = 0x0040; ///< Method flag: a bridge method generated by a compiler.
constexpr u16 Transient = 0x0080; ///< Field flag, with the same value as `Varargs`: not saved by object serialization.
constexpr u16 Varargs = 0x0080; ///< Method flag: declared with a variable number of arguments.
constexpr u16 Native = 0x0100; ///< Method flag: implemented outside Java, so it has no code.
constexpr u16 Interface = 0x0200; ///< Class flag: an interface.
constexpr u16 Abstract = 0x0400; ///< The class cannot be instantiated, or the method has no code.
constexpr u16 Strict = 0x0800; ///< Method flag: strict floating point. Used only by older class-file versions.
constexpr u16 Synthetic = 0x1000; ///< Not present in source code.
constexpr u16 Annotation = 0x2000; ///< Class flag: an annotation interface.
constexpr u16 Enum = 0x4000; ///< An enum class, or a field that declares one of its constants.
} // namespace Acc

/// The class-file major version of Java SE 27.
constexpr u16 JavaSe27Major = 71;

// ========== Constant pool ==========

/// What a method handle does with the member it refers to. The values are written to the class file as its
/// `reference_kind`, so they must not be renumbered.
enum class RefKind : u8 {
    GetField = 1,
    GetStatic = 2,
    PutField = 3,
    PutStatic = 4,
    InvokeVirtual = 5,
    InvokeStatic = 6,
    InvokeSpecial = 7,
    NewInvokeSpecial = 8, ///< Creates an object and runs the constructor referred to.
    InvokeInterface = 9,
};

/// The constant pool of one class: a table of text, numbers and references that the rest of the class file refers to by
/// index.
///
/// Each request function returns the index of the constant it describes, adding it, and any constants it is made of,
/// only if they are not there yet. Text is given as UTF-8. Indices start at 1. A long or a double takes two of them.
///
/// A request fails if the pool has no room for a constant it has to add, or if a text is invalid UTF-8 or longer than
/// 65,535 bytes of modified UTF-8. It then returns 0, and every later request returns 0 too, even for a constant that
/// is present. The first error is kept, and `ClassWriter::finish` reports it. A failed request for a constant made of
/// several may already have added some of its parts. A class that needs more indices than there are has to be split;
/// `slotsUsed` shows how near the limit it is.
///
/// A copy is an independent pool. A moved-from pool may only be assigned to or destroyed.
class ConstantPool {
public:
    /// One more than the largest usable index, and so the largest value that `count` returns.
    static constexpr u32 MaxCount = 65535;

    /// Returns the index of a `CONSTANT_Utf8` holding `text`, which is stored as modified UTF-8.
    u16 utf8(std::string_view text);
    /// Returns the index of a `CONSTANT_Integer`.
    u16 integer(i32 value);
    /// Returns the index of a `CONSTANT_Float`. Values are told apart by their bits, so 0.0 and -0.0 are two constants,
    /// and so are two NaNs with different bits.
    u16 floatConst(float value);
    /// Returns the first of the two indices of a `CONSTANT_Long`.
    u16 longConst(i64 value);
    /// Returns the first of the two indices of a `CONSTANT_Double`. Values are told apart by their bits.
    u16 doubleConst(double value);
    /// Returns the index of a `CONSTANT_Class` for an internal name such as `java/lang/Object`, or for an array type
    /// given by its descriptor, such as `[J`.
    u16 classRef(std::string_view internal_name);
    /// Returns the index of a `CONSTANT_String`, a Java string constant with the contents `text`.
    u16 string(std::string_view text);
    /// Returns the index of a `CONSTANT_NameAndType`. As in all the functions below, `descriptor` is not checked.
    u16 nameAndType(std::string_view name, std::string_view descriptor);
    /// Returns the index of a `CONSTANT_Fieldref` for a field of `owner`, a class or an interface.
    u16 fieldRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Returns the index of a `CONSTANT_Methodref` for a method of `owner`, which must be a class and not an interface.
    u16 methodRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Returns the index of a `CONSTANT_InterfaceMethodref` for a method of the interface `owner`.
    u16 interfaceMethodRef(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Returns the index of a `CONSTANT_MethodHandle` that does `kind` with the given member of `owner`.
    ///
    /// For `InvokeStatic` and `InvokeSpecial`, `is_interface` says whether `owner` is an interface. For `InvokeVirtual`
    /// and `NewInvokeSpecial` it must be false, which is not checked. The other kinds ignore it.
    u16 methodHandle(RefKind kind, std::string_view owner, std::string_view name, std::string_view descriptor,
                     bool is_interface = false);
    /// Returns the index of a `CONSTANT_MethodType` for a method descriptor.
    u16 methodType(std::string_view descriptor);

    /// Returns the number of indices in use, counting two for a long or a double.
    u32 slotsUsed() const { return next_index - 1; }
    /// Returns the number of indices still free.
    u32 slotsFree() const { return MaxCount - next_index; }
    /// Returns whether any request has failed.
    bool hasError() const { return error_.has_value(); }
    /// Returns the first failure, or an empty optional if there has been none. The reference is valid as long as the
    /// pool.
    const std::optional<Error> &error() const { return error_; }
    /// Returns the value of the file's `constant_pool_count` field, which is one more than the number of indices in
    /// use.
    u16 count() const { return static_cast<u16>(next_index); }
    /// Returns the constants as the file stores them, without the count that precedes them. The reference is valid as
    /// long as the pool, but the bytes may move when a constant is added.
    const std::vector<u8> &bytes() const { return data; }

private:
    /// Returns the index of the constant whose serialized form, tag included, is `entry`, adding it if it is new.
    /// `width` is the number of indices it takes, 1 or 2. Returns 0 if the pool has failed already, or if
    /// it has no room to add the constant, which it records as a failure.
    u16 intern(std::string &&entry, u32 width);
    /// Records a failure, unless one has been recorded already.
    void fail(std::string message);

    std::vector<u8> data;                       ///< The constants in serialized form, in index order.
    std::unordered_map<std::string, u16> index; ///< From the serialized form of a constant to its index.
    u32 next_index = 1;                         ///< The index the next new constant will get.
    std::optional<Error> error_;                ///< The first failure. Never cleared.
};

// ========== Class writer ==========

/// A finished method, in the form in which `ClassWriter::addMethod` takes it. `CodeBuilder::finish` makes one for a
/// method with a body.
///
/// The attributes contain indices into the constant pool of the class the method was built for, so it can be added only
/// to that class. Nothing checks this.
struct MethodInfo {
    u16 access = 0; ///< Flags from `Acc`.
    std::string name;
    std::string descriptor;
    u16 attributes_count = 0;   ///< Must be the number of attributes serialized in `attributes`.
    std::vector<u8> attributes; ///< The attributes as the file stores them, one after another.
    u32 code_length = 0;        ///< Bytes of bytecode, 0 without a body. `ClassWriter` ignores it.
};

/// One class being written.
///
/// To write a class, construct a writer, add the interfaces and fields, build each method with a `CodeBuilder` on this
/// writer and add the result, then call `finish`. All methods share the class's constant pool. Fields, methods and
/// interfaces appear in the file in the order they were added.
///
/// A `CodeBuilder` keeps a reference to its writer, so the writer must stay where it is while one is in use. A copy is
/// an independent class with the same contents so far. A moved-from writer may only be assigned to or destroyed.
class ClassWriter {
public:
    /// Starts the class `this_class`, which extends `super_class`. Both are internal names, such as `eco/program/P0`.
    /// An empty `super_class` means that there is none, which the JVM allows only for `java/lang/Object` and module
    /// descriptions. `access` holds flags from `Acc`; `major` and `minor` are the class-file version.
    ClassWriter(std::string_view this_class, std::string_view super_class = "java/lang/Object",
                u16 access = Acc::Public | Acc::Final | Acc::Super, u16 major = JavaSe27Major, u16 minor = 0);

    /// Returns the class's constant pool. The reference is valid as long as the writer.
    ConstantPool &pool() { return cp; }
    /// Returns the internal name of the class. The reference is valid as long as the writer.
    const std::string &thisClass() const { return this_name; }
    /// Returns the internal name of the superclass, or an empty string if there is none. The reference is valid as long
    /// as the writer.
    const std::string &superClass() const { return super_name; }
    /// Returns the class-file major version.
    u16 majorVersion() const { return major; }

    /// Declares that the class implements the interface with the given internal name. Neither a repeated interface nor
    /// the format's limit of 65,535 is checked.
    void addInterface(std::string_view internal_name);
    /// Adds a field. Fails, adding nothing, if the descriptor is malformed, if the class already has a field with the
    /// same name and descriptor, or if it already has 65,535 fields. A failure of the constant pool is not reported
    /// here but by `finish`.
    Status addField(u16 access, std::string_view name, std::string_view descriptor);
    /// Adds a finished method, which must have been built for this writer. Fails, adding nothing, if the class already
    /// has a method with the same name and descriptor, or already has 65,535 methods. The descriptor is not checked.
    Status addMethod(MethodInfo method);
    /// Adds a method without a body. `access` should include `Acc::Abstract` or `Acc::Native`, which is not checked.
    /// Fails if `parseMethodDescriptor` rejects the descriptor, or as `addMethod` does.
    Status addAbstractMethod(u16 access, std::string_view name, std::string_view descriptor);
    /// Sets the name of the source file that the class records, which the JVM shows in stack traces. A later call
    /// replaces the name.
    void setSourceFile(std::string_view file_name);

    /// Returns the number of fields added so far.
    size_t fieldCount() const { return fields.size(); }
    /// Returns the number of methods added so far.
    size_t methodCount() const { return methods.size(); }

    /// Returns the bytes of the class file.
    ///
    /// Fails, with a message that names the class, if any request to the constant pool has failed. This function
    /// may add constants, such as the names of methods, so the pool can still run out of room at this point.
    Result<std::vector<u8>> finish();

private:
    /// A field as the file stores it. `name` and `descriptor` are indices of `CONSTANT_Utf8` constants.
    struct FieldInfo {
        u16 access;
        u16 name;
        u16 descriptor;
    };

    /// Returns the start of an error message about this class: the word "class" and its name.
    std::string where() const;

    ConstantPool cp;
    std::string this_name;
    std::string super_name; ///< Empty if there is no superclass.
    u16 access;
    u16 major;
    u16 minor;
    u16 this_index;              ///< Index of the `CONSTANT_Class` of this class.
    u16 super_index;             ///< Index of the `CONSTANT_Class` of the superclass, 0 if there is none.
    std::vector<u16> interfaces; ///< Indices of `CONSTANT_Class` constants.
    std::vector<FieldInfo> fields;
    std::vector<MethodInfo> methods;
    std::set<std::string> member_keys; ///< `f` or `m`, the name and the descriptor of each member, to find duplicates.
    std::optional<u16> source_file;    ///< Index of the source file's name. Empty if none was set.
};

} // namespace eco::jvm

#endif // ECO_JVM_CLASSFILE_H
