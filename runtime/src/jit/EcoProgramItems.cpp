#include "EcoProgramItems.h"

#include "../codegen/Passes/EcoSymbolScan.h"

#include "EcoByteCodec.h"

#include "mlir/Bytecode/BytecodeImplementation.h"
#include "mlir/Bytecode/BytecodeReader.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"
#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/StringSet.h"

#include <algorithm>
#include <optional>
#include <limits>

namespace eco {

// The function first collects the symbol names that are referred to, and then keeps the declarations whose name is
// among them, without the kinds that EcoJIT.h says are left out. MLIR gives no list of uses if it meets an unregistered
// operation that might be a symbol table. Every declaration then counts as used, so that no name is missed. `eco.mcall`
// is unregistered too, but it has no region, so it is not expected to be taken for a symbol table.
std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel,
                                                  const symscan::ProgramScan *scan) {
    mlir::Region &body = module->getRegion(0);
    llvm::StringSet<> used;
    bool everyDeclarationUsed = false;
    if (scan) {
        auto use = [&](const symscan::SymbolScan &s) {
            for (const symscan::Ref &r : s.refs)
                used.insert(s.names[r.name].getValue());
        };
        for (mlir::Operation &op : body.front())
            if (auto name = op.getAttrOfType<mlir::StringAttr>(mlir::SymbolTable::getSymbolAttrName()))
                use(*scan->find(name));
        for (const symscan::SymbolScan &s : scan->others)
            use(s);
    } else if (parallel && !body.empty()) {
        // The walks only read the module, and each part writes only its own entries of `partUsed` and `partUnknown`.
        // The flags are `char` because neighbouring elements of a `std::vector<bool>` can share storage.
        std::vector<mlir::Operation *> ops;
        for (mlir::Operation &op : body.front())
            ops.push_back(&op);
        const size_t parts = std::max<size_t>(1, std::min<size_t>(ops.size(), 64));
        std::vector<llvm::StringSet<>> partUsed(parts);
        std::vector<char> partUnknown(parts, 0);
        mlir::parallelFor(module->getContext(), 0, parts, [&](size_t p) {
            const size_t from = ops.size() * p / parts, to = ops.size() * (p + 1) / parts;
            for (size_t i = from; i < to; ++i) {
                auto uses = mlir::SymbolTable::getSymbolUses(ops[i]);
                if (!uses) {
                    partUnknown[p] = 1;
                    continue;
                }
                for (const mlir::SymbolTable::SymbolUse &u : *uses)
                    partUsed[p].insert(u.getSymbolRef().getRootReference().getValue());
            }
        });
        for (size_t p = 0; p < parts; ++p) {
            everyDeclarationUsed |= partUnknown[p] != 0;
            for (const auto &e : partUsed[p])
                used.insert(e.getKey());
        }
    } else if (auto uses = mlir::SymbolTable::getSymbolUses(&body)) {
        for (const mlir::SymbolTable::SymbolUse &u : *uses)
            used.insert(u.getSymbolRef().getRootReference().getValue());
    } else {
        everyDeclarationUsed = true;
    }
    auto wanted = [&](llvm::StringRef name, mlir::LLVM::Linkage linkage) {
        return !name.starts_with("llvm.") &&
               !name.starts_with("__eco_") &&   // As `eco::markers::isMarkerName` tests.
               linkage != mlir::LLVM::Linkage::ExternWeak &&
               (everyDeclarationUsed || used.contains(name));
    };
    std::vector<std::string> names;
    if (body.empty())
        return names;
    for (mlir::Operation &op : body.front()) {
        if (auto f = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op)) {
            const bool defined = scan ? scan->defines(f.getSymNameAttr()) : !f.isExternal();
            if (!defined && wanted(f.getSymName(), f.getLinkage()))
                names.push_back(f.getSymName().str());
        } else if (auto g = llvm::dyn_cast<mlir::LLVM::GlobalOp>(op)) {
            if (!g.getValue() && !g.getInitializerBlock() &&
                g.getTlsMode() == mlir::LLVM::ThreadLocalMode::NotThreadLocal &&
                wanted(g.getSymName(), g.getLinkage()))
                names.push_back(g.getSymName().str());
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

} // namespace eco

namespace eco::jit {

namespace {
/// The text that every externs item begins with. A change to the layout of the item needs a new version for it in
/// `kProgramItemVersions`, in EcoProgramCache.h.
constexpr llvm::StringLiteral kExternsMagic("eco-program-externs=1\n");

// An alias scope, an alias scope domain and an access group each have an id, which may be a `DistinctAttr`: an
// attribute that is equal only to itself. The LLVM dialect has no bytecode encoding for the three, and MLIR writes such
// an attribute as text. Each text is parsed alone, so one `DistinctAttr` that occurs in several of them, such as the id
// of the domain of several scopes, would be read as several different ones, and the alias information would no longer
// be what was written.
//
// `writeScopeAttr` and `readScopeAttr` therefore replace the text. They write the parts of these attributes as
// references to other attributes of the same bytecode, so a part that was shared is still shared after reading. The
// entries are in the `llvm` dialect's group, where the dialect's own entries are too, and a tag at their front tells
// them apart.

/// The number at the front of an entry written by `writeScopeAttr`, which spells "ECOSC" in ASCII. The LLVM dialect's
/// own entries begin with a small number that gives their kind.
constexpr uint64_t kScopeTag = 0x45434f5343ull;
/// The kinds of attribute an entry can hold. The value follows the tag in the bytecode, so changing one changes the
/// format of the module item, which then needs a new version in `kProgramItemVersions`, in EcoProgramCache.h.
enum ScopeKind : uint64_t { kDomain = 1, kScope = 2, kAccessGroup = 3 };

/// Writes `attr` to `w` and sets `group` to the dialect it is filed under, if it is an alias scope, an alias scope
/// domain or an access group. For any other attribute returns failure and writes nothing, which leaves the attribute to
/// MLIR's default encoding.
mlir::LogicalResult writeScopeAttr(mlir::Attribute attr, std::optional<llvm::StringRef> &group,
                                   mlir::DialectBytecodeWriter &w) {
    if (auto d = llvm::dyn_cast<mlir::LLVM::AliasScopeDomainAttr>(attr)) {
        group = "llvm";
        w.writeVarInt(kScopeTag);
        w.writeVarInt(kDomain);
        w.writeAttribute(d.getId());
        w.writeOptionalAttribute(d.getDescription());
        return mlir::success();
    }
    if (auto a = llvm::dyn_cast<mlir::LLVM::AliasScopeAttr>(attr)) {
        group = "llvm";
        w.writeVarInt(kScopeTag);
        w.writeVarInt(kScope);
        w.writeAttribute(a.getId());
        w.writeAttribute(a.getDomain());
        w.writeOptionalAttribute(a.getDescription());
        return mlir::success();
    }
    if (auto g = llvm::dyn_cast<mlir::LLVM::AccessGroupAttr>(attr)) {
        group = "llvm";
        w.writeVarInt(kScopeTag);
        w.writeVarInt(kAccessGroup);
        w.writeAttribute(g.getId());
        return mlir::success();
    }
    return mlir::failure();
}

/// Reads into `out` an entry of the group of `dialect` that `writeScopeAttr` wrote.
///
/// For any other entry returns success and does not set `out`. MLIR is expected to take that as an entry this function
/// does not know, and to decode it from its start in the default way. Returns failure if the entry has the tag but the
/// rest of it cannot be read.
mlir::LogicalResult readScopeAttr(mlir::DialectBytecodeReader &r, llvm::StringRef dialect,
                                  mlir::Attribute &out) {
    uint64_t tag = 0, kind = 0;
    if (dialect != "llvm" || mlir::failed(r.readVarInt(tag)) || tag != kScopeTag)
        return mlir::success();
    if (mlir::failed(r.readVarInt(kind)))
        return mlir::failure();
    mlir::MLIRContext *ctx = r.getContext();
    switch (kind) {
    case kDomain: {
        mlir::Attribute id;
        mlir::StringAttr description;
        if (mlir::failed(r.readAttribute(id)) || mlir::failed(r.readOptionalAttribute(description)))
            return mlir::failure();
        out = mlir::LLVM::AliasScopeDomainAttr::get(ctx, id, description);
        return mlir::success();
    }
    case kScope: {
        mlir::Attribute id;
        mlir::LLVM::AliasScopeDomainAttr domain;
        mlir::StringAttr description;
        if (mlir::failed(r.readAttribute(id)) || mlir::failed(r.readAttribute(domain)) ||
            mlir::failed(r.readOptionalAttribute(description)))
            return mlir::failure();
        out = mlir::LLVM::AliasScopeAttr::get(ctx, id, domain, description);
        return mlir::success();
    }
    case kAccessGroup: {
        mlir::DistinctAttr id;
        if (mlir::failed(r.readAttribute(id)))
            return mlir::failure();
        out = mlir::LLVM::AccessGroupAttr::get(ctx, id);
        return mlir::success();
    }
    default:
        return r.emitError("program module: unknown scope attribute kind");
    }
}
} // namespace

llvm::Error writeProgramModule(mlir::ModuleOp module, llvm::raw_ostream &os,
                               ProgramModuleFormat format) {
    if (format != ProgramModuleFormat::Bytecode) {
        mlir::OpPrintingFlags flags;
        flags.enableDebugInfo(true, /*prettyForm=*/false).assumeVerified(true);
        // MLIR can be set to leave out the contents of large constants and resources, which would lose their values.
        // Limits this high make sure that none counts as large.
        flags.elideLargeElementsAttrs(std::numeric_limits<int64_t>::max());
        flags.elideLargeResourceString(std::numeric_limits<int64_t>::max());
        if (format == ProgramModuleFormat::GenericText)
            flags.printGenericOpForm(true);
        module->print(os, flags);
        return llvm::Error::success();
    }
    mlir::BytecodeWriterConfig config(kProgramModuleProducer);
    config.attachAttributeCallback(writeScopeAttr);
    if (mlir::failed(mlir::writeBytecodeToFile(module, os, config)))
        return llvm::createStringError("program module: the bytecode writer failed");
    return llvm::Error::success();
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> readProgramModule(llvm::MemoryBufferRef bytes,
                                                                   mlir::MLIRContext &context) {
    mlir::Block block;
    mlir::ParserConfig config(&context, /*verifyAfterParse=*/false);
    config.getBytecodeReaderConfig().attachAttributeCallback(readScopeAttr);
    if (mlir::isBytecode(bytes)) {
        if (mlir::failed(mlir::readBytecodeFile(bytes, &block, config)))
            return llvm::createStringError("program module: the bytecode does not read");
    } else {
        // Discards the parser's diagnostics. The caller learns of the failure from the returned error.
        mlir::ScopedDiagnosticHandler quiet(&context, [](mlir::Diagnostic &) { return mlir::success(); });
        if (mlir::failed(mlir::parseSourceString(bytes.getBuffer(), &block, config)))
            return llvm::createStringError("program module: the text does not parse");
    }
    if (block.getOperations().size() != 1)
        return llvm::createStringError("program module: not one top-level operation");
    auto module = llvm::dyn_cast<mlir::ModuleOp>(block.front());
    if (!module)
        return llvm::createStringError("program module: the top-level operation is not a module");
    module->remove();
    return mlir::OwningOpRef<mlir::ModuleOp>(module);
}

std::string encodeExternNames(const std::vector<std::string> &names) {
    eco::bytes::Writer w;
    w.raw(kExternsMagic);
    w.u32((uint32_t)names.size());
    for (const std::string &n : names)
        w.str(n);
    return w.take();
}

llvm::Expected<std::vector<std::string>> decodeExternNames(llvm::StringRef in) {
    eco::bytes::Reader r(in);
    r.expect(kExternsMagic);
    std::vector<std::string> names(r.count(4));
    for (std::string &n : names)
        n = r.str();
    if (!r.atEnd())
        return llvm::createStringError("externs: truncated, malformed or trailing bytes");
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i].empty() || (i && !(names[i - 1] < names[i])))
            return llvm::createStringError("externs: a name is empty or out of order");
    return names;
}

} // namespace eco::jit
