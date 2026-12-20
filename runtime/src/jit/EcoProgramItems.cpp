//===- EcoProgramItems.cpp - The module and externs items of a program set -===//
//
// See EcoProgramItems.h (plans/eco-run-tiering-12-lazy-cached-startup.md A2).
//
//===----------------------------------------------------------------------===//

#include "EcoProgramItems.h"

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

std::vector<std::string> externalDeclarationNames(mlir::Operation *module, bool parallel) {
    mlir::Region &body = module->getRegion(0);
    llvm::StringSet<> used;
    bool everyDeclarationUsed = false;   // an unknown op may be a symbol table: be safe
    if (parallel && !body.empty()) {
        // R-B39: the uses of each top-level operation (its own attributes and everything nested,
        // as the region's walk takes them), in parts on the context's pool, then merged. The
        // module is frozen: the walks only read.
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
               !name.starts_with("__eco_") &&   // eco::markers::isMarkerName
               linkage != mlir::LLVM::Linkage::ExternWeak &&
               (everyDeclarationUsed || used.contains(name));
    };
    std::vector<std::string> names;
    if (body.empty())
        return names;
    for (mlir::Operation &op : body.front()) {
        if (auto f = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op)) {
            if (f.isExternal() && wanted(f.getSymName(), f.getLinkage()))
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
constexpr llvm::StringLiteral kExternsMagic("eco-program-externs=1\n");

// MLIR's bytecode has no encoding of its own for the LLVM dialect's alias scopes, alias scope
// domains and access groups: it writes each as text, parsed alone on reading, so a DistinctAttr
// one of them shares with another (the domain of several scopes) comes back as several distinct
// attributes, and the loaded module's alias metadata is not the one written (measured on the
// compiler, tiering 12 S3). These callbacks give the three an encoding that writes their
// parameters as attribute references, which keeps every DistinctAttr shared as it was. They
// put the entries in the `llvm` group behind a tag no LLVM dialect encoding begins with; any
// other `llvm` entry is left to the dialect (the reader resets and falls through).
constexpr uint64_t kScopeTag = 0x45434f5343ull;   // "ECOSC"
enum ScopeKind : uint64_t { kDomain = 1, kScope = 2, kAccessGroup = 3 };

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
    return mlir::failure();   // not ours: the default encoding
}

mlir::LogicalResult readScopeAttr(mlir::DialectBytecodeReader &r, llvm::StringRef dialect,
                                  mlir::Attribute &out) {
    uint64_t tag = 0, kind = 0;
    if (dialect != "llvm" || mlir::failed(r.readVarInt(tag)) || tag != kScopeTag)
        return mlir::success();   // not ours: out stays null, the reader falls through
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
        // Diagnostics of a bad text go nowhere: the caller reports the failure.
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
