//===- JvmSsaBuilder.cpp - the eco -> jvm conversion's SSA builders ---------===//
//
// The work is divided between two classes. `OpRecorder` turns instruction calls
// into ops, with operands from a stack of SSA values, and keeps track of the
// current block. `SsaMethodBuilder` derives from it and turns locals into SSA
// values.
//
// Locals are converted while the instructions arrive. In each block, a store
// defines the local. A load looks for the definition that reaches it. While a
// block is known to have only one predecessor, the search goes on in that
// predecessor. The predecessors of a label's block are not known until all
// branches have been recorded, so a local that is read there before it is stored
// becomes an argument of the block, called a phi. `finish` knows all
// predecessors and gives each phi one value from each of them. It then removes
// the phis that turn out not to be needed.
//
// Of the ops used here only `jvm.goto` can pass block arguments. A conditional
// branch or a switch therefore does not name a label's block directly. It names a
// *trampoline*, a block of its own that holds only a `jvm.goto` to the label.
// `finish` removes the trampolines that pass nothing.
//
//===----------------------------------------------------------------------===//

#include "JvmSsaBuilder.h"

#include "dialect/JvmDialect.h"
#include "dialect/JvmEmitter.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace eco::jvm {

namespace {

// ========== Recording jvm ops ==========

namespace ir = eco::jvm::ir;
using mlir::Block;
using mlir::Type;
using mlir::Value;

/// Returns the same characters as an LLVM string reference, valid as long as those of `s` are.
llvm::StringRef sr(std::string_view s) { return llvm::StringRef(s.data(), s.size()); }

/// Returns the registered op for each `Op`, keyed by its number, as the `SimpleInsn` interface of the ops gives it.
///
/// The table is kept per thread for the context last asked for. The reference is valid until the thread ends, but the
/// contents change when the thread asks for another context. Contexts are told apart by address, so a new context at
/// the address of a destroyed one would get the old table, whose names refer to the destroyed context. `ctx` must not
/// be null.
const std::unordered_map<unsigned, mlir::RegisteredOperationName> &simpleOps(mlir::MLIRContext *ctx) {
    static thread_local mlir::MLIRContext *cached_ctx = nullptr;
    static thread_local std::unordered_map<unsigned, mlir::RegisteredOperationName> map;
    if (cached_ctx != ctx) {
        map.clear();
        for (mlir::RegisteredOperationName name : ctx->getRegisteredOperations()) {
            if (auto *iface = name.getInterface<ir::SimpleInsn>()) {
                map.emplace(static_cast<unsigned>(iface->cbOp()), name);
            }
        }
        cached_ctx = ctx;
    }
    return map;
}

/// The part of a class builder that a method builder needs: a taker of finished methods.
struct MethodReceiver {
    virtual ~MethodReceiver() = default;
    /// Takes ownership of a finished method op, which is in no class yet.
    virtual void finished(ir::MethodOp m) = 0;
};

/// The part of a method builder that does not depend on the values of locals: it declares locals, records
/// instructions as ops and follows the flow of control.
///
/// Its functions have the contracts of `MethodBuilder`. A derived class supplies loads, stores, `dup` and `finish`,
/// and decides through the protected virtual functions how control enters the block of a label.
///
/// The recorder owns the method op, and the blocks of labels not yet bound, until `finish` hands the op over. Its
/// destructor erases them if that has not happened.
class OpRecorder : public MethodBuilder {
public:
    /// Starts the method `name` of the class `class_name`. `owner` is kept and must last until `finish`; `ctx` must
    /// not be null. A malformed descriptor is recorded as an error.
    OpRecorder(MethodReceiver &owner, mlir::MLIRContext *ctx, llvm::StringRef class_name, u16 access,
                    std::string_view name, std::string_view descriptor);
    ~OpRecorder() override;

    void mark(const char *attr) override {
        marker.attr = attr ? mlir::StringAttr::get(ctx, attr) : mlir::StringAttr();
    }

    Local self() const override {
        if (!has_this || local_infos.empty()) {
            return Local{};
        }
        return Local{0, local_infos[0].first, local_infos[0].second};
    }
    Local param(size_t i) const override {
        size_t idx = i + (has_this ? 1 : 0);
        if (i >= param_count || idx >= local_infos.size()) {
            return Local{};
        }
        return Local{static_cast<u32>(idx), local_infos[idx].first, local_infos[idx].second};
    }
    Local newLocal(JType type, std::string_view ref_class) override {
        if (err || done) {
            return Local{};
        }
        if (type == JType::Void) {
            fail("a local cannot have type void");
            return Local{};
        }
        Type t = typeOf(type, type == JType::Ref ? (ref_class.empty() ? "java/lang/Object" : ref_class) : "");
        if (!t) {
            fail("bad local class '" + std::string(ref_class) + "'");
            return Local{};
        }
        u32 index = static_cast<u32>(local_types.size());
        local_types.push_back(t);
        local_infos.emplace_back(static_cast<u16>(next_slot), type);
        Local l{index, static_cast<u16>(next_slot), type};
        next_slot += slotWidth(type);
        return l;
    }
    Label newLabel() override {
        labels.push_back(LabelState{new Block(), false, 0});
        return Label{static_cast<u32>(labels.size() - 1)};
    }
    void bind(Label label) override {
        if (err || done || !checkLabel(label)) {
            return;
        }
        LabelState &l = labels[label.id];
        if (l.bound) {
            fail("label L" + std::to_string(label.id) + " bound twice");
            return;
        }
        if (cur) {
            if (is_reachable && !stack.empty()) {
                fail("the operand stack is not empty at a label");
                return;
            }
            at(cur);
            fallInto(l.block);
        }
        body().push_back(l.block);
        cur = l.block;
        l.bound = true;
        is_reachable = is_reachable || l.refs > 0;
    }
    bool reachable() const override { return is_reachable; }

    void iconst(i32 value) override {
        if (begin()) {
            push(ir::IConstOp::create(b, loc, b.getI32Type(), b.getI32IntegerAttr(value)));
        }
    }
    void lconst(i64 value) override {
        if (begin()) {
            push(ir::LConstOp::create(b, loc, b.getI64Type(), b.getI64IntegerAttr(value)));
        }
    }
    void dconst(double value) override {
        if (begin()) {
            push(ir::DConstOp::create(b, loc, b.getF64Type(), b.getF64FloatAttr(value)));
        }
    }
    void aconstNull() override {
        if (begin()) {
            push(ir::AConstNullOp::create(b, loc, ir::RefType::get(ctx, "java/lang/Object")));
        }
    }
    void ldcString(std::string_view utf8) override {
        if (begin()) {
            push(ir::LdcStringOp::create(b, loc, ir::RefType::get(ctx, "java/lang/String"), b.getStringAttr(sr(utf8))));
        }
    }
    void ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view name, std::string_view descriptor,
                         bool is_interface) override {
        if (begin()) {
            push(ir::LdcMethodHandleOp::create(b, loc, ir::RefType::get(ctx, "java/lang/invoke/MethodHandle"),
                                               static_cast<ir::RefKind>(static_cast<int>(kind)), member(owner, name),
                                               sr(descriptor), is_interface));
        }
    }
    void op(Op o) override {
        if (!begin()) {
            return;
        }
        const auto &ops = simpleOps(ctx);
        auto it = ops.find(static_cast<unsigned>(o));
        if (it == ops.end()) {
            fail("no jvm op for CodeBuilder Op #" + std::to_string(static_cast<unsigned>(o)));
            return;
        }
        llvm::StringRef sig = it->second.getInterface<ir::SimpleInsn>()->signature();
        auto [ins, outs] = sig.split('>');
        size_t n_in = 0;
        for (size_t i = 0; i < ins.size(); ++i, ++n_in) {
            if (ins[i] == '[') {
                ++i;
            }
        }
        auto args = pop(n_in);
        if (args.size() != n_in) {
            return;
        }
        llvm::SmallVector<Type, 1> results;
        for (char c : outs) {
            switch (c) {
            case 'I':
                results.push_back(b.getI32Type());
                break;
            case 'J':
                results.push_back(b.getI64Type());
                break;
            case 'F':
                results.push_back(b.getF32Type());
                break;
            case 'D':
                results.push_back(b.getF64Type());
                break;
            default: {
                // `A`, which only aaload gives: the element type of the array.
                auto a = mlir::dyn_cast<ir::ArrayType>(args[0].getType());
                if (!a) {
                    fail("aaload of a value that is not an array");
                    return;
                }
                results.push_back(a.getElementType());
            }
            }
        }
        mlir::OperationState st(loc, it->second);
        st.addOperands(args);
        st.addTypes(results);
        mlir::Operation *created = b.create(st);
        for (Value r : created->getResults()) {
            push(r);
        }
    }
    void goTo(Label target) override {
        if (!begin() || !checkLabel(target) || !emptyFor("a branch")) {
            return;
        }
        labels[target.id].refs++;
        ir::GotoOp::create(b, loc, mlir::ValueRange{}, labels[target.id].block);
        endBlock();
    }
    void ifZero(Cond cond, Label target) override {
        condBranch(1, target, [&](llvm::ArrayRef<Value> v, Block *t, Block *n) {
            ir::IfOp::create(b, loc, toCond(cond), v[0], t, n);
        });
    }
    void ifICmp(Cond cond, Label target) override {
        condBranch(2, target, [&](llvm::ArrayRef<Value> v, Block *t, Block *n) {
            ir::IfICmpOp::create(b, loc, toCond(cond), v[0], v[1], t, n);
        });
    }
    void ifACmp(Cond cond, Label target) override {
        condBranch(2, target, [&](llvm::ArrayRef<Value> v, Block *t, Block *n) {
            ir::IfACmpOp::create(b, loc, toCond(cond), v[0], v[1], t, n);
        });
    }
    void ifNull(Label target) override {
        condBranch(1, target, [&](llvm::ArrayRef<Value> v, Block *t, Block *n) { ir::IfNullOp::create(b, loc, v[0], t, n); });
    }
    void ifNonNull(Label target) override {
        condBranch(1, target,
                   [&](llvm::ArrayRef<Value> v, Block *t, Block *n) { ir::IfNonNullOp::create(b, loc, v[0], t, n); });
    }
    // Uses the same estimate of size and speed as `CodeBuilder::intSwitch`, and so chooses the same kind of switch.
    void intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target) override {
        if (!begin()) {
            return;
        }
        std::sort(cases.begin(), cases.end(), [](const auto &x, const auto &y) { return x.first < y.first; });
        for (size_t i = 1; i < cases.size(); i++) {
            if (cases[i].first == cases[i - 1].first) {
                fail("lookupswitch has duplicate key " + std::to_string(cases[i].first));
                return;
            }
        }
        if (!checkLabel(default_target)) {
            return;
        }
        for (auto &c : cases) {
            if (!checkLabel(c.second)) {
                return;
            }
        }
        auto key = pop(1);
        if (key.empty() || !emptyFor("a switch")) {
            return;
        }
        beginTargets();
        Block *dflt = takenBlock(default_target.id);
        labels[default_target.id].refs++;
        bool table = false;
        i64 lo = 0, hi = 0;
        if (!cases.empty()) {
            lo = cases.front().first;
            hi = cases.back().first;
            i64 n = static_cast<i64>(cases.size());
            i64 table_space = 4 + (hi - lo + 1);
            i64 table_time = 3;
            i64 lookup_space = 3 + 2 * n;
            i64 lookup_time = n;
            table = table_space + 3 * table_time <= lookup_space + 3 * lookup_time;
        }
        if (table) {
            std::vector<Block *> targets(static_cast<size_t>(hi - lo + 1), dflt);
            for (auto &[k, l] : cases) {
                targets[static_cast<size_t>(k - lo)] = takenBlock(l.id);
                labels[l.id].refs++;
            }
            ir::TableSwitchOp::create(b, loc, key[0], b.getI32IntegerAttr(static_cast<i32>(lo)), dflt, targets);
        } else {
            std::vector<i32> keys;
            std::vector<Block *> targets;
            for (auto &[k, l] : cases) {
                keys.push_back(k);
                targets.push_back(takenBlock(l.id));
                labels[l.id].refs++;
            }
            ir::LookupSwitchOp::create(b, loc, key[0], b.getDenseI32ArrayAttr(keys), dflt, targets);
        }
        endBlock();
    }
    void returnValue() override {
        if (!begin()) {
            return;
        }
        Value v;
        if (result_type) {
            auto p = pop(1);
            if (p.empty()) {
                return;
            }
            v = p[0];
        }
        ir::ReturnOp::create(b, loc, v);
        endBlock();
    }
    void athrow() override {
        if (!begin()) {
            return;
        }
        auto v = pop(1);
        if (!v.empty()) {
            ir::AThrowOp::create(b, loc, v[0]);
            endBlock();
        }
    }
    void getStatic(std::string_view o, std::string_view n, std::string_view d) override {
        if (!begin()) {
            return;
        }
        Type t = fieldType(d);
        if (t) {
            push(ir::GetStaticOp::create(b, loc, t, member(o, n), sr(d)));
        }
    }
    void putStatic(std::string_view o, std::string_view n, std::string_view d) override {
        if (!begin()) {
            return;
        }
        auto v = pop(1);
        if (!v.empty()) {
            ir::PutStaticOp::create(b, loc, v[0], member(o, n), sr(d));
        }
    }
    void getField(std::string_view o, std::string_view n, std::string_view d) override {
        if (!begin()) {
            return;
        }
        Type t = fieldType(d);
        auto v = pop(1);
        if (t && !v.empty()) {
            push(ir::GetFieldOp::create(b, loc, t, v[0], member(o, n), sr(d)));
        }
    }
    void invokeStatic(std::string_view o, std::string_view n, std::string_view d, bool itf) override {
        invoke(o, n, d, false, [&](Type r, llvm::ArrayRef<Value> args) {
            return ir::InvokeStaticOp::create(b, loc, r, member(o, n), sr(d), args, itf).getOperation();
        });
    }
    void invokeVirtual(std::string_view o, std::string_view n, std::string_view d) override {
        invoke(o, n, d, true, [&](Type r, llvm::ArrayRef<Value> args) {
            return ir::InvokeVirtualOp::create(b, loc, r, member(o, n), sr(d), args).getOperation();
        });
    }
    void invokeInterface(std::string_view o, std::string_view n, std::string_view d) override {
        invoke(o, n, d, true, [&](Type r, llvm::ArrayRef<Value> args) {
            return ir::InvokeInterfaceOp::create(b, loc, r, member(o, n), sr(d), args).getOperation();
        });
    }
    void invokeSpecial(std::string_view o, std::string_view n, std::string_view d) override {
        invoke(o, n, d, true, [&](Type r, llvm::ArrayRef<Value> args) {
            return ir::InvokeSpecialOp::create(b, loc, r, member(o, n), sr(d), args, false).getOperation();
        });
    }
    void putField(std::string_view o, std::string_view n, std::string_view d) override {
        if (!begin()) {
            return;
        }
        auto v = pop(2);
        if (v.size() == 2) {
            ir::PutFieldOp::create(b, loc, v[0], v[1], member(o, n), sr(d));
        }
    }
    void newInit(std::string_view c, std::string_view d) override {
        if (!begin()) {
            return;
        }
        auto m = ir::parseMethodTypes(ctx, sr(d));
        if (!m) {
            fail("malformed constructor descriptor '" + std::string(d) + "'");
            return;
        }
        auto args = pop(m->params.size());
        if (args.size() != m->params.size()) {
            return;
        }
        auto u = ir::NewOp::create(b, loc, ir::UninitType::get(ctx, sr(c)));
        push(ir::InvokeSpecialInitOp::create(b, loc, ir::RefType::get(ctx, sr(c)), Value(), u, args,
                                             member(c, "<init>"), sr(d))
                 .getOperation());
    }
    void superInit(std::string_view o, std::string_view d) override {
        if (!begin()) {
            return;
        }
        auto m = ir::parseMethodTypes(ctx, sr(d));
        if (!m) {
            fail("malformed constructor descriptor '" + std::string(d) + "'");
            return;
        }
        auto v = pop(m->params.size() + 1);
        if (v.size() != m->params.size() + 1) {
            return;
        }
        auto u = mlir::dyn_cast<ir::UninitType>(v[0].getType());
        if (!u) {
            fail("superInit: the receiver is not uninitialised");
            return;
        }
        push(ir::InvokeSpecialInitOp::create(b, loc, ir::RefType::get(ctx, u.getClassName()), Value(), v[0],
                                             llvm::ArrayRef<Value>(v).drop_front(), member(o, "<init>"), sr(d))
                 .getOperation());
    }
    void checkcast(std::string_view c) override {
        if (!begin()) {
            return;
        }
        Type t = classType(c);
        auto v = pop(1);
        if (t && !v.empty()) {
            push(ir::CheckCastOp::create(b, loc, t, v[0]));
        }
    }
    void instanceOf(std::string_view c) override {
        if (!begin()) {
            return;
        }
        Type t = classType(c);
        auto v = pop(1);
        if (t && !v.empty()) {
            push(ir::InstanceOfOp::create(b, loc, b.getI32Type(), v[0], t));
        }
    }
    void anewarray(std::string_view c) override {
        if (!begin()) {
            return;
        }
        Type e = classType(c);
        auto v = pop(1);
        if (e && !v.empty()) {
            push(ir::ANewArrayOp::create(b, loc, ir::ArrayType::get(ctx, e), v[0]));
        }
    }
    void newArray(ArrayElem e) override {
        if (!begin()) {
            return;
        }
        Type t;
        switch (e) {
        case ArrayElem::Boolean:
            t = b.getI1Type();
            break;
        case ArrayElem::Char:
            t = mlir::IntegerType::get(ctx, 16, mlir::IntegerType::Unsigned);
            break;
        case ArrayElem::Float:
            t = b.getF32Type();
            break;
        case ArrayElem::Double:
            t = b.getF64Type();
            break;
        case ArrayElem::Byte:
            t = b.getIntegerType(8);
            break;
        case ArrayElem::Short:
            t = b.getIntegerType(16);
            break;
        case ArrayElem::Int:
            t = b.getI32Type();
            break;
        case ArrayElem::Long:
            t = b.getI64Type();
            break;
        }
        auto v = pop(1);
        if (!v.empty()) {
            push(ir::NewArrayOp::create(b, loc, ir::ArrayType::get(ctx, t), v[0]));
        }
    }
    bool hasError() const override { return err.has_value(); }
    const std::optional<Error> &error() const override { return err; }
protected:
    /// Ends the current block with a transfer to `t`, the block of a label that is being bound. The insertion point
    /// is at the end of the current block.
    virtual void fallInto(Block *t) = 0;
    /// Returns the block that a branch or switch must name as its successor in order to reach label `id`. The label
    /// must exist.
    virtual Block *takenBlock(u32 id) = 0;
    /// Called at the start of each conditional branch or switch, before its calls of `takenBlock`.
    virtual void beginTargets() = 0;

    /// A listener that sets the attribute chosen with `mark` on the ops inserted through `b`.
    struct Marker : mlir::OpBuilder::Listener {
        mlir::StringAttr attr; ///< The name of the attribute, or null for none.
        void notifyOperationInserted(mlir::Operation *op, mlir::OpBuilder::InsertPoint) override {
            if (attr) {
                op->setAttr(attr, mlir::UnitAttr::get(op->getContext()));
            }
        }
    };

    /// What the recorder knows of one label.
    struct LabelState {
        Block *block; ///< The block that starts at the label. In no region until the label is bound.
        bool bound;
        u32 refs; ///< How many times branches and switches name it.
    };

    /// Returns the body of the method, valid as long as the method op.
    mlir::Region &body() { return method.getBody(); }

    /// Makes `b` insert at the end of `blk`.
    void at(Block *blk) { b.setInsertionPointToEnd(blk); }

    /// Records an error, unless one has been recorded already. The method is put in front of `message`.
    void fail(std::string message) {
        if (!err) {
            err = Error{"method " + label_text + ": " + message};
        }
    }

    /// Starts an instruction, and returns false if it must not be recorded because of an earlier error or `finish`.
    /// Otherwise there is a current block afterwards, and `b` inserts at its end. If control cannot reach the
    /// position, the block may be a new one without predecessors.
    bool begin() {
        if (err || done) {
            return false;
        }
        if (!cur) {
            cur = new Block();
            body().push_back(cur);
        }
        is_reachable = true;
        at(cur);
        return true;
    }

    /// Records that control does not continue past the op just made, and empties the stack.
    void endBlock() {
        stack.clear();
        cur = nullptr;
        is_reachable = false;
    }

    /// Returns whether this builder has a label with that number, recording an error if not.
    bool checkLabel(Label l) {
        if (l.id >= labels.size()) {
            fail("invalid label");
            return false;
        }
        return true;
    }

    /// Returns whether `l` matches a local of this builder in position, slot and type, recording an error if not.
    bool checkLocal(Local l) {
        if (!l.valid() || l.index >= local_types.size() || local_infos[l.index].first != l.slot ||
            local_infos[l.index].second != l.type) {
            fail("invalid local handle");
            return false;
        }
        return true;
    }

    /// Returns whether the stack is empty, recording an error if not. `what` completes "not empty at" in the message,
    /// such as "a branch".
    bool emptyFor(const char *what) {
        if (!stack.empty()) {
            fail(std::string("the operand stack is not empty at ") + what);
            return false;
        }
        return true;
    }

    /// Pushes `v`.
    void push(Value v) { stack.push_back(v); }
    /// Pushes the first result of `o`, which must have one.
    void push(mlir::Operation *o) { stack.push_back(o->getResult(0)); }
    /// Pushes the first result of an op given by its op class, which must have one.
    template <typename OpT, typename = decltype(std::declval<OpT>().getOperation())>
    void push(OpT o) { stack.push_back(o->getResult(0)); }

    /// Pops `n` values and returns them, the top one last. If there are fewer, records an error, pops nothing and
    /// returns an empty vector.
    std::vector<Value> pop(size_t n) {
        if (stack.size() < n) {
            fail("operand stack underflow");
            return {};
        }
        std::vector<Value> v(stack.end() - static_cast<std::ptrdiff_t>(n), stack.end());
        stack.resize(stack.size() - n);
        return v;
    }

    /// Records a conditional branch to `target` that pops `n` values, and continues in a new block for the case where
    /// it is not taken. `make(values, taken, not_taken)` must insert the branch op.
    template <typename Make>
    void condBranch(size_t n, Label target, Make make) {
        if (!begin() || !checkLabel(target)) {
            return;
        }
        auto v = pop(n);
        if (v.size() != n || !emptyFor("a branch")) {
            return;
        }
        labels[target.id].refs++;
        Block *next = new Block();
        beginTargets();
        make(v, takenBlock(target.id), next);
        body().push_back(next);
        cur = next;
    }

    /// Records a call: pops the operands that the descriptor `d` asks for, and a receiver below them if
    /// `has_receiver`, and pushes the result if there is one. `make(result_type, operands)` must insert the op and
    /// return it; the type is null for a method that returns nothing. `o` and `n` are not used.
    template <typename Make>
    void invoke(std::string_view o, std::string_view n, std::string_view d, bool has_receiver, Make make) {
        if (!begin()) {
            return;
        }
        auto m = ir::parseMethodTypes(ctx, sr(d));
        if (!m) {
            fail("malformed method descriptor '" + std::string(d) + "'");
            return;
        }
        size_t count = m->params.size() + (has_receiver ? 1 : 0);
        auto args = pop(count);
        if (args.size() != count) {
            return;
        }
        mlir::Operation *call = make(m->result, args);
        if (m->result) {
            push(call->getResult(0));
        }
        (void)o;
        (void)n;
    }

    /// Returns the reference `@owner::@name`, by which the ops name a member.
    mlir::SymbolRefAttr member(std::string_view owner, std::string_view name) {
        return mlir::SymbolRefAttr::get(b.getStringAttr(sr(owner)),
                                        {mlir::FlatSymbolRefAttr::get(b.getStringAttr(sr(name)))});
    }

    /// Returns the type of a value of a field with descriptor `d`, or records an error and returns null if `d` is
    /// malformed.
    Type fieldType(std::string_view d) {
        Type t = ir::valueTypeFromDescriptor(ctx, sr(d));
        if (!t) {
            fail("malformed field descriptor '" + std::string(d) + "'");
        }
        return t;
    }

    /// Returns the type for a class name or array descriptor, or records an error and returns null if it is
    /// malformed.
    Type classType(std::string_view c) {
        Type t = ir::typeFromClassConstant(ctx, sr(c));
        if (!t) {
            fail("malformed class name '" + std::string(c) + "'");
        }
        return t;
    }

    /// Returns the type of a local of kind `t`, null for `Void`. For `Ref` it is given by `ref_class`, and null if
    /// that is malformed.
    Type typeOf(JType t, std::string_view ref_class) {
        switch (t) {
        case JType::Int:
            return b.getI32Type();
        case JType::Long:
            return b.getI64Type();
        case JType::Float:
            return b.getF32Type();
        case JType::Double:
            return b.getF64Type();
        case JType::Ref:
            return ir::typeFromClassConstant(ctx, sr(ref_class));
        case JType::Void:
            return {};
        }
        return {};
    }

    /// Converts a condition to the dialect's enum, which has the same numbers.
    static ir::Cond toCond(Cond c) { return static_cast<ir::Cond>(static_cast<int>(c)); }

    MethodReceiver &owner; ///< Receives the finished method. Must last until then.
    Marker marker; ///< The listener of `b`.
    mlir::MLIRContext *ctx; ///< The caller's. Never null.
    mlir::OpBuilder b; ///< Makes all ops but the trampolines and the zeros.
    mlir::Location loc; ///< The location of every op: unknown.
    ir::MethodOp method; ///< In no class until `ClassBuilder::addMethod`.
    std::string label_text; ///< Class, name and descriptor, for messages.
    bool has_this = false; ///< Whether the method has a receiver.
    size_t param_count = 0; ///< Without the receiver.
    Type result_type; ///< Null if the method returns nothing.
    std::vector<Type> local_types; ///< By `Local::index`: receiver, parameters, others.
    std::vector<std::pair<u16, JType>> local_infos; ///< The slot and kind of each local.
    u32 next_slot = 0; ///< The first slot of the next local.
    std::vector<LabelState> labels; ///< Indexed by `Label::id`.
    Block *cur = nullptr; ///< The current block. Null after an unconditional transfer.
    std::vector<Value> stack; ///< The top is at the back.
    bool is_reachable = true; ///< See `MethodBuilder::reachable`.
    bool done = false; ///< Whether `finish` has been called.
    bool handed_over = false; ///< Whether `owner` has the method op.
    std::optional<Error> err; ///< The first error recorded. Never cleared.
};

OpRecorder::OpRecorder(MethodReceiver &owner, mlir::MLIRContext *ctx, llvm::StringRef class_name,
                                 u16 access, std::string_view name, std::string_view descriptor)
    : owner(owner), ctx(ctx), b(ctx), loc(mlir::UnknownLoc::get(ctx)) {
    b.setListener(&marker);
    label_text = class_name.str() + "." + std::string(name) + std::string(descriptor);
    method = ir::MethodOp::create(b, loc, b.getStringAttr(sr(name)), mlir::StringAttr(), b.getStringAttr(sr(descriptor)),
                                  ir::MethodAccessAttr::get(ctx, static_cast<ir::MethodAccess>(access)), mlir::UnitAttr(),
                                  mlir::ArrayAttr());
    cur = &method.getBody().emplaceBlock();
    std::string e;
    auto m = ir::parseMethodTypes(ctx, sr(descriptor), &e);
    if (!m) {
        fail(e);
        return;
    }
    has_this = (access & Acc::Static) == 0;
    if (has_this) {
        // `superInit` initialises the receiver of a constructor.
        if (name == "<init>") {
            local_types.push_back(ir::UninitType::get(ctx, class_name));
        } else {
            local_types.push_back(ir::RefType::get(ctx, class_name));
        }
        local_infos.emplace_back(0, JType::Ref);
        next_slot = 1;
    }
    for (Type p : m->params) {
        JType jt = *ir::computationalType(p);
        local_types.push_back(p);
        local_infos.emplace_back(static_cast<u16>(next_slot), jt);
        next_slot += slotWidth(jt);
    }
    param_count = m->params.size();
    result_type = m->result;
}

OpRecorder::~OpRecorder() {
    if (!handed_over) {
        // Bound labels' blocks are part of the method. Those of the other labels must be deleted one by one.
        method->dropAllReferences();
        for (LabelState &l : labels) {
            if (!l.bound) {
                l.block->dropAllUses();
                delete l.block;
            }
        }
        method->erase();
    }
}

// ========== Conversion: SSA-form jvm ops ==========

/// The method builder of this component, which gives locals the treatment that the file comment describes.
///
/// It also owns the trampolines until `finish` puts them into the body.
class SsaMethodBuilder final : public OpRecorder {
public:
    /// Starts a method, as the constructor of `OpRecorder` does, and makes the receiver and the parameters the
    /// arguments of the entry block.
    SsaMethodBuilder(MethodReceiver &owner, mlir::MLIRContext *ctx, llvm::StringRef class_name, u16 access,
              std::string_view name, std::string_view descriptor)
        : OpRecorder(owner, ctx, class_name, access, name, descriptor), eb(ctx) {
        entry = cur;
        for (size_t i = 0; i < local_types.size(); ++i) {
            defs[{entry, static_cast<unsigned>(i)}] = entry->addArgument(local_types[i], loc);
        }
    }
    ~SsaMethodBuilder() override {
        if (!handed_over) {
            for (Block *e : edges) {
                e->dropAllReferences();
            }
            for (Block *e : edges) {
                if (!e->getParent()) {
                    e->dropAllDefinedValueUses();
                    delete e;
                }
            }
            edges.clear();
        }
    }


    Label newLabel() override {
        Label l = OpRecorder::newLabel();
        label_blocks.insert(labels[l.id].block);
        return l;
    }

    void load(Local local) override {
        if (!begin() || !checkLocal(local)) {
            return;
        }
        push(read(local.index, cur));
    }
    void store(Local local) override {
        if (!begin() || !checkLocal(local)) {
            return;
        }
        auto v = pop(1);
        if (!v.empty()) {
            defs[{cur, local.index}] = v[0];
        }
    }
    void dup() override {
        if (!begin()) {
            return;
        }
        auto v = pop(1);
        if (!v.empty()) {
            push(v[0]);
            push(v[0]);
        }
    }
    Result<MethodInfo> finish() override;

protected:
    void fallInto(Block *t) override { ir::GotoOp::create(b, loc, mlir::ValueRange{}, t); }
    void beginTargets() override { edge_of.clear(); }
    Block *takenBlock(u32 id) override {
        auto it = edge_of.find(id);
        if (it != edge_of.end()) {
            return it->second;
        }
        Block *e = new Block();
        eb.setInsertionPointToEnd(e);
        ir::GotoOp::create(eb, loc, mlir::ValueRange{}, labels[id].block);
        edges.push_back(e);
        edge_of[id] = e;
        return e;
    }

private:
    /// Returns whether `blk` starts at a label.
    bool isLabel(Block *blk) const { return label_blocks.contains(blk); }

    /// Returns the value that local `var` has before anything is stored in it: zero or null. The constant is made on
    /// the first request, at the start of the entry block.
    Value zero(unsigned var) {
        auto it = zeros.find(var);
        if (it != zeros.end()) {
            return it->second;
        }
        mlir::OpBuilder zb(ctx);
        zb.setInsertionPointToStart(entry);
        Type t = local_types[var];
        Value z;
        if (t.isSignlessInteger(32)) {
            z = ir::IConstOp::create(zb, loc, t, zb.getI32IntegerAttr(0));
        } else if (t.isSignlessInteger(64)) {
            z = ir::LConstOp::create(zb, loc, t, zb.getI64IntegerAttr(0));
        } else if (t.isF32()) {
            z = ir::FConstOp::create(zb, loc, t, zb.getF32FloatAttr(0));
        } else if (t.isF64()) {
            z = ir::DConstOp::create(zb, loc, t, zb.getF64FloatAttr(0));
        } else {
            z = ir::AConstNullOp::create(zb, loc, t);
        }
        zeros[var] = z;
        return z;
    }

    /// Returns the value of local `var` at the end of `blk`, or at the current position if `blk` is the current
    /// block.
    ///
    /// May add a phi to a label's block and to `pending`. The answer is noted for each block that the search passes
    /// through. In a block without predecessors that is not a label's, the local reads as zero.
    Value read(unsigned var, Block *blk) {
        llvm::SmallVector<Block *, 8> path;
        Value v;
        for (;;) {
            auto it = defs.find({blk, var});
            if (it != defs.end()) {
                v = it->second;
                break;
            }
            if (isLabel(blk)) {
                mlir::BlockArgument arg = blk->addArgument(local_types[var], loc);
                defs[{blk, var}] = arg;
                pending.push_back({blk, var, arg});
                v = arg;
                break;
            }
            // A switch can name one trampoline several times, which still counts as a unique predecessor.
            Block *pred = blk->getUniquePredecessor();
            if (blk == entry || !pred) {
                v = zero(var);
                break;
            }
            path.push_back(blk);
            blk = pred;
        }
        for (Block *p : path) {
            defs[{p, var}] = v;
        }
        return v;
    }

    llvm::DenseSet<Block *> label_blocks; ///< The block of each label, bound or not.
    Block *entry = nullptr; ///< The entry block, whose arguments are the parameters.
    mlir::OpBuilder eb; ///< Makes the trampolines, which are not marked.
    std::vector<Block *> edges; ///< The trampolines. In no region until `finish`.
    llvm::DenseMap<u32, Block *> edge_of; ///< From label to trampoline, for the current branch only.
    llvm::DenseMap<std::pair<Block *, unsigned>, Value> defs; ///< The value of a local at the end of a block.
    llvm::DenseMap<unsigned, Value> zeros; ///< The results of `zero`, by local.
    /// An argument of a label's block that stands for the value of a local at the start of the block.
    struct Phi {
        Block *block;
        unsigned var; ///< The local, by `Local::index`.
        mlir::BlockArgument arg;
    };
    std::vector<Phi> pending; ///< All phis. `finish` gives them their values.
};

// After its checks this function completes the phis, deletes unreachable blocks, removes phis that are not needed,
// removes blocks that only jump on, and joins blocks where one simply follows the other. The order matters: a
// value that comes from an unreachable block must not keep a phi alive, and a trampoline can go only when its jump
// passes nothing.
Result<MethodInfo> SsaMethodBuilder::finish() {
    if (done) {
        return Error{"method " + label_text + ": finish() called twice"};
    }
    if (!err && is_reachable) {
        fail("control falls off the end of the method (missing return, goto or athrow)");
    }
    for (size_t i = 0; i < labels.size() && !err; i++) {
        if (labels[i].refs > 0 && !labels[i].bound) {
            fail("label L" + std::to_string(i) + " is a branch target but is never bound");
        }
    }
    done = true;
    if (err) {
        return *err;
    }
    // Only labels have been bound since the last transfer, and nothing reaches them.
    if (cur) {
        if (!cur->empty() || !cur->hasNoPredecessors() || cur == entry) {
            return Error{"method " + label_text + ": a block without a terminator at the end"};
        }
        cur->erase();
        cur = nullptr;
    }
    for (LabelState &l : labels) {
        if (!l.bound) {
            delete l.block;
            l.block = nullptr;
            l.bound = true;
        }
    }
    for (Block *e : edges) {
        body().push_back(e);
    }
    // Give each phi one value for each `jvm.goto` to its block. `read` may add phis to the end of the list.
    for (size_t i = 0; i < pending.size(); ++i) {
        Block *blk = pending[i].block;
        unsigned var = pending[i].var;
        llvm::SmallVector<Block *, 4> preds(blk->getPredecessors().begin(), blk->getPredecessors().end());
        for (Block *p : preds) {
            Value v = read(var, p);
            auto g = mlir::cast<ir::GotoOp>(p->getTerminator());
            g.getDestOperandsMutable().append(v);
        }
    }
    {
        // Delete the blocks that the entry block does not lead to.
        llvm::DenseSet<Block *> live;
        std::vector<Block *> work{entry};
        live.insert(entry);
        while (!work.empty()) {
            Block *blk = work.back();
            work.pop_back();
            for (Block *s : blk->getSuccessors()) {
                if (live.insert(s).second) {
                    work.push_back(s);
                }
            }
        }
        std::vector<Block *> dead;
        for (Block &blk : body()) {
            if (!live.contains(&blk)) {
                dead.push_back(&blk);
            }
        }
        for (Block *d : dead) {
            d->dropAllReferences();
        }
        for (Block *d : dead) {
            d->dropAllDefinedValueUses();
            d->erase();
        }
    }
    // Remove the phis that always have the same value, apart from passing themselves on around a loop. Removing one
    // can make another such a phi.
    for (bool changed = true; changed;) {
        changed = false;
        for (Block &blk : body()) {
            if (&blk == entry) {
                continue;
            }
            for (unsigned i = blk.getNumArguments(); i-- > 0;) {
                mlir::BlockArgument arg = blk.getArgument(i);
                Value same;
                bool trivial = true;
                for (Block *p : blk.getPredecessors()) {
                    Value in = mlir::cast<ir::GotoOp>(p->getTerminator()).getDestOperands()[i];
                    if (in == arg || in == same) {
                        continue;
                    }
                    if (same) {
                        trivial = false;
                        break;
                    }
                    same = in;
                }
                if (!trivial) {
                    continue;
                }
                // No value comes in from outside. That cannot happen in a block the entry block leads to.
                if (!same) {
                    continue;
                }
                arg.replaceAllUsesWith(same);
                for (Block *p : blk.getPredecessors()) {
                    mlir::cast<ir::GotoOp>(p->getTerminator()).getDestOperandsMutable().erase(i);
                }
                blk.eraseArgument(i);
                changed = true;
            }
        }
    }
    {
        // Remove the phis that nothing reads. A phi counts as read if an op other than a `jvm.goto` uses it, or if a
        // `jvm.goto` passes it to a phi that is read.
        llvm::DenseSet<mlir::Value> live;
        std::vector<mlir::BlockArgument> work;
        auto mark_live = [&](mlir::BlockArgument a) {
            if (live.insert(a).second) {
                work.push_back(a);
            }
        };
        for (Block &blk : body()) {
            if (&blk == entry) {
                continue;
            }
            for (mlir::BlockArgument a : blk.getArguments()) {
                for (mlir::OpOperand &u : a.getUses()) {
                    if (!mlir::isa<ir::GotoOp>(u.getOwner())) {
                        mark_live(a);
                        break;
                    }
                }
            }
        }
        while (!work.empty()) {
            mlir::BlockArgument a = work.back();
            work.pop_back();
            for (Block *p : a.getOwner()->getPredecessors()) {
                Value in = mlir::cast<ir::GotoOp>(p->getTerminator()).getDestOperands()[a.getArgNumber()];
                if (auto ia = mlir::dyn_cast<mlir::BlockArgument>(in); ia && ia.getOwner() != entry) {
                    mark_live(ia);
                }
            }
        }
        for (Block &blk : body()) {
            if (&blk == entry) {
                continue;
            }
            for (unsigned i = blk.getNumArguments(); i-- > 0;) {
                if (live.contains(blk.getArgument(i))) {
                    continue;
                }
                for (Block *p : blk.getPredecessors()) {
                    mlir::cast<ir::GotoOp>(p->getTerminator()).getDestOperandsMutable().erase(i);
                }
                blk.getArgument(i).dropAllUses();
                blk.eraseArgument(i);
            }
        }
    }
    // Remove the trampolines that pass nothing: the branch then names the label's block itself.
    for (Block *e : edges) {
        auto g = mlir::cast<ir::GotoOp>(e->getTerminator());
        if (!g.getDestOperands().empty() || &e->front() != g.getOperation()) {
            continue;
        }
        Block *target = g.getDest();
        llvm::SmallVector<mlir::BlockOperand *, 2> uses;
        for (mlir::BlockOperand &u : e->getUses()) {
            uses.push_back(&u);
        }
        for (mlir::BlockOperand *u : uses) {
            u->set(target);
        }
        e->erase();
    }
    edges.clear();
    // Remove the other blocks that only jump on and pass nothing, such as one for the path not taken of a branch that
    // a goto follows.
    for (bool changed = true; changed;) {
        changed = false;
        for (Block &blk : llvm::make_early_inc_range(body())) {
            if (&blk == entry || blk.getNumArguments() != 0 || !llvm::hasSingleElement(blk)) {
                continue;
            }
            auto g = mlir::dyn_cast<ir::GotoOp>(blk.front());
            if (!g || !g.getDestOperands().empty() || g.getDest() == &blk) {
                continue;
            }
            Block *target = g.getDest();
            llvm::SmallVector<mlir::BlockOperand *, 4> uses;
            for (mlir::BlockOperand &u : blk.getUses()) {
                uses.push_back(&u);
            }
            for (mlir::BlockOperand *u : uses) {
                u->set(target);
            }
            blk.erase();
            changed = true;
        }
    }
    // Append a block to the one before it, if the only way into it is a `jvm.goto` from there that passes nothing. The
    // order of the code stays the same.
    for (Block &blk : llvm::make_early_inc_range(body())) {
        Block *prev = blk.getPrevNode();
        if (&blk == entry || !prev || blk.getNumArguments() != 0 || blk.getSinglePredecessor() != prev) {
            continue;
        }
        auto g = mlir::dyn_cast<ir::GotoOp>(prev->getTerminator());
        if (!g || g.getDest() != &blk || !g.getDestOperands().empty()) {
            continue;
        }
        g->erase();
        prev->getOperations().splice(prev->end(), blk.getOperations());
        blk.erase();
    }
    owner.finished(method);
    handed_over = true;
    MethodInfo info;
    info.access = static_cast<u16>(method.getAccess());
    info.name = method.getSymName().str();
    info.descriptor = method.getDescriptor().str();
    return info;
}

/// The class builder of this component. It builds a `jvm.class` op in the module.
///
/// It owns the finished methods that have not been added, and its destructor erases them. The class op belongs to the
/// module, and stays there even if `finish` is never called.
class SsaClassBuilder final : public ClassBuilder, public MethodReceiver {
public:
    /// Starts the class `name` at the end of `module`. `on_class` may be empty.
    SsaClassBuilder(mlir::ModuleOp module, std::string_view name, std::function<void(mlir::Operation *)> on_class)
        : on_class(std::move(on_class)) {
        mlir::OpBuilder b = mlir::OpBuilder::atBlockEnd(module.getBody());
        cls = ir::ClassOp::create(b, b.getUnknownLoc(), b.getStringAttr(sr(name)), mlir::StringAttr(),
                                  b.getStringAttr("java/lang/Object"),
                                  ir::ClassAccessAttr::get(b.getContext(), static_cast<ir::ClassAccess>(
                                                                               Acc::Public | Acc::Final | Acc::Super)),
                                  b.getStrArrayAttr({}), mlir::StringAttr());
        cls.getBody().emplaceBlock();
    }
    ~SsaClassBuilder() override {
        for (ir::MethodOp m : pending) {
            m->erase();
        }
    }

    void setSuperName(std::string_view n) override { cls.setSuperNameAttr(mlir::StringAttr::get(cls.getContext(), sr(n))); }
    void setAccess(u16 a) override {
        cls.setAccessAttr(ir::ClassAccessAttr::get(cls.getContext(), static_cast<ir::ClassAccess>(a)));
    }
    void addInterface(std::string_view i) override {
        llvm::SmallVector<llvm::StringRef> names;
        for (mlir::Attribute a : cls.getInterfaces()) {
            names.push_back(llvm::cast<mlir::StringAttr>(a).getValue());
        }
        std::string n = sr(i).str();
        names.push_back(n);
        cls.setInterfacesAttr(mlir::Builder(cls.getContext()).getStrArrayAttr(names));
    }
    void setSourceFile(std::string_view f) override { cls.setSourceFileAttr(mlir::StringAttr::get(cls.getContext(), sr(f))); }
    Status addField(u16 access, std::string_view name, std::string_view descriptor) override {
        mlir::OpBuilder b = mlir::OpBuilder::atBlockEnd(&cls.getMembers());
        ir::FieldOp::create(b, b.getUnknownLoc(), b.getStringAttr(sr(name)), mlir::StringAttr(),
                            b.getStringAttr(sr(descriptor)),
                            ir::FieldAccessAttr::get(b.getContext(), static_cast<ir::FieldAccess>(access)));
        return Status();
    }
    std::unique_ptr<MethodBuilder> method(u16 access, std::string_view name, std::string_view descriptor) override {
        return std::make_unique<SsaMethodBuilder>(*this, cls.getContext(), cls.getSymName(), access, name, descriptor);
    }
    Status addMethod(MethodInfo m) override {
        if (pending.empty()) {
            return Error{"class " + cls.getSymName().str() + ": addMethod without a finished method"};
        }
        ir::MethodOp op = pending.front();
        pending.pop_front();
        (void)m;
        cls.getMembers().push_back(op.getOperation());
        return Status();
    }
    size_t memberCount() const override {
        ir::ClassOp c = cls;
        return c.getMembers().getOperations().size();
    }
    mlir::Operation *member(size_t i) override {
        auto it = cls.getMembers().begin();
        std::advance(it, static_cast<std::ptrdiff_t>(i));
        return &*it;
    }
    void truncateMembers(size_t n) override {
        while (cls.getMembers().getOperations().size() > n) {
            cls.getMembers().back().erase();
        }
    }
    Status finish() override {
        if (on_class) {
            on_class(cls.getOperation());
        }
        return Status();
    }
    void finished(ir::MethodOp m) override { pending.push_back(m); }

private:
    ir::ClassOp cls; ///< Belongs to the module until `on_class` takes it.
    std::deque<ir::MethodOp> pending; ///< Finished methods not yet added, oldest first.
    std::function<void(mlir::Operation *)> on_class; ///< Called by `finish`. May be empty.
};

/// The module builder of this component. It refers to a module that must outlive it.
class SsaModuleBuilder final : public ModuleBuilder {
public:
    /// Creates a builder of classes in `module`. Each class builder gets a copy of `on_class`.
    SsaModuleBuilder(mlir::ModuleOp module, std::function<void(mlir::Operation *)> on_class)
        : module(module), on_class(std::move(on_class)) {}

    std::unique_ptr<ClassBuilder> newClass(std::string_view name) override {
        return std::make_unique<SsaClassBuilder>(module, name, on_class);
    }
    void reset() override {
        for (auto cls : llvm::make_early_inc_range(module.getOps<ir::ClassOp>())) {
            cls->erase();
        }
    }

private:
    mlir::ModuleOp module; ///< Receives the classes. Not owned.
    std::function<void(mlir::Operation *)> on_class; ///< May be empty.
};

} // namespace

std::unique_ptr<ModuleBuilder> makeSsaModuleBuilder(mlir::ModuleOp module, std::function<void(mlir::Operation *)> on_class) {
    return std::make_unique<SsaModuleBuilder>(module, std::move(on_class));
}

} // namespace eco::jvm
