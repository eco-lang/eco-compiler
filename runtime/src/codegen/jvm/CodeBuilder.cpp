//===- CodeBuilder.cpp - JVM method body builder ----------------------------===//
//
// While instructions are emitted, the body is kept as a list of items: runs of
// finished bytes, branches, switches, and the positions of labels and frames.
// Only the bytes of branches and switches depend on where they end up. `finish`
// turns the list into code in three steps.
//
//   1. It builds the prologue, now that every local is known. The body follows
//      it.
//   2. It finds the offsets. A branch starts in its short form, whose offset has
//      16 bits. If the target is too far away, the branch is relaxed: a goto
//      becomes a goto_w, and a conditional branch becomes the opposite condition
//      jumping over a goto_w. That moves everything behind it and changes the
//      padding of switches, so the offsets are computed again until no branch
//      has to change. If a frame would then be at offset 0, a nop is put before
//      the body and the offsets are computed again.
//   3. It writes the code and the StackMapTable from the final offsets.
//
// Three kinds of place get a frame: a label that something branches to, the start
// of code that nothing reaches, and the instruction after a relaxed conditional
// branch, because the opposite condition jumps there.
//
//===----------------------------------------------------------------------===//

#include "CodeBuilder.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>

namespace eco::jvm {

namespace {

// The opcodes that this file names, after their mnemonics. Those of the other instructions in `Op` are in `OpTable`.
constexpr u8 Op_nop = 0x00; ///< Opcode that does nothing.
constexpr u8 Op_aconst_null = 0x01; ///< Opcode that pushes null.
/// Opcode that pushes the int 0. The opcodes for -1 and for 1 to 5 are on either side.
constexpr u8 Op_iconst_0 = 0x03;
constexpr u8 Op_lconst_0 = 0x09; ///< Opcode that pushes the long 0. The opcode for 1 follows.
constexpr u8 Op_fconst_0 = 0x0b; ///< Opcode that pushes the float 0. The opcodes for 1 and 2 follow.
constexpr u8 Op_dconst_0 = 0x0e; ///< Opcode that pushes the double 0. The opcode for 1 follows.
constexpr u8 Op_bipush = 0x10; ///< Opcode that pushes a signed byte as an int.
constexpr u8 Op_sipush = 0x11; ///< Opcode that pushes a signed 16-bit number as an int.
constexpr u8 Op_ldc = 0x12; ///< Opcode that pushes a category-1 pool constant whose index fits in one byte.
constexpr u8 Op_ldc_w = 0x13; ///< Opcode that pushes a category-1 pool constant.
constexpr u8 Op_ldc2_w = 0x14; ///< Opcode that pushes a long or double pool constant.
/// Opcode that pushes an int local. Those for the other types follow, in the order of `typeIndex`.
constexpr u8 Op_iload = 0x15;
/// Opcode that pushes the int local in slot 0. Each type has four, for slots 0 to 3, in the order of `typeIndex`.
constexpr u8 Op_iload_0 = 0x1a;
/// Opcode that pops into an int local. Those for the other types follow, in the order of `typeIndex`.
constexpr u8 Op_istore = 0x36;
/// Opcode that pops into the int local in slot 0. The others follow as for `Op_iload_0`.
constexpr u8 Op_istore_0 = 0x3b;
constexpr u8 Op_pop = 0x57; ///< Opcode that discards one category-1 value.
constexpr u8 Op_pop2 = 0x58; ///< Opcode that discards a category-2 value or two category-1 values.
constexpr u8 Op_dup = 0x59; ///< Opcode that copies the top category-1 value.
constexpr u8 Op_dup_x1 = 0x5a; ///< Opcode that copies the top value to below the second one.
constexpr u8 Op_dup2 = 0x5c; ///< Opcode that copies a category-2 value or two category-1 values.
constexpr u8 Op_swap = 0x5f; ///< Opcode that exchanges two category-1 values.
constexpr u8 Op_iinc = 0x84; ///< Opcode that adds a constant to an int local.
/// Opcode that jumps if an int equals 0. The other comparisons follow, in the order of `Cond`.
constexpr u8 Op_ifeq = 0x99;
/// Opcode that jumps if two ints are equal. The other comparisons follow, in the order of `Cond`.
constexpr u8 Op_if_icmpeq = 0x9f;
constexpr u8 Op_if_acmpeq = 0xa5; ///< Opcode that jumps if two references are the same.
constexpr u8 Op_if_acmpne = 0xa6; ///< Opcode that jumps if two references differ.
constexpr u8 Op_goto = 0xa7; ///< Opcode that jumps by a 16-bit offset.
constexpr u8 Op_tableswitch = 0xaa; ///< Opcode that jumps through a table indexed by an int.
constexpr u8 Op_lookupswitch = 0xab; ///< Opcode that jumps to the target paired with an int.
/// Opcode that returns an int. Those for the other types follow, in the order of `typeIndex`.
constexpr u8 Op_ireturn = 0xac;
constexpr u8 Op_return = 0xb1; ///< Opcode that returns from a method without a result.
constexpr u8 Op_getstatic = 0xb2; ///< Opcode that reads a static field.
constexpr u8 Op_putstatic = 0xb3; ///< Opcode that writes a static field.
constexpr u8 Op_getfield = 0xb4; ///< Opcode that reads a field of an object.
constexpr u8 Op_putfield = 0xb5; ///< Opcode that writes a field of an object.
constexpr u8 Op_invokevirtual = 0xb6; ///< Opcode that calls a method of a class with virtual dispatch.
constexpr u8 Op_invokespecial = 0xb7; ///< Opcode that calls a constructor, or a method without virtual dispatch.
constexpr u8 Op_invokestatic = 0xb8; ///< Opcode that calls a static method.
constexpr u8 Op_invokeinterface = 0xb9; ///< Opcode that calls a method of an interface.
constexpr u8 Op_new = 0xbb; ///< Opcode that makes an uninitialised object.
constexpr u8 Op_newarray = 0xbc; ///< Opcode that makes an array of a primitive type.
constexpr u8 Op_anewarray = 0xbd; ///< Opcode that makes an array of references.
constexpr u8 Op_athrow = 0xbf; ///< Opcode that throws an exception.
constexpr u8 Op_checkcast = 0xc0; ///< Opcode that checks the type of a reference, throwing if it is wrong.
constexpr u8 Op_instanceof = 0xc1; ///< Opcode that tests the type of a reference.
constexpr u8 Op_wide = 0xc4; ///< Prefix that gives the next instruction a 16-bit slot, and iinc a 16-bit constant too.
constexpr u8 Op_ifnull = 0xc6; ///< Opcode that jumps if a reference is null.
constexpr u8 Op_ifnonnull = 0xc7; ///< Opcode that jumps if a reference is not null.
constexpr u8 Op_goto_w = 0xc8; ///< Opcode that jumps by a 32-bit offset.

/// The largest number of bytes of code the class-file format allows in one method.
constexpr u32 MaxCodeLength = 65535;

/// How one `Op` is encoded and what it does to the operand stack. The strings are literals and never null.
struct OpInfo {
    u8 opcode;
    const char *name;   ///< The mnemonic.
    const char *pops;   ///< The operands, the top of the stack last, as the letters of `typeLetter`.
    const char *pushes; ///< The result as such a letter, or an empty string if there is none.
};

/// The `OpInfo` of every `Op`, indexed by its value. The assertion below checks the number of entries but not their
/// order.
constexpr OpInfo OpTable[] = {
    {0x00, "nop", "", ""},
    {0x60, "iadd", "II", "I"}, {0x61, "ladd", "JJ", "J"}, {0x62, "fadd", "FF", "F"}, {0x63, "dadd", "DD", "D"},
    {0x64, "isub", "II", "I"}, {0x65, "lsub", "JJ", "J"}, {0x66, "fsub", "FF", "F"}, {0x67, "dsub", "DD", "D"},
    {0x68, "imul", "II", "I"}, {0x69, "lmul", "JJ", "J"}, {0x6a, "fmul", "FF", "F"}, {0x6b, "dmul", "DD", "D"},
    {0x6c, "idiv", "II", "I"}, {0x6d, "ldiv", "JJ", "J"}, {0x6e, "fdiv", "FF", "F"}, {0x6f, "ddiv", "DD", "D"},
    {0x70, "irem", "II", "I"}, {0x71, "lrem", "JJ", "J"}, {0x72, "frem", "FF", "F"}, {0x73, "drem", "DD", "D"},
    {0x74, "ineg", "I", "I"}, {0x75, "lneg", "J", "J"}, {0x76, "fneg", "F", "F"}, {0x77, "dneg", "D", "D"},
    {0x78, "ishl", "II", "I"}, {0x79, "lshl", "JI", "J"}, {0x7a, "ishr", "II", "I"}, {0x7b, "lshr", "JI", "J"},
    {0x7c, "iushr", "II", "I"}, {0x7d, "lushr", "JI", "J"},
    {0x7e, "iand", "II", "I"}, {0x7f, "land", "JJ", "J"}, {0x80, "ior", "II", "I"}, {0x81, "lor", "JJ", "J"},
    {0x82, "ixor", "II", "I"}, {0x83, "lxor", "JJ", "J"},
    {0x85, "i2l", "I", "J"}, {0x86, "i2f", "I", "F"}, {0x87, "i2d", "I", "D"},
    {0x88, "l2i", "J", "I"}, {0x89, "l2f", "J", "F"}, {0x8a, "l2d", "J", "D"},
    {0x8b, "f2i", "F", "I"}, {0x8c, "f2l", "F", "J"}, {0x8d, "f2d", "F", "D"},
    {0x8e, "d2i", "D", "I"}, {0x8f, "d2l", "D", "J"}, {0x90, "d2f", "D", "F"},
    {0x91, "i2b", "I", "I"}, {0x92, "i2c", "I", "I"}, {0x93, "i2s", "I", "I"},
    {0x94, "lcmp", "JJ", "I"}, {0x95, "fcmpl", "FF", "I"}, {0x96, "fcmpg", "FF", "I"},
    {0x97, "dcmpl", "DD", "I"}, {0x98, "dcmpg", "DD", "I"},
    {0x2e, "iaload", "AI", "I"}, {0x2f, "laload", "AI", "J"}, {0x30, "faload", "AI", "F"},
    {0x31, "daload", "AI", "D"}, {0x32, "aaload", "AI", "A"}, {0x33, "baload", "AI", "I"},
    {0x34, "caload", "AI", "I"}, {0x35, "saload", "AI", "I"},
    {0x4f, "iastore", "AII", ""}, {0x50, "lastore", "AIJ", ""}, {0x51, "fastore", "AIF", ""},
    {0x52, "dastore", "AID", ""}, {0x53, "aastore", "AIA", ""}, {0x54, "bastore", "AII", ""},
    {0x55, "castore", "AII", ""}, {0x56, "sastore", "AII", ""},
    {0xbe, "arraylength", "A", "I"},
};
static_assert(sizeof(OpTable) / sizeof(OpTable[0]) == static_cast<size_t>(Op::ArrayLength) + 1,
              "OpTable must list every Op in declaration order");

/// Returns the position of a type in the groups of load, store and return opcodes, whose order is int, long, float,
/// double, reference. Any type but the first four gives the last position.
u8 typeIndex(JType t) {
    switch (t) {
    case JType::Int:
        return 0;
    case JType::Long:
        return 1;
    case JType::Float:
        return 2;
    case JType::Double:
        return 3;
    default:
        return 4;
    }
}

/// Returns the opcode of the branch that jumps exactly when `op` does not. `op` must be a conditional branch.
///
/// From ifeq to if_acmpne the opcodes come in pairs of opposites. ifnull and ifnonnull are outside that range.
u8 invertBranch(u8 op) {
    if (op == Op_ifnull) {
        return Op_ifnonnull;
    }
    if (op == Op_ifnonnull) {
        return Op_ifnull;
    }
    return static_cast<u8>(((op - Op_ifeq) ^ 1) + Op_ifeq);
}

/// Returns the words for a value of `CodeBuilder::StackEntry::Kind` in error messages, or "?" for any other number. The
/// parameter is a number because the enumeration is private. The pointer refers to a string literal, so it stays valid.
const char *kindName(u8 kind) {
    static const char *names[] = {"int", "long", "float", "double", "reference", "uninitializedThis",
                                  "uninitialized object"};
    return kind < 7 ? names[kind] : "?";
}

/// Appends the low byte of `v` to `b`.
void put1(std::vector<u8> &b, u32 v) { b.push_back(static_cast<u8>(v & 0xFF)); }
/// Appends the low 16 bits of `v` to `b`, high byte first.
void put2(std::vector<u8> &b, u32 v) {
    put1(b, v >> 8);
    put1(b, v);
}
/// Appends `v` to `b`, high byte first.
void put4(std::vector<u8> &b, u32 v) {
    put2(b, v >> 16);
    put2(b, v);
}

} // namespace

// ========== Construction ==========

CodeBuilder::CodeBuilder(ClassWriter &cw, u16 access, std::string_view name, std::string_view descriptor,
                         FrameEncoding frames)
    : cw(cw), cp(cw.pool()), access(access), name(name), descriptor(descriptor), frame_encoding(frames),
      is_ctor(false), this_init(true) {
    auto parsed = parseMethodDescriptor(descriptor);
    if (!parsed) {
        fail(parsed.error().message);
        return;
    }
    sig = std::move(*parsed);
    if (access & (Acc::Abstract | Acc::Native)) {
        fail("an abstract or native method has no code (use ClassWriter::addAbstractMethod)");
        return;
    }
    has_this = (access & Acc::Static) == 0;
    is_ctor = has_this && name == "<init>" && cw.thisClass() != "java/lang/Object";
    this_init = !is_ctor;
    if (has_this) {
        locals.push_back(LocalInfo{0, JType::Ref, cw.thisClass(), true});
        next_slot = 1;
    }
    if (next_slot + sig.param_slots > 255) {
        fail("parameters take more than 255 slots");
        return;
    }
    for (const DescType &p : sig.params) {
        locals.push_back(LocalInfo{static_cast<u16>(next_slot), p.type, p.ref_class, true});
        next_slot += slotWidth(p.type);
    }
    param_count = sig.params.size();
}

std::string CodeBuilder::methodLabel() const { return cw.thisClass() + "." + name + descriptor; }

void CodeBuilder::fail(std::string message) {
    if (error_) {
        return;
    }
    std::string where = "method " + methodLabel();
    if (insn_count > 0 && *current) {
        where += " at instruction " + std::to_string(insn_count) + " (" + current + ")";
    }
    error_ = Error{where + ": " + message};
}

bool CodeBuilder::begin(const char *insn) {
    if (error_ || finished) {
        return false;
    }
    current = insn;
    insn_count++;
    if (!is_reachable) {
        items.push_back(Item{ItemKind::FramePoint, 0, false, 0, this_init ? 1u : 0u});
        is_reachable = true;
    }
    return true;
}

void CodeBuilder::emit1(u32 b) {
    if (!items.empty() && items.back().kind == ItemKind::Fixed && items.back().a + items.back().b == fixed.size()) {
        items.back().b++;
    } else {
        items.push_back(Item{ItemKind::Fixed, 0, false, static_cast<u32>(fixed.size()), 1});
    }
    fixed.push_back(static_cast<u8>(b & 0xFF));
}

void CodeBuilder::emit2(u32 v) {
    emit1(v >> 8);
    emit1(v);
}

void CodeBuilder::emit4(u32 v) {
    emit2(v >> 16);
    emit2(v);
}

// ========== Operand-stack model ==========

void CodeBuilder::push(StackEntry::Kind kind, u32 uninit_id) {
    stack.push_back(StackEntry{kind, uninit_id});
    stack_slots += (kind == StackEntry::Long || kind == StackEntry::Double) ? 2 : 1;
    max_stack = std::max(max_stack, stack_slots);
}

void CodeBuilder::pushType(JType t) {
    switch (t) {
    case JType::Int:
        push(StackEntry::Int);
        break;
    case JType::Long:
        push(StackEntry::Long);
        break;
    case JType::Float:
        push(StackEntry::Float);
        break;
    case JType::Double:
        push(StackEntry::Double);
        break;
    case JType::Ref:
        push(StackEntry::Ref);
        break;
    case JType::Void:
        break;
    }
}

bool CodeBuilder::popExpect(StackEntry::Kind kind) {
    if (stack.empty()) {
        fail(std::string("operand stack underflow: expected ") + kindName(kind));
        return false;
    }
    StackEntry top = stack.back();
    if (top.kind != kind) {
        fail(std::string("expected ") + kindName(kind) + " on the operand stack, found " + kindName(top.kind));
        return false;
    }
    stack.pop_back();
    stack_slots -= (kind == StackEntry::Long || kind == StackEntry::Double) ? 2 : 1;
    return true;
}

bool CodeBuilder::popType(JType t) {
    switch (t) {
    case JType::Int:
        return popExpect(StackEntry::Int);
    case JType::Long:
        return popExpect(StackEntry::Long);
    case JType::Float:
        return popExpect(StackEntry::Float);
    case JType::Double:
        return popExpect(StackEntry::Double);
    case JType::Ref:
        return popExpect(StackEntry::Ref);
    case JType::Void:
        return true;
    }
    return false;
}

bool CodeBuilder::popCategory(u32 cat, StackEntry *out) {
    if (stack.empty()) {
        fail("operand stack underflow");
        return false;
    }
    StackEntry top = stack.back();
    u32 c = (top.kind == StackEntry::Long || top.kind == StackEntry::Double) ? 2 : 1;
    if (c != cat) {
        fail(std::string("expected a category-") + std::to_string(cat) + " value, found " + kindName(top.kind));
        return false;
    }
    stack.pop_back();
    stack_slots -= c;
    if (out) {
        *out = top;
    }
    return true;
}

bool CodeBuilder::stackEmptyFor(const char *what) {
    if (!stack.empty()) {
        fail(std::string("operand stack not empty (") + std::to_string(stack_slots) + " slots) at " + what +
             "; the uniform-frame discipline needs an empty stack at every branch and label");
        return false;
    }
    return true;
}

// ========== Locals ==========

Local CodeBuilder::param(size_t i) const {
    size_t idx = i + (has_this ? 1 : 0);
    if (i >= param_count || idx >= locals.size()) {
        return Local{};
    }
    return Local{static_cast<u32>(idx), locals[idx].slot, locals[idx].type};
}

Local CodeBuilder::thisLocal() const {
    if (!has_this || locals.empty()) {
        return Local{};
    }
    return Local{0, 0, JType::Ref};
}

Local CodeBuilder::newLocal(JType type, std::string_view ref_class) {
    if (error_ || finished) {
        return Local{};
    }
    if (type == JType::Void) {
        fail("a local cannot have type void");
        return Local{};
    }
    u32 width = slotWidth(type);
    if (next_slot + width > 65535) {
        fail("more than 65535 local-variable slots");
        return Local{};
    }
    std::string cls = type == JType::Ref ? std::string(ref_class.empty() ? "java/lang/Object" : ref_class) : "";
    locals.push_back(LocalInfo{static_cast<u16>(next_slot), type, std::move(cls), false});
    Local l{static_cast<u32>(locals.size() - 1), static_cast<u16>(next_slot), type};
    next_slot += width;
    return l;
}

void CodeBuilder::localInsn(u8 short_base, u8 normal, u16 slot) {
    if (slot <= 3) {
        emit1(short_base + slot);
    } else if (slot <= 255) {
        emit1(normal);
        emit1(slot);
    } else {
        emit1(Op_wide);
        emit1(normal);
        emit2(slot);
    }
}

namespace {
/// Returns whether the handle `l` is valid, has an index below `count`, and agrees with the slot and type recorded for
/// that index.
bool sameLocal(const Local &l, u32 count, u16 slot, JType type) {
    return l.valid() && l.index < count && l.slot == slot && l.type == type;
}
} // namespace

void CodeBuilder::load(Local local) {
    static const char *names[] = {"iload", "lload", "fload", "dload", "aload"};
    if (!begin(local.valid() ? names[typeIndex(local.type)] : "load")) {
        return;
    }
    if (!local.valid() || local.index >= locals.size() ||
        !sameLocal(local, static_cast<u32>(locals.size()), locals[local.index].slot, locals[local.index].type)) {
        fail("invalid local handle");
        return;
    }
    u8 ti = typeIndex(local.type);
    localInsn(static_cast<u8>(Op_iload_0 + 4 * ti), static_cast<u8>(Op_iload + ti), local.slot);
    if (has_this && local.index == 0 && !this_init) {
        push(StackEntry::UninitThis);
    } else {
        pushType(local.type);
    }
}

void CodeBuilder::store(Local local) {
    static const char *names[] = {"istore", "lstore", "fstore", "dstore", "astore"};
    if (!begin(local.valid() ? names[typeIndex(local.type)] : "store")) {
        return;
    }
    if (!local.valid() || local.index >= locals.size() ||
        !sameLocal(local, static_cast<u32>(locals.size()), locals[local.index].slot, locals[local.index].type)) {
        fail("invalid local handle");
        return;
    }
    if (!popType(local.type)) {
        return;
    }
    u8 ti = typeIndex(local.type);
    localInsn(static_cast<u8>(Op_istore_0 + 4 * ti), static_cast<u8>(Op_istore + ti), local.slot);
}

void CodeBuilder::iinc(Local local, i32 delta) {
    if (!begin("iinc")) {
        return;
    }
    if (!local.valid() || local.index >= locals.size() || local.type != JType::Int) {
        fail("iinc needs an int local");
        return;
    }
    if (local.slot <= 255 && delta >= -128 && delta <= 127) {
        emit1(Op_iinc);
        emit1(local.slot);
        emit1(static_cast<u32>(delta));
    } else if (delta >= -32768 && delta <= 32767) {
        emit1(Op_wide);
        emit1(Op_iinc);
        emit2(local.slot);
        emit2(static_cast<u32>(delta));
    } else {
        load(local);
        iconst(delta);
        op(Op::IAdd);
        store(local);
    }
}

// ========== Constants ==========

void CodeBuilder::ldcIndex(u16 index, StackEntry::Kind kind) {
    if (index == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    if (kind == StackEntry::Long || kind == StackEntry::Double) {
        emit1(Op_ldc2_w);
        emit2(index);
    } else if (index <= 255) {
        emit1(Op_ldc);
        emit1(index);
    } else {
        emit1(Op_ldc_w);
        emit2(index);
    }
    push(kind);
}

void CodeBuilder::iconst(i32 value) {
    if (!begin("iconst")) {
        return;
    }
    if (value >= -1 && value <= 5) {
        emit1(static_cast<u32>(Op_iconst_0 + value));
    } else if (value >= -128 && value <= 127) {
        emit1(Op_bipush);
        emit1(static_cast<u32>(value));
    } else if (value >= -32768 && value <= 32767) {
        emit1(Op_sipush);
        emit2(static_cast<u32>(value));
    } else {
        ldcIndex(cp.integer(value), StackEntry::Int);
        return;
    }
    push(StackEntry::Int);
}

void CodeBuilder::lconst(i64 value) {
    if (!begin("lconst")) {
        return;
    }
    if (value == 0 || value == 1) {
        emit1(static_cast<u32>(Op_lconst_0 + value));
        push(StackEntry::Long);
    } else if (value >= -32768 && value <= 32767) {
        // Two to four bytes. An ldc2_w takes three, and two pool indices as well.
        iconst(static_cast<i32>(value));
        op(Op::I2L);
    } else {
        ldcIndex(cp.longConst(value), StackEntry::Long);
    }
}

void CodeBuilder::fconst(float value) {
    if (!begin("fconst")) {
        return;
    }
    u32 bits = std::bit_cast<u32>(value);
    if (bits == std::bit_cast<u32>(0.0f) || bits == std::bit_cast<u32>(1.0f) || bits == std::bit_cast<u32>(2.0f)) {
        emit1(static_cast<u32>(Op_fconst_0 + static_cast<int>(value)));
        push(StackEntry::Float);
    } else {
        ldcIndex(cp.floatConst(value), StackEntry::Float);
    }
}

void CodeBuilder::dconst(double value) {
    if (!begin("dconst")) {
        return;
    }
    u64 bits = std::bit_cast<u64>(value);
    if (bits == std::bit_cast<u64>(0.0) || bits == std::bit_cast<u64>(1.0)) {
        emit1(static_cast<u32>(Op_dconst_0 + static_cast<int>(value)));
        push(StackEntry::Double);
    } else {
        ldcIndex(cp.doubleConst(value), StackEntry::Double);
    }
}

void CodeBuilder::aconstNull() {
    if (!begin("aconst_null")) {
        return;
    }
    emit1(Op_aconst_null);
    push(StackEntry::Ref);
}

void CodeBuilder::ldcString(std::string_view utf8) {
    if (begin("ldc")) {
        ldcIndex(cp.string(utf8), StackEntry::Ref);
    }
}

void CodeBuilder::ldcClass(std::string_view internal_name) {
    if (begin("ldc")) {
        ldcIndex(cp.classRef(internal_name), StackEntry::Ref);
    }
}

void CodeBuilder::ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view method_name,
                                  std::string_view desc, bool is_interface) {
    if (begin("ldc")) {
        ldcIndex(cp.methodHandle(kind, owner, method_name, desc, is_interface), StackEntry::Ref);
    }
}

void CodeBuilder::ldcMethodType(std::string_view desc) {
    if (begin("ldc")) {
        if (auto s = parseMethodDescriptor(desc); !s) {
            fail(s.error().message);
            return;
        }
        ldcIndex(cp.methodType(desc), StackEntry::Ref);
    }
}

// ========== Simple instructions ==========

void CodeBuilder::op(Op o) {
    const OpInfo &info = OpTable[static_cast<size_t>(o)];
    if (!begin(info.name)) {
        return;
    }
    auto kindOf = [](char c) {
        switch (c) {
        case 'I':
            return StackEntry::Int;
        case 'J':
            return StackEntry::Long;
        case 'F':
            return StackEntry::Float;
        case 'D':
            return StackEntry::Double;
        default:
            return StackEntry::Ref;
        }
    };
    std::string_view pops = info.pops;
    for (size_t i = pops.size(); i-- > 0;) {
        if (!popExpect(kindOf(pops[i]))) {
            return;
        }
    }
    emit1(info.opcode);
    for (char c : std::string_view(info.pushes)) {
        push(kindOf(c));
    }
}

void CodeBuilder::pop() {
    if (begin("pop") && popCategory(1)) {
        emit1(Op_pop);
    }
}

void CodeBuilder::pop2() {
    if (!begin("pop2")) {
        return;
    }
    if (!stack.empty() && (stack.back().kind == StackEntry::Long || stack.back().kind == StackEntry::Double)) {
        popCategory(2);
    } else if (!(popCategory(1) && popCategory(1))) {
        return;
    }
    emit1(Op_pop2);
}

void CodeBuilder::dup() {
    if (!begin("dup")) {
        return;
    }
    StackEntry e{};
    if (!popCategory(1, &e)) {
        return;
    }
    push(e.kind, e.uninit_id);
    push(e.kind, e.uninit_id);
    emit1(Op_dup);
}

void CodeBuilder::dup2() {
    if (!begin("dup2")) {
        return;
    }
    if (!stack.empty() && (stack.back().kind == StackEntry::Long || stack.back().kind == StackEntry::Double)) {
        StackEntry e = stack.back();
        push(e.kind, e.uninit_id);
    } else {
        StackEntry a{}, b{};
        if (!popCategory(1, &a) || !popCategory(1, &b)) {
            return;
        }
        push(b.kind, b.uninit_id);
        push(a.kind, a.uninit_id);
        push(b.kind, b.uninit_id);
        push(a.kind, a.uninit_id);
    }
    emit1(Op_dup2);
}

void CodeBuilder::dupX1() {
    if (!begin("dup_x1")) {
        return;
    }
    StackEntry v1{}, v2{};
    if (!popCategory(1, &v1) || !popCategory(1, &v2)) {
        return;
    }
    push(v1.kind, v1.uninit_id);
    push(v2.kind, v2.uninit_id);
    push(v1.kind, v1.uninit_id);
    emit1(Op_dup_x1);
}

void CodeBuilder::swap() {
    if (!begin("swap")) {
        return;
    }
    StackEntry a{}, b{};
    if (!popCategory(1, &a) || !popCategory(1, &b)) {
        return;
    }
    push(a.kind, a.uninit_id);
    push(b.kind, b.uninit_id);
    emit1(Op_swap);
}

// ========== Labels and control flow ==========

Label CodeBuilder::newLabel() {
    labels.push_back(LabelInfo{});
    return Label{static_cast<u32>(labels.size() - 1)};
}

bool CodeBuilder::checkLabel(Label label) {
    if (label.id >= labels.size()) {
        fail("invalid label");
        return false;
    }
    return true;
}

void CodeBuilder::referenceLabel(Label label) { labels[label.id].references++; }

void CodeBuilder::bind(Label label) {
    if (error_ || finished || !checkLabel(label)) {
        return;
    }
    current = "label";
    if (labels[label.id].bound) {
        fail("label L" + std::to_string(label.id) + " bound twice");
        return;
    }
    if (is_reachable && !stackEmptyFor("a label")) {
        return;
    }
    labels[label.id].bound = true;
    items.push_back(Item{ItemKind::Bind, 0, false, label.id, this_init ? 1u : 0u});
    // If control does not fall into the label, the code here counts as reachable only if a branch already emitted names
    // the label. If only a later, backward branch does, the next instruction adds a frame point at this offset, which
    // does no harm: `finish` writes one frame per offset.
    is_reachable = is_reachable || labels[label.id].references > 0;
}

void CodeBuilder::endBlock() {
    stack.clear();
    stack_slots = 0;
    is_reachable = false;
}

void CodeBuilder::branch(u8 opcode, Label target) {
    if (!checkLabel(target) || !stackEmptyFor("a branch")) {
        return;
    }
    referenceLabel(target);
    items.push_back(Item{ItemKind::Branch, opcode, false, target.id, this_init ? 1u : 0u});
}

void CodeBuilder::goTo(Label target) {
    if (!begin("goto")) {
        return;
    }
    branch(Op_goto, target);
    endBlock();
}

void CodeBuilder::ifZero(Cond cond, Label target) {
    if (begin("if<cond>") && popExpect(StackEntry::Int)) {
        branch(static_cast<u8>(Op_ifeq + static_cast<u8>(cond)), target);
    }
}

void CodeBuilder::ifICmp(Cond cond, Label target) {
    if (begin("if_icmp<cond>") && popExpect(StackEntry::Int) && popExpect(StackEntry::Int)) {
        branch(static_cast<u8>(Op_if_icmpeq + static_cast<u8>(cond)), target);
    }
}

void CodeBuilder::ifACmp(Cond cond, Label target) {
    if (!begin("if_acmp<cond>")) {
        return;
    }
    if (cond != Cond::Eq && cond != Cond::Ne) {
        fail("if_acmp supports only Eq and Ne");
        return;
    }
    if (popExpect(StackEntry::Ref) && popExpect(StackEntry::Ref)) {
        branch(cond == Cond::Eq ? Op_if_acmpeq : Op_if_acmpne, target);
    }
}

void CodeBuilder::ifNull(Label target) {
    if (begin("ifnull") && popExpect(StackEntry::Ref)) {
        branch(Op_ifnull, target);
    }
}

void CodeBuilder::ifNonNull(Label target) {
    if (begin("ifnonnull") && popExpect(StackEntry::Ref)) {
        branch(Op_ifnonnull, target);
    }
}

void CodeBuilder::tableSwitch(i32 low, const std::vector<Label> &targets, Label default_target) {
    if (!begin("tableswitch") || !popExpect(StackEntry::Int) || !stackEmptyFor("a tableswitch")) {
        return;
    }
    if (targets.empty()) {
        fail("tableswitch needs at least one target");
        return;
    }
    if (static_cast<i64>(low) + static_cast<i64>(targets.size()) - 1 > std::numeric_limits<i32>::max()) {
        fail("tableswitch key range exceeds int");
        return;
    }
    SwitchInfo s{true, low, {}, {}, default_target.id};
    if (!checkLabel(default_target)) {
        return;
    }
    for (Label l : targets) {
        if (!checkLabel(l)) {
            return;
        }
        s.labels.push_back(l.id);
    }
    for (u32 l : s.labels) {
        labels[l].references++;
    }
    labels[default_target.id].references++;
    switches.push_back(std::move(s));
    items.push_back(Item{ItemKind::Switch, Op_tableswitch, false, static_cast<u32>(switches.size() - 1), 0});
    endBlock();
}

void CodeBuilder::lookupSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target) {
    if (!begin("lookupswitch") || !popExpect(StackEntry::Int) || !stackEmptyFor("a lookupswitch")) {
        return;
    }
    std::sort(cases.begin(), cases.end(), [](const auto &x, const auto &y) { return x.first < y.first; });
    SwitchInfo s{false, 0, {}, {}, default_target.id};
    if (!checkLabel(default_target)) {
        return;
    }
    for (size_t i = 0; i < cases.size(); i++) {
        if (i > 0 && cases[i].first == cases[i - 1].first) {
            fail("lookupswitch has duplicate key " + std::to_string(cases[i].first));
            return;
        }
        if (!checkLabel(cases[i].second)) {
            return;
        }
        s.keys.push_back(cases[i].first);
        s.labels.push_back(cases[i].second.id);
    }
    for (u32 l : s.labels) {
        labels[l].references++;
    }
    labels[default_target.id].references++;
    switches.push_back(std::move(s));
    items.push_back(Item{ItemKind::Switch, Op_lookupswitch, false, static_cast<u32>(switches.size() - 1), 0});
    endBlock();
}

void CodeBuilder::intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target) {
    if (cases.empty()) {
        lookupSwitch(std::move(cases), default_target);
        return;
    }
    std::sort(cases.begin(), cases.end(), [](const auto &x, const auto &y) { return x.first < y.first; });
    for (size_t i = 1; i < cases.size(); i++) {
        if (cases[i].first == cases[i - 1].first) {
            lookupSwitch(std::move(cases), default_target); // Reports the repeated key.
            return;
        }
    }
    // javac's estimate: the size in 32-bit words plus three times the number of steps.
    i64 lo = cases.front().first;
    i64 hi = cases.back().first;
    i64 n = static_cast<i64>(cases.size());
    i64 table_space = 4 + (hi - lo + 1);
    i64 table_time = 3;
    i64 lookup_space = 3 + 2 * n;
    i64 lookup_time = n;
    if (table_space + 3 * table_time <= lookup_space + 3 * lookup_time) {
        std::vector<Label> targets(static_cast<size_t>(hi - lo + 1), default_target);
        for (auto &[key, label] : cases) {
            targets[static_cast<size_t>(key - lo)] = label;
        }
        tableSwitch(static_cast<i32>(lo), targets, default_target);
    } else {
        lookupSwitch(std::move(cases), default_target);
    }
}

void CodeBuilder::returnValue() {
    if (!begin("return")) {
        return;
    }
    if (sig.result.type == JType::Void) {
        if (is_ctor && !this_init) {
            fail("<init> returns before calling a super or this constructor");
            return;
        }
        emit1(Op_return);
    } else {
        if (!popType(sig.result.type)) {
            return;
        }
        emit1(static_cast<u32>(Op_ireturn + typeIndex(sig.result.type)));
    }
    endBlock();
}

void CodeBuilder::athrow() {
    if (begin("athrow") && popExpect(StackEntry::Ref)) {
        emit1(Op_athrow);
        endBlock();
    }
}

// ========== Fields and methods ==========

void CodeBuilder::fieldInsn(u8 opcode, std::string_view owner, std::string_view field, std::string_view desc) {
    auto t = parseFieldDescriptor(desc);
    if (!t) {
        fail(t.error().message);
        return;
    }
    JType type = t->type;
    switch (opcode) {
    case Op_getstatic:
        pushType(type);
        break;
    case Op_putstatic:
        if (!popType(type)) {
            return;
        }
        break;
    case Op_getfield:
        if (!popExpect(StackEntry::Ref)) {
            return;
        }
        pushType(type);
        break;
    default: // putfield. A constructor may set fields of its own class before it calls another constructor.
        if (!popType(type)) {
            return;
        }
        if (!stack.empty() && stack.back().kind == StackEntry::UninitThis && owner == cw.thisClass()) {
            stack.pop_back();
            stack_slots -= 1;
        } else if (!popExpect(StackEntry::Ref)) {
            return;
        }
        break;
    }
    u16 idx = cp.fieldRef(owner, field, desc);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(opcode);
    emit2(idx);
}

void CodeBuilder::getStatic(std::string_view owner, std::string_view field, std::string_view desc) {
    if (begin("getstatic")) {
        fieldInsn(Op_getstatic, owner, field, desc);
    }
}

void CodeBuilder::putStatic(std::string_view owner, std::string_view field, std::string_view desc) {
    if (begin("putstatic")) {
        fieldInsn(Op_putstatic, owner, field, desc);
    }
}

void CodeBuilder::getField(std::string_view owner, std::string_view field, std::string_view desc) {
    if (begin("getfield")) {
        fieldInsn(Op_getfield, owner, field, desc);
    }
}

void CodeBuilder::putField(std::string_view owner, std::string_view field, std::string_view desc) {
    if (begin("putfield")) {
        fieldInsn(Op_putfield, owner, field, desc);
    }
}

void CodeBuilder::invoke(u8 opcode, std::string_view owner, std::string_view method, std::string_view desc,
                         bool is_interface, bool has_receiver) {
    auto parsed = parseMethodDescriptor(desc);
    if (!parsed) {
        fail(parsed.error().message);
        return;
    }
    const MethodSig &callee = *parsed;
    for (size_t i = callee.params.size(); i-- > 0;) {
        if (!popType(callee.params[i].type)) {
            return;
        }
    }
    if (has_receiver) {
        bool is_init = opcode == Op_invokespecial && method == "<init>";
        if (is_init) {
            if (callee.result.type != JType::Void) {
                fail("<init> must return void");
                return;
            }
            if (stack.empty()) {
                fail("operand stack underflow: expected the object to initialise");
                return;
            }
            StackEntry recv = stack.back();
            stack.pop_back();
            stack_slots -= 1;
            if (recv.kind == StackEntry::Uninit) {
                for (StackEntry &e : stack) {
                    if (e.kind == StackEntry::Uninit && e.uninit_id == recv.uninit_id) {
                        e.kind = StackEntry::Ref;
                    }
                }
            } else if (recv.kind == StackEntry::UninitThis) {
                for (StackEntry &e : stack) {
                    if (e.kind == StackEntry::UninitThis) {
                        e.kind = StackEntry::Ref;
                    }
                }
                this_init = true;
            } else {
                fail(std::string("invokespecial <init> on a ") + kindName(recv.kind) +
                     ", not an uninitialised object");
                return;
            }
        } else if (!popExpect(StackEntry::Ref)) {
            return;
        }
    }
    u16 idx = is_interface ? cp.interfaceMethodRef(owner, method, desc) : cp.methodRef(owner, method, desc);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(opcode);
    emit2(idx);
    if (opcode == Op_invokeinterface) {
        emit1(1 + callee.param_slots);
        emit1(0);
    }
    pushType(callee.result.type);
}

void CodeBuilder::invokeStatic(std::string_view owner, std::string_view method, std::string_view desc,
                               bool is_interface) {
    if (begin("invokestatic")) {
        invoke(Op_invokestatic, owner, method, desc, is_interface, false);
    }
}

void CodeBuilder::invokeVirtual(std::string_view owner, std::string_view method, std::string_view desc) {
    if (begin("invokevirtual")) {
        invoke(Op_invokevirtual, owner, method, desc, false, true);
    }
}

void CodeBuilder::invokeSpecial(std::string_view owner, std::string_view method, std::string_view desc,
                                bool is_interface) {
    if (begin("invokespecial")) {
        invoke(Op_invokespecial, owner, method, desc, is_interface, true);
    }
}

void CodeBuilder::invokeInterface(std::string_view owner, std::string_view method, std::string_view desc) {
    if (begin("invokeinterface")) {
        invoke(Op_invokeinterface, owner, method, desc, true, true);
    }
}

// ========== Objects and arrays ==========

void CodeBuilder::newObject(std::string_view internal_name) {
    if (!begin("new")) {
        return;
    }
    u16 idx = cp.classRef(internal_name);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(Op_new);
    emit2(idx);
    push(StackEntry::Uninit, next_uninit++);
}

void CodeBuilder::checkcast(std::string_view cls) {
    if (!begin("checkcast") || !popExpect(StackEntry::Ref)) {
        return;
    }
    u16 idx = cp.classRef(cls);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(Op_checkcast);
    emit2(idx);
    push(StackEntry::Ref);
}

void CodeBuilder::instanceOf(std::string_view cls) {
    if (!begin("instanceof") || !popExpect(StackEntry::Ref)) {
        return;
    }
    u16 idx = cp.classRef(cls);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(Op_instanceof);
    emit2(idx);
    push(StackEntry::Int);
}

void CodeBuilder::anewarray(std::string_view element_class) {
    if (!begin("anewarray") || !popExpect(StackEntry::Int)) {
        return;
    }
    u16 idx = cp.classRef(element_class);
    if (idx == 0) {
        fail(cp.error() ? cp.error()->message : "constant pool error");
        return;
    }
    emit1(Op_anewarray);
    emit2(idx);
    push(StackEntry::Ref);
}

void CodeBuilder::newArray(ArrayElem element) {
    if (!begin("newarray") || !popExpect(StackEntry::Int)) {
        return;
    }
    emit1(Op_newarray);
    emit1(static_cast<u32>(element));
    push(StackEntry::Ref);
}

// ========== Layout ==========

u16 CodeBuilder::frameClassIndex(const std::string &ref_class) { return cp.classRef(ref_class); }

void CodeBuilder::writeFrameLocals(std::vector<u8> &out, bool receiver_init) {
    put2(out, static_cast<u32>(locals.size()));
    for (size_t i = 0; i < locals.size(); i++) {
        const LocalInfo &l = locals[i];
        if (i == 0 && has_this && !receiver_init) {
            put1(out, 6); // UninitializedThis.
            continue;
        }
        switch (l.type) {
        case JType::Int:
            put1(out, 1);
            break;
        case JType::Float:
            put1(out, 2);
            break;
        case JType::Double:
            put1(out, 3);
            break;
        case JType::Long:
            put1(out, 4);
            break;
        default:
            put1(out, 7); // Object_variable_info.
            put2(out, frameClassIndex(l.ref_class));
            break;
        }
    }
}

Result<MethodInfo> CodeBuilder::finish() {
    if (finished) {
        return Error{"method " + methodLabel() + ": finish() called twice"};
    }
    current = "";
    insn_count = 0;
    if (!error_ && is_reachable) {
        fail("control falls off the end of the method (missing return, goto or athrow)");
    }
    for (size_t i = 0; i < labels.size() && !error_; i++) {
        if (labels[i].references > 0 && !labels[i].bound) {
            fail("label L" + std::to_string(i) + " is a branch target but is never bound");
        }
    }
    finished = true;
    if (error_) {
        return *error_;
    }

    std::vector<u8> prologue;
    u32 prologue_stack = 0;
    for (const LocalInfo &l : locals) {
        if (l.is_param) {
            continue;
        }
        u8 ti = typeIndex(l.type);
        static const u8 zero_op[] = {Op_iconst_0, Op_lconst_0, Op_fconst_0, Op_dconst_0, Op_aconst_null};
        prologue.push_back(zero_op[ti]);
        u8 short_base = static_cast<u8>(Op_istore_0 + 4 * ti);
        u8 normal = static_cast<u8>(Op_istore + ti);
        if (l.slot <= 3) {
            prologue.push_back(static_cast<u8>(short_base + l.slot));
        } else if (l.slot <= 255) {
            prologue.push_back(normal);
            prologue.push_back(static_cast<u8>(l.slot));
        } else {
            prologue.push_back(Op_wide);
            prologue.push_back(normal);
            put2(prologue, l.slot);
        }
        prologue_stack = std::max(prologue_stack, slotWidth(l.type));
    }

    std::vector<u32> offset(items.size() + 1, 0);
    std::vector<u32> label_offset(labels.size(), 0);
    std::map<u32, bool> frames; // From offset to whether the receiver is initialised.
    u32 lead_nop = 0;
    u32 code_length = 0;
    // The loop ends because a branch that has the long form keeps it, even if it would fit the short one again.
    while (true) {
        u32 pos = static_cast<u32>(prologue.size()) + lead_nop;
        for (size_t i = 0; i < items.size(); i++) {
            Item &it = items[i];
            offset[i] = pos;
            switch (it.kind) {
            case ItemKind::Fixed:
                pos += it.b;
                break;
            case ItemKind::Branch:
                pos += !it.flag ? 3 : (it.opcode == Op_goto ? 5 : 8);
                break;
            case ItemKind::Switch: {
                const SwitchInfo &s = switches[it.a];
                u32 pad = (4 - ((pos + 1) % 4)) % 4;
                u32 n = static_cast<u32>(s.labels.size());
                pos += 1 + pad + (s.table ? 12 + 4 * n : 8 + 8 * n);
                break;
            }
            case ItemKind::Bind:
                label_offset[it.a] = pos;
                break;
            case ItemKind::FramePoint:
                break;
            }
            if (pos > 4 * MaxCodeLength) {
                break; // Far over the limit, which is reported below. Stopping here keeps `pos` from overflowing.
            }
        }
        code_length = pos;
        offset[items.size()] = pos;
        if (code_length > MaxCodeLength) {
            break;
        }
        bool changed = false;
        for (size_t i = 0; i < items.size(); i++) {
            Item &it = items[i];
            if (it.kind == ItemKind::Branch && !it.flag) {
                i64 delta = static_cast<i64>(label_offset[it.a]) - static_cast<i64>(offset[i]);
                if (delta < -32768 || delta > 32767) {
                    it.flag = true;
                    changed = true;
                }
            }
        }
        if (changed) {
            continue;
        }
        frames.clear();
        for (size_t i = 0; i < items.size(); i++) {
            const Item &it = items[i];
            if (it.kind == ItemKind::Bind && labels[it.a].references > 0) {
                frames.emplace(offset[i], it.b != 0);
            } else if (it.kind == ItemKind::FramePoint) {
                frames.emplace(offset[i], it.b != 0);
            } else if (it.kind == ItemKind::Branch && it.flag && it.opcode != Op_goto) {
                frames.emplace(offset[i] + 8, it.b != 0);
            }
        }
        // The JVM derives the frame at offset 0 from the descriptor. A nop at the start keeps any written frame away
        // from that offset.
        if (!frames.empty() && frames.begin()->first == 0 && lead_nop == 0) {
            lead_nop = 1;
            continue;
        }
        break;
    }
    if (code_length > MaxCodeLength) {
        std::string size = code_length > 4 * MaxCodeLength ? "more than " + std::to_string(4 * MaxCodeLength)
                                                           : std::to_string(code_length);
        return Error{"method " + methodLabel() + ": code is " + size + " bytes; the JVM limit is " +
                     std::to_string(MaxCodeLength) + " (split the method)"};
    }
    if (!frames.empty() && frames.rbegin()->first >= code_length) {
        return Error{"method " + methodLabel() + ": a branch targets the end of the code (no instruction there)"};
    }

    std::vector<u8> code;
    code.reserve(code_length);
    code.insert(code.end(), prologue.begin(), prologue.end());
    if (lead_nop) {
        code.push_back(Op_nop);
    }
    for (size_t i = 0; i < items.size(); i++) {
        const Item &it = items[i];
        u32 here = offset[i];
        switch (it.kind) {
        case ItemKind::Fixed:
            code.insert(code.end(), fixed.begin() + it.a, fixed.begin() + it.a + it.b);
            break;
        case ItemKind::Branch: {
            i64 delta = static_cast<i64>(label_offset[it.a]) - static_cast<i64>(here);
            if (!it.flag) {
                put1(code, it.opcode);
                put2(code, static_cast<u32>(static_cast<i32>(delta)));
            } else if (it.opcode == Op_goto) {
                put1(code, Op_goto_w);
                put4(code, static_cast<u32>(static_cast<i32>(delta)));
            } else {
                // The branch (3 bytes) skips the goto_w (5 bytes), whose own offset counts from its start.
                put1(code, invertBranch(it.opcode));
                put2(code, 8);
                put1(code, Op_goto_w);
                put4(code, static_cast<u32>(static_cast<i32>(delta - 3)));
            }
            break;
        }
        case ItemKind::Switch: {
            const SwitchInfo &s = switches[it.a];
            put1(code, it.opcode);
            while (code.size() % 4 != 0) {
                put1(code, 0);
            }
            auto rel = [&](u32 label) { return static_cast<u32>(static_cast<i32>(label_offset[label] - here)); };
            put4(code, rel(s.default_label));
            if (s.table) {
                put4(code, static_cast<u32>(s.low));
                put4(code, static_cast<u32>(s.low + static_cast<i32>(s.labels.size()) - 1));
                for (u32 l : s.labels) {
                    put4(code, rel(l));
                }
            } else {
                put4(code, static_cast<u32>(s.keys.size()));
                for (size_t k = 0; k < s.keys.size(); k++) {
                    put4(code, static_cast<u32>(s.keys[k]));
                    put4(code, rel(s.labels[k]));
                }
            }
            break;
        }
        case ItemKind::Bind:
        case ItemKind::FramePoint:
            break;
        }
    }
    if (code.size() != code_length) {
        return Error{"method " + methodLabel() + ": internal error: laid out " + std::to_string(code_length) +
                     " bytes, emitted " + std::to_string(code.size())};
    }

    // A frame gives its distance from the frame before it, less one, except that the first gives its offset.
    std::vector<u8> smt;
    u32 frame_count = 0;
    i64 previous = -1;
    std::optional<bool> previous_init;
    for (const auto &[at, receiver_init] : frames) {
        u32 delta = previous < 0 ? at : static_cast<u32>(at - previous - 1);
        bool same = frame_encoding == FrameEncoding::Compact && previous_init && *previous_init == receiver_init;
        if (same && delta <= 63) {
            put1(smt, delta); // same_frame.
        } else if (same) {
            put1(smt, 251); // same_frame_extended.
            put2(smt, delta);
        } else {
            put1(smt, 255); // full_frame.
            put2(smt, delta);
            writeFrameLocals(smt, receiver_init);
            put2(smt, 0); // Empty stack.
        }
        previous = at;
        previous_init = receiver_init;
        frame_count++;
    }

    u16 code_name = cp.utf8("Code");
    u16 smt_name = frame_count ? cp.utf8("StackMapTable") : 0;
    if (cp.hasError()) {
        return Error{"method " + methodLabel() + ": " + cp.error()->message};
    }
    if (frame_count > 65535) {
        return Error{"method " + methodLabel() + ": more than 65535 stack-map frames"};
    }

    u32 max_stack_total = std::max(max_stack, prologue_stack);
    std::vector<u8> attr;
    put2(attr, code_name);
    u32 smt_length = frame_count ? 2 + static_cast<u32>(smt.size()) : 0;
    u32 attr_length = 2 + 2 + 4 + code_length + 2 + 2 + (frame_count ? 6 + smt_length : 0);
    put4(attr, attr_length);
    put2(attr, max_stack_total);
    put2(attr, next_slot);
    put4(attr, code_length);
    attr.insert(attr.end(), code.begin(), code.end());
    put2(attr, 0); // exception_table_length.
    if (frame_count) {
        put2(attr, 1);
        put2(attr, smt_name);
        put4(attr, smt_length);
        put2(attr, frame_count);
        attr.insert(attr.end(), smt.begin(), smt.end());
    } else {
        put2(attr, 0);
    }
    if (max_stack_total > 65535) {
        return Error{"method " + methodLabel() + ": max_stack exceeds 65535"};
    }

    MethodInfo m;
    m.access = access;
    m.name = name;
    m.descriptor = descriptor;
    m.attributes_count = 1;
    m.attributes = std::move(attr);
    m.code_length = code_length;
    return m;
}

} // namespace eco::jvm
