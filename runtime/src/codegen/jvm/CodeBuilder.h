//===- CodeBuilder.h - JVM method body builder ------------------------------===//
//
// Builds one method's Code attribute under a single, enforced discipline
// (plans/jvm-backend-00-master.md D6):
//
//   * Every local is definitely assigned from method entry. The builder emits
//     the default-initialising prologue (0, 0L, 0.0f, 0.0, aconst_null for each
//     non-parameter local) itself, at finish(), when every local is known. The
//     caller declares locals whenever it likes and never writes the prologue.
//   * The operand stack is empty at every label and at every branch. Binding a
//     label or branching with a non-empty stack is an error.
//   * Hence every stack-map frame is "all declared locals at their declared
//     types, empty stack". The builder writes them itself (full_frame, or the
//     equivalent same_frame encodings after the first; FrameEncoding).
//
// The body is recorded as a list of items (fixed bytes, branches, switches,
// label bindings) and laid out at finish(): the prologue is placed first,
// branches whose offsets do not fit 16 bits are relaxed to goto_w (an
// unconditional branch) or an inverted conditional over a goto_w, switch
// padding is computed for the final offsets, and the StackMapTable is written
// for the final offsets.
//
// The builder tracks the operand stack's computational types as instructions
// are emitted, checks every instruction's operands, and computes max_stack and
// max_locals. Misuse (a type mismatch, a non-empty stack at a label, an unbound
// label, control falling off the end, a method over 65,535 bytes) records the
// first error; later calls are ignored and finish() returns it, naming the
// class and method. Nothing aborts.
//
// Code that follows an unconditional transfer (goto, a switch, return, athrow)
// and is not at a bound label is unreachable; the builder gives it a frame so
// it still verifies, and the caller need not avoid emitting it.
//
// Typical use (static long add(long, long)):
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

/**
 * A typed local-variable handle.
 *
 * Long and Double locals take slots `slot` and `slot + 1`.
 */
struct Local {
    u32 index = ~0u;            // Declaration index (parameters first); ~0u when invalid.
    u16 slot = 0;               // First local-variable slot.
    JType type = JType::Void;   // Computational type.

    // True for a handle produced by a CodeBuilder.
    bool valid() const { return index != ~0u; }
};

/**
 * A branch target. Create with CodeBuilder::newLabel, place with bind.
 */
struct Label {
    u32 id = ~0u; // Label number within its CodeBuilder; ~0u when invalid.
};

/**
 * A comparison for conditional branches.
 */
enum class Cond : u8 {
    Eq,
    Ne,
    Lt,
    Ge,
    Gt,
    Le,
};

/**
 * Instructions without operands in the code stream, emitted with CodeBuilder::op.
 *
 * Their operand types are checked from a table. Stack shuffles (pop, dup,
 * swap), loads, stores, constants, branches, returns and anything with an
 * operand have their own methods.
 */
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
    // Comparisons producing an int.
    LCmp, FCmpL, FCmpG, DCmpL, DCmpG,
    // Arrays.
    IALoad, LALoad, FALoad, DALoad, AALoad, BALoad, CALoad, SALoad,
    IAStore, LAStore, FAStore, DAStore, AAStore, BAStore, CAStore, SAStore,
    ArrayLength,
};

/**
 * Element type of a primitive array created with CodeBuilder::newArray.
 */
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

/**
 * How the StackMapTable encodes the (always identical) frames.
 *
 * Both describe the same frames: all locals, empty stack. Full writes every
 * frame as full_frame. Compact writes the first frame as full_frame and each
 * later frame with the same locals as same_frame / same_frame_extended, which
 * the verifier reads as "the previous frame's locals, empty stack".
 */
enum class FrameEncoding : u8 {
    Compact,
    Full,
};

/**
 * Builds one method body. See the file comment for the discipline it enforces.
 *
 * The ClassWriter must outlive the builder; constants go into its pool. Build
 * methods of one class one after another or interleaved, as convenient.
 */
class CodeBuilder {
public:
    // A builder for method `name` with `descriptor` and `access` in class cw. Parameters (and the
    // receiver of an instance method) become the first locals. In an instance <init> of a class
    // other than java/lang/Object the receiver is uninitializedThis until the super/this
    // constructor call.
    CodeBuilder(ClassWriter &cw, u16 access, std::string_view name, std::string_view descriptor,
                FrameEncoding frames = FrameEncoding::Compact);

    // ========== Locals ==========

    // The i-th parameter (0-based, receiver excluded).
    Local param(size_t i) const;
    // The number of parameters (receiver excluded).
    size_t paramCount() const { return param_count; }
    // The receiver of an instance method (slot 0). Invalid in a static method.
    Local thisLocal() const;
    // Declares a local. A Ref local appears in frames as `ref_class` (an internal name or array
    // descriptor); keep the default java/lang/Object unless every value stored is known to be
    // assignable to the narrower type, or the verifier rejects the frames. The prologue
    // initialises it.
    Local newLocal(JType type, std::string_view ref_class = "java/lang/Object");
    // One past the highest slot in use so far.
    u32 maxLocals() const { return next_slot; }

    // ========== Labels ==========

    // A new, unbound label.
    Label newLabel();
    // Places a label at the current position. The operand stack must be empty. Each label is
    // bound once; branches may refer to it before or after.
    void bind(Label label);
    // False right after an unconditional transfer until a referenced label is bound.
    bool reachable() const { return is_reachable; }

    // ========== Constants ==========

    // Pushes an int: iconst_<n>, bipush, sipush or ldc/ldc_w, whichever is shortest.
    void iconst(i32 value);
    // Pushes a long: lconst_0/1, bipush/sipush + i2l for 16-bit values, else ldc2_w.
    void lconst(i64 value);
    // Pushes a float: fconst_0/1/2 (exact bit patterns only, so -0.0f uses ldc), else ldc/ldc_w.
    void fconst(float value);
    // Pushes a double: dconst_0/1 (exact bit patterns only, so -0.0 uses ldc2_w), else ldc2_w.
    void dconst(double value);
    // Pushes null.
    void aconstNull();
    // Pushes a java.lang.String constant with UTF-8 contents (ldc or ldc_w).
    void ldcString(std::string_view utf8);
    // Pushes a java.lang.Class constant (ldc or ldc_w).
    void ldcClass(std::string_view internal_name);
    // Pushes a java.lang.invoke.MethodHandle constant (ldc or ldc_w).
    void ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view name,
                         std::string_view descriptor, bool is_interface = false);
    // Pushes a java.lang.invoke.MethodType constant (ldc or ldc_w).
    void ldcMethodType(std::string_view descriptor);

    // ========== Locals: load, store, iinc ==========

    // Pushes a local: <t>load_<n>, <t>load or wide <t>load as the slot requires.
    void load(Local local);
    // Pops into a local, checking the type: <t>store_<n>, <t>store or wide <t>store.
    void store(Local local);
    // Adds a constant to an int local: iinc, wide iinc, or load/add/store when the increment
    // does not fit 16 bits.
    void iinc(Local local, i32 delta);

    // ========== Operand-stack and simple instructions ==========

    // Emits an instruction without inline operands, checking its operand types.
    void op(Op op);
    // pop (one category-1 value).
    void pop();
    // pop2 (one category-2 value or two category-1 values).
    void pop2();
    // dup (category-1 top).
    void dup();
    // dup2 (one category-2 value or two category-1 values).
    void dup2();
    // dup_x1 (category-1 top two).
    void dupX1();
    // swap (two category-1 values).
    void swap();

    // ========== Control flow ==========

    // goto (goto_w when the offset needs it).
    void goTo(Label target);
    // if<cond> against zero: pops an int.
    void ifZero(Cond cond, Label target);
    // if_icmp<cond>: pops two ints (first pushed is the left operand).
    void ifICmp(Cond cond, Label target);
    // if_acmpeq / if_acmpne: pops two references. Only Eq and Ne are valid.
    void ifACmp(Cond cond, Label target);
    // ifnull: pops a reference.
    void ifNull(Label target);
    // ifnonnull: pops a reference.
    void ifNonNull(Label target);
    // tableswitch over keys low .. low + targets.size() - 1: pops an int.
    void tableSwitch(i32 low, const std::vector<Label> &targets, Label default_target);
    // lookupswitch: pops an int. Keys may be in any order; duplicates are an error.
    void lookupSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target);
    // tableswitch or lookupswitch, whichever javac's cost model prefers for these keys.
    void intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target);
    // The return instruction for the method's descriptor (ireturn/lreturn/freturn/dreturn/
    // areturn, or return for V), popping and checking the result.
    void returnValue();
    // athrow: pops a reference.
    void athrow();

    // ========== Fields and methods ==========

    // getstatic.
    void getStatic(std::string_view owner, std::string_view name, std::string_view descriptor);
    // putstatic.
    void putStatic(std::string_view owner, std::string_view name, std::string_view descriptor);
    // getfield.
    void getField(std::string_view owner, std::string_view name, std::string_view descriptor);
    // putfield.
    void putField(std::string_view owner, std::string_view name, std::string_view descriptor);
    // invokestatic (is_interface for a static interface method).
    void invokeStatic(std::string_view owner, std::string_view name, std::string_view descriptor,
                      bool is_interface = false);
    // invokevirtual. MethodHandle.invokeExact/invoke are signature-polymorphic: pass the call
    // site's descriptor.
    void invokeVirtual(std::string_view owner, std::string_view name, std::string_view descriptor);
    // invokespecial. Calling <init> on an object from newObject (or on uninitializedThis) marks
    // it initialised.
    void invokeSpecial(std::string_view owner, std::string_view name, std::string_view descriptor,
                       bool is_interface = false);
    // invokeinterface (the count operand is computed).
    void invokeInterface(std::string_view owner, std::string_view name, std::string_view descriptor);

    // ========== Objects and arrays ==========

    // new: pushes an uninitialised instance; follow with dup, the arguments and
    // invokeSpecial(cls, "<init>", ...). No label may intervene (the stack is not empty).
    void newObject(std::string_view internal_name);
    // checkcast.
    void checkcast(std::string_view internal_name_or_array);
    // instanceof.
    void instanceOf(std::string_view internal_name_or_array);
    // anewarray: pops a length, pushes an array of the given element class.
    void anewarray(std::string_view element_class);
    // newarray: pops a length, pushes a primitive array.
    void newArray(ArrayElem element);

    // ========== State ==========

    // True after the first error.
    bool hasError() const { return error_.has_value(); }
    // The first error, if any.
    const std::optional<Error> &error() const { return error_; }
    // The current operand-stack depth in slots.
    u32 stackDepth() const { return stack_slots; }
    // The largest operand-stack depth so far, in slots.
    u32 maxStack() const { return max_stack; }
    // "Class.name(descriptor)", for messages.
    std::string methodLabel() const;

    // Lays the method out (prologue, relaxation, padding, frames) and returns it for
    // ClassWriter::addMethod. Call once.
    Result<MethodInfo> finish();

private:
    // Operand-stack entry: computational type plus initialisation state.
    struct StackEntry {
        enum Kind : u8 { Int, Long, Float, Double, Ref, UninitThis, Uninit } kind;
        u32 uninit_id; // For Uninit: which `new` produced it.
    };

    struct LocalInfo {
        u16 slot;              // First slot.
        JType type;            // Computational type.
        std::string ref_class; // Frame type of a Ref local.
        bool is_param;         // Parameter (or receiver): not initialised by the prologue.
    };

    enum class ItemKind : u8 { Fixed, Branch, Switch, Bind, FramePoint };

    struct Item {
        ItemKind kind;    // What the item is.
        u8 opcode;        // Branch: the short-form opcode. Switch: tableswitch or lookupswitch.
        bool flag;        // Branch: relaxed to the long form (set by the layout).
        u32 a;            // Fixed: start in `fixed`; Branch/Bind: label; Switch: index in `switches`.
        u32 b;            // Fixed: length. Branch/Bind/FramePoint: 1 if the receiver is initialised.
    };

    struct SwitchInfo {
        bool table;                // tableswitch (else lookupswitch).
        i32 low;                   // tableswitch: lowest key.
        std::vector<i32> keys;     // lookupswitch: sorted keys.
        std::vector<u32> labels;   // Targets, parallel to the keys (or low..high).
        u32 default_label;         // Default target.
    };

    struct LabelInfo {
        bool bound = false;     // bind() was called.
        u32 references = 0;     // Branches and switch entries naming it.
    };

    bool begin(const char *insn);
    void fail(std::string message);
    void emit1(u32 b);
    void emit2(u32 v);
    void emit4(u32 v);
    void push(StackEntry::Kind kind, u32 uninit_id = 0);
    void pushType(JType t);
    bool popExpect(StackEntry::Kind kind);
    bool popType(JType t);
    bool popCategory(u32 cat, StackEntry *out = nullptr);
    bool checkLabel(Label label);
    void referenceLabel(Label label);
    void branch(u8 opcode, Label target);
    void endBlock();
    void ldcIndex(u16 index, StackEntry::Kind kind);
    void localInsn(u8 short_base, u8 normal, u16 slot);
    bool stackEmptyFor(const char *what);
    void invoke(u8 opcode, std::string_view owner, std::string_view name, std::string_view descriptor,
                bool is_interface, bool has_receiver);
    void fieldInsn(u8 opcode, std::string_view owner, std::string_view name, std::string_view descriptor);
    u16 frameClassIndex(const std::string &ref_class);
    void writeFrameLocals(std::vector<u8> &out, bool this_init);

    ClassWriter &cw;               // The class this method belongs to.
    ConstantPool &cp;              // Its constant pool.
    u16 access;                    // Method access flags.
    std::string name;              // Method name.
    std::string descriptor;        // Method descriptor.
    MethodSig sig;                 // Parsed descriptor.
    FrameEncoding frame_encoding;  // How to encode frames.
    bool is_ctor;                  // An instance <init> whose receiver starts uninitialised.
    bool this_init;                // Receiver initialised (always true outside such a <init>).
    size_t param_count = 0;        // Parameters, receiver excluded.
    bool has_this = false;         // Instance method.
    std::vector<LocalInfo> locals; // Receiver, parameters, then declared locals.
    u32 next_slot = 0;             // Next free local slot.

    std::vector<u8> fixed;         // Bytes of all Fixed items, concatenated.
    std::vector<Item> items;       // The body.
    std::vector<SwitchInfo> switches; // Switch operands.
    std::vector<LabelInfo> labels; // Per-label state.

    std::vector<StackEntry> stack; // Operand-stack model.
    u32 stack_slots = 0;           // Its depth in slots.
    u32 max_stack = 0;             // Largest depth seen.
    u32 next_uninit = 0;           // Next id for a `new`.
    bool is_reachable = true;      // Falls through to the next emitted instruction.
    const char *current = "";      // Mnemonic of the instruction being emitted, for messages.
    u32 insn_count = 0;            // Instructions emitted, for messages.
    bool finished = false;         // finish() was called.
    std::optional<Error> error_;   // First error; sticky.
};

} // namespace eco::jvm

#endif // ECO_JVM_CODEBUILDER_H
