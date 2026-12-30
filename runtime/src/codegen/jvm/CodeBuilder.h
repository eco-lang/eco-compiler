//===- CodeBuilder.h - JVM method body builder ------------------------------===//
//
// The JVM verifies a method before running it, and for that the method must
// carry stack-map frames. A frame lists the types of the locals and of the
// operand stack at one place in the code, and every target of a jump needs one.
// Working those types out in general takes a data-flow analysis. This component
// builds method bodies under a discipline that makes every frame known without
// one.
//
// The discipline has two rules:
//
//   * Every local has a value from the start of the method. The builder writes
//     a prologue, code at the start of the body that sets each local other than
//     the receiver and the parameters to zero or null. It does so in `finish`,
//     when all locals are known, so a caller may declare locals at any time and
//     never writes the prologue.
//   * The operand stack is empty at every label and at every branch. Binding a
//     label or branching with a non-empty stack is an error.
//
// Hence every frame says "all declared locals at their declared types, empty
// stack", and the builder writes the frames itself. There is one exception. In
// a constructor, the receiver has the type `uninitializedThis` until the call
// of another constructor on it. The builder follows that change in the order
// in which instructions are emitted, not along each path of control.
//
// The instructions are recorded as they are emitted and laid out by `finish`,
// because their final offsets depend on the prologue and on each other. A
// branch whose offset does not fit in 16 bits is replaced by a longer form, so
// a caller need not think about distances. The builder also works out the sizes
// of the operand stack and of the local variables that the class file states.
//
// The builder keeps the kinds of the values on the operand stack: int, long,
// float, double, reference, or an object not yet initialised. It checks the
// operands of each instruction against them. It does not track the class of a
// reference, so it does not notice a value of the wrong class. The JVM's verifier
// finds many such mistakes, but not, for example, a wrong interface type.
//
// Misuse and exceeded limits, where the builder detects them, are reported as
// an `Error` that names the class and the method. The first error is kept, later
// instructions emit nothing, and `finish` returns the error, so a caller need
// not check each call.
//
// Code that follows an unconditional transfer (a goto, a switch, a return or an
// athrow) and is not at a label some branch has named cannot be reached. The
// builder gives it a frame, because the JVM verifies unreachable code too, so a
// caller need not avoid emitting it. Code at the end of the method must finish
// with such a transfer even if nothing reaches it.
//
// Exception handlers are not supported.
//
// Typical use, for `static long add(long, long)`:
//
//   ClassWriter cw("eco/program/P0");
//   CodeBuilder cb(cw, Acc::Public | Acc::Static, "add", "(JJ)J");
//   Local r = cb.newLocal(JType::Long);
//   cb.load(cb.param(0)); cb.load(cb.param(1)); cb.op(Op::LAdd); cb.store(r);
//   cb.load(r); cb.returnValue();
//   auto m = cb.finish();              // Result<MethodInfo>
//   if (!m) report(m.error().message);
//   else (void)cw.addMethod(std::move(*m));
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_CODEBUILDER_H
#define ECO_JVM_CODEBUILDER_H

#include "ClassFile.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eco::jvm {

/// A handle on a local variable of a method being built. The receiver and the parameters are locals too.
///
/// A handle comes from `CodeBuilder::param`, `thisLocal` or `newLocal`, and may be used only with the builder that made
/// it. A handle from another builder is not always detected.
struct Local {
    u32 index = ~0u;            ///< Position among the locals: receiver, parameters, the rest. `~0u` when invalid.
    u16 slot = 0;               ///< The first slot. A `Long` or `Double` also takes the one after it.
    JType type = JType::Void;

    /// Returns whether this handle refers to a local. A handle made by default does not, nor does one that a builder
    /// returns when it has no local to give.
    bool valid() const { return index != ~0u; }
};

/// A position in a method being built that branches can name as their target.
///
/// `CodeBuilder::newLabel` makes one and `CodeBuilder::bind` gives it its position. It may be used only with the
/// builder that made it. A label from another builder is not always detected.
struct Label {
    u32 id = ~0u; ///< Number of the label within its builder. `~0u` when invalid.
};

/// The comparison a conditional branch makes, of its left operand with its right operand or with zero.
///
/// The order is that of the JVM's opcodes for these branches, which are computed from it, so it must not change.
enum class Cond : u8 {
    Eq,
    Ne,
    Lt,
    Ge,
    Gt,
    Le,
};

/// An instruction that `CodeBuilder::op` emits: one that is only an opcode, with nothing after it in the code. Each is
/// named after its JVM mnemonic.
///
/// The constants, short loads and stores, stack shuffles (pop, dup, swap), returns and athrow are not here even where
/// they are one byte long; they have functions of their own in `CodeBuilder`.
///
/// The values index a table in `CodeBuilder.cpp`, which must list the instructions in the same order.
enum class Op : u8 {
    Nop,
    // Arithmetic.
    IAdd, LAdd, FAdd, DAdd,
    ISub, LSub, FSub, DSub,
    IMul, LMul, FMul, DMul,
    IDiv, LDiv, FDiv, DDiv,
    IRem, LRem, FRem, DRem,
    INeg, LNeg, FNeg, DNeg,
    IShl, LShl, IShr, LShr, IUShr, LUShr,
    IAnd, LAnd, IOr, LOr, IXor, LXor,
    // Conversions.
    I2L, I2F, I2D, L2I, L2F, L2D, F2I, F2L, F2D, D2I, D2L, D2F, I2B, I2C, I2S,
    // Comparisons producing an int. If an operand is NaN, the forms ending in L give -1 and those ending in G give 1.
    LCmp, FCmpL, FCmpG, DCmpL, DCmpG,
    // Arrays. `BALoad` and `BAStore` serve byte and boolean arrays.
    IALoad, LALoad, FALoad, DALoad, AALoad, BALoad, CALoad, SALoad,
    IAStore, LAStore, FAStore, DAStore, AAStore, BAStore, CAStore, SAStore,
    ArrayLength,
};

/// The element type of a primitive array that `CodeBuilder::newArray` creates.
///
/// The values are written into the code as the operand of the newarray instruction, so they must not be renumbered.
enum class ArrayElem : u8 {
    Boolean = 4,
    Char = 5,
    Float = 6,
    Double = 7,
    Byte = 8,
    Short = 9,
    Int = 10,
    Long = 11,
};

/// How the stack-map frames of a method are written to its `StackMapTable` attribute. Both ways describe the same
/// frames.
enum class FrameEncoding : u8 {
    /// The first frame lists the types of all locals. A later one is written as "the same locals as the frame before,
    /// empty stack" (`same_frame` or `same_frame_extended`), unless the receiver has been initialised in between.
    Compact,
    Full, ///< Every frame lists the types of all locals (`full_frame`).
};

/// One method body being built, under the rules that the file comment sets out.
///
/// To build a method, construct a builder, emit the instructions in order, and call `finish` once. After an error, and
/// after `finish`, the functions that emit instructions do nothing.
///
/// The builder keeps a reference to its `ClassWriter`, which must outlive it, and adds constants to that writer's pool.
/// Methods of one class may be built one after another or interleaved. A copy of a builder is an independent builder of
/// the same method on the same writer. A moved-from builder may only be destroyed.
///
/// "Pushes" and "pops" below refer to the operand stack. A category-2 value is a long or a double, which takes two
/// slots; any other value is category 1. A class is given by its internal name, such as `java/lang/Object`, and where
/// an array type is allowed it is given by its descriptor, such as `[J`.
///
/// Each operand must have the type its function names. A reference must be null or an initialised object, except where
/// the function says otherwise and in those that only discard, copy or exchange values, such as `pop` and `dup`.
/// Anything else is an error. A branch or switch must leave the operand stack empty when it has popped its operands. In
/// the functions that access fields and call methods, a malformed descriptor is an error, but whether the member exists
/// is not checked.
class CodeBuilder {
public:
    /// Starts the method `name` of the class `cw`, with flags from `Acc` in `access`. The builder keeps a reference to
    /// `cw`. The receiver, if the method is not static, and the parameters become the first locals.
    ///
    /// In a method called `<init>` of any class but `java/lang/Object`, the receiver starts uninitialised and stays so
    /// until `invokeSpecial` calls a constructor on it.
    ///
    /// It is an error if `descriptor` is malformed, if `access` includes `Acc::Abstract` or `Acc::Native`, or if the
    /// parameters and the receiver take more than 255 slots.
    CodeBuilder(ClassWriter &cw, u16 access, std::string_view name, std::string_view descriptor,
                FrameEncoding frames = FrameEncoding::Compact);

    // ========== Locals ==========

    /// Returns parameter `i`, counted from 0 without the receiver, or an invalid handle if there is none.
    Local param(size_t i) const;
    /// Returns the number of parameters without the receiver. It is 0 if the constructor reported an error.
    size_t paramCount() const { return param_count; }
    /// Returns the receiver of an instance method, which is in slot 0. The handle is invalid in a static method, and
    /// may be invalid if the constructor reported an error.
    Local thisLocal() const;
    /// Declares a local, which holds zero or null until something is stored in it.
    ///
    /// `ref_class` is the class or array type that frames give a `Ref` local; for other types it is ignored, and empty
    /// means `java/lang/Object`. Name a narrower type only if every value stored is assignable to it. That is not
    /// checked here, and the JVM's verifier may reject the method otherwise.
    ///
    /// Returns an invalid handle after an error or after `finish`. A `Void` local is an error, and so are more than
    /// 65,535 slots.
    Local newLocal(JType type, std::string_view ref_class = "java/lang/Object");
    /// Returns the number of slots that the locals declared so far take, receiver and parameters included.
    u32 maxLocals() const { return next_slot; }

    // ========== Labels ==========

    /// Returns a new label, which has no position until `bind` gives it one.
    Label newLabel();
    /// Places `label` at the current position, where the operand stack must be empty. A label can be bound only once.
    /// Branches may name it before or after it is bound, and one that a branch names must be bound by the time `finish`
    /// is called.
    void bind(Label label);
    /// Returns whether the builder treats the current position as one that control can reach.
    ///
    /// It becomes false after a goto, a switch, a return or an athrow. It becomes true again when a label is bound that
    /// an earlier branch or switch names. It also becomes true when any other instruction is emitted, even though
    /// nothing can reach that instruction.
    bool reachable() const { return is_reachable; }

    // ========== Constants ==========

    /// Pushes an int. The instruction is the first of iconst, bipush, sipush and ldc that can express `value`, so only
    /// a value that does not fit in 16 bits takes a pool constant.
    void iconst(i32 value);
    /// Pushes a long. A value that fits in 16 bits takes no pool constant: it is an lconst for 0 and 1, and otherwise
    /// an int constant followed by i2l.
    void lconst(i64 value);
    /// Pushes a float with exactly the bits of `value`. Only 0.0, 1.0 and 2.0 take no pool constant; -0.0 does take
    /// one.
    void fconst(float value);
    /// Pushes a double with exactly the bits of `value`. Only 0.0 and 1.0 take no pool constant; -0.0 does take one.
    void dconst(double value);
    /// Pushes null.
    void aconstNull();
    /// Pushes a `java.lang.String` constant with the contents `utf8`, which must satisfy the conditions of
    /// `ConstantPool` on text.
    void ldcString(std::string_view utf8);
    /// Pushes the `java.lang.Class` object of a class or array type.
    void ldcClass(std::string_view internal_name);
    /// Pushes a `java.lang.invoke.MethodHandle` constant. The arguments are those of `ConstantPool::methodHandle`, and
    /// as there, the descriptor is not checked.
    void ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view name,
                         std::string_view descriptor, bool is_interface = false);
    /// Pushes a `java.lang.invoke.MethodType` constant for a method descriptor. A malformed descriptor is an error.
    void ldcMethodType(std::string_view descriptor);

    // ========== Locals: load, store, iinc ==========

    /// Pushes the value of a local.
    void load(Local local);
    /// Pops a value of the local's type into it. The class of a reference is not checked, but an object that is not yet
    /// initialised is refused.
    void store(Local local);
    /// Adds `delta` to an int local. If `delta` does not fit in 16 bits, this takes a load, an add and a store, which
    /// use two slots of the operand stack for a moment.
    void iinc(Local local, i32 delta);

    // ========== Operand-stack and simple instructions ==========

    /// Emits `op`, popping its operands and pushing its result. For an array instruction, only that the array is a
    /// reference is checked, not that it is an array or what its elements are.
    void op(Op op);
    /// Pops and discards one category-1 value.
    void pop();
    /// Pops and discards one category-2 value or two category-1 values.
    void pop2();
    /// Pushes a second copy of the top value, which must be category 1.
    void dup();
    /// Pushes a second copy of the top category-2 value, or of the top two category-1 values in the same order.
    void dup2();
    /// Inserts a copy of the top value below the second one. Both must be category 1.
    void dupX1();
    /// Exchanges the top two values, which must both be category 1.
    void swap();

    // ========== Control flow ==========

    /// Jumps to `target`.
    void goTo(Label target);
    /// Pops an int and jumps to `target` if it compares with zero as `cond` says.
    void ifZero(Cond cond, Label target);
    /// Pops two ints and jumps to `target` if they compare as `cond` says. The one pushed first is the left operand.
    void ifICmp(Cond cond, Label target);
    /// Pops two references and jumps to `target` if they are the same object (`Cond::Eq`) or are not (`Cond::Ne`). Any
    /// other `cond` is an error.
    void ifACmp(Cond cond, Label target);
    /// Pops a reference and jumps to `target` if it is null.
    void ifNull(Label target);
    /// Pops a reference and jumps to `target` if it is not null.
    void ifNonNull(Label target);
    /// Pops an int and jumps to `targets[key - low]`, or to `default_target` if the key is outside the table, using a
    /// tableswitch. It is an error if `targets` is empty or if its last key would not fit in an int.
    void tableSwitch(i32 low, const std::vector<Label> &targets, Label default_target);
    /// Pops an int and jumps to the label paired with it in `cases`, or to `default_target` if there is none, using a
    /// lookupswitch. The keys may be in any order. A repeated key is an error.
    void lookupSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target);
    /// Does what `lookupSwitch` does, using a tableswitch or a lookupswitch, whichever costs less by the estimate of
    /// size and speed that javac uses.
    void intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target);
    /// Returns from the method being built, popping the result if the method's descriptor has one. In a constructor
    /// whose receiver is still uninitialised, this is an error.
    void returnValue();
    /// Pops a reference and throws it. That it is a `Throwable` is not checked.
    void athrow();

    // ========== Fields and methods ==========

    /// Pushes the value of a static field.
    void getStatic(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Pops a value into a static field.
    void putStatic(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Pops an object and pushes the value of its field.
    void getField(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Pops a value and then an object, and stores the value in the object's field. The object may be the uninitialised
    /// receiver of a constructor if `owner` is the class being written.
    void putField(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Pops the arguments, calls a static method and pushes its result. `is_interface` says whether `owner` is an
    /// interface.
    void invokeStatic(std::string_view owner, std::string_view name, std::string_view descriptor,
                      bool is_interface = false);
    /// Pops the arguments and then the receiver, calls a method of the class `owner` on it with virtual dispatch, and
    /// pushes the result. For `invokeExact` and `invoke` of `java.lang.invoke.MethodHandle`, give the descriptor of the
    /// call site, not that of the declaration.
    void invokeVirtual(std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Pops the arguments and then the receiver, calls a method that is chosen without regard to the receiver's own
    /// class, and pushes the result. `is_interface` says whether `owner` is an interface.
    ///
    /// If the method is `<init>`, the receiver must be an object that is not yet initialised: one from `newObject`, or
    /// the receiver of the constructor being built. The descriptor must return void. The call initialises the object,
    /// and all copies of it count as initialised from then on. Whether `owner` is the right class for that object is
    /// not checked.
    void invokeSpecial(std::string_view owner, std::string_view name, std::string_view descriptor,
                       bool is_interface = false);
    /// Pops the arguments and then the receiver, calls a method of the interface `owner` on it, and pushes the result.
    void invokeInterface(std::string_view owner, std::string_view name, std::string_view descriptor);

    // ========== Objects and arrays ==========

    /// Pushes a new, uninitialised object of a class.
    ///
    /// Follow it with `dup`, the constructor's arguments and an `invokeSpecial` of `<init>`, which leaves the
    /// initialised object on the stack. Until then the object can only be duplicated, swapped or popped. No label or
    /// branch may come in between, because the operand stack is not empty there.
    void newObject(std::string_view internal_name);
    /// Pops a reference and pushes it again, as a value of the given class or array type. The program throws
    /// `ClassCastException` if it is neither null nor of that type.
    void checkcast(std::string_view internal_name_or_array);
    /// Pops a reference and pushes 1 if it is an object of the given class or array type, 0 if it is not or is null.
    void instanceOf(std::string_view internal_name_or_array);
    /// Pops an int length and pushes a new array whose elements are references of the given class or array type.
    void anewarray(std::string_view element_class);
    /// Pops an int length and pushes a new array of a primitive type.
    void newArray(ArrayElem element);

    // ========== State ==========

    /// Returns whether an error has been recorded. Most errors are. The ones that `finish` finds while it lays the
    /// method out, such as a method that is too long, are only returned by it.
    bool hasError() const { return error_.has_value(); }
    /// Returns the first error recorded, or an empty optional if there is none, with the same exceptions as `hasError`.
    /// The reference is valid as long as the builder.
    const std::optional<Error> &error() const { return error_; }
    /// Returns the current depth of the operand stack in slots.
    u32 stackDepth() const { return stack_slots; }
    /// Returns the greatest depth of the operand stack so far, in slots. The prologue is not counted.
    u32 maxStack() const { return max_stack; }
    /// Returns the class, name and descriptor of the method for use in messages, such as `eco/program/P0.add(JJ)J`.
    std::string methodLabel() const;

    /// Lays the method out and returns it, ready for `ClassWriter::addMethod` of the writer this builder was made with.
    ///
    /// Fails with the first error recorded, if any. Otherwise it fails if `reachable` returns true, if a branch or
    /// switch names a label that was never bound, if the code is longer than 65,535 bytes, if the operand stack can
    /// hold more than 65,535 slots, or if the constant pool has failed. A second call always fails.
    Result<MethodInfo> finish();

private:
    /// A value on the operand stack, as far as the builder tracks it.
    struct StackEntry {
        /// What the value is. `Ref` is null or an initialised object, `UninitThis` the receiver of a constructor before
        /// it is initialised, and `Uninit` an object from `newObject` before its constructor call. `kindName` in the
        /// source file lists names in this order.
        enum Kind : u8 { Int, Long, Float, Double, Ref, UninitThis, Uninit } kind;
        u32 uninit_id; ///< For `Uninit`, which call of `newObject` made it, so that copies can be recognised.
    };

    /// What the builder knows of one local.
    struct LocalInfo {
        u16 slot;              ///< The first slot.
        JType type;
        std::string ref_class; ///< The type of a `Ref` local in frames. Empty for other types.
        bool is_param;         ///< A parameter or the receiver, which the prologue leaves alone.
    };

    /// What an `Item` is: a run of bytes that does not depend on its offset, a goto or conditional branch, a switch,
    /// the position of a label, or a frame point, which is a position that gets a frame whether or not a label is
    /// there.
    enum class ItemKind : u8 { Fixed, Branch, Switch, Bind, FramePoint };

    /// A piece of the body. The items in order are the whole body except what `finish` puts before it. `Bind` and
    /// `FramePoint` items take no bytes.
    ///
    /// Where a member speaks of the receiver being initialised, the value is also 1 in a method whose receiver never
    /// was uninitialised, or that has none.
    struct Item {
        ItemKind kind;
        u8 opcode;        ///< Branch: the opcode of the short form. Switch: tableswitch or lookupswitch.
        bool flag;        ///< Branch: whether `finish` has given it the long form.
        u32 a;            ///< Fixed: start in `fixed`. Branch, Bind: label. Switch: index in `switches`.
        u32 b;            ///< Fixed: length. Branch, Bind, FramePoint: 1 if the receiver is initialised there, else 0.
    };

    /// The operands of a switch.
    struct SwitchInfo {
        bool table;                ///< True for a tableswitch, false for a lookupswitch.
        i32 low;                   ///< The lowest key of a tableswitch. Unused in a lookupswitch.
        std::vector<i32> keys;     ///< The keys of a lookupswitch in ascending order. Empty in a tableswitch.
        std::vector<u32> labels;   ///< One target for each of `keys`, or for each key from `low` upwards.
        u32 default_label;
    };

    /// What the builder knows of one label.
    struct LabelInfo {
        bool bound = false;
        u32 references = 0;     ///< How many times branches and switches name it. With none it gets no frame.
    };

    // Below, "pushes" and "pops" refer to the model of the operand stack only. The functions that also append code say
    // so.

    /// Starts an instruction, and returns false if it must not be emitted because of an earlier error or `finish`. If
    /// control cannot reach the current position, adds a frame point there, so that the code can be verified.
    ///
    /// `insn` is the name used in error messages. The pointer is kept, so it must refer to a string that outlives the
    /// builder, such as a literal.
    bool begin(const char *insn);
    /// Records an error, unless one has been recorded already. The method is put in front of `message`, and so are
    /// `insn_count` and `current` unless `insn_count` is 0.
    void fail(std::string message);
    /// Appends the low byte of `b` to the code.
    void emit1(u32 b);
    /// Appends the low 16 bits of `v` to the code, high byte first.
    void emit2(u32 v);
    /// Appends `v` to the code, high byte first.
    void emit4(u32 v);
    /// Pushes a value, raising the greatest depth if needed. `uninit_id` matters only for `Uninit`.
    void push(StackEntry::Kind kind, u32 uninit_id = 0);
    /// Pushes a value of type `t`, or nothing for `Void`.
    void pushType(JType t);
    /// Pops a value that must be of the given kind. Otherwise records an error and returns false.
    bool popExpect(StackEntry::Kind kind);
    /// Pops a value that must be of type `t`, as `popExpect` does. For `Void` it pops nothing and returns true.
    bool popType(JType t);
    /// Pops a value that must be of category `cat`, 1 or 2, and stores it in `*out` unless `out` is null. Otherwise
    /// records an error, leaves `*out` as it was and returns false.
    bool popCategory(u32 cat, StackEntry *out = nullptr);
    /// Returns whether this builder has a label with that number, recording an error if not.
    bool checkLabel(Label label);
    /// Counts one more branch to `label`, which must have passed `checkLabel`.
    void referenceLabel(Label label);
    /// Appends a goto or conditional branch, given by the opcode of its short form. The operands must have been popped.
    /// It is an error if the label is invalid or the operand stack is not empty.
    void branch(u8 opcode, Label target);
    /// Records that control does not continue past the instruction just emitted, and empties the operand stack.
    void endBlock();
    /// Appends the instruction that loads the pool constant `index`, and pushes a value of the given kind. An `index`
    /// of 0 means that the pool has failed, and is recorded as an error.
    void ldcIndex(u16 index, StackEntry::Kind kind);
    /// Appends a load or store of the local at `slot`, in the shortest form. `short_base` is the opcode of the one-byte
    /// form for slot 0, which those for slots 1 to 3 follow, and `normal` is the opcode that takes the slot as an
    /// operand.
    void localInsn(u8 short_base, u8 normal, u16 slot);
    /// Returns whether the operand stack is empty, recording an error if not. `what` completes "not empty at" in the
    /// message, such as "a label".
    bool stackEmptyFor(const char *what);
    /// Appends a call, with its effect on the operand stack. `opcode` is one of the four invoke instructions, and
    /// `has_receiver` must be false only for invokestatic. `is_interface` selects the kind of pool constant.
    void invoke(u8 opcode, std::string_view owner, std::string_view name, std::string_view descriptor,
                bool is_interface, bool has_receiver);
    /// Appends a field access, with its effect on the operand stack. `opcode` is getstatic, putstatic, getfield or
    /// putfield.
    void fieldInsn(u8 opcode, std::string_view owner, std::string_view name, std::string_view descriptor);
    /// Returns the pool index of the class that a frame gives a `Ref` local, or 0 if the pool has failed.
    u16 frameClassIndex(const std::string &ref_class);
    /// Appends to `out` the number of locals and the type of each, as a `full_frame` holds them. If `this_init` is
    /// false, the receiver is written as `uninitializedThis`.
    void writeFrameLocals(std::vector<u8> &out, bool this_init);

    ClassWriter &cw;               ///< The class this method belongs to. The caller owns it, and it must outlive this.
    ConstantPool &cp;              ///< The pool of `cw`, which owns it.
    u16 access;
    std::string name;
    std::string descriptor;
    MethodSig sig;                 ///< The parsed descriptor. Empty if parsing failed.
    FrameEncoding frame_encoding;
    bool is_ctor;                  ///< Whether this is an `<init>` whose receiver starts uninitialised.
    bool this_init;                ///< Whether the receiver is initialised at this point. True if `is_ctor` is false.
    size_t param_count = 0;        ///< Without the receiver.
    bool has_this = false;         ///< Whether the method has a receiver.
    std::vector<LocalInfo> locals; ///< The receiver, the parameters and the declared locals, in that order.
    u32 next_slot = 0;             ///< The first slot of the next local.

    std::vector<u8> fixed;         ///< The bytes of all `Fixed` items, one after another.
    std::vector<Item> items;       ///< The body in order, without what `finish` puts before it.
    std::vector<SwitchInfo> switches;
    std::vector<LabelInfo> labels; ///< Indexed by `Label::id`.

    std::vector<StackEntry> stack; ///< The operand stack, top at the back.
    u32 stack_slots = 0;           ///< The depth of `stack` in slots.
    u32 max_stack = 0;             ///< The greatest value `stack_slots` has had.
    u32 next_uninit = 0;           ///< The `uninit_id` for the next `newObject`.
    bool is_reachable = true;      ///< See `reachable`.
    const char *current = "";      ///< For messages: the instruction last started, or "label" after `bind`.
    u32 insn_count = 0;            ///< For messages: how many instructions `begin` has started. `finish` resets it.
    bool finished = false;         ///< Whether `finish` has been called.
    std::optional<Error> error_;   ///< The first error recorded. Never cleared.
};

} // namespace eco::jvm

#endif // ECO_JVM_CODEBUILDER_H
