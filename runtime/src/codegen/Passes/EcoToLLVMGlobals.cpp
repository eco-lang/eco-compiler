//===- EcoToLLVMGlobals.cpp - Global variable lowering patterns -----------===//
//
// Lowers the module-level state of an Elm program to LLVM: its globals, the description of its types, and the caches
// that let a constant or a string literal be read without a call once its slot is set. The contracts are on the
// declarations in `EcoToLLVMInternal.h`; this comment says how they are implemented.
//
// Each `eco.global` becomes an internal i64 global, initialised to 0. In a global that holds an `!eco.value` word, 0
// means "unset": a heap pointer is a non-zero address and every embedded constant has `ptr_ind` set, so no such word is
// 0. Such a word is converted to and from `ptr addrspace(1)` through `globalLoadI64ToValue` and
// `globalStoreValueToI64`.
//
// `__eco_init_globals` registers the module's internal i64 globals as GC roots, except three kinds of cache slot:
//
// - A CAF slot, `__eco_caf$<thunk>`, caches the value of a constant defined at top level (a CAF), which is compiled as
//   a function of no arguments, its thunk. The thunk stores into it what `eco_caf_promote` returns, and that runtime
//   function roots the slot itself when the value stays in the collected heap.
// - A scalar CAF slot, `__eco_cafs$<thunk>`, does the same for an Int, Float or Char and holds its raw bits, so it must
//   never be a root. 0 is a valid scalar, so a separate i8 global, `__eco_cafs_init$<thunk>`, says whether it is set.
// - A string-literal slot, `__eco_strlit$<literal global>`, is written only by the runtime's `*_fill` functions, and
//   only with a PermanentSpace word, which never moves and is never collected, so it needs no root.
//
// A rewritten call site tests the slot, or the flag of a scalar one, and makes the call only if the slot is unset. The
// test is built as an `scf.if` rather than new blocks, because the functions it is inserted into may still hold `scf`
// regions, which must stay single-block.
//
// A module describes its types in at most one of two forms, and each has its own lowering here:
//
// - An `eco.type_table` becomes `__eco_type_graph`, a 112-byte struct of seven (pointer, count, padding) triples. Six
//   of the arrays it points to hold no pointers (types, fields, constructors, function argument type ids, type
//   metadata and its items) and are emitted as little-endian byte blobs, in the layouts of `allocator/TypeInfo.hpp`.
//   The string array holds pointers and is built with `insertvalue`, as is the root struct.
// - Each `eco.type_desc` becomes a global of its own, in the layout of `allocator/TypeDesc.hpp`. The comment above
//   `lowerOneTypeDesc` gives the struct.
//
// `__eco_program_info` tells a host that embeds the program where to find these types and which of them is the type of
// the host's flags. `createProgramInfo` makes it.
//
// This file writes the offsets, kinds and sizes of both layouts as numbers of its own. No compile-time check compares
// them with the two headers, so they must be changed together.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../../allocator/TypeInfo.hpp"
#include "mlir/Dialect/SCF/IR/SCF.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// eco.global -> LLVM global variable declaration
//===----------------------------------------------------------------------===//

/// The pattern that replaces `eco.global` with an internal i64 global of the
/// same name, initialised to 0.
struct GlobalOpLowering : public OpConversionPattern<GlobalOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(GlobalOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        auto zeroAttr = rewriter.getI64IntegerAttr(0);

        rewriter.replaceOpWithNewOp<LLVM::GlobalOp>(
            op,
            i64Ty,
            /*isConstant=*/false,
            LLVM::Linkage::Internal,
            op.getSymName(),
            zeroAttr);

        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.load_global -> LLVM load from global address
//===----------------------------------------------------------------------===//

/// The pattern that replaces `eco.load_global` with an i64 load from the global,
/// converted to `ptr addrspace(1)` by `globalLoadI64ToValue`.
struct LoadGlobalOpLowering : public OpConversionPattern<LoadGlobalOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(LoadGlobalOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        auto globalAddr = LLVM::AddressOfOp::create(rewriter,
            loc, ptrTy, op.getGlobal());

        auto loadedValue = LLVM::LoadOp::create(rewriter, loc, i64Ty, globalAddr);
        Value result = globalLoadI64ToValue(rewriter, loc, loadedValue.getResult());

        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.store_global -> LLVM store to global address
//===----------------------------------------------------------------------===//

/// The pattern that replaces `eco.store_global` with a store of the value,
/// converted to i64 by `globalStoreValueToI64`, into the global.
struct StoreGlobalOpLowering : public OpConversionPattern<StoreGlobalOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(StoreGlobalOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        auto globalAddr = LLVM::AddressOfOp::create(rewriter,
            loc, ptrTy, op.getGlobal());

        Value valI64 = globalStoreValueToI64(rewriter, loc, adaptor.getValue());
        LLVM::StoreOp::create(rewriter, loc, valI64, globalAddr);

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.type_table -> LLVM globals for type graph
//===----------------------------------------------------------------------===//

/// The pattern that replaces `eco.type_table` with `__eco_type_graph` and the
/// private arrays it points to.
///
/// If the module already has `__eco_type_graph`, the op is erased and nothing
/// is emitted. An absent or empty array becomes a null pointer and a count of 0.
///
/// The op's verifier does not check its entries. The entries of `func_args` are
/// integers, and those of `types`, `fields`, `ctors` and `type_meta` are
/// arrays. Here an entry of the latter four that is not an array, or is too
/// short for any entry of its table, becomes zero bytes, except that a metadata
/// entry gets the name index 0xFFFFFFFF, "no name". A type entry too short only
/// for its kind keeps its id and kind and has zero data. Where an integer is
/// expected, any other attribute is written as 0. An entry of `strings` that is
/// not a string is left out but still counted. The later strings then move down
/// by one index, and the last pointers of the array are undefined.
///
/// `report_fatal_error` stops the compiler if a type has more than 65,535
/// metadata items, or if, in a nullable type, the name index of the constructor
/// without fields or the index of the null word does not fit the bits it is
/// packed into. A negative name index of a metadata entry means "no name". Most
/// other numbers are cut to the width of their field.
struct TypeTableOpLowering : public OpConversionPattern<TypeTableOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(TypeTableOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto module = op->getParentOfType<ModuleOp>();

        if (module.lookupSymbol("__eco_type_graph")) {
            rewriter.eraseOp(op);
            return success();
        }

        auto i8Ty = IntegerType::get(ctx, 8);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        // EcoTypeGraph: 112 bytes.
        auto typeGraphTy = LLVM::LLVMStructType::getLiteral(ctx, {
            ptrTy, i32Ty, i32Ty,  // types, type_count, padding1
            ptrTy, i32Ty, i32Ty,  // fields, field_count, padding2
            ptrTy, i32Ty, i32Ty,  // ctors, ctor_count, padding3
            ptrTy, i32Ty, i32Ty,  // func_args, func_arg_count, padding4
            ptrTy, i32Ty, i32Ty,  // strings, string_count, padding5
            ptrTy, i32Ty, i32Ty,  // meta, meta_count, padding6
            ptrTy, i32Ty, i32Ty   // meta_items, meta_item_count, padding7
        });

        auto typesAttr = op.getTypes();
        auto fieldsAttr = op.getFields();
        auto ctorsAttr = op.getCtors();
        auto funcArgsAttr = op.getFuncArgs();
        auto stringsAttr = op.getStrings();
        auto metaAttr = op.getTypeMeta();

        OpBuilder::InsertionGuard guard(rewriter);
        rewriter.setInsertionPointToStart(module.getBody());

        // Each pointer-free array is one `[N x i8]` global with a byte-string
        // initializer, not a chain of `insertvalue` ops, which would cost one op
        // per field. The structs have no padding beyond their explicit pad
        // fields, so the packed bytes are the array-of-structs layout. Alignment
        // is set because an i8 array would otherwise be 1-aligned, and the
        // runtime reads it through struct pointers.
        auto appendU32 = [](std::string &b, uint64_t v) {
            b.push_back(char(v & 0xFF));
            b.push_back(char((v >> 8) & 0xFF));
            b.push_back(char((v >> 16) & 0xFF));
            b.push_back(char((v >> 24) & 0xFF));
        };
        auto emitByteBlobGlobal = [&](StringRef name, const std::string &bytes,
                                      uint64_t align) -> LLVM::GlobalOp {
            auto arrTy = LLVM::LLVMArrayType::get(i8Ty, bytes.size());
            auto g = LLVM::GlobalOp::create(rewriter,
                loc, arrTy, /*isConstant=*/true, LLVM::Linkage::Private, name,
                rewriter.getStringAttr(StringRef(bytes.data(), bytes.size())));
            g.setAlignment(align);
            return g;
        };
        auto intAt = [](ArrayAttr a, unsigned i) -> int64_t {
            auto ia = llvm::dyn_cast<IntegerAttr>(a[i]);
            return ia ? ia.getInt() : 0;
        };

        // Strings: one NUL-terminated global per string, and an array of
        // pointers to them.
        uint32_t stringCount = 0;
        LLVM::GlobalOp stringsGlobal = nullptr;
        if (stringsAttr && !stringsAttr->empty()) {
            stringCount = stringsAttr->size();
            SmallVector<LLVM::GlobalOp> stringGlobals;
            for (size_t i = 0; i < stringCount; i++) {
                auto strAttr = llvm::dyn_cast<StringAttr>((*stringsAttr)[i]);
                if (!strAttr) continue;

                auto strValue = strAttr.getValue();
                auto strType = LLVM::LLVMArrayType::get(i8Ty, strValue.size() + 1);

                std::string globalName = "__eco_typestr_" + std::to_string(i);
                auto strGlobal = LLVM::GlobalOp::create(rewriter,
                    loc, strType, /*isConstant=*/true,
                    LLVM::Linkage::Private, globalName,
                    rewriter.getStringAttr(std::string(strValue) + '\0'));
                stringGlobals.push_back(strGlobal);
            }

            auto strPtrArrayTy = LLVM::LLVMArrayType::get(ptrTy, stringCount);
            stringsGlobal = LLVM::GlobalOp::create(rewriter,
                loc, strPtrArrayTy, /*isConstant=*/true,
                LLVM::Linkage::Private, "__eco_strings_array",
                Attribute());

            Block *strInitBlock = rewriter.createBlock(&stringsGlobal.getInitializerRegion());
            rewriter.setInsertionPointToStart(strInitBlock);
            Value strArray = LLVM::UndefOp::create(rewriter, loc, strPtrArrayTy);
            for (size_t i = 0; i < stringGlobals.size(); i++) {
                auto addr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, stringGlobals[i].getSymName());
                strArray = LLVM::InsertValueOp::create(rewriter, loc, strArray, addr, ArrayRef<int64_t>{(int64_t)i});
            }
            LLVM::ReturnOp::create(rewriter, loc, strArray);
            rewriter.setInsertionPointToStart(module.getBody());
        }

        // Type metadata: EcoTypeMeta, 12 bytes {u32 name_index, u32 first_item,
        // u16 item_count, u8 builtin, u8 flags}, from entries
        // [name_index, builtin, flags, item...]; the items go to a u32 array.
        uint32_t metaCount = 0;
        uint32_t metaItemCount = 0;
        LLVM::GlobalOp metaGlobal = nullptr;
        LLVM::GlobalOp metaItemsGlobal = nullptr;
        if (metaAttr && !metaAttr->empty()) {
            metaCount = metaAttr->size();
            std::string bytes;
            std::string items;
            bytes.reserve(metaCount * 12);
            for (size_t i = 0; i < metaCount; i++) {
                auto metaArr = llvm::dyn_cast<ArrayAttr>((*metaAttr)[i]);
                if (!metaArr || metaArr.size() < 3) {
                    appendU32(bytes, 0xFFFFFFFFu);
                    appendU32(bytes, 0);
                    bytes.append(4, '\0');
                    continue;
                }
                int64_t nameIdx = intAt(metaArr, 0);
                size_t nItems = metaArr.size() - 3;
                if (nItems > 0xFFFF)
                    llvm::report_fatal_error("type table: a type has more than 65535 metadata items");
                appendU32(bytes, nameIdx < 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(nameIdx));
                appendU32(bytes, metaItemCount);
                bytes.push_back(char(nItems & 0xFF));
                bytes.push_back(char((nItems >> 8) & 0xFF));
                bytes.push_back(char(intAt(metaArr, 1) & 0xFF));
                bytes.push_back(char(intAt(metaArr, 2) & 0xFF));
                for (size_t j = 3; j < metaArr.size(); j++) appendU32(items, intAt(metaArr, j));
                metaItemCount += static_cast<uint32_t>(nItems);
            }
            metaGlobal = emitByteBlobGlobal("__eco_type_meta_array", bytes, /*align=*/4);
            if (!items.empty())
                metaItemsGlobal = emitByteBlobGlobal("__eco_type_meta_items_array", items, /*align=*/4);
        }

        // Function argument type ids: u32 each.
        uint32_t funcArgCount = 0;
        LLVM::GlobalOp funcArgsGlobal = nullptr;
        if (funcArgsAttr && !funcArgsAttr->empty()) {
            funcArgCount = funcArgsAttr->size();
            std::string bytes;
            bytes.reserve(funcArgCount * 4);
            for (size_t i = 0; i < funcArgCount; i++) {
                auto intAttr = llvm::dyn_cast<IntegerAttr>((*funcArgsAttr)[i]);
                appendU32(bytes, intAttr ? intAttr.getInt() : 0);
            }
            funcArgsGlobal =
                emitByteBlobGlobal("__eco_func_args_array", bytes, /*align=*/4);
        }

        // Constructors: EcoCtorInfo, 16 bytes {u32 ctor_id, u32 name_index,
        // u32 first_field, u32 field_count}.
        uint32_t ctorCount = 0;
        LLVM::GlobalOp ctorsGlobal = nullptr;
        if (ctorsAttr && !ctorsAttr->empty()) {
            ctorCount = ctorsAttr->size();
            std::string bytes;
            bytes.reserve(ctorCount * 16);
            for (size_t i = 0; i < ctorCount; i++) {
                auto ctorArr = llvm::dyn_cast<ArrayAttr>((*ctorsAttr)[i]);
                if (!ctorArr || ctorArr.size() < 4) {
                    bytes.append(16, '\0');
                    continue;
                }
                for (size_t j = 0; j < 4; j++)
                    appendU32(bytes, intAt(ctorArr, j));
            }
            ctorsGlobal =
                emitByteBlobGlobal("__eco_ctors_array", bytes, /*align=*/4);
        }

        // Fields: EcoFieldInfo, 8 bytes {u32 name_index, u32 type_id}.
        uint32_t fieldCount = 0;
        LLVM::GlobalOp fieldsGlobal = nullptr;
        if (fieldsAttr && !fieldsAttr->empty()) {
            fieldCount = fieldsAttr->size();
            std::string bytes;
            bytes.reserve(fieldCount * 8);
            for (size_t i = 0; i < fieldCount; i++) {
                auto fieldArr = llvm::dyn_cast<ArrayAttr>((*fieldsAttr)[i]);
                if (!fieldArr || fieldArr.size() < 2) {
                    bytes.append(8, '\0');
                    continue;
                }
                for (size_t j = 0; j < 2; j++)
                    appendU32(bytes, intAt(fieldArr, j));
            }
            fieldsGlobal =
                emitByteBlobGlobal("__eco_fields_array", bytes, /*align=*/4);
        }

        // Types: EcoTypeInfo, 20 bytes {u32 type_id @0, u8 kind @4,
        // u8 pad[3] @5, u8 data[12] @8}, where `data` is laid out per kind.
        uint32_t typeCount = 0;
        LLVM::GlobalOp typesGlobal = nullptr;
        if (typesAttr && !typesAttr->empty()) {
            typeCount = typesAttr->size();
            std::string bytes;
            bytes.reserve(typeCount * 20);
            for (size_t i = 0; i < typeCount; i++) {
                auto typeArr = llvm::dyn_cast<ArrayAttr>((*typesAttr)[i]);
                if (!typeArr || typeArr.size() < 3) {
                    bytes.append(20, '\0');
                    continue;
                }

                uint32_t typeId = static_cast<uint32_t>(intAt(typeArr, 0));
                uint8_t kind = static_cast<uint8_t>(intAt(typeArr, 1));

                // An unknown kind, or one whose entry is too short for it, leaves
                // `data` zero.
                char data[12] = {0};
                auto putU16 = [&](size_t off, uint64_t v) {
                    data[off + 0] = char(v & 0xFF);
                    data[off + 1] = char((v >> 8) & 0xFF);
                };
                auto putU32 = [&](size_t off, uint64_t v) {
                    data[off + 0] = char(v & 0xFF);
                    data[off + 1] = char((v >> 8) & 0xFF);
                    data[off + 2] = char((v >> 16) & 0xFF);
                    data[off + 3] = char((v >> 24) & 0xFF);
                };

                switch (kind) {
                case 0: // Primitive: prim_kind (u8) @0
                    data[0] = char(intAt(typeArr, 2) & 0xFF);
                    break;
                case 1: // List: elem_type_id (u32) @0
                    putU32(0, intAt(typeArr, 2));
                    break;
                case 2: // Tuple: arity (u16) @0, first_field (u32) @4
                    if (typeArr.size() >= 5) {
                        putU16(0, intAt(typeArr, 2));
                        putU32(4, intAt(typeArr, 3));
                    }
                    break;
                case 3: // Record: first_field (u32) @0, field_count (u32) @4
                    if (typeArr.size() >= 4) {
                        putU32(0, intAt(typeArr, 2));
                        putU32(4, intAt(typeArr, 3));
                    }
                    break;
                case 4: // Custom: first_ctor (u32) @0, ctor_count (u32) @4
                case 7: // Wrapper (a type the compiler erased to its one field): laid out as Custom
                case 9: // Tagged (words carry the constructor index): laid out as Custom; a bare
                        // constructor's field_count carries bit 31
                    if (typeArr.size() >= 4) {
                        putU32(0, intAt(typeArr, 2));
                        putU32(4, intAt(typeArr, 3));
                    }
                    break;
                case 5: // Function: first_arg_type (u32) @0, arg_count (u16) @4,
                        // result_type_id (u32) @8
                    if (typeArr.size() >= 5) {
                        putU32(0, intAt(typeArr, 2));
                        putU16(4, intAt(typeArr, 3));
                        putU32(8, intAt(typeArr, 4));
                    }
                    break;
                case 6: // Polymorphic: constraint (u8) @0, an
                        // EcoConstraintKind.
                    data[0] = char(intAt(typeArr, 2) & 0xFF);
                    break;
                case 8: // Nullable (the field constructor's value is its field): field_type_id (u32) @0,
                        // null_name (u32) @4 holding the name's string index in bits
                        // 0-19, the null word's null-cons flag in bit 20 and its index
                        // in bits 21-30, and in bit 31 whether the nullary constructor is
                        // declared first; value_name (u32) @8
                    if (typeArr.size() >= 7) {
                        int64_t nameIdx = intAt(typeArr, 3);
                        int64_t wordIdx = intAt(typeArr, 6);
                        if (nameIdx < 0 || nameIdx >= (1 << 20))
                            llvm::report_fatal_error("type table: a nullable type's constructor name index "
                                                     "does not fit 20 bits");
                        if (wordIdx < 0 || wordIdx > 1023)
                            llvm::report_fatal_error("type table: a nullable type's null-word index is "
                                                     "outside [0, 1023] (HEAP_085)");
                        putU32(0, intAt(typeArr, 2));
                        putU32(4, static_cast<uint32_t>(nameIdx)
                                      | (intAt(typeArr, 5) ? (1u << 20) : 0u)
                                      | (static_cast<uint32_t>(wordIdx) << 21)
                                      | (typeArr.size() >= 8 && intAt(typeArr, 7) ? (1u << 31) : 0u));
                        putU32(8, intAt(typeArr, 4));
                    }
                    break;
                }

                appendU32(bytes, typeId);       // type_id @0..4
                bytes.push_back(char(kind));    // kind    @4
                bytes.append(3, '\0');          // pad     @5..8
                bytes.append(data, 12);         // data    @8..20
            }
            typesGlobal =
                emitByteBlobGlobal("__eco_types_array", bytes, /*align=*/8);
        }

        auto typeGraphGlobal = LLVM::GlobalOp::create(rewriter,
            loc, typeGraphTy, /*isConstant=*/true,
            LLVM::Linkage::External, "__eco_type_graph",
            Attribute());

        Block *graphInitBlock = rewriter.createBlock(&typeGraphGlobal.getInitializerRegion());
        rewriter.setInsertionPointToStart(graphInitBlock);

        auto zero32 = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 0);
        auto nullPtr = LLVM::ZeroOp::create(rewriter, loc, ptrTy);

        Value structVal = LLVM::UndefOp::create(rewriter, loc, typeGraphTy);

        if (typesGlobal) {
            auto typesAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, typesGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, typesAddr, ArrayRef<int64_t>{0});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{0});
        }
        auto typeCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)typeCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, typeCountCst, ArrayRef<int64_t>{1});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{2}); // padding

        if (fieldsGlobal) {
            auto fieldsAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, fieldsGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, fieldsAddr, ArrayRef<int64_t>{3});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{3});
        }
        auto fieldCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)fieldCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, fieldCountCst, ArrayRef<int64_t>{4});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{5}); // padding

        if (ctorsGlobal) {
            auto ctorsAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, ctorsGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, ctorsAddr, ArrayRef<int64_t>{6});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{6});
        }
        auto ctorCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)ctorCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, ctorCountCst, ArrayRef<int64_t>{7});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{8}); // padding

        if (funcArgsGlobal) {
            auto funcArgsAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, funcArgsGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, funcArgsAddr, ArrayRef<int64_t>{9});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{9});
        }
        auto funcArgCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)funcArgCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, funcArgCountCst, ArrayRef<int64_t>{10});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{11}); // padding

        if (stringsGlobal) {
            auto stringsAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, stringsGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, stringsAddr, ArrayRef<int64_t>{12});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{12});
        }
        auto stringCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)stringCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, stringCountCst, ArrayRef<int64_t>{13});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{14}); // padding

        if (metaGlobal) {
            auto metaAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, metaGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, metaAddr, ArrayRef<int64_t>{15});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{15});
        }
        auto metaCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)metaCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, metaCountCst, ArrayRef<int64_t>{16});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{17}); // padding

        if (metaItemsGlobal) {
            auto itemsAddr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, metaItemsGlobal.getSymName());
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, itemsAddr, ArrayRef<int64_t>{18});
        } else {
            structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, nullPtr, ArrayRef<int64_t>{18});
        }
        auto metaItemCountCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)metaItemCount);
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, metaItemCountCst, ArrayRef<int64_t>{19});
        structVal = LLVM::InsertValueOp::create(rewriter, loc, structVal, zero32, ArrayRef<int64_t>{20}); // padding

        LLVM::ReturnOp::create(rewriter, loc, structVal);

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.type_id -> load of the descriptor's runtime id
//===----------------------------------------------------------------------===//

/// The pattern that replaces `eco.type_id @K` with a 32-bit load of word 0 of
/// the descriptor global `@K` (`EcoTypeDesc::runtime_id`), zero-extended to i64.
///
/// The id is not known at compile time: `registerTypeDescs` writes it at startup,
/// and must have run before the load does.
struct TypeIdOpLowering : public OpConversionPattern<TypeIdOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(TypeIdOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);
        Value addr = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, op.getDesc());
        Value id = LLVM::LoadOp::create(rewriter, loc, IntegerType::get(ctx, 32), addr, /*alignment=*/8);
        rewriter.replaceOpWithNewOp<LLVM::ZExtOp>(op, op.getType(), id);
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoGlobalPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns) {

    auto *ctx = patterns.getContext();
    patterns.add<GlobalOpLowering>(typeConverter, ctx);
    patterns.add<LoadGlobalOpLowering>(typeConverter, ctx);
    patterns.add<StoreGlobalOpLowering>(typeConverter, ctx);
    patterns.add<TypeTableOpLowering>(typeConverter, ctx);
    patterns.add<TypeIdOpLowering>(typeConverter, ctx);
}

//===----------------------------------------------------------------------===//
// Global Root Initialization Function
//===----------------------------------------------------------------------===//

void eco::detail::createGlobalRootInitFunction(
    ModuleOp module,
    EcoRuntime &runtime) {

    // CAF slots are left out because `eco_caf_promote` roots a slot itself, at
    // its first evaluation, when the value stays in the collected heap; rooting
    // every slot up front would keep slots that are never evaluated in the
    // root set. A scalar CAF's slot holds raw Int, Float or Char bits, which the
    // collector would misread as a heap word. String-literal slots hold only
    // PermanentSpace words and need no root.
    SmallVector<LLVM::GlobalOp> ecoGlobals;
    llvm::for_each(module.getOps<LLVM::GlobalOp>(), [&](LLVM::GlobalOp globalOp) {
        if (globalOp.getLinkage() == LLVM::Linkage::Internal &&
            globalOp.getGlobalType().isInteger(64) &&
            !globalOp.getSymName().starts_with("__eco_caf$") &&
            !isScalarCafGlobalName(globalOp.getSymName()) &&
            !globalOp.getSymName().starts_with("__eco_strlit$")) {
            ecoGlobals.push_back(globalOp);
        }
    });
    // Registered in name order, not module order, so this function does not
    // change when the front end emits its globals in another order.
    llvm::sort(ecoGlobals, [](LLVM::GlobalOp a, LLVM::GlobalOp b) {
        return a.getSymName() < b.getSymName();
    });

    LLVM::GlobalOp typeGraphGlobal = nullptr;
    if (auto sym = module.lookupSymbol<LLVM::GlobalOp>("__eco_type_graph")) {
        typeGraphGlobal = sym;
    }
    LLVM::GlobalOp typeRootsGlobal = module.lookupSymbol<LLVM::GlobalOp>(kTypeRootsName);

    if (ecoGlobals.empty() && !typeGraphGlobal && !typeRootsGlobal)
        return;

    auto *ctx = runtime.ctx;
    auto loc = module.getLoc();
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());

    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto voidTy = LLVM::LLVMVoidType::get(ctx);

    auto initFuncType = LLVM::LLVMFunctionType::get(voidTy, {});
    auto initFunc = LLVM::LLVMFuncOp::create(builder,
        loc, "__eco_init_globals", initFuncType);
    initFunc.setLinkage(LLVM::Linkage::External);

    Block *entryBlock = initFunc.addEntryBlock(builder);
    builder.setInsertionPointToStart(entryBlock);

    if (typeGraphGlobal) {
        auto regFunc = runtime.getOrCreateRegisterTypeGraph(builder);
        auto typeGraphAddr = LLVM::AddressOfOp::create(builder,
            loc, ptrTy, typeGraphGlobal.getSymName());
        LLVM::CallOp::create(builder, loc, regFunc, ValueRange{typeGraphAddr});
    }
    if (typeRootsGlobal) {
        // The count is loaded, not written here, so this function does not change when a type is added.
        auto regFunc = runtime.getOrCreateRegisterTypeDescs(builder);
        Value roots = LLVM::AddressOfOp::create(builder, loc, ptrTy, kTypeRootsName);
        Value countAddr = LLVM::AddressOfOp::create(builder, loc, ptrTy, kTypeRootCountName);
        Value count = LLVM::LoadOp::create(builder, loc, IntegerType::get(ctx, 32), countAddr);
        LLVM::CallOp::create(builder, loc, regFunc, ValueRange{roots, count});
    }

    if (!ecoGlobals.empty()) {
        auto addRootFunc = runtime.getOrCreateGcAddRoot(builder);
        for (auto globalOp : ecoGlobals) {
            auto globalAddr = LLVM::AddressOfOp::create(builder,
                loc, ptrTy, globalOp.getSymName());
            LLVM::CallOp::create(builder, loc, addRootFunc, ValueRange{globalAddr});
        }
    }

    LLVM::ReturnOp::create(builder, loc, ValueRange{});
}

void eco::detail::createProgramInfo(ModuleOp module, uint32_t flagsType, StringRef flagsDesc) {
    auto *ctx = module.getContext();
    auto loc = module.getLoc();
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto i32Ty = IntegerType::get(ctx, 32);
    auto i32 = [&](int64_t v) -> Value {
        return LLVM::ConstantOp::create(builder, loc, i32Ty, builder.getI32IntegerAttr(static_cast<int32_t>(v)));
    };

    if (auto roots = module.lookupSymbol<LLVM::GlobalOp>(kTypeRootsName)) {
        // The leading 2 is the form's version number. A reader tells the two forms apart by the first 32-bit word. In
        // the other form, on a little-endian target, that is the low half of a pointer that is null or 8-aligned, and
        // so is never 2.
        auto rootsTy = dyn_cast<LLVM::LLVMArrayType>(roots.getGlobalType());
        int64_t count = rootsTy ? static_cast<int64_t>(rootsTy.getNumElements()) : 0;
        auto infoTy = LLVM::LLVMStructType::getLiteral(ctx, {i32Ty, i32Ty, ptrTy, ptrTy});
        auto global = LLVM::GlobalOp::create(builder, loc, infoTy, /*isConstant=*/true, LLVM::Linkage::External,
                                             "__eco_program_info", Attribute());
        global.setAlignment(8);
        Block *init = builder.createBlock(&global.getInitializerRegion());
        builder.setInsertionPointToStart(init);
        Value info = LLVM::UndefOp::create(builder, loc, infoTy);
        info = LLVM::InsertValueOp::create(builder, loc, info, i32(2), ArrayRef<int64_t>{0});
        info = LLVM::InsertValueOp::create(builder, loc, info, i32(count), ArrayRef<int64_t>{1});
        Value rootsAddr = LLVM::AddressOfOp::create(builder, loc, ptrTy, kTypeRootsName);
        info = LLVM::InsertValueOp::create(builder, loc, info, rootsAddr, ArrayRef<int64_t>{2});
        Value flags = flagsDesc.empty() ? Value(LLVM::ZeroOp::create(builder, loc, ptrTy))
                                        : Value(LLVM::AddressOfOp::create(builder, loc, ptrTy, flagsDesc));
        info = LLVM::InsertValueOp::create(builder, loc, info, flags, ArrayRef<int64_t>{3});
        LLVM::ReturnOp::create(builder, loc, ValueRange{info});
        return;
    }

    auto infoTy = LLVM::LLVMStructType::getLiteral(ctx, {ptrTy, i32Ty, i32Ty});
    auto global = LLVM::GlobalOp::create(builder, loc, infoTy, /*isConstant=*/true, LLVM::Linkage::External,
                                         "__eco_program_info", Attribute());
    Block *init = builder.createBlock(&global.getInitializerRegion());
    builder.setInsertionPointToStart(init);
    Value graph;
    if (module.lookupSymbol<LLVM::GlobalOp>("__eco_type_graph"))
        graph = LLVM::AddressOfOp::create(builder, loc, ptrTy, "__eco_type_graph");
    else
        graph = LLVM::ZeroOp::create(builder, loc, ptrTy);
    Value info = LLVM::UndefOp::create(builder, loc, infoTy);
    info = LLVM::InsertValueOp::create(builder, loc, info, graph, ArrayRef<int64_t>{0});
    info = LLVM::InsertValueOp::create(builder, loc, info, i32(flagsType), ArrayRef<int64_t>{1});
    info = LLVM::InsertValueOp::create(builder, loc, info, i32(0), ArrayRef<int64_t>{2});
    LLVM::ReturnOp::create(builder, loc, ValueRange{info});
}

//===----------------------------------------------------------------------===//
// eco.type_desc -> one self-contained global per type
//===----------------------------------------------------------------------===//
//
// A descriptor global is one literal struct:
//
//   { header, [k x field], [m x ctor], [p x ptr], [q x i32], [b x i8] }
//
// where each array after the header is present only when non-empty, and
//
//   header = { i32 runtime_id, i8 kind, i8 builtin, i8 flags, i8 version, i64 key_a, i64 key_b, i64 shape,
//              ptr name, i32 n, i32 n_items, ptr a, ptr b, ptr items }        (EcoTypeDesc, 72 bytes)
//   field  = { ptr name, ptr type }                                            (EcoFieldDesc, 16 bytes)
//   ctor   = { i32 tag, i32 field_count | bare << 31, ptr name, ptr fields }  (EcoCtorDesc, 24 bytes)
//
// With i64 and pointers of 8 bytes, aligned to 8, this is the C layout of `allocator/TypeDesc.hpp`, which also says
// what `n`, `a`, `b` and `items` mean for each kind. `test/codegen/type_desc_graph_dump.mlir` lowers descriptors of
// every kind and reads them back through the runtime.
//
// The ptr array holds a function's argument types, or a Nullable's two constructor names, followed for a type of the
// custom family (Custom, Wrapper, Nullable, Tagged) by its type arguments. The i32 array holds a record's slots in
// field-name order. The bytes are the names, NUL-terminated, each distinct name once. Pointers to names and to the
// descriptor's own arrays are GEPs into the global itself, and a pointer to another type is the address of its global.
// Where the array `a` would point to is empty (a record without fields, say), `n` is 0 and `a` is the descriptor's own
// address.

namespace {

/// The `EcoTypeDesc::flags` bit that says the descriptor carries metadata, a copy of `Elm::kDescHasMeta`. The lowering
/// always sets it.
constexpr int64_t kDescHasMeta = 0x80;
/// The layout version written into each descriptor, a copy of `Elm::kTypeDescVersion`, which registration requires.
constexpr int64_t kTypeDescVersion = 1;

/// Creates the global that `d` lowers to, at `builder`'s insertion point, which must be at module level. `d` itself
/// stays in the module.
///
/// `d` must satisfy its verifier: most of the attributes its kind needs are read without a check. Fails, with an error
/// on `d` and before creating anything, if the kind is unknown.
LogicalResult lowerOneTypeDesc(TypeDescOp d, OpBuilder &builder) {
    MLIRContext *ctx = builder.getContext();
    Location loc = d.getLoc();
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto i8Ty = IntegerType::get(ctx, 8);
    auto i32Ty = IntegerType::get(ctx, 32);
    auto i64Ty = IntegerType::get(ctx, 64);
    auto headerTy = LLVM::LLVMStructType::getLiteral(
        ctx, {i32Ty, i8Ty, i8Ty, i8Ty, i8Ty, i64Ty, i64Ty, i64Ty, ptrTy, i32Ty, i32Ty, ptrTy, ptrTy, ptrTy});
    auto fieldTy = LLVM::LLVMStructType::getLiteral(ctx, {ptrTy, ptrTy});
    auto ctorTy = LLVM::LLVMStructType::getLiteral(ctx, {i32Ty, i32Ty, ptrTy, ptrTy});

    const int32_t kind = d.getKind();
    auto symOf = [](Attribute a) { return cast<FlatSymbolRefAttr>(a).getValue(); };

    // A pointer to be stored in the global, recorded before the global's type, and so the GEPs into it, are known.
    struct PtrRef {
        enum { Null, Name, Type, Self } what = Null;  // Nothing below makes a `Self`.
        uint64_t name = 0;      // Name: offset in `bytes`
        StringRef type;         // Type: a descriptor symbol
        unsigned member = 0;    // Self: struct member and element index
        uint64_t index = 0;
    };
    std::string bytes;
    llvm::StringMap<uint64_t> nameAt;
    auto name = [&](StringRef s) {
        PtrRef r;
        r.what = PtrRef::Name;
        auto [it, added] = nameAt.try_emplace(s, bytes.size());
        if (added) {
            bytes.append(s.data(), s.size());
            bytes.push_back('\0');
        }
        r.name = it->second;
        return r;
    };
    auto type = [&](StringRef sym) {
        PtrRef r;
        r.what = PtrRef::Type;
        r.type = sym;
        return r;
    };
    struct Field { PtrRef name, type; };
    struct Ctor { int64_t tag, count; PtrRef name; uint64_t firstField; uint64_t nFields; };
    std::vector<Field> fields;
    std::vector<Ctor> ctors;
    std::vector<PtrRef> ptrs;
    std::vector<int64_t> items;

    int64_t n = 0;
    PtrRef a, b, itemsRef, typeName;
    enum { None, Fields, Ctors, Ptrs, Items } aIs = None, bIs = None, itemsIs = None;
    uint64_t bIndex = 0, itemsIndex = 0;
    int64_t nItems = 0;

    auto addNamedFields = [&](ArrayAttr list) {
        for (Attribute e : list) {
            auto pair = cast<ArrayAttr>(e);
            fields.push_back({name(cast<StringAttr>(pair[0]).getValue()), type(symOf(pair[1]))});
        }
    };
    const bool customFamily = kind == 4 || kind == 7 || kind == 8 || kind == 9;
    switch (kind) {
    case 0: // Primitive
        n = d.getPrim().value_or(0);
        break;
    case 6: // Polymorphic
        n = d.getConstraint().value_or(0);
        break;
    case 1: // List
        a = type(d.getElemAttr().getValue());
        break;
    case 2: { // Tuple
        ArrayAttr elems = d.getElemsAttr();
        for (Attribute e : elems)
            fields.push_back({PtrRef(), type(symOf(e))});
        n = static_cast<int64_t>(elems.size());
        aIs = Fields;
        break;
    }
    case 3: { // Record
        addNamedFields(d.getFieldsAttr());
        n = static_cast<int64_t>(d.getFieldsAttr().size());
        aIs = Fields;
        for (int32_t slot : d.getNameOrder().value_or(ArrayRef<int32_t>()))
            items.push_back(slot);
        nItems = static_cast<int64_t>(items.size());
        if (nItems) itemsIs = Items;
        break;
    }
    case 4:   // Custom
    case 7:   // Wrapper
    case 9: { // Tagged
        ArrayAttr cs = d.getCtorsAttr();
        for (Attribute c : cs) {
            auto e = cast<ArrayAttr>(c);
            auto fs = cast<ArrayAttr>(e[3]);
            Ctor ctor;
            ctor.tag = cast<IntegerAttr>(e[0]).getInt();
            ctor.name = name(cast<StringAttr>(e[1]).getValue());
            ctor.firstField = fields.size();
            ctor.nFields = fs.size();
            ctor.count = static_cast<int64_t>(fs.size()) | (cast<IntegerAttr>(e[2]).getInt() ? (int64_t(1) << 31) : 0);
            addNamedFields(fs);
            ctors.push_back(ctor);
        }
        n = static_cast<int64_t>(cs.size());
        aIs = Ctors;
        break;
    }
    case 8: { // Nullable
        a = type(d.getFieldAttr().getValue());
        n = d.getNullWord().value_or(0);
        bIs = Ptrs;
        bIndex = ptrs.size();
        ptrs.push_back(name(d.getNullName().value_or("")));
        ptrs.push_back(name(d.getValueName().value_or("")));
        break;
    }
    case 5: { // Function
        ArrayAttr args = d.getArgsAttr();
        for (Attribute x : args)
            ptrs.push_back(type(symOf(x)));
        n = static_cast<int64_t>(args.size());
        aIs = Ptrs;
        b = type(d.getRetAttr().getValue());
        break;
    }
    default:
        return d.emitError("type descriptor lowering: unknown kind ") << kind;
    }
    if (customFamily) {
        if (std::optional<StringRef> tn = d.getTypeName())
            typeName = name(*tn);
        if (ArrayAttr args = d.getTypeArgsAttr(); args && !args.empty()) {
            itemsIs = Ptrs;
            itemsIndex = ptrs.size();
            for (Attribute x : args)
                ptrs.push_back(type(symOf(x)));
            nItems = static_cast<int64_t>(args.size());
        }
    }

    SmallVector<Type> members{headerTy};
    unsigned fieldsMember = 0, ctorsMember = 0, ptrsMember = 0, itemsMember = 0, bytesMember = 0;
    if (!fields.empty()) {
        fieldsMember = members.size();
        members.push_back(LLVM::LLVMArrayType::get(fieldTy, fields.size()));
    }
    if (!ctors.empty()) {
        ctorsMember = members.size();
        members.push_back(LLVM::LLVMArrayType::get(ctorTy, ctors.size()));
    }
    if (!ptrs.empty()) {
        ptrsMember = members.size();
        members.push_back(LLVM::LLVMArrayType::get(ptrTy, ptrs.size()));
    }
    if (!items.empty()) {
        itemsMember = members.size();
        members.push_back(LLVM::LLVMArrayType::get(i32Ty, items.size()));
    }
    if (!bytes.empty()) {
        bytesMember = members.size();
        members.push_back(LLVM::LLVMArrayType::get(i8Ty, bytes.size()));
    }
    auto descTy = LLVM::LLVMStructType::getLiteral(ctx, members);

    StringRef self = d.getSymName();
    auto global = LLVM::GlobalOp::create(builder, loc, descTy, /*isConstant=*/false, LLVM::Linkage::External, self,
                                         Attribute());
    global.setAlignment(8);
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(builder.createBlock(&global.getInitializerRegion()));

    Value selfAddr = LLVM::AddressOfOp::create(builder, loc, ptrTy, self);
    Value nullPtr = LLVM::ZeroOp::create(builder, loc, ptrTy);
    auto gep = [&](unsigned member, uint64_t index) -> Value {
        SmallVector<LLVM::GEPArg> idx{0, static_cast<int32_t>(member), static_cast<int32_t>(index)};
        return LLVM::GEPOp::create(builder, loc, ptrTy, descTy, selfAddr, idx);
    };
    auto ptrValue = [&](const PtrRef &r) -> Value {
        switch (r.what) {
        case PtrRef::Null:
            return nullPtr;
        case PtrRef::Name:
            return gep(bytesMember, r.name);
        case PtrRef::Type:
            return LLVM::AddressOfOp::create(builder, loc, ptrTy, r.type);
        case PtrRef::Self:
            return gep(r.member, r.index);
        }
        return nullPtr;
    };
    // Truncates `v` to the width of `t`: 0xFFFFFFFF in an i32, and a flags byte with bit 7 set, are outside the signed
    // range.
    auto cst = [&](Type t, int64_t v) -> Value {
        llvm::APInt bits(t.getIntOrFloatBitWidth(), static_cast<uint64_t>(v), /*isSigned=*/false,
                         /*implicitTrunc=*/true);
        return LLVM::ConstantOp::create(builder, loc, t, builder.getIntegerAttr(t, bits));
    };
    auto arrayRef = [&](int which, uint64_t index) -> Value {
        switch (which) {
        case Fields: return gep(fieldsMember, index);
        case Ctors: return gep(ctorsMember, index);
        case Ptrs: return gep(ptrsMember, index);
        case Items: return gep(itemsMember, index);
        default: return Value();
        }
    };

    ArrayRef<int64_t> key = d.getKey();
    Value v = LLVM::UndefOp::create(builder, loc, descTy);
    auto put = [&](Value x, ArrayRef<int64_t> pos) { v = LLVM::InsertValueOp::create(builder, loc, v, x, pos); };
    put(cst(i32Ty, static_cast<int64_t>(0xFFFFFFFFu)), {0, 0});
    put(cst(i8Ty, kind), {0, 1});
    put(cst(i8Ty, d.getBuiltin()), {0, 2});
    put(cst(i8Ty, (d.getFlags() & 0x7F) | kDescHasMeta), {0, 3});
    put(cst(i8Ty, kTypeDescVersion), {0, 4});
    put(cst(i64Ty, key.size() > 0 ? key[0] : 0), {0, 5});
    put(cst(i64Ty, key.size() > 1 ? key[1] : 0), {0, 6});
    put(cst(i64Ty, d.getShape()), {0, 7});
    put(ptrValue(typeName), {0, 8});
    put(cst(i32Ty, n), {0, 9});
    put(cst(i32Ty, nItems), {0, 10});
    put(aIs != None ? arrayRef(aIs, 0) : ptrValue(a), {0, 11});
    put(bIs != None ? arrayRef(bIs, bIndex) : ptrValue(b), {0, 12});
    put(itemsIs != None ? arrayRef(itemsIs, itemsIndex) : nullPtr, {0, 13});

    for (size_t i = 0; i < fields.size(); ++i) {
        put(ptrValue(fields[i].name), {fieldsMember, static_cast<int64_t>(i), 0});
        put(ptrValue(fields[i].type), {fieldsMember, static_cast<int64_t>(i), 1});
    }
    for (size_t i = 0; i < ctors.size(); ++i) {
        const Ctor &c = ctors[i];
        put(cst(i32Ty, c.tag), {ctorsMember, static_cast<int64_t>(i), 0});
        put(cst(i32Ty, c.count), {ctorsMember, static_cast<int64_t>(i), 1});
        put(ptrValue(c.name), {ctorsMember, static_cast<int64_t>(i), 2});
        put(c.nFields ? gep(fieldsMember, c.firstField) : nullPtr, {ctorsMember, static_cast<int64_t>(i), 3});
    }
    for (size_t i = 0; i < ptrs.size(); ++i)
        put(ptrValue(ptrs[i]), {ptrsMember, static_cast<int64_t>(i)});
    for (size_t i = 0; i < items.size(); ++i)
        put(cst(i32Ty, items[i]), {itemsMember, static_cast<int64_t>(i)});
    if (!bytes.empty()) {
        auto bytesTy = LLVM::LLVMArrayType::get(i8Ty, bytes.size());
        Value str = LLVM::ConstantOp::create(builder, loc, bytesTy, builder.getStringAttr(bytes));
        put(str, {bytesMember});
    }
    LLVM::ReturnOp::create(builder, loc, ValueRange{v});
    return success();
}

} // namespace

void eco::detail::createTypeRoots(OpBuilder &builder, Location loc, ArrayRef<std::string> names) {
    MLIRContext *ctx = builder.getContext();
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto i32Ty = IntegerType::get(ctx, 32);
    auto rootsTy = LLVM::LLVMArrayType::get(ptrTy, names.size());
    auto roots = LLVM::GlobalOp::create(builder, loc, rootsTy, /*isConstant=*/true, LLVM::Linkage::External,
                                        kTypeRootsName, Attribute());
    roots.setAlignment(8);
    {
        OpBuilder::InsertionGuard guard(builder);
        builder.setInsertionPointToStart(builder.createBlock(&roots.getInitializerRegion()));
        Value arr = LLVM::UndefOp::create(builder, loc, rootsTy);
        for (size_t i = 0; i < names.size(); ++i) {
            Value addr = LLVM::AddressOfOp::create(builder, loc, ptrTy, names[i]);
            arr = LLVM::InsertValueOp::create(builder, loc, arr, addr, ArrayRef<int64_t>{static_cast<int64_t>(i)});
        }
        LLVM::ReturnOp::create(builder, loc, ValueRange{arr});
    }
    LLVM::GlobalOp::create(builder, loc, i32Ty, /*isConstant=*/true, LLVM::Linkage::External, kTypeRootCountName,
                           builder.getI32IntegerAttr(static_cast<int32_t>(names.size())));
}

LogicalResult eco::detail::lowerTypeDescs(ModuleOp module, eco::PartProducts *part) {
    SmallVector<TypeDescOp> descs(module.getOps<TypeDescOp>());
    if (descs.empty())
        return success();
    for (TypeTableOp t : module.getOps<TypeTableOp>())
        return t.emitError("type descriptor lowering: the module holds both eco.type_table and eco.type_desc ops "
                           "(CGEN_035)");
    MLIRContext *ctx = module.getContext();
    auto keyOf = [](TypeDescOp d) {
        ArrayRef<int64_t> k = d.getKey();
        return std::make_pair(k.size() > 0 ? uint64_t(k[0]) : 0, k.size() > 1 ? uint64_t(k[1]) : 0);
    };
    llvm::stable_sort(descs, [&](TypeDescOp a, TypeDescOp b) { return keyOf(a) < keyOf(b); });

    // The globals go in key order before the module's first descriptor, followed by the roots and their count. The
    // descriptors are erased last, because the first of them marks the insertion point.
    TypeDescOp firstInModule = *module.getOps<TypeDescOp>().begin();
    OpBuilder builder(ctx);
    builder.setInsertionPoint(firstInModule);
    SmallVector<std::string> names;
    for (TypeDescOp d : descs) {
        names.push_back(d.getSymName().str());
        if (part)
            part->typeDescs.push_back({keyOf(d), names.back()});
        if (failed(lowerOneTypeDesc(d, builder)))
            return failure();
    }
    if (!part)
        createTypeRoots(builder, descs.front().getLoc(), names);
    for (TypeDescOp d : descs)
        d.erase();
    return success();
}

//===----------------------------------------------------------------------===//
// CAF memoization guard
//
// The guarded thunk of a CAF whose value is a `ptr addrspace(1)` has this shape:
//
//   entry:  %bits = load i64 from @__eco_caf$<name>
//           cond_br (%bits != 0), ^hit, ^body
//   ^hit:   return globalLoadI64ToValue(%bits)
//   ^body:  <original body>, where every `llvm.return %r` becomes
//           %p = eco_caf_promote(globalStoreValueToI64(%r), @slot)
//           store %p, @slot
//           return globalLoadI64ToValue(%p)
//
// The hit path makes no call that can collect, and each store sits just
// before its return, so no i64 that came from a pointer is live across a
// statepoint.
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Scalar CAFs
//
// A thunk returning i64, f64 or i32 keeps its value's bits in the i64 global
// `__eco_cafs$<name>` (the lowered eco.global) and whether it has one in the
// i8 global `__eco_cafs_init$<name>`. The guarded thunk:
//
//   entry:  %set = load i8 from @__eco_cafs_init$<name>
//           cond_br (%set != 0), ^hit, ^body
//   ^hit:   return fromScalarSlotBits(load i64 from @__eco_cafs$<name>)
//   ^body:  <original body>, where every `llvm.return %r` becomes
//           store toScalarSlotBits(%r), @__eco_cafs$<name>
//           store 1 : i8, @__eco_cafs_init$<name>
//           return %r
//
// No GC pointer is involved, so there is no barrier, no promotion and no root.
//===----------------------------------------------------------------------===//

/// The start of the name of a scalar CAF's value slot; the thunk's symbol follows. The front end gives the `eco.global`
/// of such a slot its name, so it must use the same prefix.
static constexpr llvm::StringLiteral kScalarCafSlotPrefix = "__eco_cafs$";
/// The start of the name of the flag that says whether a scalar CAF's slot is set; the thunk's symbol follows.
static constexpr llvm::StringLiteral kScalarCafFlagPrefix = "__eco_cafs_init$";

bool eco::detail::isScalarCafType(Type t) {
    if (auto it = dyn_cast<IntegerType>(t))
        return it.getWidth() == 64 || it.getWidth() == 32;
    return t.isF64();
}

bool eco::detail::isScalarCafGlobalName(llvm::StringRef name) {
    return name.starts_with(kScalarCafSlotPrefix) ||
           name.starts_with(kScalarCafFlagPrefix);
}

/// Emits the conversion of `v`, whose type `isScalarCafType` must accept, to the i64 its slot keeps, and returns that:
/// `v` itself (Int), its bits (Float) or its zero extension (Char).
static Value toScalarSlotBits(OpBuilder &b, Location loc, Value v) {
    auto i64Ty = b.getI64Type();
    Type t = v.getType();
    if (t == i64Ty)
        return v;
    if (t.isF64())
        return LLVM::BitcastOp::create(b, loc, i64Ty, v);
    return LLVM::ZExtOp::create(b, loc, i64Ty, v);
}

/// Emits the conversion of the slot bits `bits` back to the type `t`, and returns the value: the inverse of
/// `toScalarSlotBits`.
static Value fromScalarSlotBits(OpBuilder &b, Location loc, Value bits, Type t) {
    if (t == bits.getType())
        return bits;
    if (t.isF64())
        return LLVM::BitcastOp::create(b, loc, t, bits);
    return LLVM::TruncOp::create(b, loc, t, bits);
}

void eco::detail::materializeScalarCafFlags(
    ModuleOp module, const llvm::DenseSet<llvm::StringRef> &cafMemoFuncs) {
    if (cafMemoFuncs.empty())
        return;
    auto *ctx = module.getContext();
    auto i8Ty = IntegerType::get(ctx, 8);
    SmallVector<std::string> names;
    for (LLVM::LLVMFuncOp func : module.getOps<LLVM::LLVMFuncOp>()) {
        if (func.isExternal() || !cafMemoFuncs.contains(func.getSymName()))
            continue;
        auto fnTy = func.getFunctionType();
        if (fnTy.getNumParams() != 0 || !isScalarCafType(fnTy.getReturnType()))
            continue;
        names.push_back((kScalarCafFlagPrefix + func.getSymName()).str());
    }
    OpBuilder mb = OpBuilder::atBlockEnd(module.getBody());
    for (const std::string &name : names) {
        if (module.lookupSymbol(name))
            continue;
        LLVM::GlobalOp::create(mb, module.getLoc(), i8Ty, /*isConstant=*/false,
                               LLVM::Linkage::Internal, name,
                               mb.getIntegerAttr(i8Ty, 0));
    }
}

/// Gives `func`, a scalar CAF, its memoization guard, as `installCafMemoGuard` describes, and returns success. `func`
/// must have a body, take no arguments and return a type `isScalarCafType` accepts.
static LogicalResult installScalarCafMemoGuard(LLVM::LLVMFuncOp func) {
    auto *ctx = func.getContext();
    auto loc = func.getLoc();
    Region &body = func.getBody();
    Block *oldEntry = &body.front();

    auto i8Ty = IntegerType::get(ctx, 8);
    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    Type resultTy = func.getFunctionType().getReturnType();

    std::string slotName = (kScalarCafSlotPrefix + func.getSymName()).str();
    std::string flagName = (kScalarCafFlagPrefix + func.getSymName()).str();

    OpBuilder builder(ctx);

    // The existing returns are rewritten before the hit block is made, so its
    // return is not.
    SmallVector<LLVM::ReturnOp> rets;
    body.walk([&](LLVM::ReturnOp r) { rets.push_back(r); });
    for (LLVM::ReturnOp r : rets) {
        builder.setInsertionPoint(r);
        auto slot = LLVM::AddressOfOp::create(builder, loc, ptrTy, slotName);
        Value bits = toScalarSlotBits(builder, loc, r.getOperand(0));
        LLVM::StoreOp::create(builder, loc, bits, slot);
        auto flag = LLVM::AddressOfOp::create(builder, loc, ptrTy, flagName);
        auto one = LLVM::ConstantOp::create(builder, loc, i8Ty, 1);
        LLVM::StoreOp::create(builder, loc, one, flag);
    }

    // The thunk has no parameters, so the new entry block has no arguments.
    Block *entry = new Block();
    body.push_front(entry);
    Block *hit = new Block();
    body.push_back(hit);

    builder.setInsertionPointToEnd(entry);
    auto flag = LLVM::AddressOfOp::create(builder, loc, ptrTy, flagName);
    auto set = LLVM::LoadOp::create(builder, loc, i8Ty, flag);
    auto zero = LLVM::ConstantOp::create(builder, loc, i8Ty, 0);
    auto isSet = LLVM::ICmpOp::create(builder, loc, LLVM::ICmpPredicate::ne,
                                      set, zero);
    LLVM::CondBrOp::create(builder, loc, isSet, hit, oldEntry);

    builder.setInsertionPointToEnd(hit);
    auto slot = LLVM::AddressOfOp::create(builder, loc, ptrTy, slotName);
    auto bits = LLVM::LoadOp::create(builder, loc, i64Ty, slot);
    Value cached = fromScalarSlotBits(builder, loc, bits, resultTy);
    LLVM::ReturnOp::create(builder, loc, ValueRange{cached});

    return success();
}

void eco::detail::declareCafPromote(ModuleOp module, Location loc) {
    if (module.lookupSymbol<LLVM::LLVMFuncOp>("eco_caf_promote"))
        return;
    auto *ctx = module.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    OpBuilder mb = OpBuilder::atBlockEnd(module.getBody());
    auto promoteTy = LLVM::LLVMFunctionType::get(i64Ty, {i64Ty, ptrTy});
    auto decl = LLVM::LLVMFuncOp::create(mb, loc, "eco_caf_promote", promoteTy);
    decl->setAttr("passthrough",
                  ArrayAttr::get(ctx, {StringAttr::get(ctx, "gc-leaf-function")}));
}

LogicalResult eco::detail::installCafMemoGuard(LLVM::LLVMFuncOp func,
                                              bool &promoteDeclared) {
    if (func.isExternal())
        return success();

    auto *ctx = func.getContext();
    auto loc = func.getLoc();
    Region &body = func.getBody();
    Block *oldEntry = &body.front();

    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto hptrTy = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);

    auto fnTy = func.getFunctionType();
    if (fnTy.getNumParams() == 0 && isScalarCafType(fnTy.getReturnType()))
        return installScalarCafMemoGuard(func);
    if (fnTy.getNumParams() != 0 || fnTy.getReturnType() != hptrTy)
        return func.emitError(
            "eco.caf_memo on a function that is not a thunk returning "
            "!eco.value, i64, f64 or i32");

    std::string slotName = ("__eco_caf$" + func.getSymName()).str();

    OpBuilder builder(ctx);

    // `eco_caf_promote` is gc-leaf, so RS4GC adds no statepoint at the call
    // and the converted i64 may be passed to it.
    if (!promoteDeclared)
        declareCafPromote(func->getParentOfType<ModuleOp>(), loc);
    promoteDeclared = true;

    // The existing returns are rewritten before the hit block is made, so its
    // return is not. Each returns what `eco_caf_promote` returned, which may
    // be a copy in PermanentSpace, so the call that computes the value returns
    // the same object as later calls.
    SmallVector<LLVM::ReturnOp> rets;
    body.walk([&](LLVM::ReturnOp r) { rets.push_back(r); });
    for (LLVM::ReturnOp r : rets) {
        builder.setInsertionPoint(r);
        auto addr = LLVM::AddressOfOp::create(builder, loc, ptrTy, slotName);
        Value bits = globalStoreValueToI64(builder, loc, r.getOperand(0));
        auto perm = LLVM::CallOp::create(builder,
            loc, TypeRange{i64Ty}, llvm::StringRef("eco_caf_promote"),
            ValueRange{bits, addr});
        LLVM::StoreOp::create(builder, loc, perm.getResult(), addr);
        Value promoted = globalLoadI64ToValue(builder, loc, perm.getResult());
        r.setOperand(0, promoted);
    }

    // The thunk has no parameters, so the new entry block has no arguments.
    Block *entry = new Block();
    body.push_front(entry);
    Block *hit = new Block();
    body.push_back(hit);

    builder.setInsertionPointToEnd(entry);
    auto addr = LLVM::AddressOfOp::create(builder, loc, ptrTy, slotName);
    auto bits = LLVM::LoadOp::create(builder, loc, i64Ty, addr);
    auto zero = LLVM::ConstantOp::create(builder, loc, i64Ty, 0);
    auto isSet = LLVM::ICmpOp::create(builder, loc, LLVM::ICmpPredicate::ne,
                                              bits, zero);
    LLVM::CondBrOp::create(builder, loc, isSet, hit, oldEntry);

    builder.setInsertionPointToEnd(hit);
    Value cached = globalLoadI64ToValue(builder, loc, bits);
    LLVM::ReturnOp::create(builder, loc, ValueRange{cached});

    return success();
}

//===----------------------------------------------------------------------===//
// CAF caller-side fast path
//
// A call `%v = llvm.call @thunk()` becomes
//
//   %bits  = llvm.load @__eco_caf$thunk
//   %isset = llvm.icmp ne %bits, 0
//   %v = scf.if %isset -> ptr<1> {
//     scf.yield globalLoadI64ToValue(%bits)
//   } else {
//     scf.yield llvm.call @thunk()   // the guarded thunk fills the slot
//   }
//
// so a use that hits the cache does not call the thunk, and has no statepoint.
// `%bits` may be the address of an object in the collected heap, held as an i64
// that RS4GC does not track, so nothing that can collect may come between the
// load and the conversion. `%v` is an ordinary `ptr<1>` value.
//
// A call of a scalar CAF tests the callee's `__eco_cafs_init$` flag instead,
// and its hit arm yields the `__eco_cafs$` slot's bits converted back to the
// call's result type.
//===----------------------------------------------------------------------===//

void eco::detail::rewriteCafCallSitesFast(
    LLVM::LLVMFuncOp func,
    const llvm::DenseSet<llvm::StringRef> &cafMemoFuncs) {
    if (func.isExternal())
        return;

    auto *ctx = func.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto hptrTy = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);

    // Collected first, because the rewrite moves each call into a new region.
    SmallVector<LLVM::CallOp> sites;
    func.walk([&](LLVM::CallOp call) {
        auto callee = call.getCallee();
        if (!callee || !cafMemoFuncs.contains(*callee))
            return;
        if (call.getNumOperands() != 0 || call->getNumResults() != 1)
            return;
        Type t = call->getResult(0).getType();
        if (t != hptrTy && !isScalarCafType(t))
            return;
        sites.push_back(call);
    });

    for (LLVM::CallOp call : sites) {
        auto loc = call.getLoc();
        Type resultTy = call->getResult(0).getType();

        if (resultTy != hptrTy) {
            // A scalar CAF: the flag says whether the slot holds the value.
            auto i8Ty = IntegerType::get(ctx, 8);
            std::string slotName = (kScalarCafSlotPrefix + *call.getCallee()).str();
            std::string flagName = (kScalarCafFlagPrefix + *call.getCallee()).str();
            OpBuilder bb(call);
            auto flag = LLVM::AddressOfOp::create(bb, loc, ptrTy, flagName);
            auto set = LLVM::LoadOp::create(bb, loc, i8Ty, flag);
            auto zero = LLVM::ConstantOp::create(bb, loc, i8Ty, 0);
            auto isSet =
                LLVM::ICmpOp::create(bb, loc, LLVM::ICmpPredicate::ne, set, zero);
            auto ifOp = scf::IfOp::create(bb, loc, TypeRange{resultTy}, isSet,
                                          /*withElseRegion=*/true);
            {
                OpBuilder hb = OpBuilder::atBlockBegin(ifOp.thenBlock());
                auto slot = LLVM::AddressOfOp::create(hb, loc, ptrTy, slotName);
                auto bits = LLVM::LoadOp::create(hb, loc, i64Ty, slot);
                Value cached = fromScalarSlotBits(hb, loc, bits, resultTy);
                scf::YieldOp::create(hb, loc, ValueRange{cached});
            }
            call->getResult(0).replaceAllUsesWith(ifOp.getResult(0));
            call->moveBefore(ifOp.elseBlock(), ifOp.elseBlock()->end());
            {
                OpBuilder mb = OpBuilder::atBlockEnd(ifOp.elseBlock());
                scf::YieldOp::create(mb, loc, ValueRange{call->getResult(0)});
            }
            continue;
        }

        std::string slotName = ("__eco_caf$" + *call.getCallee()).str();

        OpBuilder bb(call);
        auto addr = LLVM::AddressOfOp::create(bb, loc, ptrTy, slotName);
        auto bits = LLVM::LoadOp::create(bb, loc, i64Ty, addr);
        auto zero = LLVM::ConstantOp::create(bb, loc, i64Ty, 0);
        auto isSet =
            LLVM::ICmpOp::create(bb, loc, LLVM::ICmpPredicate::ne, bits, zero);

        auto ifOp = scf::IfOp::create(bb, loc, TypeRange{hptrTy}, isSet,
                                         /*withElseRegion=*/true);

        {
            OpBuilder hb = OpBuilder::atBlockBegin(ifOp.thenBlock());
            Value cached = globalLoadI64ToValue(hb, loc, bits);
            scf::YieldOp::create(hb, loc, ValueRange{cached});
        }

        // The miss arm is the original call, moved.
        call->getResult(0).replaceAllUsesWith(ifOp.getResult(0));
        call->moveBefore(ifOp.elseBlock(), ifOp.elseBlock()->end());
        {
            OpBuilder mb = OpBuilder::atBlockEnd(ifOp.elseBlock());
            scf::YieldOp::create(mb, loc, ValueRange{call->getResult(0)});
        }
    }
}

//===----------------------------------------------------------------------===//
// String-literal interning cache
//
// Evaluating a non-empty string literal, or a non-empty text of a string case,
// is a call such as
//
//   %s = llvm.call @eco_alloc_string_literal_utf8(@__eco_str_<h>, len)
//
// which is not gc-leaf, because it may allocate, so RS4GC makes it a
// statepoint. The cache gives each literal global an i64 slot and tests it, as
// the CAF fast path does:
//
//   %bits  = llvm.load @__eco_strlit$__eco_str_<h>
//   %isset = llvm.icmp ne %bits, 0
//   scf.if %isset -> ptr<1> {
//     scf.yield globalLoadI64ToValue(%bits)          // no runtime call, no statepoint
//   } else {
//     scf.yield llvm.call @eco_string_literal_utf8_fill(
//                   @__eco_str_<h>, len, @__eco_strlit$__eco_str_<h>)
//   }
//
// The `*_fill` functions store into the slot only a value in PermanentSpace,
// because nothing roots the slot; a literal that is not there leaves its slot 0,
// and every evaluation of it then takes the call.
//===----------------------------------------------------------------------===//

/// Returns whether the string-literal cache is on: true unless
/// `ECO_STRLIT_CACHE` is exactly `0`. The variable is read once per process.
static bool strLitCacheEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_STRLIT_CACHE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether `callee` names one of the two runtime functions that
/// return the String of a literal without filling a cache slot.
static bool isStringLiteralAllocCallee(llvm::StringRef callee) {
    return callee == "eco_alloc_string_literal_utf8" ||
           callee == "eco_alloc_string_literal";
}

void eco::detail::materializeStringLiteralSlots(ModuleOp module,
                                                llvm::StringSet<> &slots) {
    if (!strLitCacheEnabled())
        return;

    auto *ctx = module.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto i32Ty = IntegerType::get(ctx, 32);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto hptrTy = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);

    // Collected first, in module order, because the slots are appended to the
    // block being iterated. `slots` also serves as the check for an existing
    // slot, instead of a `lookupSymbol` per literal.
    SmallVector<StringRef> literals;
    for (auto globalOp : module.getOps<LLVM::GlobalOp>()) {
        StringRef name = globalOp.getSymName();
        if (name.starts_with("__eco_strlit$")) {
            slots.insert(name);
            continue;
        }
        if (!name.starts_with("__eco_str_"))
            continue;
        if (globalOp.getLinkage() != LLVM::Linkage::Internal)
            continue;
        if (!isa<LLVM::LLVMArrayType>(globalOp.getGlobalType()))
            continue;
        literals.push_back(name);
    }
    if (literals.empty())
        return;

    auto loc = module.getLoc();
    OpBuilder builder = OpBuilder::atBlockEnd(module.getBody());
    for (StringRef name : literals) {
        std::string slotName = ("__eco_strlit$" + name).str();
        if (!slots.insert(slotName).second)
            continue;
        LLVM::GlobalOp::create(builder, loc, i64Ty, /*isConstant=*/false,
                                       LLVM::Linkage::Internal, slotName,
                                       builder.getI64IntegerAttr(0));
    }

    // Declared here because `rewriteStringLiteralCallSitesFast`, which adds the
    // calls to them, may run on several functions in parallel and so must not add
    // to the module.
    for (const char *name :
         {"eco_string_literal_fill", "eco_string_literal_utf8_fill"}) {
        if (module.lookupSymbol<LLVM::LLVMFuncOp>(name))
            continue;
        auto fnTy = LLVM::LLVMFunctionType::get(hptrTy, {ptrTy, i32Ty, ptrTy});
        LLVM::LLVMFuncOp::create(builder, loc, name, fnTy);
    }
}

void eco::detail::rewriteStringLiteralCallSitesFast(
    LLVM::LLVMFuncOp func, const llvm::StringSet<> &slots) {
    if (func.isExternal() || !strLitCacheEnabled())
        return;

    auto *ctx = func.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    auto hptrTy = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);

    // Collected first, because the rewrite erases each call.
    SmallVector<LLVM::CallOp> sites;
    func.walk([&](LLVM::CallOp call) {
        auto callee = call.getCallee();
        if (!callee || !isStringLiteralAllocCallee(*callee))
            return;
        if (call->getNumOperands() != 2 || call->getNumResults() != 1)
            return;
        if (call->getResult(0).getType() != hptrTy)
            return;
        auto addrOf = call->getOperand(0).getDefiningOp<LLVM::AddressOfOp>();
        if (!addrOf || !addrOf.getGlobalName().starts_with("__eco_str_"))
            return;
        std::string slotName = ("__eco_strlit$" + addrOf.getGlobalName()).str();
        if (!slots.contains(slotName))
            return;
        sites.push_back(call);
    });

    for (LLVM::CallOp call : sites) {
        auto loc = call.getLoc();
        auto addrOf = call->getOperand(0).getDefiningOp<LLVM::AddressOfOp>();
        std::string slotName = ("__eco_strlit$" + addrOf.getGlobalName()).str();
        StringRef fillName = *call.getCallee() == "eco_alloc_string_literal_utf8"
                                 ? "eco_string_literal_utf8_fill"
                                 : "eco_string_literal_fill";
        Value bytes = call->getOperand(0);
        Value len = call->getOperand(1);

        OpBuilder bb(call);
        auto slotAddr = LLVM::AddressOfOp::create(bb, loc, ptrTy, slotName);
        auto bits = LLVM::LoadOp::create(bb, loc, i64Ty, slotAddr);
        auto zero = LLVM::ConstantOp::create(bb, loc, i64Ty, 0);
        auto isSet =
            LLVM::ICmpOp::create(bb, loc, LLVM::ICmpPredicate::ne, bits, zero);
        auto ifOp = scf::IfOp::create(bb, loc, TypeRange{hptrTy}, isSet,
                                         /*withElseRegion=*/true);
        {
            OpBuilder hb = OpBuilder::atBlockBegin(ifOp.thenBlock());
            Value cached = globalLoadI64ToValue(hb, loc, bits);
            scf::YieldOp::create(hb, loc, ValueRange{cached});
        }
        {
            OpBuilder mb = OpBuilder::atBlockEnd(ifOp.elseBlock());
            auto fill = LLVM::CallOp::create(mb, loc, TypeRange{hptrTy}, fillName,
                                                ValueRange{bytes, len, slotAddr});
            scf::YieldOp::create(mb, loc, ValueRange{fill.getResult()});
        }

        call->getResult(0).replaceAllUsesWith(ifOp.getResult(0));
        call->erase();
    }
}
