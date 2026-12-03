//===- EcoToLLVMTypes.cpp - Type and constant lowering patterns -----------===//
//
// The eco-to-llvm conversion patterns for the operations that produce an Elm value without allocating a new
// object: `eco.constant`, `eco.constant.null_cons`, `eco.constant.spare` and `eco.string_literal`.
//
// The two constant operations need no heap object at all. An embedded constant (False, True, or Empty, which
// stands for Unit, Nil, Nothing and the empty String among others) and a null-cons word (a nullary constructor
// with its declaration index in bits 43-52) are HPointer words that are not addresses, so each lowers to an
// `i64` constant converted by `inttoptr` to `ptr addrspace(1)`. The words come from `value_enc::encodeConstant`
// and `value_enc::encodeNullCons` in EcoToLLVMInternal.h, which own the encoding.
//
// A non-empty literal is built at run time from immutable, content-addressed data.
// The empty literal is the Empty constant and has no global. Body conversion runs
// in parallel and may not create module-level symbols, so pre-materialization
// creates data and records each site's stable name in EcoRuntime. Equal content
// at different sites keeps distinct data addresses: runtime interning and mutable
// cache slots use them as identity keys. ASCII data uses [L x i8], other data uses
// [L x i16].
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../EcoDialect.h"
#include "../EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/SHA256.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// eco.constant -> inttoptr of the embedded-constant word
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant` to its embedded-constant word as a `ptr addrspace(1)`.
 *
 * The op's kind is passed to `encodeConstant` unchecked.
 */
struct ConstantOpLowering : public OpConversionPattern<ConstantOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        int64_t kindValue = static_cast<int64_t>(op.getKind());
        int64_t encoded = value_enc::encodeConstant(kindValue);

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.constant.null_cons -> inttoptr of the null-cons word (HEAP_044)
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant.null_cons` to the null-cons word of its declaration index, as a
 * `ptr addrspace(1)`.
 *
 * An index below 0 or above `value_enc::NullConsMax` aborts the compiler with `report_fatal_error`.
 */
struct ConstantNullConsOpLowering
    : public OpConversionPattern<ConstantNullConsOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantNullConsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        // The op verifier already rejects this range; the check here does not depend on verification having
        // run.
        int64_t tag = op.getTag();
        if (tag < 0 || tag > static_cast<int64_t>(value_enc::NullConsMax))
            llvm::report_fatal_error(
                "eco.constant.null_cons: ctor index exceeds the 10-bit "
                "null_cons_idx capacity (HEAP_044)");
        int64_t encoded =
            value_enc::encodeNullCons(static_cast<uint64_t>(tag));

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.constant.spare -> inttoptr of the spare word (HEAP_085)
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant.spare` to the spare word of its level, as a `ptr addrspace(1)`.
 *
 * A level below 1 or above `value_enc::NullConsMax` aborts the compiler with `report_fatal_error`.
 */
struct ConstantSpareOpLowering : public OpConversionPattern<ConstantSpareOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantSpareOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        // The op verifier already rejects this range; the check here does not depend on verification having
        // run.
        int64_t level = op.getLevel();
        if (level < 1 || level > static_cast<int64_t>(value_enc::NullConsMax))
            llvm::report_fatal_error("eco.constant.spare: level outside [1, 1023] (HEAP_085)");
        int64_t encoded = value_enc::encodeSpare(static_cast<uint64_t>(level));

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.string_literal -> call eco_alloc_string_literal[_utf8]
//===----------------------------------------------------------------------===//

// Returns whether every byte of `s` is below 0x80, which decides whether a literal's global holds bytes or
// UTF-16 code units.
//
// `isAsciiCasePattern` in EcoToLLVMControlFlow.cpp is a separate copy of the same test for string-case
// patterns. Nothing ties the two together.
static bool isAsciiLiteral(llvm::StringRef s) {
    for (char c : s)
        if (static_cast<unsigned char>(c) & 0x80) return false;
    return true;
}

/**
 * The pattern that lowers a non-empty `eco.string_literal` to a call that builds the String from its global
 * content-addressed data, and the empty literal to the Empty constant.
 *
 * The global must already exist: `preMaterializeStringLiterals` must have run on this `EcoRuntime` for the
 * literal's function. A missing entry is a lowering error.
 */
struct StringLiteralOpLowering : public OpConversionPattern<StringLiteralOp> {
    // The runtime whose data map and runtime-function declarations the pattern uses. It must outlive the
    // pattern.
    const EcoRuntime &runtime;

    // Creates the pattern; `runtime` must outlive it.
    StringLiteralOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringLiteralOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        StringRef value = op.getValue();

        auto hptrTy = getHPtrLLVMType(*ctx);

        if (value.empty()) {
            int64_t encoded = value_enc::encodeConstant(value_enc::Empty);
            Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
            Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
            rewriter.replaceOp(op, result);
            return success();
        }

        // Only read here: the module's symbol table must not change while bodies are converted in parallel.
        auto nameIt = runtime.stringLiteralGlobalForOp.find(op.getOperation());
        if (nameIt == runtime.stringLiteralGlobalForOp.end()) {
            return op.emitOpError("string-literal global not pre-materialized");
        }
        auto addrOf = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, nameIt->second.getValue());

        if (isAsciiLiteral(value)) {
            auto func = runtime.getOrCreateAllocStringLiteralUtf8(rewriter);
            auto lenVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                static_cast<int32_t>(value.size()));
            auto call = LLVM::CallOp::create(rewriter, loc, func,
                ValueRange{addrOf, lenVal});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        std::vector<uint16_t> utf16 = utf8ToUtf16(value);
        size_t length = utf16.size();
        auto func = runtime.getOrCreateAllocStringLiteral(rewriter);
        auto lengthVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
            static_cast<int32_t>(length));
        auto call = LLVM::CallOp::create(rewriter, loc, func,
            ValueRange{addrOf, lengthVal});

        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoTypePatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<ConstantOpLowering>(typeConverter, ctx);
    patterns.add<ConstantNullConsOpLowering>(typeConverter, ctx);
    patterns.add<ConstantSpareOpLowering>(typeConverter, ctx);
    patterns.add<StringLiteralOpLowering>(typeConverter, ctx, runtime);
}

namespace {

// Valid Unicode uses the contract's scalar-count frame. A separate byte frame
// keeps malformed MLIR strings deterministic without changing their decoding.
std::string stringFrame(StringRef value) {
    auto *begin = reinterpret_cast<const llvm::UTF8 *>(value.data());
    auto *cursor = begin;
    bool valid = llvm::isLegalUTF8String(&cursor, begin + value.size());
    std::string frame;
    size_t count = 0;
    if (valid) {
        auto units = utf8ToUtf16(value);
        for (size_t i = 0; i < units.size(); ++i) {
            uint32_t scalar = units[i];
            if (scalar >= 0xD800 && scalar <= 0xDBFF) {
                scalar = 0x10000 + ((scalar - 0xD800) << 10) + (units[++i] - 0xDC00);
            }
            frame += std::to_string(scalar) + ",";
            ++count;
        }
    } else {
        for (unsigned char byte : value.bytes()) {
            frame += std::to_string(byte) + ",";
        }
        count = value.size();
    }
    return std::string(valid ? "unicode:" : "bytes:") +
           std::to_string(count) + ":" + frame;
}

} // namespace

StringAttr eco::detail::preMaterializeStringData(
    OpBuilder &builder, const EcoRuntime &runtime, Operation *site, StringAttr valueAttr,
    StringRef kind, uint64_t sameContentOrdinal) {
    assert(!runtime.frozen && "string data created during parallel body conversion");
    StringRef value = valueAttr.getValue();
    assert(!value.empty() && "empty string uses the embedded Empty constant");
    auto owner = site->getParentOfType<LLVM::LLVMFuncOp>();
    if (!owner) {
        llvm::report_fatal_error("stable string site has no owning LLVM function");
    }
    // Counting only this content within its owner prevents an unrelated earlier
    // literal, case pattern, or function from shifting the discriminator.
    std::string key = "eco.string.site.v1:" + stringFrame(kind) +
        stringFrame(owner.getSymName()) + stringFrame(value) + ":" + std::to_string(sameContentOrdinal);
    llvm::SHA256 hash;
    hash.update(key);
    std::string globalName = "__eco_str_" + llvm::toHex(hash.final(), /*LowerCase=*/true);
    auto inserted = runtime.stringGlobalKeys.try_emplace(globalName, key);
    if (!inserted.second && inserted.first->second != key) {
        llvm::report_fatal_error("stable string symbol collision: " + llvm::Twine(globalName));
    }
    // Existing input symbols cannot silently supply data or ownership metadata.
    // This also detects a clash with a function, not only another LLVM global.
    if (runtime.lookupSymbol(globalName) || runtime.isPending(globalName)) {
        llvm::report_fatal_error("stable string symbol already defined: " + llvm::Twine(globalName));
    }

    auto loc = site->getLoc();
    auto *ctx = builder.getContext();
    auto unitTy = isAsciiLiteral(value) ? IntegerType::get(ctx, 8) : getU16StorageType(ctx);
    std::vector<uint16_t> units;
    if (isAsciiLiteral(value)) {
        units.assign(value.bytes_begin(), value.bytes_end());
    } else {
        units = utf8ToUtf16(value);
    }
    auto arrayTy = LLVM::LLVMArrayType::get(unitTy, units.size());
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(runtime.module.getBody());
    auto globalOp = LLVM::GlobalOp::create(builder, loc, arrayTy, /*isConstant=*/true,
        LLVM::Linkage::Internal, globalName, Attribute{});
    auto symbol = builder.getStringAttr(globalName);
    auto identityAttr = [&](StringRef name, StringRef fallback) {
        auto attr = owner->getAttrOfType<StringAttr>(name);
        return attr ? attr : builder.getStringAttr(fallback);
    };
    globalOp->setAttr("eco.unit_id", identityAttr("eco.unit_id", "eco.unit.v1:link"));
    globalOp->setAttr("eco.symbol_id", symbol);
    globalOp->setAttr("eco.owner", identityAttr("eco.owner", key));
    globalOp->setAttr("eco.module", identityAttr("eco.module", ""));
    globalOp->setAttr("eco.package", identityAttr("eco.package", ""));
    globalOp->setAttr("eco.identity_version", builder.getStringAttr("1"));
    runtime.cacheSymbol(globalOp);
    deferOrBuild(runtime, ctx, [=](OpBuilder &builder) mutable {
        Block *initBlock = builder.createBlock(&globalOp.getInitializerRegion());
        builder.setInsertionPointToStart(initBlock);
        SmallVector<APInt> values;
        values.reserve(units.size());
        for (uint16_t unit : units) {
            values.emplace_back(unitTy.getWidth(), unit);
        }
        auto denseAttr = DenseElementsAttr::get(
            RankedTensorType::get({static_cast<int64_t>(units.size())}, unitTy), ArrayRef<APInt>(values));
        Value arrayVal = LLVM::ConstantOp::create(builder, loc, arrayTy, denseAttr);
        LLVM::ReturnOp::create(builder, loc, arrayVal);
    }, builder);
    return symbol;
}

void eco::detail::preMaterializeStringLiterals(
    OpBuilder &builder, const EcoRuntime &runtime, llvm::ArrayRef<PreMatDemand> demand) {
    for (const PreMatDemand &d : demand) {
        llvm::DenseMap<StringAttr, uint64_t> occurrences;
        for (Operation *o : d.literals) {
            auto op = cast<StringLiteralOp>(o);
            if (!op.getValue().empty()) {
                auto value = op.getValueAttr();
                runtime.stringLiteralGlobalForOp[o] =
                    preMaterializeStringData(builder, runtime, o, value, "literal", occurrences[value]++);
            }
        }
    }
}
