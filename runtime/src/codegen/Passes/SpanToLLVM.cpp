//===- SpanToLLVM.cpp - eco.span ops to LLVM dialect lowering -------------===//
//
// The span ops of the eco dialect (EcoSpanOps.td, plus the eco.string.utf8_*
// and eco.bytes.encoder_* ops of EcoStringOps.td and EcoBytesOps.td) describe
// fused Bytes encoders and decoders as straight-line reads and writes through
// a cursor, and this pass turns them into LLVM dialect so that those reads
// and writes become plain loads and stores. It runs just before EcoToLLVM.
// Design: design_docs/span-fusion.md.
//
// A cursor (`!eco.span.cursor<u8>`) is a position in a ByteBuffer's body
// together with the end of that body. It lowers to an LLVM struct of two raw
// pointers, `{current, end}`. Most span ops lower to inline LLVM ops on that
// struct: a load or store at `current`, then a new cursor with `current`
// advanced. The rest call `elm_*` runtime helpers, which this pass declares in
// the module. Only u8 cursors of the bytes family exist so far; a new element
// width or family adds patterns here, not a pass.
//
// Raw pointers are what make the lowering fast, and they are also its one
// hazard. A ByteBuffer below the large-object threshold lives in the nursery,
// and a minor GC moves it, so a cursor that is live across an op that may run
// a GC would point into memory the buffer has left. The buffer itself is an
// `eco.value`, a ptr addrspace(1) that RS4GC relocates across a GC, so the fix
// is to re-derive the cursor from its buffer. The largest single piece of this
// file is that re-derivation (`SpanGCSafety`, invariant BFOPS_039), which
// runs on the span ops before any of them is converted. The lowering patterns
// that follow it are many, short and mostly alike.
//
//===----------------------------------------------------------------------===//

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoMarkerFacts.h"
#include "EcoParallel.h"
#include "EcoToLLVMInternal.h"

#include "mlir/Conversion/LLVMCommon/ConversionTarget.h"
#include "mlir/Conversion/LLVMCommon/TypeConverter.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Transforms/DialectConversion.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/bit.h"

// The fused reads and writes below swap bytes (`LLVM::ByteSwapOp`) only for a big-endian request, which is
// right only when the code runs on a little-endian host, as the JIT and AOT outputs of this build do. This file
// is built as C++17, so it uses LLVM's `llvm::endianness` in place of C++20's `std::endian`.
static_assert(llvm::endianness::native == llvm::endianness::little,
              "Eco assumes a little-endian host (Bytes swaps, HPointer layout)");

using namespace mlir;

namespace {

// The unit attribute SpanGCSafety sets on an eco.span.alloc whose buffer must be
// a builder while it is filled; the alloc's lowering then calls
// elm_bytebuffer_builder_begin (BFOPS_039, SPAN_002).
constexpr llvm::StringLiteral kBuilderAttr = "eco.builder";

// Returns whether a cursor of type `type` is an index cursor, `{i64, i64}`
// (position, end): the array and chunk families (SPAN_004). It holds no
// pointer, so a GC does not invalidate it. A bytes or string cursor is a
// pointer cursor, rebuilt across GC points (BFOPS_039; plans/eco-span-04 D1).
bool isIndexCursor(eco::SpanCursorType type) {
    return type.getFamily() == eco::SpanFamily::Array || type.getFamily() == eco::SpanFamily::Chunk;
}

// Returns whether `t` is a string cursor.
bool isStringCursor(eco::SpanCursorType t) {
    return t.getFamily() == eco::SpanFamily::String;
}

// Returns whether `v` is an index cursor (`isIndexCursor`).
bool isIndexCursorValue(Value v) {
    auto t = dyn_cast<eco::SpanCursorType>(v.getType());
    return t && isIndexCursor(t);
}

// Returns the element kind the runtime gives an array of cursor type `type`'s
// element: 0 boxed, 1 Int, 2 Float, 3 Char.
int64_t arrayKindOf(eco::SpanCursorType type) {
    switch (type.getElem()) {
    case eco::SpanElem::Int: return 1;
    case eco::SpanElem::Float: return 2;
    case eco::SpanElem::Char: return 3;
    default: return 0;
    }
}

// Returns whether `op` is one of the ops this pass lowers: an eco.span op, one of
// the eco.string.utf8_* and eco.bytes.encoder_* ops, or eco.string.width / shape / flat.
bool isSpanFamilyOp(Operation *op) {
    return op->getName().getStringRef().starts_with("eco.span.") ||
           isa<eco::StringUtf8WidthOp, eco::StringUtf8EncodeOp, eco::StringUtf8DecodeOp,
               eco::BytesEncoderWidthOp, eco::BytesEncoderWriteOp, eco::StringWidthOp,
               eco::StringShapeOp, eco::StringFlatOp, eco::StringRestViewOp, eco::StringUtf8EnabledOp,
               eco::StringAsciiUnitOp,
               eco::ListNodeKindOp, eco::ListConsHeadOp,
               eco::ListConsTailOp, eco::ListChunkOp, eco::ListMakeChunkOp>(op);
}

//===----------------------------------------------------------------------===//
// Type Converter
//===----------------------------------------------------------------------===//

/**
 * The type converter for this pass: a `!eco.span.cursor<u8>` becomes the LLVM
 * struct `{ptr, ptr}` (current, end), a cursor over an array element (`int`,
 * `float`, `char`, `boxed`) the struct `{i64, i64}` (position, end), which
 * holds no pointer (plans/eco-span-03 D1), and an `eco.value` becomes ptr
 * addrspace(1). The other elements arrive with plans/eco-span-04..05; the op
 * verifiers reject them until then.
 *
 * The `eco.value` conversion must agree with the one EcoToLLVM uses, since
 * both passes convert the same values.
 */
class SpanTypeConverter : public LLVMTypeConverter {
public:
    explicit SpanTypeConverter(MLIRContext *ctx) : LLVMTypeConverter(ctx) {
        addConversion([](eco::SpanCursorType type) -> Type {
            if (isIndexCursor(type)) {
                auto i64 = IntegerType::get(type.getContext(), 64);
                return LLVM::LLVMStructType::getLiteral(type.getContext(), {i64, i64});
            }
            assert((type.getFamily() == eco::SpanFamily::Bytes ||
                    type.getFamily() == eco::SpanFamily::String) &&
                   "only bytes and string cursors are pointer cursors (SPAN_001)");
            auto ptrType = LLVM::LLVMPointerType::get(type.getContext());
            return LLVM::LLVMStructType::getLiteral(type.getContext(),
                                                     {ptrType, ptrType});
        });

        addConversion([](eco::ValueType type) -> Type {
            return LLVM::LLVMPointerType::get(type.getContext(), /*addressSpace=*/1);
        });

        // Both materializations bridge any one-value type mismatch with an
        // unrealized_conversion_cast, for later passes to resolve.
        addSourceMaterialization([](OpBuilder &builder, Type resultType,
                                    ValueRange inputs, Location loc) -> Value {
            if (inputs.size() != 1)
                return nullptr;
            return UnrealizedConversionCastOp::create(builder,
                loc, resultType, inputs).getResult(0);
        });

        addTargetMaterialization([](OpBuilder &builder, Type resultType,
                                    ValueRange inputs, Location loc) -> Value {
            if (inputs.size() != 1)
                return nullptr;
            return UnrealizedConversionCastOp::create(builder,
                loc, resultType, inputs).getResult(0);
        });
    }
};

//===----------------------------------------------------------------------===//
// Runtime Function Declarations & Cache
//===----------------------------------------------------------------------===//

/**
 * The runtime helper declarations the lowering patterns call, found or
 * created once per module by `ensureRuntimeFunctions`.
 */
struct SpanRuntimeFuncs {
    LLVM::LLVMFuncOp allocBytebuffer;
    LLVM::LLVMFuncOp bytebufferLen;
    LLVM::LLVMFuncOp bytebufferData;
    LLVM::LLVMFuncOp builderBegin;
    LLVM::LLVMFuncOp builderEnd;
    LLVM::LLVMFuncOp utf8Width;
    LLVM::LLVMFuncOp utf8Copy;
    LLVM::LLVMFuncOp utf8Decode;
    LLVM::LLVMFuncOp encoderSize;
    LLVM::LLVMFuncOp encoderWriteInto;
    LLVM::LLVMFuncOp arrayBuilderAlloc;  // eco_array_builder_alloc (plans/eco-span-03)
    LLVM::LLVMFuncOp arrayBuilderFinish; // eco_array_builder_finish, gc-leaf
    LLVM::LLVMFuncOp arrayCheckKind;     // eco_array_check_kind, gc-leaf
    LLVM::LLVMFuncOp arrayFill;          // eco_array_fill, gc-leaf
    LLVM::LLVMFuncOp resolveFwd;         // the __eco_resolve_fwd marker (HEAP_030), gc-leaf
    LLVM::LLVMFuncOp reresolveFwd;       // the __eco_reresolve_fwd marker (P3.7), gc-leaf
    // String spans (plans/eco-span-04).
    LLVM::LLVMFuncOp stringData;         // the __eco_string_data_inline marker, gc-leaf
    LLVM::LLVMFuncOp stringShape;        // the __eco_string_shape_inline marker, gc-leaf
    // List templates (plans/eco-span-05).
    LLVM::LLVMFuncOp allocInline;        // the __eco_alloc_inline marker (constant size)
    LLVM::LLVMFuncOp allocInlineDyn;     // the __eco_alloc_inline_dyn marker (run-time size); may collect
    LLVM::LLVMFuncOp listNodeKind;       // the __eco_list_node_kind_inline marker, gc-leaf
    LLVM::LLVMFuncOp stringLen;          // the __eco_string_len_inline marker, gc-leaf
    LLVM::LLVMFuncOp stringFlat;         // eco_string_flat
    LLVM::LLVMFuncOp stringExtract;      // eco_string_extract
    LLVM::LLVMFuncOp stringView;         // eco_string_view
    LLVM::LLVMFuncOp stringBuilderAlloc; // eco_string_builder_alloc
    LLVM::LLVMFuncOp utf8Enabled;        // eco_utf8_strings_enabled, gc-leaf
    LLVM::LLVMFuncOp asciiUnit;          // eco_ascii_unit_string, gc-leaf
    LLVM::LLVMFuncOp stringCheckWidth;   // eco_string_check_width, gc-leaf (validating builds)
};

// Returns the runtime helpers the patterns call, declaring in `module` each
// one that `symTable` does not already hold as an LLVM function.
//
// It also declares `elm_maybe_nothing` and `elm_maybe_just`, which the result
// does not include. New declarations go at the start of the module body and
// are added to `symTable`. When it declares anything, `builder`'s insertion
// point is left at the start of the module body.
static SpanRuntimeFuncs ensureRuntimeFunctions(ModuleOp module, OpBuilder &builder,
                                               mlir::SymbolTable &symTable) {
    auto loc = module.getLoc();
    auto ctx = module.getContext();
    auto i8Ptr = LLVM::LLVMPointerType::get(ctx);
    auto i32 = builder.getI32Type();

    auto declareFunc = [&](StringRef name, Type resultType,
                           ArrayRef<Type> argTypes) -> LLVM::LLVMFuncOp {
        if (auto existing = symTable.lookup<LLVM::LLVMFuncOp>(name))
            return existing;
        auto funcType = LLVM::LLVMFunctionType::get(resultType, argTypes);
        builder.setInsertionPointToStart(module.getBody());
        auto func = LLVM::LLVMFuncOp::create(builder, loc, name, funcType);
        symTable.insert(func);
        return func;
    };

    SpanRuntimeFuncs funcs;

    auto hptr = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);

    // ByteBuffer operations
    funcs.allocBytebuffer = declareFunc("elm_alloc_bytebuffer", hptr, {i32});
    funcs.bytebufferLen = declareFunc("elm_bytebuffer_len", i32, {hptr});
    funcs.bytebufferData = declareFunc("elm_bytebuffer_data", i8Ptr, {hptr});
    auto voidTy = LLVM::LLVMVoidType::get(ctx);
    funcs.builderBegin = declareFunc("elm_bytebuffer_builder_begin", voidTy, {hptr});
    funcs.builderEnd = declareFunc("elm_bytebuffer_builder_end", voidTy, {hptr});

    // UTF-8 operations
    funcs.utf8Width = declareFunc("elm_utf8_width", i32, {hptr});
    funcs.utf8Copy = declareFunc("elm_utf8_copy", i32, {hptr, i8Ptr});
    funcs.utf8Decode = declareFunc("elm_utf8_decode", hptr, {hptr, i32, i32});

    // Encoder-tree operations (bytes-fusion escape hatch)
    funcs.encoderSize = declareFunc("elm_encoder_size", i32, {hptr});
    funcs.encoderWriteInto = declareFunc("elm_encoder_write_into", i32, {hptr, i8Ptr});

    // Maybe operations
    declareFunc("elm_maybe_nothing", hptr, {});
    declareFunc("elm_maybe_just", hptr, {hptr});

    // Array spans (plans/eco-span-03). The gc-leaf ones carry the passthrough
    // themselves: EcoToLLVM reuses a declaration it finds and adds nothing.
    auto i64 = builder.getI64Type();
    auto gcLeaf = [&](LLVM::LLVMFuncOp fn) {
        eco::detail::attachGcLeafPassthrough(builder, fn);
        return fn;
    };
    // The ByteBuffer accessors only read the buffer through resolveFast (ElmBytesRuntime.cpp, HeapHelpers.hpp):
    // they never allocate, so they are not GC points (plans/native-perf-gaps-from-jvm-study.md P5.0).
    gcLeaf(funcs.bytebufferLen);
    gcLeaf(funcs.bytebufferData);
    funcs.arrayBuilderAlloc = declareFunc("eco_array_builder_alloc", hptr, {i64, i32});
    funcs.arrayBuilderFinish = gcLeaf(declareFunc("eco_array_builder_finish", voidTy, {hptr, i64}));
    funcs.arrayCheckKind = gcLeaf(declareFunc("eco_array_check_kind", voidTy, {hptr, i32}));
    funcs.arrayFill = gcLeaf(declareFunc("eco_array_fill", voidTy, {hptr, i64, i64, i64}));
    funcs.resolveFwd = gcLeaf(declareFunc("__eco_resolve_fwd", hptr, {hptr}));
    funcs.reresolveFwd = gcLeaf(declareFunc("__eco_reresolve_fwd", hptr, {hptr, hptr}));
    // The slot-cast barriers eco.span.load and eco.span.store use for a boxed slot.
    gcLeaf(declareFunc(eco::kSlotToHPtrSym, hptr, {i64}));
    gcLeaf(declareFunc(eco::kHPtrToSlotSym, i64, {hptr}));

    // String spans (plans/eco-span-04).
    // Markers that EcoBackend expands inline (plans/eco-span-04, inline follow-up).
    funcs.stringData = gcLeaf(declareFunc("__eco_string_data_inline", i8Ptr, {hptr}));
    funcs.stringShape = gcLeaf(declareFunc("__eco_string_shape_inline", i32, {hptr}));
    // List templates (plans/eco-span-05): inline allocation, constant (gc-leaf as EcoToLLVM declares it; its
    // expansion carries the collecting slow call) and run-time sized (not gc-leaf: the MLIR planners must see
    // a call that may collect), and the node test.
    funcs.allocInline = gcLeaf(declareFunc("__eco_alloc_inline", hptr, {i64}));
    funcs.allocInlineDyn = declareFunc("__eco_alloc_inline_dyn", hptr, {i64});
    funcs.listNodeKind = gcLeaf(declareFunc("__eco_list_node_kind_inline", i32, {hptr}));
    funcs.stringLen = gcLeaf(declareFunc("__eco_string_len_inline", i64, {hptr}));
    funcs.stringFlat = declareFunc("eco_string_flat", hptr, {hptr});
    funcs.stringExtract = declareFunc("eco_string_extract", hptr, {hptr, i64, i64});
    funcs.stringView = declareFunc("eco_string_view", hptr, {hptr, i64, i64});
    funcs.stringBuilderAlloc = declareFunc("eco_string_builder_alloc", hptr, {i64, i32});
    funcs.utf8Enabled = gcLeaf(declareFunc("eco_utf8_strings_enabled", IntegerType::get(ctx, 8), {}));
    funcs.asciiUnit = gcLeaf(declareFunc("eco_ascii_unit_string", hptr, {i64}));
    funcs.stringCheckWidth = gcLeaf(declareFunc("eco_string_check_width", voidTy, {hptr, i32}));

    return funcs;
}

// Returns the first byte of the body of `buffer`, the object a pointer cursor
// of type `t` is over: elm_bytebuffer_data for bytes, the __eco_string_data_inline
// marker for a string.
static Value bufferData(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt,
                        eco::SpanCursorType t, Value buffer) {
    return LLVM::CallOp::create(b, loc, isStringCursor(t) ? rt.stringData : rt.bytebufferData,
                                ValueRange{buffer}).getResult();
}

//===----------------------------------------------------------------------===//
// Helper Functions
//===----------------------------------------------------------------------===//

// Builds a cursor value of LLVM type `cursorLLVMType` from `ptr` (current)
// and `end`.
static Value createCursor(OpBuilder &builder, Location loc, Value ptr,
                          Value end, Type cursorLLVMType) {
    Value cursor = LLVM::UndefOp::create(builder, loc, cursorLLVMType);
    cursor = LLVM::InsertValueOp::create(builder, loc, cursor, ptr,
                                                  ArrayRef<int64_t>{0});
    cursor = LLVM::InsertValueOp::create(builder, loc, cursor, end,
                                                  ArrayRef<int64_t>{1});
    return cursor;
}

// Returns the current pointer of a lowered `cursor`.
static Value extractPtr(OpBuilder &builder, Location loc, Value cursor) {
    auto ptrType = LLVM::LLVMPointerType::get(builder.getContext());
    return LLVM::ExtractValueOp::create(builder, loc, ptrType, cursor,
                                                 ArrayRef<int64_t>{0});
}

// Returns the end pointer of a lowered `cursor`.
static Value extractEnd(OpBuilder &builder, Location loc, Value cursor) {
    auto ptrType = LLVM::LLVMPointerType::get(builder.getContext());
    return LLVM::ExtractValueOp::create(builder, loc, ptrType, cursor,
                                                 ArrayRef<int64_t>{1});
}

// Returns a lowered cursor whose current pointer is `bytes` bytes past
// `cursor`'s and whose end is the same. Nothing checks it against the end.
static Value advanceCursor(OpBuilder &builder, Location loc, Value cursor,
                           Value bytes, Type cursorLLVMType) {
    Value ptr = extractPtr(builder, loc, cursor);
    Value end = extractEnd(builder, loc, cursor);

    Value newPtr = LLVM::GEPOp::create(builder,
        loc, ptr.getType(), builder.getI8Type(), ptr, bytes);

    return createCursor(builder, loc, newPtr, end, cursorLLVMType);
}

// Returns the bytes one element of a pointer cursor of type `t` takes: 2 for
// u16 (a String's UTF-16 unit), 1 for u8.
static int64_t unitBytes(eco::SpanCursorType t) {
    return t.getElem() == eco::SpanElem::U16 ? 2 : 1;
}

// Returns `n` (i32 or i64) elements of a pointer cursor of type `t` as an i64
// byte count.
static Value unitsToBytes(OpBuilder &b, Location loc, Value n, eco::SpanCursorType t) {
    auto i64 = b.getI64Type();
    if (n.getType() != i64)
        n = LLVM::ZExtOp::create(b, loc, i64, n);
    int64_t w = unitBytes(t);
    if (w == 1)
        return n;
    return LLVM::MulOp::create(b, loc, i64, n, LLVM::ConstantOp::create(b, loc, i64, w));
}

//===----------------------------------------------------------------------===//
// Cursors across GC points (BFOPS_039)
//===----------------------------------------------------------------------===//
//
// A GC point here is an op that may run a GC, as `mayCollect` decides. Every
// cursor that is live across a GC point is re-derived from its buffer:
// eco.span.cursor_offsets before the op records the cursor's two offsets from the
// start of the buffer's body, and eco.span.cursor_rebase after it builds a new
// cursor at those offsets in the (possibly moved) body. A structural check
// then rejects any cursor use still reachable from its definition through a
// GC point.
//
// Index cursors (over array elements, plans/eco-span-03 D1) are exempt from
// both: they hold a position and an end, not pointers, and every access
// through one re-resolves the array value, which RS4GC relocates.
//
// To re-derive a cursor, its buffer must be known. Cursors are grouped into
// classes with a union-find: a cursor made by eco.span.alloc starts a class
// whose buffer is the alloc's other result, a cursor made by eco.span.cursor
// one whose buffer is that op's operand, and a cursor that a span op, a loop,
// a region result or a branch argument passes
// along joins the class of the cursor it came from. A class reached from two
// different buffers is ambiguous and has no known buffer.
//
// eco.span.extract and eco.string.utf8_decode are GC points themselves. Their
// own lowerings re-derive the cursor (and, for extract, the source pointer)
// from the buffer this analysis finds for their cursor, after the allocation;
// elm_utf8_decode re-derives its own source pointer.

/**
 * The analysis and rewrite described above, for the top-level ops of one
 * module.
 *
 * One object is run on each top-level op in turn. The cursor classes, their
 * buffers, the resolved bases and the `mayCollect` answers accumulate across
 * them, because after `run` the object answers `bufferOf` and `mayCollect` for
 * the lowering patterns and the pass, so it must outlive the conversion. The
 * list of cursors to consider is per top-level op: `run` clears it, so the
 * work on one op is proportional to that op's size, not the module's
 * (plans/span-gc-safety-linear.md).
 */
class SpanGCSafety {
public:
    // Creates an analysis that looks up callees in `symbols`, which it keeps
    // a reference to and which must outlive it.
    explicit SpanGCSafety(SymbolTable &symbols) : symbols(symbols) {}

    // Rewrites `top` so that no cursor is live across a GC point, then checks
    // that none is. Emits an error on the offending op and fails when a
    // cursor that must be re-derived has no single buffer in scope, when an
    // encoder cursor that crosses a GC point is used outside its eco.span.alloc's
    // block or by a terminator, or when the
    // check finds a cursor use reachable through a GC point. On failure `top`
    // may already be partly rewritten.
    LogicalResult run(Operation *top) {
        // Scratch for this op only: no cursor of another top-level op is visible in it.
        cursors.clear();
        rebasedCursors.clear();
        collectResolved(top);
        buildClasses(top);
        if (failed(insertRebases(top)) || failed(insertBuilders(top)))
            return failure();
        return verify(top);
    }

    // Returns the buffer `cursor` points into, or a null value when its class
    // has no buffer or two different ones.
    Value bufferOf(Value cursor) {
        Value rep = find(cursor);
        auto it = buffers.find(rep);
        return it == buffers.end() || ambiguous.contains(rep) ? Value() : it->second;
    }

    // Returns whether `op`, or an op nested in it, may run a GC.
    //
    // The answer is conservative: an op not known to be GC-free counts as a GC
    // point. A span-family op is one only if it is eco.span.alloc,
    // eco.span.extract or eco.string.utf8_decode. An `eco.call` is not one if it carries
    // `eco.callee_gc_leaf`, and neither is any `eco.call`, `func.call` or
    // `llvm.call` whose callee is a scratch helper, a cursor marker (as
    // `eco::markers` defines them) or an LLVM function declared with the
    // `gc-leaf-function` passthrough. An scf op or `eco.case` is one only if
    // something inside it is; any other op with regions is one. Other LLVM
    // ops and terminators are not. A pure op is one only if it is an
    // `eco.construct.*` (list, tuple, record, custom) or `eco.box`. Any other
    // op is. Answers are memoized per op.
    bool mayCollect(Operation *op) {
        auto it = memo.find(op);
        if (it != memo.end())
            return it->second;
        bool r = computeMayCollect(op);
        memo[op] = r;
        return r;
    }

private:
    // A block's ops numbered in order, with running counts of its GC points:
    // `before[i]` is how many of its first `i` ops may collect.
    struct GcPrefix {
        DenseMap<Operation *, unsigned> pos;
        SmallVector<unsigned> before;
    };

    SymbolTable &symbols; // The module's symbols, owned by the caller.
    DenseMap<Operation *, bool> memo; // `mayCollect` answers so far.
    // Union-find over cursor values: one class per set of cursors that point
    // into the same buffer. A value absent from `parent` is its own class.
    DenseMap<Value, Value> parent;
    DenseMap<Value, Value> buffers;       // Class representative -> buffer.
    llvm::DenseSet<Value> ambiguous;      // Representatives with two buffers.
    SmallVector<Value> cursors;           // Every cursor value of the current top-level op, including rebased ones.
    SmallVector<Value> rebasedCursors;    // One member per rebase inserted in the current top-level op.
    DenseMap<Value, size_t> cursorIndex;  // Each cursor's position in `cursors` (insertRebases).
    DenseMap<Block *, std::unique_ptr<GcPrefix>> gcPrefix; // verify's per-block tables
    DenseMap<Region *, bool> regionGc;                      // verify: whether a region may collect

    // Values that are, or flow from, an eco.span.resolve result (P3.7): array
    // bases resolved once for many accesses. They are re-derived after a GC
    // point like a u8 cursor, by a new eco.span.resolve of their buffer.
    llvm::DenseSet<Value> resolvedSet;

    // Returns whether `v` is tracked like a cursor: a `!eco.span.cursor`, or a
    // resolved array base.
    bool isCursor(Value v) const {
        return isa<eco::SpanCursorType>(v.getType()) || resolvedSet.contains(v);
    }

    // Collects into `resolvedSet` every eco.span.resolve result in `top` and,
    // through `scf.for` iteration arguments, yields and results, every value
    // that carries one.
    void collectResolved(Operation *top) {
        top->walk([&](eco::SpanResolveOp r) { resolvedSet.insert(r.getBase()); });
        bool changed = true;
        while (changed) {
            changed = false;
            top->walk([&](scf::ForOp f) {
                auto inits = f.getInitArgs();
                auto iters = f.getRegionIterArgs();
                auto yields = f.getBody()->getTerminator()->getOperands();
                for (unsigned i = 0; i < inits.size(); ++i) {
                    if (resolvedSet.contains(inits[i]) || resolvedSet.contains(yields[i])) {
                        changed |= resolvedSet.insert(iters[i]).second;
                        changed |= resolvedSet.insert(f.getResult(i)).second;
                    }
                }
            });
        }
    }

    // Returns whether `op` belongs to the dialect with namespace `ns`.
    static bool inDialect(Operation *op, StringRef ns) {
        return op->getName().getDialectNamespace() == ns;
    }

    // Returns whether a call to `name` cannot run a GC: it is a scratch
    // helper, a cursor marker, or an LLVM function in `symbols` declared with
    // the `gc-leaf-function` passthrough.
    bool leafCallee(StringRef name) {
        if (eco::markers::isScratchHelper(name) || eco::markers::isCursorMarker(name))
            return true;
        if (auto fn = symbols.lookup<LLVM::LLVMFuncOp>(name)) {
            if (auto pt = fn.getPassthrough())
                for (Attribute a : *pt)
                    if (auto s = dyn_cast<StringAttr>(a); s && s.getValue() == "gc-leaf-function")
                        return true;
        }
        return false;
    }

    // Computes `mayCollect` for `op` without consulting the memo for `op`
    // itself.
    bool computeMayCollect(Operation *op) {
        if (op->getNumRegions() > 0) {
            // Structured control flow collects iff something inside it does;
            // any other region-holding op is assumed to collect.
            if (!inDialect(op, "scf") && !isa<eco::CaseOp>(op))
                return true;
            for (Region &region : op->getRegions())
                for (Block &block : region)
                    for (Operation &nested : block)
                        if (mayCollect(&nested))
                            return true;
            return false;
        }
        if (isSpanFamilyOp(op))
            return isa<eco::SpanAllocOp, eco::SpanExtractOp, eco::SpanViewOp, eco::StringFlatOp,
                       eco::StringUtf8DecodeOp, eco::ListMakeChunkOp, eco::StringRestViewOp>(op);
        if (isa<eco::CallOp>(op)) {
            if (op->hasAttr("eco.callee_gc_leaf"))
                return false;
            auto callee = op->getAttrOfType<FlatSymbolRefAttr>("callee");
            return !(callee && leafCallee(callee.getValue()));
        }
        if (auto call = dyn_cast<func::CallOp>(op))
            return !leafCallee(call.getCallee());
        if (auto call = dyn_cast<LLVM::CallOp>(op)) {
            auto callee = call.getCallee();
            return !(callee && leafCallee(*callee));
        }
        if (op->hasTrait<OpTrait::IsTerminator>())
            return false;
        if (inDialect(op, "llvm"))
            return false; // non-call LLVM ops
        if (isPure(op))
            // Pure but allocating (EcoGCPrepare's may-alloc set).
            return isa<eco::ListConstructOp, eco::Tuple2ConstructOp,
                       eco::Tuple3ConstructOp, eco::RecordConstructOp,
                       eco::CustomConstructOp, eco::BoxOp>(op);
        return true;
    }

    // Returns the representative of `v`'s class, compressing the path.
    Value find(Value v) {
        auto it = parent.find(v);
        if (it == parent.end() || it->second == v)
            return v;
        Value root = find(it->second);
        parent[v] = root;
        return root;
    }

    // Merges the classes of `a` and `b` when both are cursors, keeping `b`'s
    // representative. A buffer `a`'s class had is recorded for the merged
    // class, which becomes ambiguous if it differs from `b`'s.
    void unite(Value a, Value b) {
        if (!isCursor(a) || !isCursor(b))
            return;
        Value ra = find(a), rb = find(b);
        if (ra == rb)
            return;
        parent[ra] = rb;
        auto ia = buffers.find(ra);
        if (ia != buffers.end()) {
            Value buffer = ia->second;
            buffers.erase(ia);
            setBuffer(rb, buffer);
        }
        if (ambiguous.erase(ra))
            ambiguous.insert(rb);
    }

    // Records `buffer` as the buffer of the class `rep` represents, marking
    // the class ambiguous if it already had a different one.
    void setBuffer(Value rep, Value buffer) {
        auto [it, inserted] = buffers.try_emplace(rep, buffer);
        if (!inserted && it->second != buffer)
            ambiguous.insert(rep);
    }

    // Unites `a` and `b` pairwise, up to the shorter of the two.
    void uniteRange(ValueRange a, ValueRange b) {
        for (auto [x, y] : llvm::zip(a, b))
            unite(x, y);
    }

    // Collects every cursor block argument and op result in `top`, and puts
    // each cursor into the class of the cursor it is derived from.
    void buildClasses(Operation *top) {
        top->walk([&](Block *block) {
            for (BlockArgument arg : block->getArguments())
                if (isCursor(arg))
                    cursors.push_back(arg);
        });
        top->walk([&](Operation *op) {
            for (Value r : op->getResults())
                if (isCursor(r))
                    cursors.push_back(r);
        });
        top->walk([&](Operation *op) {
            if (auto alloc = dyn_cast<eco::SpanAllocOp>(op)) {
                parent.try_emplace(alloc.getCursor(), alloc.getCursor());
                setBuffer(find(alloc.getCursor()), alloc.getBuffer());
            } else if (auto init = dyn_cast<eco::SpanCursorOp>(op)) {
                parent.try_emplace(init.getCursor(), init.getCursor());
                setBuffer(find(init.getCursor()), init.getBuffer());
            } else if (auto res = dyn_cast<eco::SpanResolveOp>(op)) {
                // A resolved base's buffer is the value it resolves.
                parent.try_emplace(res.getBase(), res.getBase());
                setBuffer(find(res.getBase()), res.getBuffer());
            } else if (auto copy = dyn_cast<eco::SpanCopyOp>(op)) {
                // Two cursors, each threaded into its own result.
                unite(copy.getDstResult(), copy.getDstCursor());
                unite(copy.getSrcResult(), copy.getSrcCursor());
            } else if (isSpanFamilyOp(op)) {
                // A cursor-threading op: its new cursor points into the
                // same buffer as the cursor it consumed. Only cursors join a
                // class: the `buffer` operand and an extracted object do not.
                for (Value in : op->getOperands())
                    if (isCursor(in))
                        for (Value out : op->getResults())
                            if (isCursor(out))
                                unite(out, in);
            } else if (auto w = dyn_cast<scf::WhileOp>(op)) {
                uniteRange(w.getInits(), w.getBeforeArguments());
                auto cond = w.getConditionOp();
                uniteRange(cond.getArgs(), w.getAfterArguments());
                uniteRange(cond.getArgs(), w.getResults());
                uniteRange(w.getYieldOp()->getOperands(), w.getBeforeArguments());
            } else if (auto f = dyn_cast<scf::ForOp>(op)) {
                uniteRange(f.getInitArgs(), f.getRegionIterArgs());
                uniteRange(f.getBody()->getTerminator()->getOperands(), f.getRegionIterArgs());
                uniteRange(f.getInitArgs(), f.getResults());
            } else if (op->getNumRegions() > 0) {
                // scf.if, scf.index_switch, eco.case: each region's
                // terminator yields the op's results.
                for (Region &region : op->getRegions())
                    for (Block &block : region)
                        if (!block.empty() && block.back().hasTrait<OpTrait::IsTerminator>() &&
                            block.back().getNumOperands() == op->getNumResults())
                            uniteRange(block.back().getOperands(), op->getResults());
            } else if (auto br = dyn_cast<BranchOpInterface>(op)) {
                for (unsigned i = 0, e = op->getNumSuccessors(); i < e; ++i) {
                    SuccessorOperands so = br.getSuccessorOperands(i);
                    Block *dest = op->getSuccessor(i);
                    for (unsigned k = 0, n = so.size(); k < n; ++k)
                        if (Value v = so[k])
                            unite(v, dest->getArgument(k));
                }
            }
        });
    }

    // Returns whether `v` is defined in a block that contains `op`, or an
    // ancestor of it, and before that ancestor. This is structural dominance:
    // it looks only up the region nesting, not across blocks.
    static bool visibleAt(Value v, Operation *op) {
        Block *defBlock = v.getParentBlock();
        Operation *anc = defBlock->findAncestorOpInBlock(*op);
        if (!anc)
            return false;
        Operation *def = v.getDefiningOp();
        return !def || (def != anc && def->isBeforeInBlock(anc));
    }

    // Returns whether `v` has a use, possibly nested, in an op after `op` in
    // `op`'s block.
    static bool usedAfter(Value v, Operation *op) {
        Block *block = op->getBlock();
        for (Operation *user : v.getUsers()) {
            Operation *anc = block->findAncestorOpInBlock(*user);
            if (anc && anc != op && op->isBeforeInBlock(anc))
                return true;
        }
        return false;
    }

    // Sets `buffer` to the buffer of `cursor` and succeeds when that buffer is
    // known, is an `eco.value` and is visible at `at`. Otherwise emits an
    // error on `at` and fails; `buffer` then holds whatever `bufferOf` gave.
    LogicalResult bufferFor(Value cursor, Operation *at, Value &buffer) {
        buffer = bufferOf(cursor);
        if (!buffer) {
            at->emitError("span: a cursor is live across this op, which may run a GC, "
                          "and its buffer is unknown, so it cannot be re-derived (BFOPS_039)");
            return failure();
        }
        if (!isa<eco::ValueType>(buffer.getType()) || !visibleAt(buffer, at)) {
            at->emitError("span: the buffer of a cursor live across this op, which may run "
                          "a GC, is not an eco.value in scope here (BFOPS_039)");
            return failure();
        }
        return success();
    }

    // Whether `cursor` is one a GC point may need to rebase: a pointer cursor
    // or a resolved base, not an index cursor (which holds no pointer, and
    // whose accesses re-resolve the array value, which RS4GC relocates).
    bool rebaseable(Value v) const { return isCursor(v) && !isIndexCursorValue(v); }

    // Inserts the rebases `insertRebases` describes for the GC points of
    // `block`, in one sweep over its ops.
    //
    // A cursor is live at the op at position `k` when it is visible there and
    // used after it: `from <= k < last`, where `from` is 0 for a block argument
    // or a cursor of an enclosing block that is visible here, and one past the
    // defining op for a cursor defined in the block; and `last` is the largest
    // position of an op of the block that is, or contains, a use. At a GC
    // point each live cursor, in `cursors` order, is rebased; its later uses
    // then belong to the fresh cursor, which takes its place in the live set
    // from `k + 1` until the old `last`.
    LogicalResult rebaseBlock(Block *block) {
        SmallVector<Operation *> ops;
        DenseMap<Operation *, unsigned> pos;
        bool anyGc = false;
        for (Operation &op : *block) {
            pos[&op] = ops.size();
            ops.push_back(&op);
            anyGc |= mayCollect(&op);
        }
        if (!anyGc)
            return success();
        const unsigned n = ops.size();

        // The largest position in `block` of an op that is, or holds, a use of `v`.
        auto lastUse = [&](Value v) -> unsigned {
            unsigned last = 0;
            bool any = false;
            for (Operation *user : v.getUsers())
                if (Operation *anc = block->findAncestorOpInBlock(*user)) {
                    unsigned p = pos.lookup(anc);
                    if (!any || p > last)
                        last = p;
                    any = true;
                }
            return any ? last : 0; // 0: never after any position, so never live
        };

        // Candidates, each with the position it becomes visible at.
        SmallVector<std::pair<unsigned, Value>> candidates;
        DenseSet<Value> seen;
        auto consider = [&](Value v, unsigned from) {
            if (rebaseable(v) && seen.insert(v).second)
                candidates.push_back({from, v});
        };
        for (BlockArgument arg : block->getArguments())
            consider(arg, 0);
        for (unsigned k = 0; k < n; ++k) {
            for (Value r : ops[k]->getResults())
                consider(r, k + 1);
            // Cursors of an enclosing block used in this op, or in an op nested in it.
            ops[k]->walk([&](Operation *inner) {
                for (Value v : inner->getOperands()) {
                    if (seen.contains(v) || !rebaseable(v))
                        continue;
                    Block *defBlock = v.getParentBlock();
                    if (defBlock == block || defBlock->findAncestorOpInBlock(*ops[k]) == nullptr)
                        continue; // this block's own, or not from an enclosing block
                    if (visibleAt(v, ops[k]))
                        consider(v, 0);
                }
            });
        }

        // Activations by position, and the live cursors keyed by their index in `cursors`.
        SmallVector<SmallVector<Value, 2>> startsAt(n + 1);
        DenseMap<Value, unsigned> lastOf;
        for (auto &[from, v] : candidates) {
            unsigned last = lastUse(v);
            if (from < last) {
                startsAt[from].push_back(v);
                lastOf[v] = last;
            }
        }
        std::map<size_t, Value> live;
        OpBuilder builder(block->getParentOp()->getContext());
        for (unsigned k = 0; k < n; ++k) {
            for (Value v : startsAt[k]) {
                assert(cursorIndex.count(v) && "every candidate is in `cursors`");
                live.emplace(cursorIndex.lookup(v), v);
            }
            Operation *gcPoint = ops[k];
            if (!mayCollect(gcPoint))
                continue;
            SmallVector<std::pair<size_t, Value>> now(live.begin(), live.end());
            for (auto &[index, cursor] : now) {
                unsigned last = lastOf.lookup(cursor);
                if (last <= k) {
                    live.erase(index); // no use after this point
                    continue;
                }
                Value buffer;
                if (failed(bufferFor(cursor, gcPoint, buffer)))
                    return failure();
                Location loc = gcPoint->getLoc();
                Value fresh;
                if (resolvedSet.contains(cursor)) {
                    // A resolved base: resolve its buffer again after the GC point.
                    builder.setInsertionPointAfter(gcPoint);
                    fresh = eco::SpanResolveOp::create(builder, loc, buffer.getType(),
                                                       eco::SpanFamily::Array, buffer, cursor)
                                .getBase();
                    resolvedSet.insert(fresh);
                } else {
                    builder.setInsertionPoint(gcPoint);
                    auto offsets = eco::SpanCursorOffsetsOp::create(builder,
                        loc, builder.getI64Type(), builder.getI64Type(), cursor, buffer);
                    builder.setInsertionPointAfter(gcPoint);
                    auto rebase = eco::SpanCursorRebaseOp::create(builder,
                        loc, cursor.getType(), buffer, offsets.getPos(), offsets.getEnd());
                    fresh = rebase.getCursor();
                }
                Operation *freshOp = fresh.getDefiningOp();
                cursor.replaceUsesWithIf(fresh, [&](OpOperand &use) {
                    // A re-resolve names the base it replaces (`prev`): keep that use.
                    if (use.getOwner() == freshOp)
                        return false;
                    Operation *anc = block->findAncestorOpInBlock(*use.getOwner());
                    return anc && anc != gcPoint && gcPoint->isBeforeInBlock(anc);
                });
                parent.try_emplace(fresh, fresh);
                unite(fresh, cursor);
                cursors.push_back(fresh);
                rebasedCursors.push_back(cursor);
                cursorIndex[fresh] = cursors.size() - 1;
                // The old cursor has no use after this point now; the fresh one is
                // live from the next op to the old cursor's last use.
                live.erase(index);
                lastOf[fresh] = last;
                startsAt[k + 1].push_back(fresh);
            }
        }
        return success();
    }

    // Brackets each GC point in `top` with eco.span.cursor_offsets and
    // eco.span.cursor_rebase for every cursor visible at it and used after it,
    // and redirects those later uses to the rebased cursor. Also requires a
    // known buffer for the cursor of every eco.string.utf8_decode. Fails,
    // with an error emitted, as `bufferFor` does.
    //
    // A cursor used inside a nested op after the GC point is redirected too.
    // A rebased cursor joins the class of the one it replaces and is itself
    // considered at later GC points.
    //
    // Each block is swept once (`rebaseBlock`), so the work is linear in the
    // op's size rather than GC points times cursors
    // (plans/span-gc-safety-linear.md D2). The cursors rebased at one GC point
    // are taken in their order in `cursors`, as a scan of that list would.
    LogicalResult insertRebases(Operation *top) {
        SmallVector<Block *> blocks;
        top->walk([&](Block *b) { blocks.push_back(b); });
        cursorIndex.clear();
        for (size_t i = 0; i < cursors.size(); ++i)
            cursorIndex[cursors[i]] = i;
        for (Block *block : blocks)
            if (failed(rebaseBlock(block)))
                return failure();
        // eco.string.utf8_decode allocates and needs its cursor's buffer whether
        // or not a cursor is live across it: its lowering re-derives from it.
        // eco.span.extract names its buffer as an operand.
        WalkResult wr = top->walk([&](Operation *op) {
            if (!isa<eco::StringUtf8DecodeOp>(op))
                return WalkResult::advance();
            Value buffer;
            if (failed(bufferFor(op->getOperand(0), op, buffer)))
                return WalkResult::interrupt();
            return WalkResult::advance();
        });
        return failure(wr.wasInterrupted());
    }

    // Marks as a builder each buffer that an encoder writes after a GC point,
    // by setting the unit attribute `eco.builder` on its eco.span.alloc, whose
    // lowering then calls elm_bytebuffer_builder_begin right after the
    // allocation, and inserting eco.span.builder_end after the last op in the
    // alloc's block that uses one of its rebased cursor classes. When the
    // emitter emitted eco.span.finish, that op is the finish.
    //
    // A buffer written after a GC point has survived a GC. HEAP_SNAPSHOT_001
    // forbids writing into an object that has survived a GC unless its
    // builder bit is set, and a builder is kept young until the bit is
    // cleared (HEAP_BUILDER_001). An encoder buffer is one whose cursor class
    // is rooted at an eco.span.alloc, not an eco.span.cursor. Fails with an
    // error when one of its cursors is used outside the eco.span.alloc's block
    // or by a terminator.
    LogicalResult insertBuilders(Operation *top) {
        llvm::DenseSet<Value> rebasedReps;
        for (Value v : rebasedCursors)
            rebasedReps.insert(find(v));
        // alloc -> classes
        llvm::MapVector<Operation *, SmallVector<Value, 2>> writers;
        top->walk([&](eco::SpanAllocOp alloc) {
            Value rep = find(alloc.getCursor());
            if (rebasedReps.contains(rep))
                writers[alloc.getOperation()].push_back(rep);
        });
        if (writers.empty())
            return success();
        // The members of each class, in `cursors` order (plans/span-gc-safety-linear.md D3).
        DenseMap<Value, SmallVector<size_t, 4>> members;
        for (size_t i = 0; i < cursors.size(); ++i)
            members[find(cursors[i])].push_back(i);
        OpBuilder builder(top->getContext());
        for (auto &[allocOp, reps] : writers) {
            auto alloc = cast<eco::SpanAllocOp>(allocOp);
            if (isStringCursor(cast<eco::SpanCursorType>(alloc.getCursor().getType()))) {
                // A String has no builder bit (HEAP_SNAPSHOT_001): one of unknown length is
                // built in the unit scratch instead (plans/eco-span-04 D3).
                alloc->emitError("span: a String builder is written across an op that may run "
                                 "a GC; build it in the String unit scratch (plans/eco-span-04 D3)");
                return failure();
            }
            Block *block = alloc->getBlock();
            Operation *last = nullptr;
            SmallVector<size_t> inClasses;
            for (Value rep : reps)
                if (auto it = members.find(rep); it != members.end())
                    inClasses.append(it->second.begin(), it->second.end());
            llvm::sort(inClasses);
            inClasses.erase(std::unique(inClasses.begin(), inClasses.end()), inClasses.end());
            for (size_t i : inClasses) {
                Value c = cursors[i];
                for (Operation *user : c.getUsers()) {
                    Operation *anc = block->findAncestorOpInBlock(*user);
                    if (!anc || anc->hasTrait<OpTrait::IsTerminator>()) {
                        user->emitError("span: an encoder cursor that crosses a GC point "
                                        "leaves the block of its eco.span.alloc (BFOPS_039)");
                        return failure();
                    }
                    if (!last || last->isBeforeInBlock(anc))
                        last = anc;
                }
            }
            alloc->setAttr(kBuilderAttr, builder.getUnitAttr());
            builder.setInsertionPointAfter(last);
            eco::SpanBuilderEndOp::create(builder, last->getLoc(), alloc.getBuffer());
        }
        return success();
    }

    // Returns a GC point that lies on some path from `v`'s definition to
    // `user`, or null if there is none.
    //
    // A loop containing `user` that may collect counts as one, because a
    // later iteration reuses the cursor after the GC. When `user` is in a
    // different block of the same region as the definition, any GC point
    // anywhere in that region counts.
    Operation *collectBetween(Value v, Operation *user) {
        Block *defBlock = v.getParentBlock();
        Operation *cur = user;
        while (cur->getBlock() != defBlock) {
            Block *b = cur->getBlock();
            for (Operation &o : *b) {
                if (&o == cur)
                    break;
                if (mayCollect(&o))
                    return &o;
            }
            Operation *parentOp = b->getParentOp();
            if (!parentOp || !defBlock->getParentOp() ||
                !defBlock->getParentOp()->isAncestor(parentOp)) {
                // Different blocks of one region (unstructured control
                // flow): only safe when nothing in the region collects.
                for (Block &rb : *defBlock->getParent())
                    for (Operation &o : rb)
                        if (mayCollect(&o))
                            return &o;
                return nullptr;
            }
            if (isa<scf::WhileOp, scf::ForOp>(parentOp) && mayCollect(parentOp))
                return parentOp;
            cur = parentOp;
        }
        Operation *def = v.getDefiningOp();
        Operation *o = def ? def->getNextNode() : &defBlock->front();
        for (; o && o != cur; o = o->getNextNode())
            if (mayCollect(o))
                return o;
        return nullptr;
    }

    // Returns `b`'s table, building it on first use. The tables hold for one
    // `verify` call, which changes no IR.
    const GcPrefix &prefixOf(Block *b) {
        std::unique_ptr<GcPrefix> &slot = gcPrefix[b];
        if (!slot) {
            slot = std::make_unique<GcPrefix>();
            slot->before.push_back(0);
            for (Operation &o : *b) {
                slot->pos[&o] = slot->before.size() - 1;
                slot->before.push_back(slot->before.back() + (mayCollect(&o) ? 1 : 0));
            }
        }
        return *slot;
    }

    // Returns whether any op in `region`'s blocks may collect.
    bool regionCollects(Region *region) {
        auto [it, inserted] = regionGc.try_emplace(region, false);
        if (inserted)
            for (Block &rb : *region)
                if (prefixOf(&rb).before.back() > 0) {
                    it->second = true;
                    break;
                }
        return it->second;
    }

    // Returns whether `collectBetween(v, user)` finds a GC point, in time
    // proportional to the nesting depth between them rather than to the ops
    // it would scan (plans/span-gc-safety-linear.md D4).
    bool collectsBetween(Value v, Operation *user) {
        Block *defBlock = v.getParentBlock();
        Operation *cur = user;
        while (cur->getBlock() != defBlock) {
            Block *b = cur->getBlock();
            const GcPrefix &p = prefixOf(b);
            if (p.before[p.pos.lookup(cur)] > 0)
                return true;
            Operation *parentOp = b->getParentOp();
            if (!parentOp || !defBlock->getParentOp() ||
                !defBlock->getParentOp()->isAncestor(parentOp))
                return regionCollects(defBlock->getParent());
            if (isa<scf::WhileOp, scf::ForOp>(parentOp) && mayCollect(parentOp))
                return true;
            cur = parentOp;
        }
        const GcPrefix &p = prefixOf(defBlock);
        Operation *def = v.getDefiningOp();
        unsigned from = def ? p.pos.lookup(def) + 1 : 0;
        unsigned to = p.pos.lookup(cur);
        // `collectBetween` scans from the op after the definition up to `cur`,
        // or to the block's end when `cur` is not after the definition.
        unsigned end = to >= from ? to : p.before.size() - 1;
        return p.before[end] > p.before[from];
    }

    // Checks that no cursor operand in `top` is reachable from its definition
    // through a GC point, and emits an error on the first use that is.
    LogicalResult verify(Operation *top) {
        gcPrefix.clear();
        regionGc.clear();
        // A view shares its buffer's storage, so the buffer must be published: a view
        // of an eco.span.alloc result needs that alloc's eco.span.finish before it
        // (plans/eco-span-04 D5).
        DominanceInfo dom(top);
        WalkResult views = top->walk([&](eco::SpanViewOp view) {
            auto alloc = view.getBuffer().getDefiningOp<eco::SpanAllocOp>();
            if (!alloc)
                return WalkResult::advance();
            for (Operation *u : view.getBuffer().getUsers())
                if (isa<eco::SpanFinishOp>(u) && dom.properlyDominates(u, view))
                    return WalkResult::advance();
            view.emitError("span: a view of a builder before its eco.span.finish would "
                           "publish an alias of it (plans/eco-span-04 D5)");
            return WalkResult::interrupt();
        });
        if (views.wasInterrupted())
            return failure();
        WalkResult wr = top->walk([&](Operation *user) {
            for (OpOperand &operand : user->getOpOperands()) {
                Value v = operand.get();
                if (!isCursor(v) || isIndexCursorValue(v))
                    continue;
                // A re-resolve's `prev` names the base it replaces; the backend
                // keeps it only when no GC can have run (expandReresolveMarkers),
                // and RS4GC relocates it like any heap pointer.
                if (auto res = dyn_cast<eco::SpanResolveOp>(user))
                    if (res.getPrev() && operand.getOperandNumber() == 1)
                        continue;
                if (collectsBetween(v, user)) {
                    Operation *gc = collectBetween(v, user); // the same answer, naming the op
                    assert(gc && "collectsBetween and collectBetween agree");
                    user->emitError("span: a cursor is used after an op that may run a GC "
                                    "without being re-derived (BFOPS_039): ")
                        << gc->getName() << " at " << gc->getLoc();
                    return WalkResult::interrupt();
                }
            }
            return WalkResult::advance();
        });
        return failure(wr.wasInterrupted());
    }
};

//===----------------------------------------------------------------------===//
// Array spans (plans/eco-span-03)
//===----------------------------------------------------------------------===//
//
// An array cursor is `{i64 pos, i64 end}`. Every slot access resolves the array
// value through the `__eco_resolve_fwd` marker and addresses the slot with a GEP
// in `ptr addrspace(1)`, as eco.array.get does (HEAP_030, REP_LLVM_001), so no
// raw pointer outlives the access.

namespace layout = eco::detail::layout;

/**
 * The LLVM alias scopes of the array builders in the span ops (P3.7). Each
 * eco.span.alloc of the array family opens a scope, declared right after the
 * allocation with `llvm.experimental.noalias.scope.decl` so that it holds per
 * dynamic allocation. Stores into the new array are in its scope, and a load
 * from an array value that properly dominates the allocation is `noalias` with
 * it: that value existed before the array did, so it is another object. This
 * lets LLVM vectorize a template loop, whose input and output are
 * `ptr addrspace(1)` it cannot compare at run time.
 */
struct ArrayAliasScopes {
    DenseMap<Operation *, LLVM::AliasScopeAttr> allocScope; // eco.span.alloc -> its scope
    DenseMap<Operation *, ArrayAttr> storeScopes;           // eco.span.store -> [scope]
    DenseMap<Operation *, ArrayAttr> loadNoalias;           // eco.span.load -> scopes it is noalias with
};

// The unit attribute SpanToLLVM sets on an array eco.span.cursor whose end no
// op reads: its lowering then reads no length, and so emits no forwarding check
// for it (an unused `eco_follow_forward` call is not removed by LLVM).
constexpr const char *kEndUnusedAttr = "eco.end_unused";

// The unit attribute SpanToLLVM sets on an access (eco.span.store, write, copy)
// whose buffer (copy: destination) is an array from an eco.span.alloc earlier in
// the same block with no op that may collect in between: the builder cannot have
// been forwarded, so the access addresses it with no forwarding check.
constexpr const char *kFreshBuilderAttr = "eco.fresh_builder";

// Builds an index cursor of LLVM type `cursorType` from `pos` and `end` (i64).
static Value createIndexCursor(OpBuilder &b, Location loc, Value pos, Value end,
                               Type cursorType) {
    Value c = LLVM::UndefOp::create(b, loc, cursorType);
    c = LLVM::InsertValueOp::create(b, loc, c, pos, ArrayRef<int64_t>{0});
    return LLVM::InsertValueOp::create(b, loc, c, end, ArrayRef<int64_t>{1});
}

// Returns field `index` (0 position, 1 end) of a lowered index cursor.
static Value indexCursorField(OpBuilder &b, Location loc, Value cursor, int64_t index) {
    return LLVM::ExtractValueOp::create(b, loc, b.getI64Type(), cursor,
                                        ArrayRef<int64_t>{index});
}

// Returns a `ptr addrspace(1)` to byte `byteOffset` of the array `arr`, after the
// forwarding check, or with none when `resolved` says `arr` is already the result
// of eco.span.resolve (P3.7).
static Value arrayFieldPtr(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr,
                           Value byteOffset, bool resolved = false) {
    auto hptrTy = LLVM::LLVMPointerType::get(b.getContext(), /*addressSpace=*/1);
    Value base = resolved ? arr
                          : LLVM::CallOp::create(b, loc, rt.resolveFwd, ValueRange{arr}).getResult();
    return LLVM::GEPOp::create(b, loc, hptrTy, b.getI8Type(), base, ValueRange{byteOffset});
}

// Returns a `ptr addrspace(1)` to slot `idx` (i64) of the array `arr` (`resolved`
// as for `arrayFieldPtr`).
static Value arraySlotPtr(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr,
                          Value idx, bool resolved = false) {
    auto i64 = b.getI64Type();
    Value scaled = LLVM::MulOp::create(b, loc, i64, idx,
        LLVM::ConstantOp::create(b, loc, i64, static_cast<int64_t>(layout::PtrSize)));
    Value offset = LLVM::AddOp::create(b, loc, i64,
        LLVM::ConstantOp::create(b, loc, i64, static_cast<int64_t>(layout::ArrayElementsOffset)),
        scaled);
    return arrayFieldPtr(b, loc, rt, arr, offset, resolved);
}

// Returns the capacity (`header.size`) of the ListBacking `lb` as an i32, read through the forwarding check
// (plans/eco-span-05).
static Value backingCapacity32(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value lb) {
    Value ptr = arrayFieldPtr(b, loc, rt, lb, LLVM::ConstantOp::create(b, loc, b.getI64Type(), int64_t{4}));
    return LLVM::LoadOp::create(b, loc, b.getI32Type(), ptr, 4);
}

// Returns the length of the array `arr` as an i32, read through the forwarding check.
static Value arrayLength32(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr) {
    Value ptr = arrayFieldPtr(b, loc, rt, arr,
        LLVM::ConstantOp::create(b, loc, b.getI64Type(),
                                 static_cast<int64_t>(layout::ArrayLengthOffset)));
    return LLVM::LoadOp::create(b, loc, b.getI32Type(), ptr, 4);
}

// Returns the element of SSA type `valueType` in slot `idx` (i64) of the array
// `arr` (`resolved` as for `arraySlotPtr`), its load tagged `noalias` with
// `noalias` when given. A boxed slot's word becomes a pointer through the
// slot-cast barrier (heapLoadI64ToValue).
static Value loadArraySlot(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr, Value idx,
                           Type valueType, const TypeConverter *tc, bool resolved, ArrayAttr noalias) {
    auto i64 = b.getI64Type();
    Value slot = arraySlotPtr(b, loc, rt, arr, idx, resolved);
    bool boxed = isa<eco::ValueType>(valueType);
    Type t = boxed ? i64 : tc->convertType(valueType);
    auto ld = LLVM::LoadOp::create(b, loc, t, slot, layout::Alignment);
    if (noalias)
        ld.setNoaliasScopesAttr(noalias);
    return boxed ? eco::detail::heapLoadI64ToValue(b, loc, ld.getResult()) : ld.getResult();
}

// Stores `v`, of SSA type `valueType`, in slot `idx` (i64) of the array `arr`
// being built, as an i64 word (a Float bitcast, a Char zero-extended, a boxed
// value through the slot-cast barrier and tagged `eco.boxed_slot`), its stores
// in the alias scopes `own` when given. For a boxed value the array's length
// then becomes `idx + 1` (SPAN_005).
static void storeArraySlot(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr, Value idx,
                           Value v, Type valueType, bool resolved, ArrayAttr own, bool trackLength = true) {
    auto i64 = b.getI64Type();
    Value slot = arraySlotPtr(b, loc, rt, arr, idx, resolved);
    bool boxed = isa<eco::ValueType>(valueType);
    Value word;
    if (boxed)
        word = eco::detail::heapStoreValueToI64(b, loc, v);
    else if (valueType.isF64())
        word = LLVM::BitcastOp::create(b, loc, i64, v);
    else if (eco::isEcoCharType(valueType))
        word = LLVM::ZExtOp::create(b, loc, i64, v);
    else
        word = v;
    auto store = LLVM::StoreOp::create(b, loc, word, slot, layout::Alignment);
    if (own)
        store.setAliasScopesAttr(own);
    if (boxed)
        store->setAttr("eco.boxed_slot", b.getUnitAttr());
    // A ListBacking (the chunk family) has no length to track: its boxed slots are zeroed at allocation
    // and offset 8 holds `hd` (plans/eco-span-05 D3).
    if (boxed && trackLength) {
        Value next = LLVM::AddOp::create(b, loc, i64, idx, LLVM::ConstantOp::create(b, loc, i64, 1));
        Value next32 = LLVM::TruncOp::create(b, loc, b.getI32Type(), next);
        Value lenPtr = arrayFieldPtr(b, loc, rt, arr,
            LLVM::ConstantOp::create(b, loc, i64, static_cast<int64_t>(layout::ArrayLengthOffset)),
            resolved);
        auto lenStore = LLVM::StoreOp::create(b, loc, next32, lenPtr, 4);
        if (own)
            lenStore.setAliasScopesAttr(own);
    }
}

/**
 * Lowers eco.span.load: the slot at the cursor's position plus `index`, loaded as
 * the element's type. A boxed slot's word becomes a pointer through the slot-cast
 * barrier (heapLoadI64ToValue).
 */
struct SpanLoadOpLowering : public OpConversionPattern<eco::SpanLoadOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes &scopes;
    // Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it.
    SpanLoadOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt,
                       const ArrayAliasScopes &scopes)
        : OpConversionPattern(tc, ctx), rt(rt), scopes(scopes) {}

    LogicalResult
    matchAndRewrite(eco::SpanLoadOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
        Value idx = LLVM::AddOp::create(rewriter, loc, i64, pos, adaptor.getIndex());
        rewriter.replaceOp(op, loadArraySlot(rewriter, loc, rt, adaptor.getBuffer(), idx,
                                             op.getValue().getType(), getTypeConverter(),
                                             op.getResolved(), scopes.loadNoalias.lookup(op)));
        return success();
    }
};

/**
 * Lowers eco.span.store: the value is stored in the slot at the cursor's position
 * plus `index` as an i64 word (a Float bitcast, a Char zero-extended, a boxed value
 * through the slot-cast barrier, tagged `eco.boxed_slot` for EcoBoxedStoreVerify).
 * For a boxed array the length then becomes that index plus one (D2).
 */
struct SpanStoreOpLowering : public OpConversionPattern<eco::SpanStoreOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes &scopes;
    // Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it.
    SpanStoreOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt,
                        const ArrayAliasScopes &scopes)
        : OpConversionPattern(tc, ctx), rt(rt), scopes(scopes) {}

    LogicalResult
    matchAndRewrite(eco::SpanStoreOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
        Value idx = LLVM::AddOp::create(rewriter, loc, i64, pos, adaptor.getIndex());
        bool chunk = cast<eco::SpanCursorType>(op.getCursor().getType()).getFamily() == eco::SpanFamily::Chunk;
        storeArraySlot(rewriter, loc, rt, adaptor.getBuffer(), idx, adaptor.getValue(),
                       op.getValue().getType(), op.getResolved() || op->hasAttr(kFreshBuilderAttr),
                       scopes.storeScopes.lookup(op), /*trackLength=*/!chunk);
        rewriter.eraseOp(op);
        return success();
    }
};

/**
 * Lowers eco.span.resolve to the `__eco_resolve_fwd` marker, which
 * ExpandInlineDeref expands into the forwarding check before RS4GC, or, with
 * `prev`, to the `__eco_reresolve_fwd` marker (`expandReresolveMarkers`).
 */
struct SpanResolveOpLowering : public OpConversionPattern<eco::SpanResolveOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanResolveOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanResolveOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Value base = adaptor.getPrev()
            ? LLVM::CallOp::create(rewriter, op.getLoc(), rt.reresolveFwd,
                                   ValueRange{adaptor.getBuffer(), adaptor.getPrev()}).getResult()
            : LLVM::CallOp::create(rewriter, op.getLoc(), rt.resolveFwd,
                                   ValueRange{adaptor.getBuffer()}).getResult();
        rewriter.replaceOp(op, base);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Lowering Patterns
//===----------------------------------------------------------------------===//
//
// Every pattern that takes `rt` keeps a reference to it, which must outlive the
// pattern.

/**
 * Lowers eco.span.alloc to a call of `elm_alloc_bytebuffer`, whose ptr
 * addrspace(1) result is the converted `eco.value` with no cast, and a cursor
 * from the buffer's data pointer to that pointer plus its length, both read
 * from the runtime. When SpanGCSafety marked the alloc `eco.builder`, a call of
 * `elm_bytebuffer_builder_begin` follows the allocation.
 */
struct SpanAllocOpLowering : public OpConversionPattern<eco::SpanAllocOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes *scopes; // The array builders' alias scopes, or null.
    // Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it.
    SpanAllocOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt,
                        const ArrayAliasScopes *scopes = nullptr)
        : OpConversionPattern(tc, ctx), rt(rt), scopes(scopes) {}

    LogicalResult
    matchAndRewrite(eco::SpanAllocOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto cursorEcoType = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (cursorEcoType.getFamily() == eco::SpanFamily::Chunk) {
            // A ListBacking builder of `size` elements (plans/eco-span-05 D3, D7), allocated inline: the
            // header (tag, kind, builder bit, size), `hd` 0, and a boxed backing's slots zeroed, all stored
            // before any GC point. `size` is at most 510 (4096 bytes), as the template guarantees.
            auto i64 = rewriter.getI64Type();
            namespace ve = eco::detail::value_enc;
            Value n = LLVM::ZExtOp::create(rewriter, loc, i64, adaptor.getSize());
            Value bytes = LLVM::AddOp::create(rewriter, loc, i64,
                LLVM::ConstantOp::create(rewriter, loc, i64, 16),
                LLVM::ShlOp::create(rewriter, loc, i64, n, LLVM::ConstantOp::create(rewriter, loc, i64, 3)));
            Value obj = LLVM::CallOp::create(rewriter, loc, rt.allocInlineDyn, ValueRange{bytes}).getResult();
            uint64_t kind = arrayKindOf(cursorEcoType);
            uint64_t low = ve::composeHeader(ve::TagListBacking, kind, 0) | (uint64_t{1} << ve::HeaderBuilderShift);
            Value hdr = LLVM::OrOp::create(rewriter, loc, i64,
                LLVM::ConstantOp::create(rewriter, loc, i64, static_cast<int64_t>(low)),
                LLVM::ShlOp::create(rewriter, loc, i64, n,
                                    LLVM::ConstantOp::create(rewriter, loc, i64, ve::HeaderSizeShift)));
            LLVM::StoreOp::create(rewriter, loc, hdr, obj, 8);
            auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
            Value hdp = LLVM::GEPOp::create(rewriter, loc, hptrTy, rewriter.getI8Type(), obj,
                                            ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, 8)});
            LLVM::StoreOp::create(rewriter, loc, LLVM::ConstantOp::create(rewriter, loc, i64, 0), hdp, 8);
            if (kind == 0) {
                Value elems = LLVM::GEPOp::create(rewriter, loc, hptrTy, rewriter.getI8Type(), obj,
                                                  ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, 16)});
                LLVM::MemsetOp::create(rewriter, loc, elems,
                    LLVM::ConstantOp::create(rewriter, loc, rewriter.getI8Type(), rewriter.getI8IntegerAttr(0)),
                    LLVM::ShlOp::create(rewriter, loc, i64, n, LLVM::ConstantOp::create(rewriter, loc, i64, 3)),
                    /*isVolatile=*/false);
            }
            Value zero = LLVM::ConstantOp::create(rewriter, loc, i64, 0);
            rewriter.replaceOp(op, {obj, createIndexCursor(rewriter, loc, zero, n,
                                         getTypeConverter()->convertType(cursorEcoType))});
            return success();
        }
        if (isIndexCursor(cursorEcoType)) {
            // An array builder (plans/eco-span-03): eco_array_builder_alloc makes it a builder.
            auto i64 = rewriter.getI64Type();
            Value n = LLVM::ZExtOp::create(rewriter, loc, i64, adaptor.getSize());
            Value kind = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(),
                                                  arrayKindOf(cursorEcoType));
            Value buffer = LLVM::CallOp::create(rewriter, loc, rt.arrayBuilderAlloc,
                                                ValueRange{n, kind}).getResult();
            if (scopes) {
                auto it = scopes->allocScope.find(op);
                if (it != scopes->allocScope.end())
                    LLVM::NoAliasScopeDeclOp::create(rewriter, loc, it->second);
            }
            Value zero = LLVM::ConstantOp::create(rewriter, loc, i64, 0);
            Value cursor = createIndexCursor(rewriter, loc, zero, n,
                getTypeConverter()->convertType(cursorEcoType));
            rewriter.replaceOp(op, {buffer, cursor});
            return success();
        }

        if (isStringCursor(cursorEcoType) && op->hasAttr("eco.small_u8") && unitBytes(cursorEcoType) == 1) {
            // A short UTF-8 leaf (1 to 31 bytes, UTF-8 Strings enabled: the emitter's guarantee), allocated
            // inline: the full header word, and the last word zeroed (the padding after the bytes; under 32
            // bytes a leaf has no hash slot, HEAP_088). Its bytes are the cursor's to write; nothing between
            // here and them can collect (SpanGCSafety rejects a String builder written across a GC point).
            // With `eco.hash_slot` (String.slice's short copies, plans/native-vs-js-gaps-2.md M5) the leaf
            // ends in a hash slot as makeUtf8LeafFromBytes(slot = true) gives it: kHashSlotFlag in the header
            // and 4 more bytes (flatStringByteSize(n, 1, true)), the slot empty in the zeroed last word.
            const bool slotted = op->hasAttr("eco.hash_slot");
            auto i64 = rewriter.getI64Type();
            namespace ve = eco::detail::value_enc;
            auto c64 = [&](int64_t v) { return LLVM::ConstantOp::create(rewriter, loc, i64, v); };
            Value n = LLVM::ZExtOp::create(rewriter, loc, i64, adaptor.getSize());
            Value bytes = LLVM::AndOp::create(rewriter, loc,
                LLVM::AddOp::create(rewriter, loc, n, c64(slotted ? 19 : 15)), c64(~7ll));
            Value buffer = LLVM::CallOp::create(rewriter, loc, rt.allocInlineDyn, ValueRange{bytes}).getResult();
            auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
            const uint64_t hdr0 = ve::composeHeader(ve::TagStringUtf8Leaf, 0, 0) | (slotted ? ve::HeaderHashSlotFlag : 0);
            Value hdr = LLVM::OrOp::create(rewriter, loc,
                c64(static_cast<int64_t>(hdr0)),
                LLVM::ShlOp::create(rewriter, loc, n, c64(ve::HeaderSizeShift)));
            LLVM::StoreOp::create(rewriter, loc, hdr, buffer, 8);
            Value lastW = LLVM::GEPOp::create(rewriter, loc, hptrTy, rewriter.getI8Type(), buffer,
                                              ValueRange{LLVM::SubOp::create(rewriter, loc, bytes, c64(8))});
            LLVM::StoreOp::create(rewriter, loc, c64(0), lastW, 8);
            Value data = bufferData(rewriter, loc, rt, cursorEcoType, buffer);
            Value end = LLVM::GEPOp::create(rewriter, loc, data.getType(), rewriter.getI8Type(),
                                            data, unitsToBytes(rewriter, loc, n, cursorEcoType));
            rewriter.replaceOp(op, {buffer, createCursor(rewriter, loc, data, end,
                getTypeConverter()->convertType(cursorEcoType))});
            return success();
        }
        if (isStringCursor(cursorEcoType)) {
            // A String of `size` blank units of the cursor's width, final from here
            // (eco_string_builder_alloc); the cursor writes through its data pointer.
            auto i64 = rewriter.getI64Type();
            Value n = LLVM::ZExtOp::create(rewriter, loc, i64, adaptor.getSize());
            Value w = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(),
                                               unitBytes(cursorEcoType));
            Value buffer = LLVM::CallOp::create(rewriter, loc, rt.stringBuilderAlloc,
                                                ValueRange{n, w}).getResult();
            Value data = bufferData(rewriter, loc, rt, cursorEcoType, buffer);
            Value end = LLVM::GEPOp::create(rewriter, loc, data.getType(), rewriter.getI8Type(),
                                            data, unitsToBytes(rewriter, loc, n, cursorEcoType));
            rewriter.replaceOp(op, {buffer, createCursor(rewriter, loc, data, end,
                getTypeConverter()->convertType(cursorEcoType))});
            return success();
        }

        Value buffer = LLVM::CallOp::create(rewriter,
            loc, rt.allocBytebuffer, ValueRange{adaptor.getSize()}).getResult();

        if (op->hasAttr(kBuilderAttr))
            LLVM::CallOp::create(rewriter, loc, rt.builderBegin, ValueRange{buffer});

        auto dataCall = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{buffer});
        Value ptr = dataCall.getResult();

        auto lenCall = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferLen, ValueRange{buffer});
        Value len = lenCall.getResult();

        Value end = LLVM::GEPOp::create(rewriter,
            loc, ptr.getType(), rewriter.getI8Type(), ptr, len);

        Type cursorType = getTypeConverter()->convertType(op.getCursor().getType());
        Value cursor = createCursor(rewriter, loc, ptr, end, cursorType);

        rewriter.replaceOp(op, {buffer, cursor});
        return success();
    }
};

/**
 * Lowers eco.span.cursor to a cursor from the buffer's data pointer to that
 * pointer plus its length, both read from the runtime.
 */


// Returns whether no op reads the end of the index cursor `cursor`, following it
// through the ops that thread it into a new cursor (read, write, advance,
// extract, copy). Any other user, `require` and `finish` among them, reads it,
// as does a use the walk does not know (a loop or a branch).
static bool indexCursorEndUnused(Value cursor) {
    SmallVector<Value, 8> work{cursor};
    while (!work.empty()) {
        Value c = work.pop_back_val();
        for (OpOperand &use : c.getUses()) {
            Operation *u = use.getOwner();
            if (isa<eco::SpanLoadOp, eco::SpanStoreOp>(u))
                continue;
            if (auto r = dyn_cast<eco::SpanReadOp>(u))
                work.push_back(r.getResult());
            else if (auto w = dyn_cast<eco::SpanWriteOp>(u))
                work.push_back(w.getResult());
            else if (auto a = dyn_cast<eco::SpanAdvanceOp>(u))
                work.push_back(a.getResult());
            else if (auto x = dyn_cast<eco::SpanExtractOp>(u))
                work.push_back(x.getResult());
            else if (auto cp = dyn_cast<eco::SpanCopyOp>(u))
                work.push_back(use.get() == cp.getDstCursor() ? cp.getDstResult() : cp.getSrcResult());
            else
                return false;
        }
    }
    return true;
}

struct SpanCursorOpLowering : public OpConversionPattern<eco::SpanCursorOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanCursorOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanCursorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto cursorEcoType = cast<eco::SpanCursorType>(op.getType());
        if (cursorEcoType.getFamily() == eco::SpanFamily::Chunk) {
            // A ListBacking: {0, capacity}, the capacity being `header.size` (plans/eco-span-05).
            auto i64 = rewriter.getI64Type();
            Value cap = op->hasAttr(kEndUnusedAttr)
                ? LLVM::ConstantOp::create(rewriter, loc, i64, 0).getResult()
                : LLVM::ZExtOp::create(rewriter, loc, i64,
                      backingCapacity32(rewriter, loc, rt, adaptor.getBuffer())).getResult();
            Value zero = LLVM::ConstantOp::create(rewriter, loc, i64, 0);
            rewriter.replaceOp(op, createIndexCursor(rewriter, loc, zero, cap,
                                   getTypeConverter()->convertType(cursorEcoType)));
            return success();
        }
        if (isIndexCursor(cursorEcoType)) {
            auto i64 = rewriter.getI64Type();
            Value len = op->hasAttr(kEndUnusedAttr)
                ? LLVM::ConstantOp::create(rewriter, loc, i64, 0).getResult()
                : LLVM::ZExtOp::create(rewriter, loc, i64,
                      arrayLength32(rewriter, loc, rt, adaptor.getBuffer())).getResult();
#if ECO_HEAP_VALIDATE
            // HEAP_046: a non-empty array has the element kind its Elm type gives.
            Value kind = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(),
                                                  arrayKindOf(cursorEcoType));
            LLVM::CallOp::create(rewriter, loc, rt.arrayCheckKind,
                                 ValueRange{adaptor.getBuffer(), kind});
#endif
            Value zero = LLVM::ConstantOp::create(rewriter, loc, i64, 0);
            rewriter.replaceOp(op, createIndexCursor(rewriter, loc, zero, len,
                                   getTypeConverter()->convertType(cursorEcoType)));
            return success();
        }

        Value ptr = bufferData(rewriter, loc, rt, cursorEcoType, adaptor.getBuffer());
        Value len;
        if (isStringCursor(cursorEcoType)) {
            // A String's length in units (0 for the Empty constant), as bytes.
            len = unitsToBytes(rewriter, loc,
                LLVM::CallOp::create(rewriter, loc, rt.stringLen,
                                     ValueRange{adaptor.getBuffer()}).getResult(),
                cursorEcoType);
#if ECO_HEAP_VALIDATE
            // The String's width must be the cursor's (an all-ASCII form is u8, HEAP_032).
            Value w = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(),
                                               unitBytes(cursorEcoType));
            LLVM::CallOp::create(rewriter, loc, rt.stringCheckWidth,
                                 ValueRange{adaptor.getBuffer(), w});
#endif
        } else {
            len = LLVM::CallOp::create(rewriter,
                loc, rt.bytebufferLen, ValueRange{adaptor.getBuffer()}).getResult();
        }

        Value end = LLVM::GEPOp::create(rewriter,
            loc, ptr.getType(), rewriter.getI8Type(), ptr, len);

        Type cursorType = getTypeConverter()->convertType(op.getType());
        Value cursor = createCursor(rewriter, loc, ptr, end, cursorType);

        rewriter.replaceOp(op, cursor);
        return success();
    }
};

/**
 * Lowers eco.span.length to a call of `elm_bytebuffer_len`.
 */
struct SpanLengthOpLowering : public OpConversionPattern<eco::SpanLengthOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanLengthOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanLengthOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        if (op.getFamily() == eco::SpanFamily::String) {
            // `__eco_string_len_inline`: 0 for an embedded constant, else the header size.
            Value len = LLVM::CallOp::create(rewriter, op.getLoc(), rt.stringLen,
                                             ValueRange{adaptor.getBuffer()}).getResult();
            if (!op.getLength().getType().isInteger(64))
                len = LLVM::TruncOp::create(rewriter, op.getLoc(), rewriter.getI32Type(), len);
            rewriter.replaceOp(op, len);
            return success();
        }
        Value len32 = op.getFamily() == eco::SpanFamily::Chunk
            ? backingCapacity32(rewriter, op.getLoc(), rt, adaptor.getBuffer())
            : op.getFamily() == eco::SpanFamily::Array
            ? arrayLength32(rewriter, op.getLoc(), rt, adaptor.getBuffer())
            : LLVM::CallOp::create(rewriter, op.getLoc(), rt.bytebufferLen,
                                   ValueRange{adaptor.getBuffer()}).getResult();
        if (op.getLength().getType().isInteger(64))
            len32 = LLVM::ZExtOp::create(rewriter, op.getLoc(), rewriter.getI64Type(), len32);
        rewriter.replaceOp(op, len32);
        return success();
    }
};

/**
 * Lowers eco.span.require to an i1 that is true when `count` is at most the
 * number of bytes between the cursor's current pointer and its end, compared
 * unsigned in 64 bits. An i32 count is zero-extended first; an i64 count, a
 * length read from the data, is compared as it is, so neither a negative Elm
 * Int nor one of 2^32 or more passes (BFOPS_013).
 */
struct SpanRequireOpLowering : public OpConversionPattern<eco::SpanRequireOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanRequireOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();

        Value avail;
        if (isIndexCursorValue(op.getCursor())) {
            avail = LLVM::SubOp::create(rewriter, loc,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 1),
                indexCursorField(rewriter, loc, adaptor.getCursor(), 0));
        } else {
            Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
            Value end = extractEnd(rewriter, loc, adaptor.getCursor());
            Value ptrInt = LLVM::PtrToIntOp::create(rewriter, loc, i64, ptr);
            Value endInt = LLVM::PtrToIntOp::create(rewriter, loc, i64, end);
            avail = LLVM::SubOp::create(rewriter, loc, endInt, ptrInt);
            if (unitBytes(cast<eco::SpanCursorType>(op.getCursor().getType())) == 2)
                avail = LLVM::LShrOp::create(rewriter, loc, avail,
                                             LLVM::ConstantOp::create(rewriter, loc, i64, 1));
        }

        Value count = adaptor.getCount();
        if (count.getType() != i64)
            count = LLVM::ZExtOp::create(rewriter, loc, i64, count);

        Value ok = LLVM::ICmpOp::create(rewriter,
            loc, LLVM::ICmpPredicate::ule, count, avail);

        rewriter.replaceOp(op, ok);
        return success();
    }
};

/**
 * Lowers eco.span.advance: an index cursor's position plus `count`, or a byte
 * cursor's pointer `count` bytes on.
 */
struct SpanAdvanceOpLowering : public OpConversionPattern<eco::SpanAdvanceOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanAdvanceOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Type cursorType = getTypeConverter()->convertType(op.getType());
        Value n = adaptor.getCount();
        if (n.getType() != i64)
            n = LLVM::ZExtOp::create(rewriter, loc, i64, n);
        if (isIndexCursorValue(op.getCursor())) {
            Value pos = LLVM::AddOp::create(rewriter, loc, i64,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 0), n);
            rewriter.replaceOp(op, createIndexCursor(rewriter, loc, pos,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 1), cursorType));
        } else {
            auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
            rewriter.replaceOp(op, advanceCursor(rewriter, loc, adaptor.getCursor(),
                                                 unitsToBytes(rewriter, loc, n, ct), cursorType));
        }
        return success();
    }
};

/**
 * Lowers eco.span.write to a store of the value's low byte and a cursor one
 * byte further on.
 */
struct SpanWriteOpLowering : public OpConversionPattern<eco::SpanWriteOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanWriteOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanWriteOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getType());

        if (isIndexCursorValue(op.getCursor())) {
            // An array cursor: a store at the position, then the position one on.
            Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
            storeArraySlot(rewriter, loc, rt, adaptor.getBuffer(), pos, adaptor.getValue(),
                           op.getValue().getType(), op->hasAttr(kFreshBuilderAttr), ArrayAttr());
            Value next = LLVM::AddOp::create(rewriter, loc, pos,
                LLVM::ConstantOp::create(rewriter, loc, rewriter.getI64Type(), 1));
            rewriter.replaceOp(op, createIndexCursor(rewriter, loc, next,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 1), cursorType));
            return success();
        }

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        int64_t w = unitBytes(cast<eco::SpanCursorType>(op.getCursor().getType()));
        Type unitTy = w == 2 ? rewriter.getI16Type() : rewriter.getI8Type();

        Value unit = LLVM::TruncOp::create(rewriter, loc, unitTy, adaptor.getValue());

        LLVM::StoreOp::create(rewriter, loc, unit, ptr);

        Value one = LLVM::ConstantOp::create(rewriter,
            loc, rewriter.getI32Type(), w);
        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(),
                                        one, cursorType);

        rewriter.replaceOp(op, newCursor);
        return success();
    }
};

/**
 * Lowers eco.span.write_scalar to an unaligned store of the value as the
 * scalar, and a cursor the scalar's width further on. An integer is truncated
 * to the width (a signed and an unsigned scalar of one width store the same
 * bits); an f32 is rounded from the f64.
 *
 * The bytes are swapped for big-endian and stored as they are otherwise, so
 * the result is right only on a little-endian target.
 */
struct SpanWriteScalarOpLowering : public OpConversionPattern<eco::SpanWriteScalarOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanWriteScalarOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getType());
        bool bigEndian = op.getEndian() == eco::SpanEndian::BE;

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        Value stored;
        int width;
        switch (op.getScalar()) {
        case eco::SpanScalar::U16:
        case eco::SpanScalar::I16:
        case eco::SpanScalar::U32:
        case eco::SpanScalar::I32: {
            bool is16 = op.getScalar() == eco::SpanScalar::U16 ||
                        op.getScalar() == eco::SpanScalar::I16;
            width = is16 ? 2 : 4;
            stored = LLVM::TruncOp::create(rewriter,
                loc, is16 ? rewriter.getI16Type() : rewriter.getI32Type(), adaptor.getValue());
            if (bigEndian)
                stored = LLVM::ByteSwapOp::create(rewriter, loc, stored);
            break;
        }
        case eco::SpanScalar::F32: {
            width = 4;
            Value val32 = LLVM::FPTruncOp::create(rewriter,
                loc, rewriter.getF32Type(), adaptor.getValue());
            // Bitcast f32 to i32 for byte swapping
            Value asInt = LLVM::BitcastOp::create(rewriter,
                loc, rewriter.getI32Type(), val32);
            if (bigEndian)
                asInt = LLVM::ByteSwapOp::create(rewriter, loc, asInt);
            stored = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF32Type(), asInt);
            break;
        }
        case eco::SpanScalar::F64: {
            width = 8;
            // Bitcast f64 to i64 for byte swapping
            Value asInt = LLVM::BitcastOp::create(rewriter,
                loc, rewriter.getI64Type(), adaptor.getValue());
            if (bigEndian)
                asInt = LLVM::ByteSwapOp::create(rewriter, loc, asInt);
            stored = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF64Type(), asInt);
            break;
        }
        case eco::SpanScalar::I8:
            return rewriter.notifyMatchFailure(op, "one-byte write_scalar (the verifier rejects it)");
        }

        LLVM::StoreOp::create(rewriter, loc, stored, ptr, /*alignment=*/1);

        Value widthVal = LLVM::ConstantOp::create(rewriter,
            loc, rewriter.getI32Type(), width);
        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(),
                                        widthVal, cursorType);

        rewriter.replaceOp(op, newCursor);
        return success();
    }
};

/**
 * Lowers eco.span.copy to one memcpy of `count` elements and both cursors that
 * many elements further on. For bytes, between the raw cursors; for an array,
 * between the slots at the cursors' positions, each base resolved once, after
 * which a boxed destination's length covers the copied slots (SPAN_005).
 */
struct SpanCopyOpLowering : public OpConversionPattern<eco::SpanCopyOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanCopyOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanCopyOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Type cursorType = getTypeConverter()->convertType(op.getDstResult().getType());
        Value n = adaptor.getCount();
        Value n64 = n.getType() == i64 ? n : LLVM::ZExtOp::create(rewriter, loc, i64, n).getResult();

        if (isIndexCursorValue(op.getDstCursor())) {
            Value dpos = indexCursorField(rewriter, loc, adaptor.getDstCursor(), 0);
            Value spos = indexCursorField(rewriter, loc, adaptor.getSrcCursor(), 0);
            bool fresh = op->hasAttr(kFreshBuilderAttr);
            Value dst = arraySlotPtr(rewriter, loc, rt, adaptor.getDst(), dpos, fresh);
            Value src = arraySlotPtr(rewriter, loc, rt, adaptor.getSrc(), spos);
            Value bytes = LLVM::MulOp::create(rewriter, loc, i64, n64,
                LLVM::ConstantOp::create(rewriter, loc, i64, static_cast<int64_t>(layout::PtrSize)));
            LLVM::MemcpyOp::create(rewriter, loc, dst, src, bytes, /*isVolatile=*/false);
            Value dnext = LLVM::AddOp::create(rewriter, loc, i64, dpos, n64);
            Value snext = LLVM::AddOp::create(rewriter, loc, i64, spos, n64);
            if (cast<eco::SpanCursorType>(op.getDstCursor().getType()).getElem() == eco::SpanElem::Boxed) {
                // The length is raised only when something was copied: a zero copy into
                // an empty builder leaves the length the builder has.
                Value lenPtr = arrayFieldPtr(rewriter, loc, rt, adaptor.getDst(),
                    LLVM::ConstantOp::create(rewriter, loc, i64,
                                             static_cast<int64_t>(layout::ArrayLengthOffset)),
                    fresh);
                Value old = LLVM::ZExtOp::create(rewriter, loc, i64,
                    LLVM::LoadOp::create(rewriter, loc, rewriter.getI32Type(), lenPtr, 4));
                Value grows = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::ugt, dnext, old);
                Value len = LLVM::SelectOp::create(rewriter, loc, grows, dnext, old);
                LLVM::StoreOp::create(rewriter, loc,
                    LLVM::TruncOp::create(rewriter, loc, rewriter.getI32Type(), len), lenPtr, 4);
            }
            rewriter.replaceOp(op, {
                createIndexCursor(rewriter, loc, dnext,
                    indexCursorField(rewriter, loc, adaptor.getDstCursor(), 1), cursorType),
                createIndexCursor(rewriter, loc, snext,
                    indexCursorField(rewriter, loc, adaptor.getSrcCursor(), 1), cursorType)});
            return success();
        }

        Value dptr = extractPtr(rewriter, loc, adaptor.getDstCursor());
        Value sptr = extractPtr(rewriter, loc, adaptor.getSrcCursor());
        Value nb = unitsToBytes(rewriter, loc, n64, cast<eco::SpanCursorType>(op.getDstCursor().getType()));
        LLVM::MemcpyOp::create(rewriter, loc, dptr, sptr, nb, /*isVolatile=*/false);
        rewriter.replaceOp(op, {
            advanceCursor(rewriter, loc, adaptor.getDstCursor(), nb, cursorType),
            advanceCursor(rewriter, loc, adaptor.getSrcCursor(), nb, cursorType)});
        return success();
    }
};

/**
 * Lowers eco.span.fill on an array builder to `eco_array_fill` with the value's
 * slot word, and the cursor `count` elements on.
 */
struct SpanFillOpLowering : public OpConversionPattern<eco::SpanFillOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanFillOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanFillOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Type valueType = op.getValue().getType();
        Value v = adaptor.getValue();
        Value word;
        if (isa<eco::ValueType>(valueType))
            word = eco::detail::heapStoreValueToI64(rewriter, loc, v);
        else if (valueType.isF64())
            word = LLVM::BitcastOp::create(rewriter, loc, i64, v);
        else if (eco::isEcoCharType(valueType))
            word = LLVM::ZExtOp::create(rewriter, loc, i64, v);
        else
            word = v;
        Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
        LLVM::CallOp::create(rewriter, loc, rt.arrayFill,
                             ValueRange{adaptor.getBuffer(), pos, adaptor.getCount(), word});
        Value next = LLVM::AddOp::create(rewriter, loc, i64, pos, adaptor.getCount());
        rewriter.replaceOp(op, createIndexCursor(rewriter, loc, next,
            indexCursorField(rewriter, loc, adaptor.getCursor(), 1),
            getTypeConverter()->convertType(op.getResult().getType())));
        return success();
    }
};

/**
 * Lowers eco.string.utf8_encode to a call of `elm_utf8_copy`, and a cursor
 * advanced by the byte count it returns.
 */
struct StringUtf8EncodeOpLowering : public OpConversionPattern<eco::StringUtf8EncodeOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    StringUtf8EncodeOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                               const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::StringUtf8EncodeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getType());

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());

        auto copyCall = LLVM::CallOp::create(rewriter,
            loc, rt.utf8Copy, ValueRange{adaptor.getString(), ptr});
        Value bytesWritten = copyCall.getResult();

        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(),
                                        bytesWritten, cursorType);

        rewriter.replaceOp(op, newCursor);
        return success();
    }
};

/**
 * Lowers an op whose only operand is a heap value and whose only result is an
 * i32, eco.string.utf8_width or eco.bytes.encoder_width (whichever `OpT` is),
 * to a call of `fn` on that value: `elm_utf8_width` or `elm_encoder_size`, the
 * runtime walker that measures an encoder tree's width in bytes.
 */
template <typename OpT>
struct WidthCallOpLowering : public OpConversionPattern<OpT> {
    LLVM::LLVMFuncOp fn;
    // Creates the pattern calling `fn`.
    WidthCallOpLowering(const TypeConverter &tc, MLIRContext *ctx, LLVM::LLVMFuncOp fn)
        : OpConversionPattern<OpT>(tc, ctx), fn(fn) {}

    LogicalResult
    matchAndRewrite(OpT op, typename OpT::Adaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto result = LLVM::CallOp::create(rewriter,
            op.getLoc(), fn, ValueRange{adaptor.getOperands()[0]});
        rewriter.replaceOp(op, result.getResult());
        return success();
    }
};

/**
 * Lowers eco.bytes.encoder_write to a call of `elm_encoder_write_into` at the
 * cursor's current pointer, and a cursor advanced by the byte count it
 * returns.
 *
 * `mayCollect` does not count this op as a GC point, so the walker must not
 * run a GC.
 */
struct BytesEncoderWriteOpLowering : public OpConversionPattern<eco::BytesEncoderWriteOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    BytesEncoderWriteOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                                const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::BytesEncoderWriteOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getType());

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());

        auto writeCall = LLVM::CallOp::create(rewriter,
            loc, rt.encoderWriteInto, ValueRange{adaptor.getEncoder(), ptr});
        Value bytesWritten = writeCall.getResult();

        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(),
                                        bytesWritten, cursorType);

        rewriter.replaceOp(op, newCursor);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Read Operations Lowering (Decoder)
//===----------------------------------------------------------------------===//
//
// Each fixed-width read loads its bytes one at a time and assembles them in
// the requested byte order, so it is independent of the target's endianness
// and alignment. Integers are widened to i64 and floats to f64, and each read
// yields the value and a cursor past it. No read checks the end; a preceding
// eco.span.require is what checks the end.

/**
 * Lowers eco.span.read to a byte load zero-extended to i64.
 */
struct SpanReadOpLowering : public OpConversionPattern<eco::SpanReadOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanReadOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanReadOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());

        if (isIndexCursorValue(op.getCursor())) {
            // An array cursor: the slot at the position, then the position one on.
            Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
            Value x = loadArraySlot(rewriter, loc, rt, adaptor.getBuffer(), pos, op.getValue().getType(),
                                    getTypeConverter(), /*resolved=*/false, ArrayAttr());
            Value next = LLVM::AddOp::create(rewriter, loc, pos,
                LLVM::ConstantOp::create(rewriter, loc, rewriter.getI64Type(), 1));
            rewriter.replaceOp(op, {x, createIndexCursor(rewriter, loc, next,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 1), cursorType)});
            return success();
        }

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        int64_t w = unitBytes(cast<eco::SpanCursorType>(op.getCursor().getType()));
        Type unitTy = w == 2 ? rewriter.getI16Type() : rewriter.getI8Type();

        Value unit = LLVM::LoadOp::create(rewriter, loc, unitTy, ptr);

        Value value = LLVM::ZExtOp::create(rewriter, loc, rewriter.getI64Type(), unit);

        Value one = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(), w);
        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(), one, cursorType);

        rewriter.replaceOp(op, {value, newCursor});
        return success();
    }
};

// Returns the `n` bytes at `ptr` assembled into an integer of type `intType`
// (n bits wide in all), the byte at `ptr` most significant when `bigEndian`.
// Used by the 4- and 8-byte reads.
static Value loadBytesAsInt(OpBuilder &builder, Location loc, Value ptr, int n,
                            Type intType, bool bigEndian) {
    SmallVector<Value, 8> bytes;
    for (int i = 0; i < n; ++i) {
        Value offset = LLVM::ConstantOp::create(builder, loc, builder.getI32Type(), i);
        Value ptrI = LLVM::GEPOp::create(builder,
            loc, ptr.getType(), builder.getI8Type(), ptr, offset);
        bytes.push_back(LLVM::LoadOp::create(builder, loc, builder.getI8Type(), ptrI));
    }

    Value val = LLVM::ConstantOp::create(builder, loc, intType, 0);
    for (int i = 0; i < n; ++i) {
        int byteIdx = bigEndian ? i : (n - 1 - i);
        Value ext = LLVM::ZExtOp::create(builder, loc, intType, bytes[byteIdx]);
        int shift = (n - 1 - i) * 8;
        if (shift > 0) {
            Value shiftAmt = LLVM::ConstantOp::create(builder, loc, intType, shift);
            ext = LLVM::ShlOp::create(builder, loc, ext, shiftAmt);
        }
        val = LLVM::OrOp::create(builder, loc, val, ext);
    }
    return val;
}

/**
 * Lowers eco.span.read_scalar to the scalar read at the cursor and a cursor
 * past it: i8 a byte load sign-extended to i64; u16 and i16 a 16-bit value
 * and u32 and i32 a 32-bit value, zero- or sign-extended to i64; f32 a 32-bit
 * pattern read as f32 and extended to f64; f64 a 64-bit pattern read as f64.
 */
struct SpanReadScalarOpLowering : public OpConversionPattern<eco::SpanReadScalarOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanReadScalarOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());
        bool bigEndian = op.getEndian() == eco::SpanEndian::BE;
        auto i64 = rewriter.getI64Type();

        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        Value value;
        int width;
        switch (op.getScalar()) {
        case eco::SpanScalar::I8: {
            width = 1;
            Value byte = LLVM::LoadOp::create(rewriter, loc, rewriter.getI8Type(), ptr);
            value = LLVM::SExtOp::create(rewriter, loc, i64, byte);
            break;
        }
        case eco::SpanScalar::U16:
        case eco::SpanScalar::I16: {
            width = 2;
            Value b0 = LLVM::LoadOp::create(rewriter, loc, rewriter.getI8Type(), ptr);
            Value oneVal = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(), 1);
            Value ptr1 = LLVM::GEPOp::create(rewriter,
                loc, ptr.getType(), rewriter.getI8Type(), ptr, oneVal);
            Value b1 = LLVM::LoadOp::create(rewriter, loc, rewriter.getI8Type(), ptr1);

            Value b0_16 = LLVM::ZExtOp::create(rewriter, loc, rewriter.getI16Type(), b0);
            Value b1_16 = LLVM::ZExtOp::create(rewriter, loc, rewriter.getI16Type(), b1);

            Value eight = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI16Type(), 8);
            Value val16;
            if (bigEndian) {
                // Big-endian: (b0 << 8) | b1
                Value shifted = LLVM::ShlOp::create(rewriter, loc, b0_16, eight);
                val16 = LLVM::OrOp::create(rewriter, loc, shifted, b1_16);
            } else {
                // Little-endian: (b1 << 8) | b0
                Value shifted = LLVM::ShlOp::create(rewriter, loc, b1_16, eight);
                val16 = LLVM::OrOp::create(rewriter, loc, shifted, b0_16);
            }
            if (op.getScalar() == eco::SpanScalar::U16)
                value = LLVM::ZExtOp::create(rewriter, loc, i64, val16);
            else
                value = LLVM::SExtOp::create(rewriter, loc, i64, val16);
            break;
        }
        case eco::SpanScalar::U32:
        case eco::SpanScalar::I32:
        case eco::SpanScalar::F32: {
            width = 4;
            Value val32 = loadBytesAsInt(rewriter, loc, ptr, 4, rewriter.getI32Type(), bigEndian);
            if (op.getScalar() == eco::SpanScalar::U32) {
                value = LLVM::ZExtOp::create(rewriter, loc, i64, val32);
            } else if (op.getScalar() == eco::SpanScalar::I32) {
                value = LLVM::SExtOp::create(rewriter, loc, i64, val32);
            } else {
                Value f32Val = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF32Type(), val32);
                value = LLVM::FPExtOp::create(rewriter, loc, rewriter.getF64Type(), f32Val);
            }
            break;
        }
        case eco::SpanScalar::F64: {
            width = 8;
            Value val64 = loadBytesAsInt(rewriter, loc, ptr, 8, i64, bigEndian);
            value = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF64Type(), val64);
            break;
        }
        }

        Value widthVal = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(), width);
        Value newCursor = advanceCursor(rewriter, loc, adaptor.getCursor(), widthVal, cursorType);

        rewriter.replaceOp(op, {value, newCursor});
        return success();
    }
};

// Returns the converted form of the buffer `gc` found for `cursor`, or a null
// value when it found none.
static Value convertedBufferOf(SpanGCSafety &gc, Value cursor,
                               ConversionPatternRewriter &rewriter) {
    Value buffer = gc.bufferOf(cursor);
    return buffer ? rewriter.getRemappedValue(buffer) : Value();
}

// Returns the i64 offsets of a lowered `cursor`'s current and end pointers
// from `data`, the start of its buffer's body.
static std::pair<Value, Value> cursorOffsets(OpBuilder &builder, Location loc,
                                             Value cursor, Value data) {
    auto i64 = builder.getI64Type();
    Value base = LLVM::PtrToIntOp::create(builder, loc, i64, data);
    Value ptr = LLVM::PtrToIntOp::create(builder, loc, i64, extractPtr(builder, loc, cursor));
    Value end = LLVM::PtrToIntOp::create(builder, loc, i64, extractEnd(builder, loc, cursor));
    return {LLVM::SubOp::create(builder, loc, ptr, base),
            LLVM::SubOp::create(builder, loc, end, base)};
}

/**
 * Lowers eco.span.cursor_offsets to the cursor's two offsets from the start of
 * its buffer's body.
 */
struct SpanCursorOffsetsOpLowering : public OpConversionPattern<eco::SpanCursorOffsetsOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanCursorOffsetsOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                                const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanCursorOffsetsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value data = bufferData(rewriter, loc, rt, cast<eco::SpanCursorType>(op.getCursor().getType()),
                                adaptor.getBuffer());
        auto [pos, end] = cursorOffsets(rewriter, loc, adaptor.getCursor(), data);
        rewriter.replaceOp(op, {pos, end});
        return success();
    }
};

/**
 * Lowers eco.span.cursor_rebase to a cursor at the given offsets from the
 * start of the buffer's body, as the body is at that point.
 */
struct SpanCursorRebaseOpLowering : public OpConversionPattern<eco::SpanCursorRebaseOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanCursorRebaseOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                               const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanCursorRebaseOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value data = bufferData(rewriter, loc, rt, cast<eco::SpanCursorType>(op.getType()),
                                adaptor.getBuffer());
        Value ptr = LLVM::GEPOp::create(rewriter,
            loc, data.getType(), rewriter.getI8Type(), data, adaptor.getPos());
        Value end = LLVM::GEPOp::create(rewriter,
            loc, data.getType(), rewriter.getI8Type(), data, adaptor.getEnd());
        Type cursorType = getTypeConverter()->convertType(op.getType());
        rewriter.replaceOp(op, createCursor(rewriter, loc, ptr, end, cursorType));
        return success();
    }
};

/**
 * Lowers eco.span.builder_end to a call of `elm_bytebuffer_builder_end` on the
 * buffer, which clears its builder bit.
 */
struct SpanBuilderEndOpLowering : public OpConversionPattern<eco::SpanBuilderEndOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanBuilderEndOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                             const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanBuilderEndOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        LLVM::CallOp::create(rewriter, op.getLoc(), rt.builderEnd,
                             ValueRange{adaptor.getBuffer()});
        rewriter.eraseOp(op);
        return success();
    }
};

/**
 * Lowers eco.span.finish. For the bytes family the publication point needs no
 * code; its use of the final cursor already placed any builder_end (SPAN_003).
 * For an array cursor it calls eco_array_builder_finish with the cursor's end,
 * which sets the length and clears the builder bit.
 */
struct SpanFinishOpLowering : public OpConversionPattern<eco::SpanFinishOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanFinishOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanFinishOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (ct.getFamily() == eco::SpanFamily::Chunk) {
            // A ListBacking: clear the builder bit (HEAP_BUILDER_003); `hd` stays 0 (plans/eco-span-05).
            auto loc = op.getLoc();
            auto i32 = rewriter.getI32Type();
            Value base = LLVM::CallOp::create(rewriter, loc, rt.resolveFwd, ValueRange{adaptor.getBuffer()}).getResult();
            Value w = LLVM::LoadOp::create(rewriter, loc, i32, base, 8);
            Value cleared = LLVM::AndOp::create(rewriter, loc, i32, w,
                LLVM::ConstantOp::create(rewriter, loc, i32, static_cast<int32_t>(0x7FFFFFFF)));
            LLVM::StoreOp::create(rewriter, loc, cleared, base, 8);
        } else if (isIndexCursorValue(op.getCursor())) {
            auto loc = op.getLoc();
            Value end = indexCursorField(rewriter, loc, adaptor.getCursor(), 1);
            LLVM::CallOp::create(rewriter, loc, rt.arrayBuilderFinish,
                                 ValueRange{adaptor.getBuffer(), end});
        }
        rewriter.eraseOp(op);
        return success();
    }
};

// Lowers a String eco.span.extract or eco.span.view: `helper` (eco_string_extract
// or eco_string_view) on the cursor's unit offset in `buffer` and `count`, then the
// cursor `count` units on, rebuilt from `buffer` after the call, which may collect
// (RS4GC relocates `buffer`). Returns the new String and the new cursor.
static SmallVector<Value, 2> lowerStringSub(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt,
                                            LLVM::LLVMFuncOp helper, eco::SpanCursorType ct,
                                            Value buffer, Value cursor, Value count64,
                                            Type cursorType) {
    auto i64 = b.getI64Type();
    Value w = LLVM::ConstantOp::create(b, loc, i64, unitBytes(ct));
    Value data0 = bufferData(b, loc, rt, ct, buffer);
    auto [posB, endB] = cursorOffsets(b, loc, cursor, data0);
    Value pos = LLVM::UDivOp::create(b, loc, i64, posB, w);
    Value str = LLVM::CallOp::create(b, loc, helper, ValueRange{buffer, pos, count64}).getResult();
    Value data1 = bufferData(b, loc, rt, ct, buffer);
    Value nextB = LLVM::AddOp::create(b, loc, i64, posB, LLVM::MulOp::create(b, loc, i64, count64, w));
    Value ptr = LLVM::GEPOp::create(b, loc, data1.getType(), b.getI8Type(), data1, nextB);
    Value end = LLVM::GEPOp::create(b, loc, data1.getType(), b.getI8Type(), data1, endB);
    return {str, createCursor(b, loc, ptr, end, cursorType)};
}

/**
 * Lowers eco.span.view on a String cursor to `eco_string_view` (lowerStringSub).
 */
struct SpanViewOpLowering : public OpConversionPattern<eco::SpanViewOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanViewOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanViewOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Value n = adaptor.getCount();
        if (n.getType() != i64)
            n = LLVM::ZExtOp::create(rewriter, loc, i64, n);
        rewriter.replaceOp(op, lowerStringSub(rewriter, loc, rt, rt.stringView,
                                              cast<eco::SpanCursorType>(op.getCursor().getType()),
                                              adaptor.getBuffer(), adaptor.getCursor(), n,
                                              getTypeConverter()->convertType(op.getResult().getType())));
        return success();
    }
};

/**
 * Lowers eco.string.shape to the `__eco_string_shape_inline` marker (0 Empty, 1
 * UTF-8, 2 flat UTF-16, 3 rope), eco.string.width to `shape >= 2` (a rope reports
 * UTF-16, as SPAN_009 has it) and eco.string.flat to
 * `eco_string_flat(s)`.
 */
struct StringWidthOpLowering : public OpConversionPattern<eco::StringWidthOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    StringWidthOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::StringWidthOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value w = LLVM::CallOp::create(rewriter, loc, rt.stringShape,
                                       ValueRange{adaptor.getString()}).getResult();
        Value two = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(), 2);
        rewriter.replaceOp(op, LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::uge, w, two));
        return success();
    }
};

struct StringShapeOpLowering : public OpConversionPattern<eco::StringShapeOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    StringShapeOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::StringShapeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.stringShape,
                                                    ValueRange{adaptor.getString()}).getResult());
        return success();
    }
};

// Lowers eco.string.utf8_enabled to a call of the gc-leaf eco_utf8_strings_enabled (an i8), tested against 0.
struct StringUtf8EnabledOpLowering : public OpConversionPattern<eco::StringUtf8EnabledOp> {
    const SpanRuntimeFuncs &rt;
    StringUtf8EnabledOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::StringUtf8EnabledOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value v = LLVM::CallOp::create(rewriter, loc, rt.utf8Enabled, ValueRange{}).getResult();
        Value z = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI8Type(), 0);
        rewriter.replaceOp(op, LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::ne, v, z).getResult());
        return success();
    }
};

// Lowers eco.string.ascii_unit to a call of the gc-leaf eco_ascii_unit_string (P8.2), which EcoBackend turns into a
// load of the table entry.
struct StringAsciiUnitOpLowering : public OpConversionPattern<eco::StringAsciiUnitOp> {
    const SpanRuntimeFuncs &rt;
    StringAsciiUnitOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::StringAsciiUnitOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.asciiUnit,
                                                    ValueRange{adaptor.getUnit()}).getResult());
        return success();
    }
};

struct StringFlatOpLowering : public OpConversionPattern<eco::StringFlatOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    StringFlatOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::StringFlatOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.stringFlat,
                                                    ValueRange{adaptor.getString()}).getResult());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// List nodes (plans/eco-span-05)
//===----------------------------------------------------------------------===//

// Returns the i64 word at byte `off` of the heap object `obj`, read through the forwarding check.
static Value loadNodeWord(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value obj, int64_t off,
                          Type t = Type()) {
    Value ptr = arrayFieldPtr(b, loc, rt, obj, LLVM::ConstantOp::create(b, loc, b.getI64Type(), off));
    Type ty = t ? t : b.getI64Type();
    return LLVM::LoadOp::create(b, loc, ty, ptr, ty.isInteger(32) ? 4 : 8);
}

// Converts the i64 word `w` of a slot to SSA type `valueType`: a boxed value through the slot-cast barrier, a
// Float bitcast, a Char truncated.
static Value slotWordAs(OpBuilder &b, Location loc, Value w, Type valueType, const TypeConverter *tc) {
    if (isa<eco::ValueType>(valueType))
        return eco::detail::heapLoadI64ToValue(b, loc, w);
    if (valueType.isF64())
        return LLVM::BitcastOp::create(b, loc, b.getF64Type(), w);
    if (eco::isEcoCharType(valueType))
        return LLVM::TruncOp::create(b, loc, tc->convertType(valueType), w);
    return w;
}

/** Lowers eco.list.node_kind to the `__eco_list_node_kind_inline` marker (EcoBackend expands it). */
struct ListNodeKindOpLowering : public OpConversionPattern<eco::ListNodeKindOp> {
    const SpanRuntimeFuncs &rt;
    ListNodeKindOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListNodeKindOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.listNodeKind,
                                                    ValueRange{adaptor.getNode()}).getResult());
        return success();
    }
};

/** Lowers eco.list.cons_head: the word at 8 as the result's type. */
struct ListConsHeadOpLowering : public OpConversionPattern<eco::ListConsHeadOp> {
    const SpanRuntimeFuncs &rt;
    ListConsHeadOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListConsHeadOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        Value w = loadNodeWord(rewriter, op.getLoc(), rt, adaptor.getNode(), layout::ConsHeadOffset);
        rewriter.replaceOp(op, slotWordAs(rewriter, op.getLoc(), w, op.getHead().getType(), getTypeConverter()));
        return success();
    }
};

/** Lowers eco.list.cons_tail: the word at 16, through the slot-cast barrier. */
struct ListConsTailOpLowering : public OpConversionPattern<eco::ListConsTailOp> {
    const SpanRuntimeFuncs &rt;
    ListConsTailOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListConsTailOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        Value w = loadNodeWord(rewriter, op.getLoc(), rt, adaptor.getNode(), layout::ConsTailOffset);
        rewriter.replaceOp(op, eco::detail::heapLoadI64ToValue(rewriter, op.getLoc(), w));
        return success();
    }
};

/** Lowers eco.list.chunk: a ConsChunk's backing (8), offset (u32 at 16), len (u32 at 20) and next (24). */
struct ListChunkOpLowering : public OpConversionPattern<eco::ListChunkOp> {
    const SpanRuntimeFuncs &rt;
    ListChunkOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListChunkOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type(), i32 = rewriter.getI32Type();
        Value node = adaptor.getNode();
        Value backing = eco::detail::heapLoadI64ToValue(rewriter, loc, loadNodeWord(rewriter, loc, rt, node, 8));
        Value off = LLVM::ZExtOp::create(rewriter, loc, i64, loadNodeWord(rewriter, loc, rt, node, 16, i32));
        Value len = LLVM::ZExtOp::create(rewriter, loc, i64, loadNodeWord(rewriter, loc, rt, node, 20, i32));
        Value next = eco::detail::heapLoadI64ToValue(rewriter, loc, loadNodeWord(rewriter, loc, rt, node, 24));
        rewriter.replaceOp(op, {backing, off, len, next});
        return success();
    }
};

/**
 * Lowers eco.list.make_chunk to an inline 32-byte allocation (`__eco_alloc_inline`) and the stores of every
 * field straight after it (HEAP_034(b)): the header (Tag_ConsChunk, the kind, size 0), the backing and next
 * through the slot-cast barrier, offset and len as u32.
 */
struct ListMakeChunkOpLowering : public OpConversionPattern<eco::ListMakeChunkOp> {
    const SpanRuntimeFuncs &rt;
    ListMakeChunkOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListMakeChunkOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type(), i32 = rewriter.getI32Type(), i8 = rewriter.getI8Type();
        auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
        namespace ve = eco::detail::value_enc;
        // The pointer words after the allocation (a raw word must not be live across a GC point,
        // REP_LLVM_001(a)); the slot-cast barriers between the bump and the stores are gc-leaf (HEAP_034(b)).
        Value obj = LLVM::CallOp::create(rewriter, loc, rt.allocInline,
                                         ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, 32)}).getResult();
        Value bw = eco::detail::heapStoreValueToI64(rewriter, loc, adaptor.getBacking());
        Value nw = eco::detail::heapStoreValueToI64(rewriter, loc, adaptor.getNext());
        auto at = [&](int64_t off) {
            return LLVM::GEPOp::create(rewriter, loc, hptrTy, i8, obj,
                                       ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, off)});
        };
        uint64_t hdr = ve::composeHeader(ve::TagConsChunk, static_cast<uint64_t>(op.getKind()), 0);
        LLVM::StoreOp::create(rewriter, loc, LLVM::ConstantOp::create(rewriter, loc, i64, static_cast<int64_t>(hdr)),
                              obj, 8);
        auto s1 = LLVM::StoreOp::create(rewriter, loc, bw, at(8), 8);
        s1->setAttr("eco.boxed_slot", rewriter.getUnitAttr());
        LLVM::StoreOp::create(rewriter, loc, LLVM::TruncOp::create(rewriter, loc, i32, adaptor.getOffset()), at(16), 4);
        LLVM::StoreOp::create(rewriter, loc, LLVM::TruncOp::create(rewriter, loc, i32, adaptor.getLen()), at(20), 4);
        auto s2 = LLVM::StoreOp::create(rewriter, loc, nw, at(24), 8);
        s2->setAttr("eco.boxed_slot", rewriter.getUnitAttr());
        rewriter.replaceOp(op, obj);
        return success();
    }
};

// Lowers eco.string.rest_view (plans/native-vs-js-gaps.md N5) straight-line, as StringOps::unconsRest builds
// the rest of a String: a StringSlice of a UTF-16 form or a UTF-8 view of a UTF-8 form, 24 bytes, allocated
// inline (HEAP_034), sharing the units with the root base. The tag and the old offset are scalars read before
// the bump; the base word is read after it from the String resolved again, since RS4GC relocates the String
// across the bump's slow path and a raw word must not be live across it (REP_LLVM_001(a)). A slice's or view's
// base is its own base, anything else's is itself (a large String's header, never its body, HEAP_026). The
// offset load selects its address too: a 16-byte leaf has nothing at +16, and every String form is at least 16
// bytes, so +8 is in bounds. Between the bump and the stores everything is gc-leaf (HEAP_034(b)).
struct StringRestViewOpLowering : public OpConversionPattern<eco::StringRestViewOp> {
    const SpanRuntimeFuncs &rt;
    StringRestViewOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::StringRestViewOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type(), i32 = rewriter.getI32Type(), i8 = rewriter.getI8Type();
        auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
        namespace ve = eco::detail::value_enc;
        auto c64 = [&](int64_t v) { return LLVM::ConstantOp::create(rewriter, loc, i64, v); };
        auto c32 = [&](int64_t v) { return LLVM::ConstantOp::create(rewriter, loc, i32, v); };
        auto at = [&](Value p, int64_t off) {
            return LLVM::GEPOp::create(rewriter, loc, hptrTy, i8, p, ValueRange{c64(off)});
        };
        Value s = adaptor.getString();
        Value b0 = LLVM::CallOp::create(rewriter, loc, rt.resolveFwd, ValueRange{s}).getResult();
        Value hdr = LLVM::LoadOp::create(rewriter, loc, i32, b0, 8);
        Value tag = LLVM::AndOp::create(rewriter, loc, hdr, c32((1 << ve::TagBits) - 1));
        auto isTag = [&](int64_t t) { return LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::eq, tag, c32(t)); };
        Value isView8 = isTag(ve::TagStringUtf8View);
        Value isView = LLVM::OrOp::create(rewriter, loc, isTag(ve::TagStringSlice), isView8);
        Value isU8 = LLVM::OrOp::create(rewriter, loc, isTag(ve::TagStringUtf8Leaf), isView8);
        Value offRaw = LLVM::LoadOp::create(rewriter, loc, i32,
                                            LLVM::SelectOp::create(rewriter, loc, isView, at(b0, 16), b0), 4);
        Value off0 = LLVM::SelectOp::create(rewriter, loc, isView, offRaw, c32(0));
        Value obj = LLVM::CallOp::create(rewriter, loc, rt.allocInline, ValueRange{c64(24)}).getResult();
        Value b1 = LLVM::CallOp::create(rewriter, loc, rt.resolveFwd, ValueRange{s}).getResult();
        Value w8 = LLVM::LoadOp::create(rewriter, loc, i64, at(b1, 8), 8);
        Value baseVal = LLVM::SelectOp::create(rewriter, loc, isView, eco::detail::heapLoadI64ToValue(rewriter, loc, w8), s);
        Value bw = eco::detail::heapStoreValueToI64(rewriter, loc, baseVal);
        Value hdrW = LLVM::OrOp::create(rewriter, loc,
            LLVM::SelectOp::create(rewriter, loc, isU8,
                                   c64(static_cast<int64_t>(ve::composeHeader(ve::TagStringUtf8View, 0, 0))),
                                   c64(static_cast<int64_t>(ve::composeHeader(ve::TagStringSlice, 0, 0)))),
            LLVM::ShlOp::create(rewriter, loc, adaptor.getLength(), c64(ve::HeaderSizeShift)));
        LLVM::StoreOp::create(rewriter, loc, hdrW, obj, 8);
        auto sb = LLVM::StoreOp::create(rewriter, loc, bw, at(obj, 8), 8);
        sb->setAttr("eco.boxed_slot", rewriter.getUnitAttr());
        // The offset (u32) and a zero hash slot (u32) as one little-endian word.
        Value offNew = LLVM::AddOp::create(rewriter, loc, LLVM::ZExtOp::create(rewriter, loc, i64, off0), adaptor.getUsed());
        LLVM::StoreOp::create(rewriter, loc, LLVM::AndOp::create(rewriter, loc, offNew, c64(0xFFFFFFFFll)), at(obj, 16), 8);
        rewriter.replaceOp(op, obj);
        return success();
    }
};

// Returns `c & 0xFC00 == tag` for an i32 `c`: a high (0xD800) or low (0xDC00)
// surrogate test.
static Value surrogateIs(OpBuilder &b, Location loc, Value c, int64_t tag) {
    auto i32 = b.getI32Type();
    Value m = LLVM::AndOp::create(b, loc, c, LLVM::ConstantOp::create(b, loc, i32, 0xFC00));
    return LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::eq, m,
                                LLVM::ConstantOp::create(b, loc, i32, tag));
}

// Returns the code point of the surrogate pair `hi`, `lo` (i32s).
static Value combinePair(OpBuilder &b, Location loc, Value hi, Value lo) {
    auto i32 = b.getI32Type();
    auto c = [&](int64_t v) { return LLVM::ConstantOp::create(b, loc, i32, v); };
    Value h = LLVM::ShlOp::create(b, loc, LLVM::SubOp::create(b, loc, hi, c(0xD800)), c(10));
    Value l = LLVM::SubOp::create(b, loc, lo, c(0xDC00));
    return LLVM::AddOp::create(b, loc, LLVM::AddOp::create(b, loc, h, l), c(0x10000));
}

// Loads the u16 unit at `p` as an i32.
static Value loadUnit16(OpBuilder &b, Location loc, Value p) {
    return LLVM::ZExtOp::create(b, loc, b.getI32Type(), LLVM::LoadOp::create(b, loc, b.getI16Type(), p));
}

/**
 * Lowers eco.span.read_char. On u8: the byte, one on. On u16, without a branch
 * (the op may sit in a single-block region): the unit `c0`, the unit after it
 * read from `ptr + 2` when that is before the end and from `ptr` otherwise, and
 * the pair's code point when `c0` is a high surrogate and the next a low one
 * inside the span (StringOps::nextCodePoint), else `c0`.
 */
struct SpanReadCharOpLowering : public OpConversionPattern<eco::SpanReadCharOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanReadCharOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i32 = rewriter.getI32Type();
        auto i64 = rewriter.getI64Type();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());
        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        Value end = extractEnd(rewriter, loc, adaptor.getCursor());
        auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (unitBytes(ct) == 1) {
            Value b = LLVM::ZExtOp::create(rewriter, loc, i32,
                LLVM::LoadOp::create(rewriter, loc, rewriter.getI8Type(), ptr));
            Value one = LLVM::ConstantOp::create(rewriter, loc, i64, 1);
            rewriter.replaceOp(op, {b, advanceCursor(rewriter, loc, adaptor.getCursor(), one, cursorType)});
            return success();
        }
        Value c0 = loadUnit16(rewriter, loc, ptr);
        Value p1 = LLVM::GEPOp::create(rewriter, loc, ptr.getType(), rewriter.getI8Type(), ptr,
                                       ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, 2)});
        Value has1 = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::ult,
                                          LLVM::PtrToIntOp::create(rewriter, loc, i64, p1),
                                          LLVM::PtrToIntOp::create(rewriter, loc, i64, end));
        Value c1 = loadUnit16(rewriter, loc, LLVM::SelectOp::create(rewriter, loc, has1, p1, ptr));
        Value pair = LLVM::AndOp::create(rewriter, loc,
            LLVM::AndOp::create(rewriter, loc, has1, surrogateIs(rewriter, loc, c0, 0xD800)),
            surrogateIs(rewriter, loc, c1, 0xDC00));
        Value cp = LLVM::SelectOp::create(rewriter, loc, pair, combinePair(rewriter, loc, c0, c1), c0);
        Value step = LLVM::SelectOp::create(rewriter, loc, pair,
                                            LLVM::ConstantOp::create(rewriter, loc, i64, 4),
                                            LLVM::ConstantOp::create(rewriter, loc, i64, 2));
        rewriter.replaceOp(op, {cp, advanceCursor(rewriter, loc, adaptor.getCursor(), step, cursorType)});
        return success();
    }
};

/**
 * Lowers eco.span.read_char_back: on u8 the byte before `pos`; on u16 the unit
 * before `pos`, combined with the one before it when that is a high surrogate
 * and it is a low one (StringOps::prevCodePoint), without a branch.
 */
struct SpanReadCharBackOpLowering : public OpConversionPattern<eco::SpanReadCharBackOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanReadCharBackOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i32 = rewriter.getI32Type();
        auto i64 = rewriter.getI64Type();
        auto c = [&](int64_t v) { return LLVM::ConstantOp::create(rewriter, loc, i64, v); };
        Value base = extractPtr(rewriter, loc, adaptor.getCursor());
        Value pos = adaptor.getPos();
        Value last = LLVM::SubOp::create(rewriter, loc, pos, c(1));
        auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
        auto at = [&](Value idx) {
            return LLVM::GEPOp::create(rewriter, loc, base.getType(), rewriter.getI8Type(), base,
                                       ValueRange{LLVM::MulOp::create(rewriter, loc, idx, c(unitBytes(ct)))});
        };
        if (unitBytes(ct) == 1) {
            Value b = LLVM::ZExtOp::create(rewriter, loc, i32,
                LLVM::LoadOp::create(rewriter, loc, rewriter.getI8Type(), at(last)));
            rewriter.replaceOp(op, {b, last});
            return success();
        }
        Value lo = loadUnit16(rewriter, loc, at(last));
        Value has0 = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::sge, pos, c(2));
        Value prevIdx = LLVM::SelectOp::create(rewriter, loc, has0,
                                               LLVM::SubOp::create(rewriter, loc, pos, c(2)), last);
        Value hi = loadUnit16(rewriter, loc, at(prevIdx));
        Value pair = LLVM::AndOp::create(rewriter, loc,
            LLVM::AndOp::create(rewriter, loc, has0, surrogateIs(rewriter, loc, lo, 0xDC00)),
            surrogateIs(rewriter, loc, hi, 0xD800));
        Value cp = LLVM::SelectOp::create(rewriter, loc, pair, combinePair(rewriter, loc, hi, lo), lo);
        Value start = LLVM::SelectOp::create(rewriter, loc, pair, prevIdx, last);
        rewriter.replaceOp(op, {cp, start});
        return success();
    }
};

/**
 * Lowers eco.span.write_char. On u8 the low byte, one on. On u16 without a branch:
 * for a code point above 0xFFFF the low surrogate is stored at `ptr + 2` and the
 * high one at `ptr`, four bytes on; otherwise the unit is stored at `ptr` twice
 * (the first store's address falls back to `ptr`), two on, so nothing is written
 * past a span that has room for one unit only.
 */
struct SpanWriteCharOpLowering : public OpConversionPattern<eco::SpanWriteCharOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(eco::SpanWriteCharOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i32 = rewriter.getI32Type();
        auto i64 = rewriter.getI64Type();
        auto i16 = rewriter.getI16Type();
        auto c32 = [&](int64_t v) { return LLVM::ConstantOp::create(rewriter, loc, i32, v); };
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());
        Value ptr = extractPtr(rewriter, loc, adaptor.getCursor());
        Value cp = adaptor.getCodePoint();
        auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (unitBytes(ct) == 1) {
            LLVM::StoreOp::create(rewriter, loc,
                LLVM::TruncOp::create(rewriter, loc, rewriter.getI8Type(), cp), ptr);
            rewriter.replaceOp(op, advanceCursor(rewriter, loc, adaptor.getCursor(),
                                                 LLVM::ConstantOp::create(rewriter, loc, i64, 1), cursorType));
            return success();
        }
        Value pair = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::uge, cp, c32(0x10000));
        Value v = LLVM::SubOp::create(rewriter, loc, cp, c32(0x10000));
        Value hi = LLVM::AddOp::create(rewriter, loc, c32(0xD800), LLVM::LShrOp::create(rewriter, loc, v, c32(10)));
        Value lo = LLVM::AddOp::create(rewriter, loc, c32(0xDC00), LLVM::AndOp::create(rewriter, loc, v, c32(0x3FF)));
        Value first = LLVM::SelectOp::create(rewriter, loc, pair, hi, cp);
        Value second = LLVM::SelectOp::create(rewriter, loc, pair, lo, cp);
        Value p1 = LLVM::GEPOp::create(rewriter, loc, ptr.getType(), rewriter.getI8Type(), ptr,
                                       ValueRange{LLVM::ConstantOp::create(rewriter, loc, i64, 2)});
        Value secondAt = LLVM::SelectOp::create(rewriter, loc, pair, p1, ptr);
        LLVM::StoreOp::create(rewriter, loc, LLVM::TruncOp::create(rewriter, loc, i16, second), secondAt);
        LLVM::StoreOp::create(rewriter, loc, LLVM::TruncOp::create(rewriter, loc, i16, first), ptr);
        Value step = LLVM::SelectOp::create(rewriter, loc, pair,
                                            LLVM::ConstantOp::create(rewriter, loc, i64, 4),
                                            LLVM::ConstantOp::create(rewriter, loc, i64, 2));
        rewriter.replaceOp(op, advanceCursor(rewriter, loc, adaptor.getCursor(), step, cursorType));
        return success();
    }
};

/**
 * Lowers eco.span.extract to a new object holding the next `count` elements
 * of `buffer` and a cursor past them.
 *
 * For bytes, the allocation may run a GC that moves the source buffer, so the
 * cursor's offsets are taken before it and the source pointer and new cursor
 * are rebuilt from the source buffer, an `!eco.value` RS4GC relocates, after
 * it. An array's index cursor needs nothing (SPAN_004). It keeps a reference
 * to `rt`, which must outlive it.
 */
struct SpanExtractOpLowering : public OpConversionPattern<eco::SpanExtractOp> {
    const SpanRuntimeFuncs &rt;
    // Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanExtractOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanExtractOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());
        Value count = adaptor.getCount();
        Value count64 = count.getType() == i64 ? count
                                               : LLVM::ZExtOp::create(rewriter, loc, i64, count).getResult();

        if (isIndexCursorValue(op.getCursor())) {
            // A new array builder of `count` slots, one memcpy from the source's slots
            // at the position, published. The source is a GC value across the
            // allocation and the index cursor holds no pointer (SPAN_004).
            auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
            Value kind = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI32Type(), arrayKindOf(ct));
            Value fresh = LLVM::CallOp::create(rewriter, loc, rt.arrayBuilderAlloc,
                                               ValueRange{count64, kind}).getResult();
            Value pos = indexCursorField(rewriter, loc, adaptor.getCursor(), 0);
            Value zero = LLVM::ConstantOp::create(rewriter, loc, i64, 0);
            Value dst = arraySlotPtr(rewriter, loc, rt, fresh, zero);
            Value src = arraySlotPtr(rewriter, loc, rt, adaptor.getBuffer(), pos);
            Value bytes = LLVM::MulOp::create(rewriter, loc, i64, count64,
                LLVM::ConstantOp::create(rewriter, loc, i64, static_cast<int64_t>(layout::PtrSize)));
            LLVM::MemcpyOp::create(rewriter, loc, dst, src, bytes, /*isVolatile=*/false);
            LLVM::CallOp::create(rewriter, loc, rt.arrayBuilderFinish, ValueRange{fresh, count64});
            Value next = LLVM::AddOp::create(rewriter, loc, i64, pos, count64);
            rewriter.replaceOp(op, {fresh, createIndexCursor(rewriter, loc, next,
                indexCursorField(rewriter, loc, adaptor.getCursor(), 1), cursorType)});
            return success();
        }

        if (isStringCursor(cast<eco::SpanCursorType>(op.getCursor().getType()))) {
            rewriter.replaceOp(op, lowerStringSub(rewriter, loc, rt, rt.stringExtract,
                                                  cast<eco::SpanCursorType>(op.getCursor().getType()),
                                                  adaptor.getBuffer(), adaptor.getCursor(), count64,
                                                  cursorType));
            return success();
        }

        Value source = adaptor.getBuffer();

        // Offsets of the cursor in the source, before the allocation.
        Value data0 = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{source}).getResult();
        auto [pos, endOff] = cursorOffsets(rewriter, loc, adaptor.getCursor(), data0);

        auto allocCall = LLVM::CallOp::create(rewriter,
            loc, rt.allocBytebuffer, ValueRange{count.getType() == i64
                ? LLVM::TruncOp::create(rewriter, loc, rewriter.getI32Type(), count).getResult()
                : count});
        Value newBuffer = allocCall.getResult();

        // Re-derive the source pointer from the relocated buffer.
        Value data1 = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{source}).getResult();
        Value srcPtr = LLVM::GEPOp::create(rewriter,
            loc, data1.getType(), rewriter.getI8Type(), data1, pos);
        Value end = LLVM::GEPOp::create(rewriter,
            loc, data1.getType(), rewriter.getI8Type(), data1, endOff);

        auto dataCall = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{newBuffer});
        Value dstPtr = dataCall.getResult();

        LLVM::MemcpyOp::create(rewriter, loc, dstPtr, srcPtr, count64, /*isVolatile=*/false);

        Value newCursor = advanceCursor(
            rewriter, loc, createCursor(rewriter, loc, srcPtr, end, cursorType),
            adaptor.getCount(), cursorType);

        rewriter.replaceOp(op, {newBuffer, newCursor});
        return success();
    }
};

/**
 * Lowers eco.string.utf8_decode to a call of `elm_utf8_decode` on the next
 * `count` bytes, a cursor past them, and an `ok` that is true when the result
 * is not null.
 *
 * `elm_utf8_decode` is given the buffer and an offset rather than a pointer,
 * because it allocates; its own comment says how it keeps the buffer safe.
 * The new cursor is rebuilt from the buffer after the call. The offset is
 * truncated to 32 bits. The pattern fails to match when `gc` knows no buffer
 * for the cursor. It keeps references to `rt` and `gc`, which must outlive it.
 */
struct StringUtf8DecodeOpLowering : public OpConversionPattern<eco::StringUtf8DecodeOp> {
    const SpanRuntimeFuncs &rt;
    SpanGCSafety &gc;
    // Creates the pattern over `rt`'s declarations and `gc`'s buffers.
    StringUtf8DecodeOpLowering(const TypeConverter &tc, MLIRContext *ctx,
                               const SpanRuntimeFuncs &rt, SpanGCSafety &gc)
        : OpConversionPattern(tc, ctx), rt(rt), gc(gc) {}

    LogicalResult
    matchAndRewrite(eco::StringUtf8DecodeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());
        Value source = convertedBufferOf(gc, op.getCursor(), rewriter);
        if (!source)
            return rewriter.notifyMatchFailure(op, "buffer of the cursor unknown");

        Value data0 = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{source}).getResult();
        auto [pos, endOff] = cursorOffsets(rewriter, loc, adaptor.getCursor(), data0);
        Value pos32 = LLVM::TruncOp::create(rewriter, loc, rewriter.getI32Type(), pos);

        // elm_utf8_decode returns null for invalid UTF-8.
        auto decodeCall = LLVM::CallOp::create(rewriter,
            loc, rt.utf8Decode, ValueRange{source, pos32, adaptor.getCount()});
        Value stringVal = decodeCall.getResult();

        auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
        Value nullPtr = LLVM::ZeroOp::create(rewriter, loc, hptrTy);
        Value ok = LLVM::ICmpOp::create(rewriter,
            loc, LLVM::ICmpPredicate::ne, stringVal, nullPtr);

        // Re-derive the cursor from the relocated buffer, advanced by count.
        Value data1 = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{source}).getResult();
        Value ptr = LLVM::GEPOp::create(rewriter,
            loc, data1.getType(), rewriter.getI8Type(), data1, pos);
        Value end = LLVM::GEPOp::create(rewriter,
            loc, data1.getType(), rewriter.getI8Type(), data1, endOff);
        Value newCursor = advanceCursor(
            rewriter, loc, createCursor(rewriter, loc, ptr, end, cursorType),
            adaptor.getCount(), cursorType);

        rewriter.replaceOp(op, {stringVal, newCursor, ok});
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Pass Definition
//===----------------------------------------------------------------------===//

/**
 * The module pass `createSpanToLLVMPass` returns, registered as `span-to-llvm`.
 *
 * It converts only the top-level ops that contain a span-family op, and
 * converts no other op, though their operands may be bridged with
 * unrealized_conversion_cast. A module with no span-family op is left
 * unchanged.
 */
struct SpanToLLVMPass : public PassWrapper<SpanToLLVMPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(SpanToLLVMPass)

    StringRef getArgument() const override { return "span-to-llvm"; }
    StringRef getDescription() const override {
        return "Lower the eco.span, eco.string.utf8_* and eco.bytes.encoder_* ops to LLVM dialect";
    }

    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<LLVM::LLVMDialect>();
        registry.insert<eco::EcoDialect>();
    }

    void runOnOperation() override {
        ModuleOp module = getOperation();
        MLIRContext *ctx = &getContext();

        // Find the top-level ops that hold a span-family op, scanning them in
        // parallel chunks; each index's flag is written only by the chunk that
        // holds it. Only those ops are analysed and converted, and a module
        // with none gets no symbol table and none of the 12 runtime
        // declarations.
        SmallVector<Operation *> tops;
        for (Operation &op : *module.getBody())
            tops.push_back(&op);
        std::vector<uint8_t> hasSpan(tops.size(), 0);
        eco::forEachChunk(ctx, tops.size(), [&](size_t lo, size_t hi) {
            for (size_t i = lo; i < hi; ++i)
                tops[i]->walk([&](Operation *op) {
                    if (isSpanFamilyOp(op)) {
                        hasSpan[i] = 1;
                        return WalkResult::interrupt();
                    }
                    return WalkResult::advance();
                });
        });
        SmallVector<Operation *> spanTops;
        for (size_t i = 0; i < tops.size(); ++i)
            if (hasSpan[i])
                spanTops.push_back(tops[i]);
        if (spanTops.empty())
            return;

        // One symbol table, shared by the declarations and the GC analysis.
        OpBuilder builder(ctx);
        mlir::SymbolTable symTable(module);
        SpanRuntimeFuncs rtFuncs = ensureRuntimeFunctions(module, builder, symTable);

        // Pre-create distinct alias scopes in deterministic module order so
        // parallel chunks produce byte-identical IR and object files.
        auto aliasDomain = LLVM::AliasScopeDomainAttr::get(ctx, StringAttr::get(ctx, "eco.span.array"));
        DenseMap<Operation *, LLVM::AliasScopeAttr> preAllocScopes;
        for (Operation *top : spanTops) {
            top->walk([&](eco::SpanAllocOp a) {
                if (isIndexCursor(cast<eco::SpanCursorType>(a.getCursor().getType())))
                    preAllocScopes[a] = LLVM::AliasScopeAttr::get(aliasDomain);
            });
        }

        // Analyze and convert each chunk of top-level span functions in
        // parallel. `symTable` and `preAllocScopes` are read-only here; all
        // analysis, alias-scope maps, and dialect-conversion state live per
        // chunk.
        std::atomic<bool> anyFailed{false};
        eco::forEachChunk(ctx, spanTops.size(), [&](size_t lo, size_t hi) {
            if (anyFailed.load(std::memory_order_relaxed))
                return;

            SpanGCSafety gcSafety(symTable);
            for (size_t i = lo; i < hi; ++i) {
                if (failed(gcSafety.run(spanTops[i]))) {
                    anyFailed.store(true, std::memory_order_relaxed);
                    return;
                }
            }

            // Accesses to a builder allocated earlier in the block, no GC point between.
            for (size_t i = lo; i < hi; ++i) {
                spanTops[i]->walk([&](eco::SpanAllocOp a) {
                    if (!isIndexCursor(cast<eco::SpanCursorType>(a.getCursor().getType())))
                        return;
                    Value buf = a.getBuffer();
                    for (Operation *op = a->getNextNode(); op; op = op->getNextNode()) {
                        Value target;
                        if (auto st = dyn_cast<eco::SpanStoreOp>(op))
                            target = st.getBuffer();
                        else if (auto w = dyn_cast<eco::SpanWriteOp>(op))
                            target = w.getBuffer();
                        else if (auto cp = dyn_cast<eco::SpanCopyOp>(op))
                            target = cp.getDst();
                        if (target == buf)
                            op->setAttr(kFreshBuilderAttr, UnitAttr::get(ctx));
                        if (gcSafety.mayCollect(op))
                            break;
                    }
                });
            }

            // Array cursors whose end nothing reads (an Array.get's) skip the length read.
            for (size_t i = lo; i < hi; ++i) {
                spanTops[i]->walk([&](eco::SpanCursorOp c) {
                    if (isIndexCursor(cast<eco::SpanCursorType>(c.getType())) &&
                        indexCursorEndUnused(c.getCursor()))
                        c->setAttr(kEndUnusedAttr, UnitAttr::get(ctx));
                });
            }

            // The array builders' alias scopes (P3.7), read from the unconverted ops.
            ArrayAliasScopes scopes;
            auto bufferOfAccess = [&](Value buffer) {
                Value b = gcSafety.bufferOf(buffer);
                return b ? b : buffer;
            };
            for (size_t i = lo; i < hi; ++i) {
                Operation *top = spanTops[i];
                SmallVector<eco::SpanAllocOp> topAllocs;
                top->walk([&](eco::SpanAllocOp a) {
                    if (auto it = preAllocScopes.find(a); it != preAllocScopes.end()) {
                        scopes.allocScope[a] = it->second;
                        topAllocs.push_back(a);
                    }
                });
                if (topAllocs.empty())
                    continue;
                DominanceInfo dom(top);
                top->walk([&](eco::SpanStoreOp st) {
                    Value b = bufferOfAccess(st.getBuffer());
                    if (auto a = b.getDefiningOp<eco::SpanAllocOp>())
                        if (auto it = scopes.allocScope.find(a); it != scopes.allocScope.end())
                            scopes.storeScopes[st] = ArrayAttr::get(ctx, {it->second});
                });
                top->walk([&](eco::SpanLoadOp ld) {
                    Value b = bufferOfAccess(ld.getBuffer());
                    SmallVector<Attribute> noalias;
                    for (eco::SpanAllocOp a : topAllocs)
                        if (dom.properlyDominates(b, a))
                            noalias.push_back(scopes.allocScope[a]);
                    if (!noalias.empty())
                        scopes.loadNoalias[ld] = ArrayAttr::get(ctx, noalias);
                });
            }

            SpanTypeConverter typeConverter(ctx);

            ConversionTarget target(*ctx);
            target.addLegalDialect<LLVM::LLVMDialect>();
            // Every span-family op is converted; no other op is, as later passes
            // lower them.
            target.markUnknownOpDynamicallyLegal([](Operation *op) { return !isSpanFamilyOp(op); });

            RewritePatternSet patterns(ctx);

            patterns.add<SpanAllocOpLowering>(typeConverter, ctx, rtFuncs, &scopes);
            patterns.add<SpanCursorOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanLengthOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanCopyOpLowering, SpanFillOpLowering, SpanReadOpLowering,
                         SpanWriteOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<StringUtf8EncodeOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<WidthCallOpLowering<eco::StringUtf8WidthOp>>(typeConverter, ctx,
                                                                      rtFuncs.utf8Width);
            patterns.add<WidthCallOpLowering<eco::BytesEncoderWidthOp>>(typeConverter, ctx,
                                                                       rtFuncs.encoderSize);
            patterns.add<BytesEncoderWriteOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanExtractOpLowering, SpanViewOpLowering, StringWidthOpLowering,
                         StringShapeOpLowering, StringFlatOpLowering,
                         StringUtf8EnabledOpLowering, StringAsciiUnitOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<ListNodeKindOpLowering, ListConsHeadOpLowering, ListConsTailOpLowering,
                         ListChunkOpLowering, ListMakeChunkOpLowering,
                         StringRestViewOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<StringUtf8DecodeOpLowering>(typeConverter, ctx, rtFuncs, gcSafety);
            patterns.add<SpanCursorOffsetsOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanCursorRebaseOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanBuilderEndOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanFinishOpLowering>(typeConverter, ctx, rtFuncs);
            patterns.add<SpanLoadOpLowering>(typeConverter, ctx, rtFuncs, scopes);
            patterns.add<SpanStoreOpLowering>(typeConverter, ctx, rtFuncs, scopes);
            patterns.add<SpanResolveOpLowering>(typeConverter, ctx, rtFuncs);

            patterns.add<
                SpanRequireOpLowering,
                SpanAdvanceOpLowering,
                SpanReadCharOpLowering,
                SpanReadCharBackOpLowering,
                SpanWriteCharOpLowering,
                SpanReadScalarOpLowering,
                SpanWriteScalarOpLowering
            >(typeConverter, ctx);

            ArrayRef<Operation *> chunkOps(spanTops.data() + lo, hi - lo);
            if (failed(applyPartialConversion(chunkOps, target, std::move(patterns))))
                anyFailed.store(true, std::memory_order_relaxed);
        });

        if (anyFailed.load(std::memory_order_relaxed))
            signalPassFailure();
    }
};

} // anonymous namespace

//===----------------------------------------------------------------------===//
// Pass Registration
//===----------------------------------------------------------------------===//

namespace eco {

std::unique_ptr<Pass> createSpanToLLVMPass() {
    return std::make_unique<SpanToLLVMPass>();
}

} // namespace eco
