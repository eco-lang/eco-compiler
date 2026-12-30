// Operations of other dialects are recognised here by name or by their attributes, and never by their C++ class.
// `arith.constant` is also created by name. This file therefore needs neither the `arith` nor the `func` dialect's
// headers.

#include "EcoTypeKeys.h"

#include "EcoOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"

#include <optional>

using namespace mlir;

LogicalResult eco::densifyTypeIds(ModuleOp module) {
    TypeTableOp table;
    for (TypeTableOp t : module.getOps<TypeTableOp>()) {
        if (!t.getTypeKeysAttr())
            continue;
        if (table)
            return t.emitError("EcoDensifyTypeIds: more than one eco.type_table carries type_keys");
        table = t;
    }
    if (!table)
        return success();

    ArrayRef<int64_t> keys = table.getTypeKeysAttr().asArrayRef();
    size_t typeCount = table.getTypesAttr() ? table.getTypesAttr().size() : 0;
    if (keys.size() != typeCount)
        return table.emitError("EcoDensifyTypeIds: type_keys has ")
               << keys.size() << " entries but types has " << typeCount;

    llvm::DenseMap<int64_t, int64_t> keyToIndex;
    keyToIndex.reserve(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] < kTypeKeyBase)
            return table.emitError("EcoDensifyTypeIds: type_keys[")
                   << i << "] = " << keys[i] << " is below 2^32, so is not a type key";
        if (!keyToIndex.try_emplace(keys[i], static_cast<int64_t>(i)).second)
            return table.emitError("EcoDensifyTypeIds: type key ") << keys[i] << " appears twice in type_keys";
    }

    MLIRContext *ctx = module.getContext();
    StringAttr typeIdName = StringAttr::get(ctx, "type_id");
    StringAttr markerName = StringAttr::get(ctx, kTypeKeyMarker);
    StringAttr flagsName = StringAttr::get(ctx, "eco.flags_type");
    StringAttr valueName = StringAttr::get(ctx, "value");
    StringRef constantName = "arith.constant";
    bool failed = false;

    // Returns the index of `key`. If the table lacks it, reports an error at `op` that calls the place `site`, sets
    // `failed` and returns nothing, so that the walk goes on and further errors are found too.
    auto indexOf = [&](Operation *op, int64_t key, StringRef site) -> std::optional<int64_t> {
        auto it = keyToIndex.find(key);
        if (it != keyToIndex.end())
            return it->second;
        op->emitError("EcoDensifyTypeIds: ")
            << site << " = " << key
            << (key < kTypeKeyBase ? " is not a type key (below 2^32) in a module whose type table has type_keys"
                                   : " is not a key of the module's type table");
        failed = true;
        return std::nullopt;
    };

    // Replaces the key in `attr`, the attribute `name` of `op`, by its index, keeping the integer type. Leaves it as it
    // is if the key is unknown.
    auto rewriteInt = [&](Operation *op, StringAttr name, IntegerAttr attr, StringRef site) {
        if (auto idx = indexOf(op, attr.getInt(), site))
            op->setAttr(name, IntegerAttr::get(attr.getType(), *idx));
    };

    module.walk([&](Operation *op) {
        if (auto dbg = dyn_cast<DbgOp>(op)) {
            if (DenseI64ArrayAttr ids = dbg.getArgTypeIdsAttr()) {
                SmallVector<int64_t> dense;
                dense.reserve(ids.size());
                for (int64_t key : ids.asArrayRef()) {
                    auto idx = indexOf(op, key, "eco.dbg arg_type_ids entry");
                    dense.push_back(idx ? *idx : key);
                }
                dbg.setArgTypeIdsAttr(DenseI64ArrayAttr::get(ctx, dense));
            }
            return;
        }
        if (auto hash = dyn_cast<HashOp>(op)) {
            if (IntegerAttr id = hash.getTypeIdAttr())
                rewriteInt(op, typeIdName, id, "eco.hash type_id");
            return;
        }
        DictionaryAttr discardable = op->getDiscardableAttrDictionary();
        if (discardable.empty())
            return;
        if (discardable.get(markerName)) {
            if (op->getName().getStringRef() != constantName) {
                op->emitError("EcoDensifyTypeIds: eco.type_key marks an op that is not an arith.constant");
                failed = true;
                return;
            }
            auto value = dyn_cast_or_null<IntegerAttr>(op->getAttr(valueName));
            if (!value) {
                op->emitError("EcoDensifyTypeIds: an arith.constant marked eco.type_key has no integer value");
                failed = true;
                return;
            }
            rewriteInt(op, valueName, value, "arith.constant {eco.type_key} value");
            op->removeAttr(markerName);
            return;
        }
        if (Attribute a = discardable.get(typeIdName)) {
            if (auto id = dyn_cast<IntegerAttr>(a))
                rewriteInt(op, typeIdName, id, op->getName().getStringRef().str() + " type_id");
        }
        if (Attribute a = discardable.get(flagsName)) {
            if (auto id = dyn_cast<IntegerAttr>(a); id && id.getInt() != kNoFlagsType)
                rewriteInt(op, flagsName, id, "eco.flags_type");
        }
    });

    if (failed)
        return failure();
    table.removeTypeKeysAttr();
    return success();
}

LogicalResult eco::lowerTypeDescsToTable(ModuleOp module) {
    SmallVector<TypeDescOp> descs(module.getOps<TypeDescOp>());
    if (descs.empty())
        return success();
    for (TypeTableOp t : module.getOps<TypeTableOp>())
        return t.emitError("lowerTypeDescsToTable: the module holds both eco.type_table and eco.type_desc ops");

    MLIRContext *ctx = module.getContext();
    Type i64 = IntegerType::get(ctx, 64);
    TypeDescOp first = descs.front();

    // Returns the two numbers of the key, as a pair that sorts in rank order.
    auto keyOf = [](TypeDescOp d) {
        ArrayRef<int64_t> k = d.getKey();
        return std::make_pair(k.size() > 0 ? uint64_t(k[0]) : 0, k.size() > 1 ? uint64_t(k[1]) : 0);
    };
    llvm::stable_sort(descs, [&](TypeDescOp a, TypeDescOp b) { return keyOf(a) < keyOf(b); });
    llvm::StringMap<int64_t> rankOfSym;
    for (size_t i = 0; i < descs.size(); ++i) {
        if (i > 0 && keyOf(descs[i]) == keyOf(descs[i - 1]))
            return descs[i].emitError("lowerTypeDescsToTable: two type descriptors have one key");
        rankOfSym[descs[i].getSymName()] = static_cast<int64_t>(i);
    }

    bool failed = false;
    // Returns the rank of the descriptor that the symbol `a` names. If there is none, reports an error at `at` that
    // calls the reference `what`, sets `failed` and returns 0, so that further errors are found too.
    auto rankOf = [&](Operation *at, Attribute a, StringRef what) -> int64_t {
        auto sym = dyn_cast_or_null<FlatSymbolRefAttr>(a);
        if (sym) {
            auto it = rankOfSym.find(sym.getValue());
            if (it != rankOfSym.end())
                return it->second;
        }
        at->emitError("lowerTypeDescsToTable: ") << what << " does not name an eco.type_desc of the module";
        failed = true;
        return 0;
    };
    // Returns `v` as an `i64` attribute.
    auto I = [&](int64_t v) -> Attribute { return IntegerAttr::get(i64, v); };
    // Returns `vs` as an array of `i64` attributes, the form of an entry of the table.
    auto row = [&](ArrayRef<int64_t> vs) -> Attribute {
        SmallVector<Attribute> as;
        for (int64_t v : vs)
            as.push_back(I(v));
        return ArrayAttr::get(ctx, as);
    };

    SmallVector<Attribute> types, fields, ctors, funcArgs, strings, meta;
    llvm::StringMap<int64_t> stringIndex;
    // Returns the index of `s` in `strings`, adding it at the end if it is new.
    auto str = [&](StringRef s) -> int64_t {
        auto [it, added] = stringIndex.try_emplace(s, static_cast<int64_t>(strings.size()));
        if (added)
            strings.push_back(StringAttr::get(ctx, s));
        return it->second;
    };
    // Appends the fields of a record or a constructor, given as `[[name, @type], ...]`, to `fields`.
    auto addFields = [&](Operation *at, ArrayAttr list) {
        for (Attribute e : list) {
            auto pair = cast<ArrayAttr>(e);
            int64_t name = str(cast<StringAttr>(pair[0]).getValue());
            fields.push_back(row({name, rankOf(at, pair[1], "a field type")}));
        }
    };

    // The kinds are the numbers of `EcoTypeKind` in allocator/TypeInfo.hpp.
    for (size_t r = 0; r < descs.size(); ++r) {
        TypeDescOp d = descs[r];
        Operation *at = d;
        int64_t id = static_cast<int64_t>(r);
        int32_t kind = d.getKind();
        switch (kind) {
        case 0: // Primitive
            types.push_back(row({id, 0, d.getPrim().value_or(0)}));
            break;
        case 1: // List
            types.push_back(row({id, 1, rankOf(at, d.getElemAttr(), "elem")}));
            break;
        case 2: { // Tuple
            int64_t firstField = static_cast<int64_t>(fields.size());
            ArrayAttr elems = d.getElemsAttr();
            for (Attribute e : elems)
                fields.push_back(row({0, rankOf(at, e, "a tuple element")}));
            int64_t n = static_cast<int64_t>(elems.size());
            types.push_back(row({id, 2, n, firstField, n}));
            break;
        }
        case 3: { // Record
            int64_t firstField = static_cast<int64_t>(fields.size());
            addFields(at, d.getFieldsAttr());
            types.push_back(row({id, 3, firstField, static_cast<int64_t>(d.getFieldsAttr().size())}));
            break;
        }
        case 4: // Custom
        case 7: // Wrapper
        case 9: { // Tagged
            int64_t firstCtor = static_cast<int64_t>(ctors.size());
            ArrayAttr cs = d.getCtorsAttr();
            for (Attribute c : cs) {
                auto e = cast<ArrayAttr>(c);
                int64_t name = str(cast<StringAttr>(e[1]).getValue());
                int64_t firstField = static_cast<int64_t>(fields.size());
                auto fs = cast<ArrayAttr>(e[3]);
                addFields(at, fs);
                int64_t count = static_cast<int64_t>(fs.size());
                if (cast<IntegerAttr>(e[2]).getInt())
                    count += int64_t(1) << 31;
                ctors.push_back(row({cast<IntegerAttr>(e[0]).getInt(), name, firstField, count}));
            }
            types.push_back(row({id, kind, firstCtor, static_cast<int64_t>(cs.size())}));
            break;
        }
        case 8: { // Nullable
            int64_t nullName = str(d.getNullName().value_or(""));
            int64_t valueName = str(d.getValueName().value_or(""));
            int64_t word = d.getNullWord().value_or(0);
            types.push_back(row({id, 8, rankOf(at, d.getFieldAttr(), "field"), nullName, valueName, word & 1,
                                 (word >> 1) & 0x3FF, (word >> 11) & 1}));
            break;
        }
        case 5: { // Function
            int64_t firstArg = static_cast<int64_t>(funcArgs.size());
            ArrayAttr args = d.getArgsAttr();
            for (Attribute a : args)
                funcArgs.push_back(I(rankOf(at, a, "a function argument")));
            types.push_back(row({id, 5, firstArg, static_cast<int64_t>(args.size()), rankOf(at, d.getRetAttr(), "ret")}));
            break;
        }
        case 6: // Polymorphic
            types.push_back(row({id, 6, d.getConstraint().value_or(1)}));
            break;
        default:
            return d.emitError("lowerTypeDescsToTable: unknown kind ") << kind;
        }

        SmallVector<int64_t> entry;
        entry.push_back(d.getTypeName() ? str(*d.getTypeName()) : -1);
        entry.push_back(d.getBuiltin());
        entry.push_back(d.getFlags());
        if (kind == 3) {
            for (int32_t slot : d.getNameOrder().value_or(ArrayRef<int32_t>()))
                entry.push_back(slot);
        } else if (ArrayAttr args = d.getTypeArgsAttr()) {
            for (Attribute a : args)
                entry.push_back(rankOf(at, a, "a type argument"));
        }
        meta.push_back(row(entry));
    }
    if (failed)
        return failure();

    StringAttr flagsName = StringAttr::get(ctx, "eco.flags_type");
    StringAttr typeName = StringAttr::get(ctx, "type");
    StringAttr typeIdName = StringAttr::get(ctx, "type_id");
    OperationName constantName("arith.constant", ctx);
    SmallVector<TypeIdOp> typeIds;
    module.walk([&](Operation *op) {
        if (auto t = dyn_cast<TypeIdOp>(op)) {
            typeIds.push_back(t);
            return;
        }
        if (auto dbg = dyn_cast<DbgOp>(op)) {
            if (ArrayAttr syms = dbg.getArgTypesAttr()) {
                SmallVector<int64_t> ids;
                for (Attribute s : syms)
                    ids.push_back(rankOf(op, s, "an eco.dbg arg_types entry"));
                dbg.setArgTypeIdsAttr(DenseI64ArrayAttr::get(ctx, ids));
                dbg.removeArgTypesAttr();
            }
            return;
        }
        if (isa<ValueEqOp>(op)) {
            if (Attribute a = op->getDiscardableAttr(typeName)) {
                op->setDiscardableAttr(typeIdName, I(rankOf(op, a, "eco.value.eq type")));
                op->removeDiscardableAttr(typeName);
            }
            return;
        }
        if (Attribute a = op->getDiscardableAttr(flagsName); a && isa<FlatSymbolRefAttr>(a))
            op->setDiscardableAttr(flagsName, I(rankOf(op, a, "eco.flags_type")));
    });
    if (!typeIds.empty() && !constantName.isRegistered())
        return typeIds.front().emitError("lowerTypeDescsToTable: replacing eco.type_id needs the arith dialect");
    for (TypeIdOp t : typeIds) {
        int64_t rank = rankOf(t, t.getDescAttr(), "eco.type_id");
        OpBuilder b(t);
        OperationState st(t.getLoc(), constantName);
        st.addAttribute("value", IntegerAttr::get(t.getType(), rank));
        st.addTypes(t.getType());
        Operation *c = b.create(st);
        t.getResult().replaceAllUsesWith(c->getResult(0));
        t.erase();
    }
    if (failed)
        return failure();

    OpBuilder b(first);
    TypeTableOp::create(b, first.getLoc(), ArrayAttr::get(ctx, types), ArrayAttr::get(ctx, fields),
                        ArrayAttr::get(ctx, ctors), ArrayAttr::get(ctx, funcArgs), ArrayAttr::get(ctx, strings),
                        ArrayAttr::get(ctx, meta), DenseI64ArrayAttr());
    for (TypeDescOp d : descs)
        d.erase();
    return success();
}
