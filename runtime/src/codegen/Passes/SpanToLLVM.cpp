//===- SpanToLLVM.cpp - eco.span ops to LLVM dialect lowering -------------===//
//
// Reading a decoder's bytes, a String's characters or an array's elements one
// at a time should cost a load or a store, not a call into the runtime. The
// span ops of the eco dialect describe such accesses, and this pass lowers them
// to the LLVM dialect, mostly to inline code. It runs just before `EcoToLLVM`,
// which lowers the rest of the dialect.
//
// A *span* is the run of elements in the body of one heap object. The object's
// *family* is bytes, string, array or chunk; a chunk span is over a
// `ListBacking`, the array that holds the elements of a chunked list. A *cursor*
// (`!eco.span.cursor<family, elem>`) is a position in a span together with the
// span's end. It becomes an LLVM struct of two fields, of one of two sorts:
//
// - A *pointer cursor*, over bytes or a String, is two raw pointers,
//   `{current, end}`. Its elements are bytes (u8) or UTF-16 units (u16).
// - An *index cursor*, over an array or a chunk backing, is two integers,
//   `{position, end}`. It holds no pointer, so each access also takes the object.
//   Its elements are Ints, Floats, Chars or boxed values, in 8-byte slots.
//
// An access does not check that the cursor is before its end. That check is an op
// of its own, `eco.span.require`, or the bound of a loop. `eco.span.read_char`
// does look at the end, but only to see whether a second UTF-16 unit follows the
// first. The pass also lowers the few ops that code around a span needs:
// conversions between Strings and UTF-8 bytes, writes of whole
// `Bytes.Encode.Encoder` trees, and ops that inspect or make Strings and list
// nodes. `isSpanFamilyOp` gives the whole set.
//
// Raw pointers make pointer cursors fast, and they are also the main hazard. A
// *GC point* is an op that may run a collection, and a collection can move a
// buffer in the nursery, which leaves a cursor pointing at memory the buffer
// has left. The buffer itself is an `eco.value`, lowered to a
// `ptr addrspace(1)`, and LLVM's RS4GC pass has the collector update values of
// that type. So a pointer cursor that is live across a GC point must be derived
// again from its buffer after it. Before the ops of a function are converted,
// `SpanGCSafety` does this where it can, for the ops that its `mayCollect`
// counts as GC points, and otherwise reports an error. It is the largest single
// piece of this file. The lowering patterns that follow it are many, short and
// mostly alike.
//
// Some lowerings call a *marker*: a function named `__eco_*` that has no body,
// whose calls the LLVM back end later replaces with inline code. A function is
// *gc-leaf* when its declaration carries the `gc-leaf-function` attribute.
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

// Multi-byte writes swap bytes (`LLVM::ByteSwapOp`) only for a big-endian request, which is right only when the
// generated code runs on a little-endian machine. This tests the machine the compiler itself runs on. This file is
// built as C++17, so it uses LLVM's `llvm::endianness` in place of C++20's `std::endian`.
static_assert(llvm::endianness::native == llvm::endianness::little,
              "Eco assumes a little-endian host (Bytes swaps, HPointer layout)");

using namespace mlir;

namespace {

/// The unit attribute `SpanGCSafety` sets on an `eco.span.alloc` of the bytes family when the alloc's own cursor, or
/// one derived from it, is still used after a GC point, so that the buffer may still be written there. The lowering
/// then makes the buffer a builder, an object still being filled that the collector keeps young, straight after
/// allocating it.
constexpr llvm::StringLiteral kBuilderAttr = "eco.builder";

/// Returns whether a cursor of type `type` is an index cursor, one of the array or chunk family.
bool isIndexCursor(eco::SpanCursorType type) {
    return type.getFamily() == eco::SpanFamily::Array || type.getFamily() == eco::SpanFamily::Chunk;
}

/// Returns whether `t` is the type of a cursor over a String.
bool isStringCursor(eco::SpanCursorType t) {
    return t.getFamily() == eco::SpanFamily::String;
}

/// Returns whether `v` is an index cursor. It is false for a value that is not a cursor.
bool isIndexCursorValue(Value v) {
    auto t = dyn_cast<eco::SpanCursorType>(v.getType());
    return t && isIndexCursor(t);
}

/// Returns the slot kind of the elements of an array or chunk cursor of type `type`: 0 boxed, 1 Int, 2 Float,
/// 3 Char. A u8 or u16 element also gives 0.
int64_t arrayKindOf(eco::SpanCursorType type) {
    switch (type.getElem()) {
    case eco::SpanElem::Int: return 1;
    case eco::SpanElem::Float: return 2;
    case eco::SpanElem::Char: return 3;
    default: return 0;
    }
}

/// Returns whether `op` is one of the ops this pass lowers: any op whose name starts with `eco.span.`, or one of the
/// listed ops on Strings, encoders and list nodes.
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

/// The type converter of this pass. A pointer cursor becomes the LLVM struct `{ptr, ptr}`, an index cursor
/// `{i64, i64}`, and an `eco.value` a `ptr addrspace(1)`. Other types convert as in `LLVMTypeConverter`.
///
/// Its results for cursors and for `eco.value` must equal those of the converter in `EcoToLLVM`, which converts what
/// this pass leaves, such as a loop that carries a cursor.
class SpanTypeConverter : public LLVMTypeConverter {
public:
    /// Creates a converter for types of `ctx`, which must outlive it.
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

        // Both materializations bridge a one-value type mismatch with an unrealized_conversion_cast, which later
        // passes resolve.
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

/// The declarations of the runtime functions and markers that the lowering patterns call, as
/// `ensureRuntimeFunctions` gives them. The module owns the functions.
///
/// "May collect" below means that a call can run a collection. The members marked gc-leaf have that attribute.
struct SpanRuntimeFuncs {
    LLVM::LLVMFuncOp allocBytebuffer;    ///< `elm_alloc_bytebuffer`; may collect.
    LLVM::LLVMFuncOp bytebufferLen;      ///< `elm_bytebuffer_len`, gc-leaf.
    LLVM::LLVMFuncOp bytebufferData;     ///< `elm_bytebuffer_data`, gc-leaf.
    LLVM::LLVMFuncOp builderBegin;       ///< `elm_bytebuffer_builder_begin`.
    LLVM::LLVMFuncOp builderEnd;         ///< `elm_bytebuffer_builder_end`.
    LLVM::LLVMFuncOp utf8Width;          ///< `elm_utf8_width`.
    LLVM::LLVMFuncOp utf8Copy;           ///< `elm_utf8_copy`.
    LLVM::LLVMFuncOp utf8Decode;         ///< `elm_utf8_decode`; may collect.
    LLVM::LLVMFuncOp encoderSize;        ///< `elm_encoder_size`.
    LLVM::LLVMFuncOp encoderWriteInto;   ///< `elm_encoder_write_into`.
    LLVM::LLVMFuncOp arrayBuilderAlloc;  ///< `eco_array_builder_alloc`; may collect.
    LLVM::LLVMFuncOp arrayBuilderFinish; ///< `eco_array_builder_finish`, gc-leaf.
    LLVM::LLVMFuncOp arrayCheckKind;     ///< `eco_array_check_kind`, gc-leaf; called only by validating builds.
    LLVM::LLVMFuncOp arrayFill;          ///< `eco_array_fill`, gc-leaf.
    LLVM::LLVMFuncOp resolveFwd;         ///< The `__eco_resolve_fwd` marker, gc-leaf.
    LLVM::LLVMFuncOp reresolveFwd;       ///< The `__eco_reresolve_fwd` marker, gc-leaf.
    LLVM::LLVMFuncOp stringData;         ///< The `__eco_string_data_inline` marker, gc-leaf.
    LLVM::LLVMFuncOp stringShape;        ///< The `__eco_string_shape_inline` marker, gc-leaf.
    /// The `__eco_alloc_inline` marker, for a size known at compile time. It is gc-leaf, but its expansion may collect.
    LLVM::LLVMFuncOp allocInline;
    LLVM::LLVMFuncOp allocInlineDyn;     ///< The `__eco_alloc_inline_dyn` marker, for a run-time size; may collect.
    LLVM::LLVMFuncOp listNodeKind;       ///< The `__eco_list_node_kind_inline` marker, gc-leaf.
    LLVM::LLVMFuncOp stringLen;          ///< The `__eco_string_len_inline` marker, gc-leaf.
    LLVM::LLVMFuncOp stringFlat;         ///< `eco_string_flat`; may collect.
    LLVM::LLVMFuncOp stringExtract;      ///< `eco_string_extract`; may collect.
    LLVM::LLVMFuncOp stringView;         ///< `eco_string_view`; may collect.
    LLVM::LLVMFuncOp stringBuilderAlloc; ///< `eco_string_builder_alloc`; may collect.
    LLVM::LLVMFuncOp utf8Enabled;        ///< `eco_utf8_strings_enabled`, gc-leaf.
    LLVM::LLVMFuncOp asciiUnit;          ///< `eco_ascii_unit_string`, gc-leaf.
    LLVM::LLVMFuncOp stringCheckWidth;   ///< `eco_string_check_width`, gc-leaf; called only by validating builds.
};

/// Returns the functions the patterns call, declaring in `module` each one that `symTable` does not already hold as an
/// LLVM function. `symTable` must be the symbol table of `module`.
///
/// It also declares the slot-cast barriers, which the patterns call by name, and `elm_maybe_nothing` and
/// `elm_maybe_just`, which nothing in this file calls. A function that must be gc-leaf gets the attribute even if its
/// declaration was already there. New declarations go at the start of the module body and are added to `symTable`.
/// Declaring a function moves `builder`'s insertion point.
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

    // Bytes.
    funcs.allocBytebuffer = declareFunc("elm_alloc_bytebuffer", hptr, {i32});
    funcs.bytebufferLen = declareFunc("elm_bytebuffer_len", i32, {hptr});
    funcs.bytebufferData = declareFunc("elm_bytebuffer_data", i8Ptr, {hptr});
    auto voidTy = LLVM::LLVMVoidType::get(ctx);
    funcs.builderBegin = declareFunc("elm_bytebuffer_builder_begin", voidTy, {hptr});
    funcs.builderEnd = declareFunc("elm_bytebuffer_builder_end", voidTy, {hptr});

    // UTF-8 conversions.
    funcs.utf8Width = declareFunc("elm_utf8_width", i32, {hptr});
    funcs.utf8Copy = declareFunc("elm_utf8_copy", i32, {hptr, i8Ptr});
    funcs.utf8Decode = declareFunc("elm_utf8_decode", hptr, {hptr, i32, i32});

    // Encoder trees, for the parts of an encoder that are not known at compile time.
    funcs.encoderSize = declareFunc("elm_encoder_size", i32, {hptr});
    funcs.encoderWriteInto = declareFunc("elm_encoder_write_into", i32, {hptr, i8Ptr});

    // Maybe values.
    declareFunc("elm_maybe_nothing", hptr, {});
    declareFunc("elm_maybe_just", hptr, {hptr});

    // Array spans. The gc-leaf attribute must be added here, because EcoToLLVM reuses a declaration that it finds
    // and adds nothing to it.
    auto i64 = builder.getI64Type();
    auto gcLeaf = [&](LLVM::LLVMFuncOp fn) {
        eco::detail::attachGcLeafPassthrough(builder, fn);
        return fn;
    };
    // The two Bytes accessors only read the buffer, so they are not GC points.
    gcLeaf(funcs.bytebufferLen);
    gcLeaf(funcs.bytebufferData);
    funcs.arrayBuilderAlloc = declareFunc("eco_array_builder_alloc", hptr, {i64, i32});
    funcs.arrayBuilderFinish = gcLeaf(declareFunc("eco_array_builder_finish", voidTy, {hptr, i64}));
    funcs.arrayCheckKind = gcLeaf(declareFunc("eco_array_check_kind", voidTy, {hptr, i32}));
    funcs.arrayFill = gcLeaf(declareFunc("eco_array_fill", voidTy, {hptr, i64, i64, i64}));
    funcs.resolveFwd = gcLeaf(declareFunc("__eco_resolve_fwd", hptr, {hptr}));
    funcs.reresolveFwd = gcLeaf(declareFunc("__eco_reresolve_fwd", hptr, {hptr, hptr}));
    // The slot-cast barriers, for the words of boxed slots.
    gcLeaf(declareFunc(eco::kSlotToHPtrSym, hptr, {i64}));
    gcLeaf(declareFunc(eco::kHPtrToSlotSym, i64, {hptr}));

    // String spans.
    funcs.stringData = gcLeaf(declareFunc("__eco_string_data_inline", i8Ptr, {hptr}));
    funcs.stringShape = gcLeaf(declareFunc("__eco_string_shape_inline", i32, {hptr}));
    // Inline allocation, and the list node test. `__eco_alloc_inline` is gc-leaf as EcoToLLVM declares it, although
    // its expansion has a slow path that may collect. `__eco_alloc_inline_dyn` is not, so that the MLIR analyses of
    // GC points see a call that may collect.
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

/// Emits a call that returns a raw pointer to the first element of `buffer`, a Bytes value or a String according to
/// `t`, the type of a pointer cursor over it.
///
/// The emitted pointer is null for the Empty constant, and for a String that is a rope. If it is into an object in the
/// nursery, it is stale once a collection has moved the object.
static Value bufferData(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt,
                        eco::SpanCursorType t, Value buffer) {
    return LLVM::CallOp::create(b, loc, isStringCursor(t) ? rt.stringData : rt.bytebufferData,
                                ValueRange{buffer}).getResult();
}

//===----------------------------------------------------------------------===//
// Helper Functions
//===----------------------------------------------------------------------===//

/// Emits a cursor of the struct type `cursorLLVMType`, which must be a pointer cursor's, from the pointers `ptr`
/// (current) and `end`.
static Value createCursor(OpBuilder &builder, Location loc, Value ptr,
                          Value end, Type cursorLLVMType) {
    Value cursor = LLVM::UndefOp::create(builder, loc, cursorLLVMType);
    cursor = LLVM::InsertValueOp::create(builder, loc, cursor, ptr,
                                                  ArrayRef<int64_t>{0});
    cursor = LLVM::InsertValueOp::create(builder, loc, cursor, end,
                                                  ArrayRef<int64_t>{1});
    return cursor;
}

/// Emits a read of the current pointer of the lowered pointer cursor `cursor`.
static Value extractPtr(OpBuilder &builder, Location loc, Value cursor) {
    auto ptrType = LLVM::LLVMPointerType::get(builder.getContext());
    return LLVM::ExtractValueOp::create(builder, loc, ptrType, cursor,
                                                 ArrayRef<int64_t>{0});
}

/// Emits a read of the end pointer of the lowered pointer cursor `cursor`.
static Value extractEnd(OpBuilder &builder, Location loc, Value cursor) {
    auto ptrType = LLVM::LLVMPointerType::get(builder.getContext());
    return LLVM::ExtractValueOp::create(builder, loc, ptrType, cursor,
                                                 ArrayRef<int64_t>{1});
}

/// Emits a pointer cursor whose current pointer is `bytes` bytes past `cursor`'s and whose end is the same. `bytes` is
/// an i32, which the GEP takes as signed, or an i64. Nothing checks the new position against the end.
static Value advanceCursor(OpBuilder &builder, Location loc, Value cursor,
                           Value bytes, Type cursorLLVMType) {
    Value ptr = extractPtr(builder, loc, cursor);
    Value end = extractEnd(builder, loc, cursor);

    Value newPtr = LLVM::GEPOp::create(builder,
        loc, ptr.getType(), builder.getI8Type(), ptr, bytes);

    return createCursor(builder, loc, newPtr, end, cursorLLVMType);
}

/// Returns the size in bytes of an element of a pointer cursor of type `t`: 2 for u16, a String's UTF-16 unit, and 1
/// for u8.
static int64_t unitBytes(eco::SpanCursorType t) {
    return t.getElem() == eco::SpanElem::U16 ? 2 : 1;
}

/// Emits the size in bytes, as an i64, of `n` elements of a pointer cursor of type `t`. `n` is an i32, taken as
/// unsigned, or an i64.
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
// Cursors across GC points
//===----------------------------------------------------------------------===//
//
// A pointer cursor that is live across a GC point (an op for which `mayCollect`
// is true) must be derived again from its buffer. This is called a *rebase*:
// `eco.span.cursor_offsets` before the op records the distances of the cursor's
// two pointers from the start of the buffer's body, and `eco.span.cursor_rebase`
// after it makes a new cursor at those distances in the body, which may have
// moved. `insertRebases` says which cursors are rebased. A final check, `verify`,
// then rejects a use of a cursor that is still separated from its definition by a
// GC point.
//
// An index cursor needs neither step, since it holds no pointer. But a loop over
// an array may resolve the array once, with `eco.span.resolve`, and use the
// result for many accesses. Such a *resolved base* is tracked like a pointer
// cursor, and its rebase is another `eco.span.resolve` after the GC point.
//
// To rebase a cursor, its buffer must be known. Cursors are grouped into classes
// with a union-find. A cursor made by `eco.span.alloc` starts a class whose
// buffer is that op's other result, and one made by `eco.span.cursor` a class
// whose buffer is that op's operand. A cursor that a span op, a loop, a region
// result or a branch argument passes along joins the class of the cursor it came
// from. A class reached from two different buffers is ambiguous, and its buffer
// counts as unknown.
//
// Some span ops that take a pointer cursor are GC points themselves:
// `eco.span.extract`, `eco.span.view` and `eco.string.utf8_decode`. Their own
// lowerings derive the resulting cursor again after the call that may collect.
// The first two name their buffer as an operand. `eco.string.utf8_decode` does
// not, so its lowering asks this analysis for it.

/// The analysis and rewrite described above, for some of the top-level ops of one module.
///
/// `run` is called on each top-level op in turn. What it learns about buffers and GC points accumulates, so that after
/// `run` the object answers `bufferOf` and `mayCollect` for those ops. A lowering pattern asks `bufferOf` during the
/// conversion, so the object must outlive it. Each call considers only the cursors of the op it is given, so the work
/// on one op does not grow with the number of cursors in the rest of the module.
///
/// An object must be used by one thread at a time. Several objects may work at once on different top-level ops and
/// share one symbol table, which they only read.
class SpanGCSafety {
public:
    /// Creates an analysis that looks up callees in `symbols`. It keeps a reference to `symbols`, which must outlive
    /// it.
    explicit SpanGCSafety(SymbolTable &symbols) : symbols(symbols) {}

    /// Rebases the pointer cursors and resolved bases of `top` as `insertRebases` describes, then checks the result
    /// with `verify`.
    ///
    /// It fails, with an error emitted on the op concerned, when:
    /// - a cursor that must be rebased, or the cursor of an `eco.string.utf8_decode`, has no single known buffer, or
    ///   its buffer is not an `eco.value` in scope there;
    /// - a cursor of a String from `eco.span.alloc` is used after a GC point;
    /// - a cursor over an allocated buffer, in a class that was rebased, is used outside the block of its
    ///   `eco.span.alloc` or by a terminator of that block;
    /// - an `eco.span.view` is of a buffer from an `eco.span.alloc` with no `eco.span.finish` that dominates the view;
    /// - the final check finds a GC point between a cursor's definition and a use of it.
    ///
    /// On failure `top` may already be partly rewritten.
    LogicalResult run(Operation *top) {
        // These cover this op only: no cursor of another top-level op is visible in it.
        cursors.clear();
        rebasedCursors.clear();
        collectResolved(top);
        buildClasses(top);
        if (failed(insertRebases(top)) || failed(insertBuilders(top)))
            return failure();
        return verify(top);
    }

    /// Returns the buffer that `cursor`, a cursor or resolved base of an op already given to `run`, is into. The result
    /// is null when its class has no buffer or two different ones, and for a value that is neither a cursor nor a
    /// resolved base.
    Value bufferOf(Value cursor) {
        Value rep = find(cursor);
        auto it = buffers.find(rep);
        return it == buffers.end() || ambiguous.contains(rep) ? Value() : it->second;
    }

    /// Returns whether `op`, or an op nested in it, may run a collection.
    ///
    /// An op that no rule below covers counts as a GC point.
    /// - An scf op with regions, or an `eco.case`, is one if an op inside it is. Any other op with regions is one.
    /// - Of the ops this pass lowers, `eco.span.alloc`, `eco.span.extract`, `eco.span.view`, `eco.string.flat`,
    ///   `eco.string.utf8_decode`, `eco.string.rest_view` and `eco.list.make_chunk` are.
    /// - An `eco.call`, `func.call` or `llvm.call` is one unless its callee is known not to collect, as `leafCallee`
    ///   says. An `eco.call` with `eco.callee_gc_leaf` is not one.
    /// - Terminators and other LLVM ops are not.
    /// - A pure op is counted only if it is `eco.box`, or an `eco.construct` op for a list cell, tuple, record or
    ///   custom value. `eco.project.list_tail` is pure and so is not counted, although on a chunked list its lowering
    ///   may call a function that collects.
    ///
    /// The first answer for an op is kept, so later changes to the op or to its callee are not seen.
    bool mayCollect(Operation *op) {
        auto it = memo.find(op);
        if (it != memo.end())
            return it->second;
        bool r = computeMayCollect(op);
        memo[op] = r;
        return r;
    }

private:
    /// The ops of one block numbered in order, with running counts of its GC points.
    struct GcPrefix {
        DenseMap<Operation *, unsigned> pos; ///< Each op's position in the block, from 0.
        SmallVector<unsigned> before;        ///< `before[i]` is how many of the first `i` ops may collect.
    };

    SymbolTable &symbols;             ///< The module's symbols, owned by the caller.
    DenseMap<Operation *, bool> memo; ///< The `mayCollect` answers so far.
    /// The union-find over cursors and resolved bases. A class holds the values that `buildClasses` and the rebases
    /// have joined. Two classes may have the same buffer. A value absent from the map is its own class.
    DenseMap<Value, Value> parent;
    DenseMap<Value, Value> buffers;       ///< The buffer of each class that has one, by representative.
    llvm::DenseSet<Value> ambiguous;      ///< The representatives of classes with two different buffers.
    /// Every cursor and resolved base of the current top-level op, including the new ones that rebasing made.
    SmallVector<Value> cursors;
    SmallVector<Value> rebasedCursors;    ///< The value that each rebase in the current top-level op replaced.
    DenseMap<Value, size_t> cursorIndex;  ///< The position in `cursors` of each value there, for `insertRebases`.
    DenseMap<Block *, std::unique_ptr<GcPrefix>> gcPrefix; ///< The tables `prefixOf` has built for `verify`.
    DenseMap<Region *, bool> regionGc;                     ///< The answers of `regionCollects` during `verify`.

    /// The resolved bases: results of `eco.span.resolve`, and values that carry one through an `scf.for`.
    llvm::DenseSet<Value> resolvedSet;

    /// Returns whether `v` is tracked by this analysis: a cursor of either sort, or a resolved base.
    bool isCursor(Value v) const {
        return isa<eco::SpanCursorType>(v.getType()) || resolvedSet.contains(v);
    }

    /// Adds to `resolvedSet` every `eco.span.resolve` result in `top`, and every iteration argument and result of an
    /// `scf.for` that carries one. No other loop or branch is followed.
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

    /// Returns whether `op` belongs to the dialect with namespace `ns`.
    static bool inDialect(Operation *op, StringRef ns) {
        return op->getName().getDialectNamespace() == ns;
    }

    /// Returns whether a call to `name` is known not to collect: `name` is a scratch helper or a cursor marker, as
    /// `eco::markers` defines them, or an LLVM function in `symbols` whose declaration is gc-leaf.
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

    /// Computes `mayCollect` for `op`, without looking up or recording the answer for `op` itself.
    bool computeMayCollect(Operation *op) {
        if (op->getNumRegions() > 0) {
            // Structured control flow collects if and only if something inside it does. Any other op with regions is
            // assumed to collect.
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
            return false; // LLVM ops other than calls.
        if (isPure(op))
            // These are pure but allocate.
            return isa<eco::ListConstructOp, eco::Tuple2ConstructOp,
                       eco::Tuple3ConstructOp, eco::RecordConstructOp,
                       eco::CustomConstructOp, eco::BoxOp>(op);
        return true;
    }

    /// Returns the representative of `v`'s class, and shortens the path to it for later calls.
    Value find(Value v) {
        auto it = parent.find(v);
        if (it == parent.end() || it->second == v)
            return v;
        Value root = find(it->second);
        parent[v] = root;
        return root;
    }

    /// Merges the classes of `a` and `b`, or does nothing if either is not tracked (`isCursor`).
    ///
    /// The representative of `b`'s class represents the merged one. The merged class has the buffer that either class
    /// had, and is ambiguous if they had different ones or if either was ambiguous.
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

    /// Records `buffer` as the buffer of the class that `rep` represents. If the class already has a different one, it
    /// keeps that one and becomes ambiguous.
    void setBuffer(Value rep, Value buffer) {
        auto [it, inserted] = buffers.try_emplace(rep, buffer);
        if (!inserted && it->second != buffer)
            ambiguous.insert(rep);
    }

    /// Unites the values of `a` and `b` pairwise, up to the length of the shorter.
    void uniteRange(ValueRange a, ValueRange b) {
        for (auto [x, y] : llvm::zip(a, b))
            unite(x, y);
    }

    /// Adds every tracked block argument and op result in `top` to `cursors`, and puts each into the class of the value
    /// it is derived from.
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
                // The buffer of a resolved base is the value that was resolved.
                parent.try_emplace(res.getBase(), res.getBase());
                setBuffer(find(res.getBase()), res.getBuffer());
            } else if (auto copy = dyn_cast<eco::SpanCopyOp>(op)) {
                // Two cursors, each threaded into its own result.
                unite(copy.getDstResult(), copy.getDstCursor());
                unite(copy.getSrcResult(), copy.getSrcCursor());
            } else if (isSpanFamilyOp(op)) {
                // The cursor that a span op returns is into the same buffer as the cursor it took. Only tracked values
                // join a class, so the `buffer` operand and an extracted object do not.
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
                // An scf.if, scf.index_switch or eco.case, or any other op with regions: a terminator with as many
                // operands as the op has results is taken to yield them.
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

    /// Returns whether `v` is defined in a block that contains `op` or an ancestor of `op`, and before that op. A block
    /// argument of such a block counts as defined before all its ops.
    ///
    /// It looks only up the nesting of regions, so it is false for a value from another block of the same region, even
    /// one that dominates `op`.
    static bool visibleAt(Value v, Operation *op) {
        Block *defBlock = v.getParentBlock();
        Operation *anc = defBlock->findAncestorOpInBlock(*op);
        if (!anc)
            return false;
        Operation *def = v.getDefiningOp();
        return !def || (def != anc && def->isBeforeInBlock(anc));
    }

    /// Returns whether `v` has a use in an op after `op` in `op`'s block, or in an op nested in one.
    static bool usedAfter(Value v, Operation *op) {
        Block *block = op->getBlock();
        for (Operation *user : v.getUsers()) {
            Operation *anc = block->findAncestorOpInBlock(*user);
            if (anc && anc != op && op->isBeforeInBlock(anc))
                return true;
        }
        return false;
    }

    /// Sets `buffer` to the buffer of `cursor`, and succeeds if it is known, is an `eco.value` and is visible at `at`
    /// (`visibleAt`). Otherwise emits an error on `at` and fails, and `buffer` holds whatever `bufferOf` returned.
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

    /// Returns whether `v` must be derived again after a GC point: it is a pointer cursor or a resolved base.
    bool rebaseable(Value v) const { return isCursor(v) && !isIndexCursorValue(v); }

    /// Inserts the rebases that `insertRebases` describes for the GC points of `block` itself, not those of nested
    /// blocks, in one sweep over its ops.
    ///
    /// Positions count the ops of `block` from 0. A cursor is live at position `k` when `from <= k < last`. Here `last`
    /// is the largest position of an op that is, or contains, a use of it. `from` is one past the defining op for a
    /// cursor defined in the block, and 0 for a block argument or for a cursor of an enclosing block that is visible
    /// here. At a GC point, the live cursors are rebased in the order of `cursors`. The later uses of each then belong
    /// to the new cursor, which is live from `k + 1` until the old one's `last`.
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

        // Returns the largest position in `block` of an op that is, or contains, a use of `v`, or 0 if there is none.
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
            return any ? last : 0; // No position is below 0, so a value with no use is never live.
        };

        // The values to consider, each with the position from which it is visible.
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
            // Cursors of an enclosing block that are used in this op, or in an op nested in it.
            ops[k]->walk([&](Operation *inner) {
                for (Value v : inner->getOperands()) {
                    if (seen.contains(v) || !rebaseable(v))
                        continue;
                    Block *defBlock = v.getParentBlock();
                    if (defBlock == block || defBlock->findAncestorOpInBlock(*ops[k]) == nullptr)
                        continue; // Defined in this block, or not in an enclosing one.
                    if (visibleAt(v, ops[k]))
                        consider(v, 0);
                }
            });
        }

        // The values that become live at each position, and the live ones by their index in `cursors`.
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
                    live.erase(index); // It has no use after this point.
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
                    // The new resolve names the base it replaces, as `prev`. Keep that use.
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
                // The old cursor now has no use after this point. The new one is live from the next op to the old
                // one's last use.
                live.erase(index);
                lastOf[fresh] = last;
                startsAt[k + 1].push_back(fresh);
            }
        }
        return success();
    }

    /// Derives again each pointer cursor and resolved base that a GC point in `top` separates from a later use in the
    /// GC point's own block, or in an op nested there, and makes those later uses use the new value. A cursor that is
    /// live across a GC point only through the back edge of an scf loop, or through a use in another block of the
    /// region that defines it, is not derived again, and `verify` rejects it.
    ///
    /// A pointer cursor gets an `eco.span.cursor_offsets` before the GC point and an `eco.span.cursor_rebase` after it.
    /// A resolved base gets a new `eco.span.resolve` after it. The new value joins the class of the one it replaces and
    /// is itself considered at later GC points. The function also requires a known buffer for the cursor of every
    /// `eco.string.utf8_decode`. It fails, with an error emitted, where `bufferFor` does.
    ///
    /// Each block is swept once, which avoids comparing every GC point with every cursor. The result does not depend on
    /// the order of hash tables, because the cursors at one GC point are taken in their order in `cursors`.
    LogicalResult insertRebases(Operation *top) {
        SmallVector<Block *> blocks;
        top->walk([&](Block *b) { blocks.push_back(b); });
        cursorIndex.clear();
        for (size_t i = 0; i < cursors.size(); ++i)
            cursorIndex[cursors[i]] = i;
        for (Block *block : blocks)
            if (failed(rebaseBlock(block)))
                return failure();
        // The lowering of eco.string.utf8_decode needs the buffer of its cursor whether or not a cursor is live across
        // the op. eco.span.extract and eco.span.view name their buffer as an operand.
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

    /// Makes a builder of each buffer from an `eco.span.alloc` in `top` whose class of cursors was rebased, and so may
    /// be written after a GC point.
    ///
    /// An object that has survived a collection may be written only while its builder bit is set, and a builder is kept
    /// young until the bit is cleared. So the function sets `eco.builder` on the alloc, and inserts an
    /// `eco.span.builder_end` after the last op of the alloc's block that uses a cursor of the class, or contains a
    /// use. That is the `eco.span.finish` when there is one after the last write. A buffer that came from an
    /// `eco.span.cursor` already existed and is left alone.
    ///
    /// It fails, with an error emitted, if the buffer is a String, or if a cursor of the class is used outside the
    /// alloc's block or by a terminator of it.
    LogicalResult insertBuilders(Operation *top) {
        llvm::DenseSet<Value> rebasedReps;
        for (Value v : rebasedCursors)
            rebasedReps.insert(find(v));
        // The representatives of the rebased classes, by alloc.
        llvm::MapVector<Operation *, SmallVector<Value, 2>> writers;
        top->walk([&](eco::SpanAllocOp alloc) {
            Value rep = find(alloc.getCursor());
            if (rebasedReps.contains(rep))
                writers[alloc.getOperation()].push_back(rep);
        });
        if (writers.empty())
            return success();
        // The members of each class, as ascending indices into `cursors`.
        DenseMap<Value, SmallVector<size_t, 4>> members;
        for (size_t i = 0; i < cursors.size(); ++i)
            members[find(cursors[i])].push_back(i);
        OpBuilder builder(top->getContext());
        for (auto &[allocOp, reps] : writers) {
            auto alloc = cast<eco::SpanAllocOp>(allocOp);
            if (isStringCursor(cast<eco::SpanCursorType>(alloc.getCursor().getType()))) {
                // A String has no builder bit, so it must be filled with no GC point in between. One of unknown
                // length is built in a scratch area outside the heap instead.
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

    /// Returns a GC point that may run between the definition of `v` and `user`, or null if it finds none. `v` must be
    /// defined in the block of `user` or of an ancestor of it, or in another block of a region that contains `user`.
    ///
    /// An `scf.while` or `scf.for` that contains `user` but not the definition counts if it may collect, because a
    /// later iteration uses `v` after the collection. When `user` is under a different block of the same region as the
    /// definition, any GC point in that region counts, and so does any before the op that owns the region, in that op's
    /// block. The result is then not always an op that runs between the two.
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
                // Different blocks of one region, which is unstructured control flow. Any op of the region that may
                // collect counts.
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

    /// Returns the table of `b`, which it builds on first use. The reference stays valid until the next `verify`, which
    /// clears the tables. A table is right only while the block does not change, and `verify` changes no IR.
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

    /// Returns whether any op in `region`'s blocks may collect. The answer is kept until the next `verify`.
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

    /// Returns whether `collectBetween(v, user)` finds a GC point. Once the tables of the blocks are built, its cost
    /// depends on the nesting depth between the two, not on the number of ops between them.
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
        // `collectBetween` scans from the op after the definition up to `cur`, or to the end of the block when `cur`
        // is not after the definition.
        unsigned end = to >= from ? to : p.before.size() - 1;
        return p.before[end] > p.before[from];
    }

    /// Checks that `collectBetween` finds no GC point before any use in `top` of a pointer cursor or resolved base,
    /// other than a use as the `prev` of an `eco.span.resolve`. Checks also that each `eco.span.view` in `top` of a
    /// buffer from an `eco.span.alloc` is dominated by an `eco.span.finish` of it. Emits an error on the first failure
    /// it finds and fails.
    LogicalResult verify(Operation *top) {
        gcPrefix.clear();
        regionGc.clear();
        // A view shares its buffer's storage, so the buffer must be finished: a view of an eco.span.alloc result needs
        // an eco.span.finish of it that dominates the view.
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
                // The `prev` operand of a second resolve may cross a GC point. The back end uses it only when it can
                // show that no collection can have run, and RS4GC treats it like any other heap pointer.
                if (auto res = dyn_cast<eco::SpanResolveOp>(user))
                    if (res.getPrev() && operand.getOperandNumber() == 1)
                        continue;
                if (collectsBetween(v, user)) {
                    Operation *gc = collectBetween(v, user); // The same answer, but naming the op.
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
// Array and chunk spans
//===----------------------------------------------------------------------===//
//
// An `ElmArray` and a `ListBacking` both keep their elements in 8-byte slots from
// byte 16, so the two families share the code below, and "array" there means
// either unless a comment says otherwise. An access passes the object through the
// `__eco_resolve_fwd` marker, unless it is already resolved, and then addresses
// the slot with a GEP in `ptr addrspace(1)`, so it makes no raw pointer.

namespace layout = eco::detail::layout;

/// The LLVM alias scopes that separate stores into a newly allocated array from loads of objects that existed before.
///
/// This is meant to let LLVM vectorize a loop that reads one array and writes another, whose `ptr addrspace(1)`
/// pointers it cannot compare at run time. Each `eco.span.alloc` of the array or chunk family has a scope. An
/// `eco.span.store` is in the scope if its buffer operand is the alloc's result, or a resolved base that
/// `SpanGCSafety` traces to it. One that reaches the object another way, such as through an argument of an
/// `scf.while`, has no scope. An `eco.span.load` is `noalias` with the scope if the loaded object's value properly
/// dominates the alloc. Within one execution of the alloc that object existed first, and so is another one. In a loop
/// it may be an object that an earlier execution made. For an array, the lowering of the alloc declares the scope
/// right after the allocation, so that the scope stands for one execution. It declares none for a chunk, so there the
/// `noalias` can be untrue.
struct ArrayAliasScopes {
    DenseMap<Operation *, LLVM::AliasScopeAttr> allocScope; ///< The scope of each `eco.span.alloc`.
    DenseMap<Operation *, ArrayAttr> storeScopes;           ///< The scopes each `eco.span.store` is in.
    DenseMap<Operation *, ArrayAttr> loadNoalias;           ///< The scopes each `eco.span.load` is noalias with.
};

/// The unit attribute this pass sets on an `eco.span.cursor` of the array or chunk family whose end no op reads. The
/// lowering then reads no length, and gives the cursor an end of 0.
constexpr const char *kEndUnusedAttr = "eco.end_unused";

/// The unit attribute this pass sets on an `eco.span.store`, `eco.span.write` or `eco.span.copy` into an array or chunk
/// backing that an `eco.span.alloc` earlier in the same block made, with no GC point in between. The access then uses
/// the object as it is, without the `__eco_resolve_fwd` marker.
constexpr const char *kFreshBuilderAttr = "eco.fresh_builder";

/// Emits an index cursor of the struct type `cursorType` from `pos` and `end`, both i64.
static Value createIndexCursor(OpBuilder &b, Location loc, Value pos, Value end,
                               Type cursorType) {
    Value c = LLVM::UndefOp::create(b, loc, cursorType);
    c = LLVM::InsertValueOp::create(b, loc, c, pos, ArrayRef<int64_t>{0});
    return LLVM::InsertValueOp::create(b, loc, c, end, ArrayRef<int64_t>{1});
}

/// Emits a read of field `index` of the lowered index cursor `cursor`: 0 is the position and 1 the end.
static Value indexCursorField(OpBuilder &b, Location loc, Value cursor, int64_t index) {
    return LLVM::ExtractValueOp::create(b, loc, b.getI64Type(), cursor,
                                        ArrayRef<int64_t>{index});
}

/// Emits a `ptr addrspace(1)` to byte `byteOffset` (i64) of the heap object `arr`.
///
/// `arr` goes through the `__eco_resolve_fwd` marker first, unless `resolved` is true, which says that it is the result
/// of an `eco.span.resolve` or a new object that no collection can have moved.
static Value arrayFieldPtr(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr,
                           Value byteOffset, bool resolved = false) {
    auto hptrTy = LLVM::LLVMPointerType::get(b.getContext(), /*addressSpace=*/1);
    Value base = resolved ? arr
                          : LLVM::CallOp::create(b, loc, rt.resolveFwd, ValueRange{arr}).getResult();
    return LLVM::GEPOp::create(b, loc, hptrTy, b.getI8Type(), base, ValueRange{byteOffset});
}

/// Emits a `ptr addrspace(1)` to slot `idx` (i64) of the array `arr`. `resolved` is as for `arrayFieldPtr`. Nothing
/// checks `idx`.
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

/// Emits a read of the capacity of the `ListBacking` `lb` as an i32. It is `Header.size`, the upper half of the header
/// word, at byte 4.
static Value backingCapacity32(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value lb) {
    Value ptr = arrayFieldPtr(b, loc, rt, lb, LLVM::ConstantOp::create(b, loc, b.getI64Type(), int64_t{4}));
    return LLVM::LoadOp::create(b, loc, b.getI32Type(), ptr, 4);
}

/// Emits a read of the length of the `ElmArray` `arr` as an i32.
static Value arrayLength32(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value arr) {
    Value ptr = arrayFieldPtr(b, loc, rt, arr,
        LLVM::ConstantOp::create(b, loc, b.getI64Type(),
                                 static_cast<int64_t>(layout::ArrayLengthOffset)));
    return LLVM::LoadOp::create(b, loc, b.getI32Type(), ptr, 4);
}

/// Emits a load of slot `idx` (i64) of the array `arr` as an element whose type before conversion is `valueType`. `tc`
/// converts that type.
///
/// `resolved` is as for `arrayFieldPtr`. The load is marked noalias with the scopes `noalias`, unless that is null. A
/// boxed slot's word becomes a pointer through the slot-cast barrier.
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

/// Emits a store of `v`, whose type before conversion is `valueType`, in slot `idx` (i64) of the array `arr`, which is
/// still being built.
///
/// The slot gets an i64 word: a Float's bits, a Char zero-extended, or a boxed value through the slot-cast barrier. The
/// store of a boxed value is tagged `eco.boxed_slot`, which the pass that checks boxed stores looks for. `resolved` is
/// as for `arrayFieldPtr`, and the stores are in the alias scopes `own`, unless that is null.
///
/// If `trackLength` is true and the value is boxed, the array's length becomes `idx + 1`. The collector traces a boxed
/// array only up to its length, so elements must be stored in index order. `trackLength` must be false for a
/// `ListBacking`.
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
    // A ListBacking has no length to keep: its boxed slots are zeroed when it is allocated, and the word where an
    // ElmArray has its length is another field, `hd`.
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

/// Lowers `eco.span.load` to a load of the slot at the cursor's position plus `index`.
struct SpanLoadOpLowering : public OpConversionPattern<eco::SpanLoadOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes &scopes;
    /// Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it.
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

/// Lowers `eco.span.store` to a store in the slot at the cursor's position plus `index`. For a boxed `ElmArray` the
/// length then becomes that slot's index plus one.
struct SpanStoreOpLowering : public OpConversionPattern<eco::SpanStoreOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes &scopes;
    /// Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it.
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

/// Lowers `eco.span.resolve` to a call of the `__eco_resolve_fwd` marker or, when the op names the base it replaces as
/// `prev`, of `__eco_reresolve_fwd`. The back end expands the second to `prev` itself where it can show that no
/// collection can have run since `prev` was defined.
struct SpanResolveOpLowering : public OpConversionPattern<eco::SpanResolveOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
// The types below are rewrite patterns, one for each op or, for `WidthCallOpLowering`, for two. A pattern that takes
// `rt` keeps a reference to it. Operand names in the comments are those of the op.

/// Lowers `eco.span.alloc` to the allocation of an object of the cursor's family and a cursor over its whole body.
///
/// - A chunk backing is allocated inline, as a builder. Its size must be at most 510 elements, which the code that
///   emits the op guarantees.
/// - An array comes from `eco_array_builder_alloc`, also as a builder. Its alias scope, if `scopes` has one, is
///   declared after it.
/// - A String with u8 units and the unit attribute `eco.small_u8` is a UTF-8 leaf, allocated inline.
/// - Any other String comes from `eco_string_builder_alloc`. A String has no builder bit.
/// - A Bytes value comes from `elm_alloc_bytebuffer`, and is made a builder if the op has `eco.builder`.
///
/// A String or Bytes value of size 0 is the Empty constant, and its cursor is empty.
struct SpanAllocOpLowering : public OpConversionPattern<eco::SpanAllocOp> {
    const SpanRuntimeFuncs &rt;
    const ArrayAliasScopes *scopes; ///< The alias scopes of the new arrays, or null for none.
    /// Creates the pattern over `rt`'s declarations and `scopes`, which must outlive it. `scopes` may be null.
    SpanAllocOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt,
                        const ArrayAliasScopes *scopes = nullptr)
        : OpConversionPattern(tc, ctx), rt(rt), scopes(scopes) {}

    LogicalResult
    matchAndRewrite(eco::SpanAllocOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto cursorEcoType = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (cursorEcoType.getFamily() == eco::SpanFamily::Chunk) {
            // Everything the collector reads is stored before any GC point: the header (tag, kind, builder bit and
            // size), `hd` as 0, and zeros in the slots of a boxed backing. The object takes 16 + 8 * size bytes, and
            // the marker's limit of 4096 bytes is where the limit of 510 elements comes from.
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
            // eco_array_builder_alloc returns an array that is already a builder.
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
            // The code that emits the op guarantees 1 to 31 bytes and that UTF-8 Strings are enabled. The header is
            // stored, and the last word is zeroed. Without a hash slot that clears all the padding after the bytes;
            // with one, up to 3 bytes of padding before the last word may stay unwritten. The cursor writes the bytes,
            // and nothing before that can collect, because SpanGCSafety rejects a String written across a GC point. A
            // leaf this short has a hash slot only with `eco.hash_slot`: then the header has the hash-slot flag and the
            // object is 4 bytes longer before rounding. The slot is the end of the zeroed word, which marks it as
            // empty.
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
            // A String of `size` units of the cursor's width, whose contents the cursor writes.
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

/// Returns whether no op reads the end of the index cursor `cursor`.
///
/// It follows the cursor through the ops that pass it on as a new cursor: read, write, advance, extract and copy. Loads
/// and stores do not read the end. Any other use counts as reading it, including a require, a finish, a loop and a
/// branch.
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

/// Lowers `eco.span.cursor` to a cursor over the whole body of an existing object.
///
/// A chunk backing gives `{0, capacity}` and an array `{0, length}`, or an end of 0 if the op has `eco.end_unused`. A
/// String or Bytes value gives its data pointer and that pointer plus its length in bytes. A build with
/// `ECO_HEAP_VALIDATE` also emits a check that an array has the cursor's element kind, or a String its unit width.
struct SpanCursorOpLowering : public OpConversionPattern<eco::SpanCursorOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanCursorOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanCursorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto cursorEcoType = cast<eco::SpanCursorType>(op.getType());
        if (cursorEcoType.getFamily() == eco::SpanFamily::Chunk) {
            // The end is the backing's capacity.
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
            // Checks that a non-empty array has the element kind of the cursor.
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
            // The length is in units, and 0 for the Empty constant.
            len = unitsToBytes(rewriter, loc,
                LLVM::CallOp::create(rewriter, loc, rt.stringLen,
                                     ValueRange{adaptor.getBuffer()}).getResult(),
                cursorEcoType);
#if ECO_HEAP_VALIDATE
            // Checks that the String's units have the cursor's width. A String in a UTF-8 form is all ASCII, and u8.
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

/// Lowers `eco.span.length` to a read of the number of elements, as an i32 or an i64 according to the op's result: a
/// String's length in units, a chunk backing's capacity, an array's length, or a Bytes value's length from
/// `elm_bytebuffer_len`.
struct SpanLengthOpLowering : public OpConversionPattern<eco::SpanLengthOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanLengthOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanLengthOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        if (op.getFamily() == eco::SpanFamily::String) {
            // The marker gives 0 for the Empty constant, and otherwise the size in the header.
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

/// Lowers `eco.span.require` to an i1 that is true when `count` is at most the number of elements between the cursor's
/// position and its end.
///
/// The comparison is unsigned and in 64 bits. An i32 count is zero-extended. An i64 count, such as a length read from
/// the data, is compared as it is, so a negative Elm Int does not pass, and one of 2^32 or more is not cut short.
///
/// The cursor must not be past its end, which nothing checks: the number left would wrap to a huge one.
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

/// Lowers `eco.span.advance` to the cursor `count` elements further on, with the same end. An i32 count is
/// zero-extended. Nothing checks the new position.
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

/// Lowers `eco.span.write` to a store of one element at the cursor, and the cursor one element further on.
///
/// A pointer cursor stores the low byte (u8) or the low 16 bits (u16) of the value. An array cursor stores a slot, and
/// for a boxed array the length then covers it.
struct SpanWriteOpLowering : public OpConversionPattern<eco::SpanWriteOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanWriteOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanWriteOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getType());

        if (isIndexCursorValue(op.getCursor())) {
            // The verifier admits no chunk here, so the length can be kept.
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

/// Lowers `eco.span.write_scalar` to an unaligned store of the value as the scalar, and the cursor the scalar's width
/// further on. An integer is truncated to the width, so a signed and an unsigned scalar of one width store the same
/// bits. An f32 is rounded from the f64.
///
/// The bytes are swapped for a big-endian write and stored as they are otherwise, which is right only on a
/// little-endian target.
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
            // Only an integer can be byte-swapped.
            Value asInt = LLVM::BitcastOp::create(rewriter,
                loc, rewriter.getI32Type(), val32);
            if (bigEndian)
                asInt = LLVM::ByteSwapOp::create(rewriter, loc, asInt);
            stored = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF32Type(), asInt);
            break;
        }
        case eco::SpanScalar::F64: {
            width = 8;
            // Only an integer can be byte-swapped.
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

/// Lowers `eco.span.copy` to one memcpy of `count` elements, and both cursors that many elements further on. If the
/// destination is a boxed array, its length is then raised to cover the copied slots.
struct SpanCopyOpLowering : public OpConversionPattern<eco::SpanCopyOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
                // The length only ever goes up, so a copy of no elements leaves the builder's length as it was.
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

/// Lowers `eco.span.fill`, which is on an array being built, to a call of `eco_array_fill` with the value as a slot
/// word, and the cursor `count` elements further on.
struct SpanFillOpLowering : public OpConversionPattern<eco::SpanFillOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.string.utf8_encode` to a call of `elm_utf8_copy` at the cursor, and the cursor advanced by the number of
/// bytes that the call returns.
///
/// `mayCollect` does not count this op as a GC point, so that function must not run a collection.
struct StringUtf8EncodeOpLowering : public OpConversionPattern<eco::StringUtf8EncodeOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `OpT`, which is `eco.string.utf8_width` or `eco.bytes.encoder_width`, to a call of a runtime function on the
/// op's one operand, a heap value. The i32 that the call returns, a number of bytes, is the result.
///
/// `mayCollect` does not count these ops as GC points, so the function must not run a collection.
template <typename OpT>
struct WidthCallOpLowering : public OpConversionPattern<OpT> {
    LLVM::LLVMFuncOp fn; ///< The function to call: `elm_utf8_width` or `elm_encoder_size`.
    /// Creates the pattern that calls `fn`.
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

/// Lowers `eco.bytes.encoder_write` to a call of `elm_encoder_write_into` at the cursor, and the cursor advanced by the
/// number of bytes that the call returns.
///
/// `mayCollect` does not count this op as a GC point, so that function must not run a collection.
struct BytesEncoderWriteOpLowering : public OpConversionPattern<eco::BytesEncoderWriteOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
// Reads
//===----------------------------------------------------------------------===//
//
// `eco.span.read` and `eco.span.read_scalar` give the value and a cursor past it,
// and do not check the end. The code that emits them must have checked, with an
// `eco.span.require` or the bound of a loop.

/// Lowers `eco.span.read` to a load of the element at the cursor, and the cursor one element further on. A u8 or u16
/// unit is zero-extended to i64. An array element is loaded as its own type.
struct SpanReadOpLowering : public OpConversionPattern<eco::SpanReadOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanReadOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanReadOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type cursorType = getTypeConverter()->convertType(op.getResult().getType());

        if (isIndexCursorValue(op.getCursor())) {
            // An array cursor: load the slot at the position, then add one to the position.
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

/// Emits loads of the `n` bytes at `ptr`, one at a time, and returns them assembled into an integer of type `intType`,
/// which must be `n` bytes wide. The byte at `ptr` is the most significant one if `bigEndian`, and otherwise the least.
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

/// Lowers `eco.span.read_scalar` to a read of the scalar at the cursor, and a cursor past it.
///
/// The bytes are loaded one at a time and assembled in the byte order asked for, so the read does not depend on the
/// alignment or the byte order of the target. An integer is extended to i64, with or without sign as the scalar says,
/// and an f32 to f64.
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
                // (b0 << 8) | b1
                Value shifted = LLVM::ShlOp::create(rewriter, loc, b0_16, eight);
                val16 = LLVM::OrOp::create(rewriter, loc, shifted, b1_16);
            } else {
                // (b1 << 8) | b0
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

/// Returns the converted value of the buffer that `gc` knows for `cursor`, or null if it knows none. `cursor` is a
/// value from before the conversion.
static Value convertedBufferOf(SpanGCSafety &gc, Value cursor,
                               ConversionPatternRewriter &rewriter) {
    Value buffer = gc.bufferOf(cursor);
    return buffer ? rewriter.getRemappedValue(buffer) : Value();
}

/// Emits the distances in bytes, as i64s, of the current and the end pointer of the lowered pointer cursor `cursor`, in
/// that order, from `data`, the start of its buffer's body.
static std::pair<Value, Value> cursorOffsets(OpBuilder &builder, Location loc,
                                             Value cursor, Value data) {
    auto i64 = builder.getI64Type();
    Value base = LLVM::PtrToIntOp::create(builder, loc, i64, data);
    Value ptr = LLVM::PtrToIntOp::create(builder, loc, i64, extractPtr(builder, loc, cursor));
    Value end = LLVM::PtrToIntOp::create(builder, loc, i64, extractEnd(builder, loc, cursor));
    return {LLVM::SubOp::create(builder, loc, ptr, base),
            LLVM::SubOp::create(builder, loc, end, base)};
}

/// Lowers `eco.span.cursor_offsets` to the distances in bytes of the cursor's two pointers from the start of its
/// buffer's body.
struct SpanCursorOffsetsOpLowering : public OpConversionPattern<eco::SpanCursorOffsetsOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.span.cursor_rebase` to a cursor at the given distances from the start of the buffer's body, wherever the
/// body is when the op runs.
struct SpanCursorRebaseOpLowering : public OpConversionPattern<eco::SpanCursorRebaseOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.span.builder_end` to a call of `elm_bytebuffer_builder_end`, which clears the buffer's builder bit.
struct SpanBuilderEndOpLowering : public OpConversionPattern<eco::SpanBuilderEndOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.span.finish`, which marks the point where a filled object is published.
///
/// For an array it calls `eco_array_builder_finish`, which sets the length to the cursor's end and clears the builder
/// bit. For a chunk backing it clears the bit inline. For Bytes and Strings it emits nothing: a Bytes builder is ended
/// by its own `eco.span.builder_end`, and a String is never one.
struct SpanFinishOpLowering : public OpConversionPattern<eco::SpanFinishOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    SpanFinishOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}

    LogicalResult
    matchAndRewrite(eco::SpanFinishOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto ct = cast<eco::SpanCursorType>(op.getCursor().getType());
        if (ct.getFamily() == eco::SpanFamily::Chunk) {
            // The builder bit is bit 31, the top bit of the lower half of the header word. `hd` stays 0.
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

/// Lowers an `eco.span.extract` or `eco.span.view` of a String, and returns the resulting String and the new cursor, in
/// that order.
///
/// It emits a call of `helper`, which must be `eco_string_extract` or `eco_string_view`, for the `count64` units at
/// `cursor`, a cursor of type `ct` over `buffer`. The call may collect, so the new cursor, which has the struct type
/// `cursorType` and is `count64` units further on, is made from `buffer` after it.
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

/// Lowers `eco.span.view`, which is only on Strings, to a call of `eco_string_view`, and a cursor past the units that
/// the view shares.
struct SpanViewOpLowering : public OpConversionPattern<eco::SpanViewOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.string.width` to a test that the String's shape (see `StringShapeOpLowering`) is 2 or more. It is
/// therefore true for a rope as well as for a flat UTF-16 String.
struct StringWidthOpLowering : public OpConversionPattern<eco::StringWidthOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.string.shape` to a call of the `__eco_string_shape_inline` marker, which gives 0 for the Empty constant,
/// 1 for a UTF-8 form, 2 for a flat UTF-16 form and 3 for a rope.
struct StringShapeOpLowering : public OpConversionPattern<eco::StringShapeOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.string.utf8_enabled` to a call of `eco_utf8_strings_enabled`, whose i8 result is tested against 0.
struct StringUtf8EnabledOpLowering : public OpConversionPattern<eco::StringUtf8EnabledOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.string.ascii_unit` to a call of `eco_ascii_unit_string`. The back end normally replaces the call with a
/// load from the runtime's table of one-unit Strings.
struct StringAsciiUnitOpLowering : public OpConversionPattern<eco::StringAsciiUnitOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    StringAsciiUnitOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::StringAsciiUnitOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.asciiUnit,
                                                    ValueRange{adaptor.getUnit()}).getResult());
        return success();
    }
};

/// Lowers `eco.string.flat` to a call of `eco_string_flat`, which returns a flat copy of a rope, and any other String
/// itself.
struct StringFlatOpLowering : public OpConversionPattern<eco::StringFlatOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
// List nodes
//===----------------------------------------------------------------------===//

/// Emits a load of the word at byte `off` of the heap object `obj`, which goes through the `__eco_resolve_fwd` marker.
/// The load has type `t`, an i32 or an i64, or i64 when `t` is null.
static Value loadNodeWord(OpBuilder &b, Location loc, const SpanRuntimeFuncs &rt, Value obj, int64_t off,
                          Type t = Type()) {
    Value ptr = arrayFieldPtr(b, loc, rt, obj, LLVM::ConstantOp::create(b, loc, b.getI64Type(), off));
    Type ty = t ? t : b.getI64Type();
    return LLVM::LoadOp::create(b, loc, ty, ptr, ty.isInteger(32) ? 4 : 8);
}

/// Emits the conversion of `w`, the i64 word of a slot, to an element whose type before conversion is `valueType`. A
/// boxed value goes through the slot-cast barrier, a Float is bitcast, a Char truncated, and an Int is `w` itself. `tc`
/// converts the type of a Char.
static Value slotWordAs(OpBuilder &b, Location loc, Value w, Type valueType, const TypeConverter *tc) {
    if (isa<eco::ValueType>(valueType))
        return eco::detail::heapLoadI64ToValue(b, loc, w);
    if (valueType.isF64())
        return LLVM::BitcastOp::create(b, loc, b.getF64Type(), w);
    if (eco::isEcoCharType(valueType))
        return LLVM::TruncOp::create(b, loc, tc->convertType(valueType), w);
    return w;
}

/// Lowers `eco.list.node_kind` to a call of the `__eco_list_node_kind_inline` marker, which gives 0 for Nil, 1 for a
/// cons cell and 2 for a chunk.
struct ListNodeKindOpLowering : public OpConversionPattern<eco::ListNodeKindOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    ListNodeKindOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListNodeKindOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, op.getLoc(), rt.listNodeKind,
                                                    ValueRange{adaptor.getNode()}).getResult());
        return success();
    }
};

/// Lowers `eco.list.cons_head` to a load of a cons cell's head as the type of the op's result.
struct ListConsHeadOpLowering : public OpConversionPattern<eco::ListConsHeadOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    ListConsHeadOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListConsHeadOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        Value w = loadNodeWord(rewriter, op.getLoc(), rt, adaptor.getNode(), layout::ConsHeadOffset);
        rewriter.replaceOp(op, slotWordAs(rewriter, op.getLoc(), w, op.getHead().getType(), getTypeConverter()));
        return success();
    }
};

/// Lowers `eco.list.cons_tail` to a load of a cons cell's tail, through the slot-cast barrier.
struct ListConsTailOpLowering : public OpConversionPattern<eco::ListConsTailOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    ListConsTailOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListConsTailOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        Value w = loadNodeWord(rewriter, op.getLoc(), rt, adaptor.getNode(), layout::ConsTailOffset);
        rewriter.replaceOp(op, eco::detail::heapLoadI64ToValue(rewriter, op.getLoc(), w));
        return success();
    }
};

/// Lowers `eco.list.chunk` to loads of the fields of a `ConsChunk`: the backing at byte 8, the 32-bit offset at 16, the
/// 32-bit length of the whole list from this node at 20, and the next node at 24. The offset and the length are
/// zero-extended to i64.
struct ListChunkOpLowering : public OpConversionPattern<eco::ListChunkOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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

/// Lowers `eco.list.make_chunk` to an inline allocation of a 32-byte `ConsChunk` and stores of all its fields. The
/// offset and the length are truncated to 32 bits.
struct ListMakeChunkOpLowering : public OpConversionPattern<eco::ListMakeChunkOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
    ListMakeChunkOpLowering(const TypeConverter &tc, MLIRContext *ctx, const SpanRuntimeFuncs &rt)
        : OpConversionPattern(tc, ctx), rt(rt) {}
    LogicalResult matchAndRewrite(eco::ListMakeChunkOp op, OpAdaptor adaptor,
                                  ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64 = rewriter.getI64Type(), i32 = rewriter.getI32Type(), i8 = rewriter.getI8Type();
        auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
        namespace ve = eco::detail::value_enc;
        // The two pointers become raw words only after the allocation, because a raw word that is live across a GC
        // point is not updated by the collector. The barriers that convert them are gc-leaf, so nothing between the
        // allocation and the stores can collect.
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

/// Lowers `eco.string.rest_view` to an inline allocation of a 24-byte object that shares the units of a flat String
/// after its first code point: a `StringSlice` of a UTF-16 form, or a UTF-8 view of a UTF-8 form. It emits no branch.
///
/// The String must not be the Empty constant or a rope. `used` is the number of units in its first code point, and
/// `length` the number after it. The emitted code checks none of this.
///
/// The new object refers to the root base, so slices and views never chain: the base of a String that is itself a slice
/// or view, and otherwise the String, which for a large String is its header and not its body.
///
/// The allocation may collect. The tag and the old offset are plain numbers, so they are read before it. The word of
/// the base is a raw pointer that the collector would not update, so it is read afterwards, from the String resolved
/// again. Nothing between the allocation and the stores can collect.
struct StringRestViewOpLowering : public OpConversionPattern<eco::StringRestViewOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
        // Only a slice or view has an offset at byte 16, and a leaf may end there. For any other form the load reads
        // the header instead, and its result is not used. The load of the base word at byte 8 below needs no such care,
        // because every String object is at least 16 bytes.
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
        // The 32-bit offset and an empty 32-bit hash slot, as one little-endian word.
        Value offNew = LLVM::AddOp::create(rewriter, loc, LLVM::ZExtOp::create(rewriter, loc, i64, off0), adaptor.getUsed());
        LLVM::StoreOp::create(rewriter, loc, LLVM::AndOp::create(rewriter, loc, offNew, c64(0xFFFFFFFFll)), at(obj, 16), 8);
        rewriter.replaceOp(op, obj);
        return success();
    }
};

/// Emits a test that `c & 0xFC00` equals `tag`, for a UTF-16 unit `c` held as an i32. With 0xD800 it tests for a high
/// surrogate, and with 0xDC00 for a low one.
static Value surrogateIs(OpBuilder &b, Location loc, Value c, int64_t tag) {
    auto i32 = b.getI32Type();
    Value m = LLVM::AndOp::create(b, loc, c, LLVM::ConstantOp::create(b, loc, i32, 0xFC00));
    return LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::eq, m,
                                LLVM::ConstantOp::create(b, loc, i32, tag));
}

/// Emits the code point of the surrogate pair `hi`, `lo`, all i32s. The result means nothing for other units.
static Value combinePair(OpBuilder &b, Location loc, Value hi, Value lo) {
    auto i32 = b.getI32Type();
    auto c = [&](int64_t v) { return LLVM::ConstantOp::create(b, loc, i32, v); };
    Value h = LLVM::ShlOp::create(b, loc, LLVM::SubOp::create(b, loc, hi, c(0xD800)), c(10));
    Value l = LLVM::SubOp::create(b, loc, lo, c(0xDC00));
    return LLVM::AddOp::create(b, loc, LLVM::AddOp::create(b, loc, h, l), c(0x10000));
}

/// Emits a load of the UTF-16 unit at `p`, zero-extended to i32.
static Value loadUnit16(OpBuilder &b, Location loc, Value p) {
    return LLVM::ZExtOp::create(b, loc, b.getI32Type(), LLVM::LoadOp::create(b, loc, b.getI16Type(), p));
}

/// Lowers `eco.span.read_char` to a read of the code point at the cursor, and a cursor past it.
///
/// On u8 it is one byte. On u16 it is the two units of a surrogate pair, if a high surrogate is followed by a low one
/// before the end, and otherwise the one unit as it is. No branch is emitted, because the op may be in a region that
/// must have a single block. The second unit is therefore always loaded, from the first one's address when there is
/// none before the end.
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

/// Lowers `eco.span.read_char_back` to a read of the code point that ends just before `pos`, and the position of its
/// first unit.
///
/// On u8 it is the byte before `pos`. On u16 it is the unit before `pos`, combined with the one before that when the
/// two are a surrogate pair. No branch is emitted: when `pos` is 1, the load of the earlier unit reads the later one
/// again. `pos` counts units from the cursor's position, which must be the start of the String's units, and must be
/// greater than 0. Nothing checks either.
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

/// Lowers `eco.span.write_char` to a store of the code point at the cursor, and a cursor past it.
///
/// On u8 it stores the low byte. On u16 it stores one unit, or a surrogate pair for a code point above 0xFFFF. No
/// branch is emitted, so there are always two stores. For a single unit both go to the same address, so nothing is
/// written past a span that has room for one unit only.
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

/// Lowers `eco.span.extract` to a value that holds the next `count` elements, and a cursor past them. With an index
/// cursor the value is a new array. For Bytes it is a new object, or the Empty constant for no elements. For a String
/// it comes from `eco_string_extract`, which copies the units unless it can return an existing String, such as the
/// Empty constant for no units, the String itself for the whole of it, or a shared String of one ASCII unit.
///
/// The allocation may collect and move the source, a `ptr addrspace(1)` that RS4GC keeps up to date. For Bytes, the
/// cursor's distances from the start of the source are therefore taken before the allocation, and the source pointer
/// and the new cursor are made from them after it. For a String, `lowerStringSub` does the same around
/// `eco_string_extract`. An array's index cursor needs nothing.
struct SpanExtractOpLowering : public OpConversionPattern<eco::SpanExtractOp> {
    const SpanRuntimeFuncs &rt;
    /// Creates the pattern over `rt`'s declarations, which must outlive it.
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
            // Fill a new array builder of `count` slots with one memcpy, then finish it. The source is a GC value
            // across the allocation, and is resolved after it.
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

        // The cursor's distances from the start of the source, taken before the allocation.
        Value data0 = LLVM::CallOp::create(rewriter,
            loc, rt.bytebufferData, ValueRange{source}).getResult();
        auto [pos, endOff] = cursorOffsets(rewriter, loc, adaptor.getCursor(), data0);

        auto allocCall = LLVM::CallOp::create(rewriter,
            loc, rt.allocBytebuffer, ValueRange{count.getType() == i64
                ? LLVM::TruncOp::create(rewriter, loc, rewriter.getI32Type(), count).getResult()
                : count});
        Value newBuffer = allocCall.getResult();

        // The source may have moved, so find its bytes again.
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

/// Lowers `eco.string.utf8_decode` to a call of `elm_utf8_decode` on the next `count` bytes, a cursor past them, and an
/// `ok` that is true when the call's result is not null.
///
/// The call may collect, so it is given the buffer and an offset, truncated to 32 bits, rather than a pointer. The new
/// cursor is made from the buffer after the call. The pattern fails to match when the analysis knows no buffer for the
/// cursor.
struct StringUtf8DecodeOpLowering : public OpConversionPattern<eco::StringUtf8DecodeOp> {
    const SpanRuntimeFuncs &rt;
    SpanGCSafety &gc; ///< The analysis that knows the buffer of each cursor.
    /// Creates the pattern over `rt`'s declarations and `gc`'s buffers. Both must outlive it.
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

        // elm_utf8_decode returns null for bytes that are not valid UTF-8.
        auto decodeCall = LLVM::CallOp::create(rewriter,
            loc, rt.utf8Decode, ValueRange{source, pos32, adaptor.getCount()});
        Value stringVal = decodeCall.getResult();

        auto hptrTy = LLVM::LLVMPointerType::get(rewriter.getContext(), 1);
        Value nullPtr = LLVM::ZeroOp::create(rewriter, loc, hptrTy);
        Value ok = LLVM::ICmpOp::create(rewriter,
            loc, LLVM::ICmpPredicate::ne, stringVal, nullPtr);

        // The buffer may have moved, so make the cursor again from its bytes, advanced by `count`.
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

/// The module pass that `createSpanToLLVMPass` returns. Its argument name is `span-to-llvm`.
///
/// It converts only the top-level ops that contain a span-family op (`isSpanFamilyOp`), in parallel. Inside them it
/// converts only the span-family ops, though it may bridge the operands of others with unrealized_conversion_cast. A
/// module with no span-family op is left unchanged.
struct SpanToLLVMPass : public PassWrapper<SpanToLLVMPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(SpanToLLVMPass)

    StringRef getArgument() const override { return "span-to-llvm"; }
    /// The text leaves out the String and list ops that are not `utf8_*`.
    StringRef getDescription() const override {
        return "Lower the eco.span, eco.string.utf8_* and eco.bytes.encoder_* ops to LLVM dialect";
    }

    /// Adds the LLVM and eco dialects, whose ops the pass creates.
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<LLVM::LLVMDialect>();
        registry.insert<eco::EcoDialect>();
    }

    /// Runs the pass on the module. It signals failure if the GC analysis or the conversion of any op fails, in which
    /// case the module may be partly converted.
    void runOnOperation() override {
        ModuleOp module = getOperation();
        MLIRContext *ctx = &getContext();

        // Find the top-level ops that hold a span-family op, scanning them in parallel chunks. A chunk writes only the
        // flags of its own indices, and they are read after all chunks are done. A module with no such op gets no
        // symbol table and none of the runtime declarations.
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

        // One symbol table, shared by the declarations and the GC analyses.
        OpBuilder builder(ctx);
        mlir::SymbolTable symTable(module);
        SpanRuntimeFuncs rtFuncs = ensureRuntimeFunctions(module, builder, symTable);

        // Make the alias scopes here, in module order. Most are distinct attributes, so making them in the parallel
        // chunks would let the order in which threads run change the output. The domain has a fixed id, so that every run
        // of this pass uses the same one. The scopes of an append helper have ids made from its name and their order in
        // it, because each part of a program that is lowered alone has its own copy and the copies must be equal.
        const StringAttr domainName = StringAttr::get(ctx, "eco.span.array");
        auto aliasDomain = LLVM::AliasScopeDomainAttr::get(ctx, domainName, domainName);
        DenseMap<Operation *, LLVM::AliasScopeAttr> preAllocScopes;
        for (Operation *top : spanTops) {
            auto name = top->getAttrOfType<StringAttr>(mlir::SymbolTable::getSymbolAttrName());
            const bool copied = name && name.getValue().starts_with(eco::kListAppendHelper);
            unsigned count = 0;
            top->walk([&](eco::SpanAllocOp a) {
                if (!isIndexCursor(cast<eco::SpanCursorType>(a.getCursor().getType())))
                    return;
                preAllocScopes[a] =
                    copied ? LLVM::AliasScopeAttr::get(ctx, StringAttr::get(ctx, name.getValue() + "." + Twine(count++)),
                                                       aliasDomain, StringAttr())
                           : LLVM::AliasScopeAttr::get(aliasDomain);
            });
        }

        // Analyse and convert chunks of `spanTops` in parallel. The chunks share `symTable`, `preAllocScopes` and
        // `rtFuncs` and only read them. The analysis, the maps of alias scopes and the conversion belong to one chunk.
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

            // Mark the accesses to a new array or chunk backing before the first GC point after its allocation.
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

            // Mark the array and chunk cursors whose end nothing reads, as when a single element is read.
            for (size_t i = lo; i < hi; ++i) {
                spanTops[i]->walk([&](eco::SpanCursorOp c) {
                    if (isIndexCursor(cast<eco::SpanCursorType>(c.getType())) &&
                        indexCursorEndUnused(c.getCursor()))
                        c->setAttr(kEndUnusedAttr, UnitAttr::get(ctx));
                });
            }

            // Collect the alias scopes of the accesses while the ops are not yet converted.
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
            // Every span-family op must be converted. Any other op stays as it is, for later passes.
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
