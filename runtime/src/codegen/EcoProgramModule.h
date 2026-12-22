//===- EcoProgramModule.h - Load the front end's output as one module -----===//
//
// The front end writes a program either as one MLIR module (text or bytecode)
// or as a *bundle* of per-unit bytecode fragments
// (plans/incremental-front-end-04-mlir-fragment-cache.md, step C2; the format
// is described in compiler/src/Compiler/GenerateMlir/Bundle.elm). Every reader
// of front-end output loads it through `eco::loadProgramModule`, which gives
// the same single module either way, so nothing after the loader knows that
// bundles exist:
//
//   1. A file that does not start with "ECOB" is parsed by MLIR's own parser,
//      as before.
//   2. A bundle's fragments are parsed one by one with verification off, and
//      their top-level ops are spliced into one module in bundle order.
//   3. A symbol defined by two fragments is allowed only when the two ops are
//      structurally equal (kernel declarations, type descriptors and re-queued
//      lambdas, which every unit that uses them carries); the first is kept.
//      Two different ops under one symbol fail the load: the front end has
//      already checked this before writing the bundle, so it means a corrupt
//      or mixed bundle.
//   4. The merged module is verified once, if the parser config asks for it.
//
// The loader reads only the buffer it is given (no file access of its own),
// so it adds no read site to the JIT cache's lint (JITC_002).
//
// Header-only, so that every tool that already links MLIR's parser can use
// it without a new library dependency.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_MODULE_H
#define ECO_PROGRAM_MODULE_H

#include "mlir/Bytecode/BytecodeReader.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OperationSupport.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"

#include <chrono>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

namespace eco {

/// What `loadProgramModule` measured: whether the input was a bundle, its
/// fragment count and the number of duplicate ops dropped, and the time of
/// each step in seconds (parse is the whole parse for a plain module).
struct ProgramLoadStats {
    bool bundle = false;
    unsigned fragments = 0;
    unsigned duplicates = 0;
    uint64_t bytes = 0;
    double parseSeconds = 0;
    double mergeSeconds = 0;
    double verifySeconds = 0;
};

/// One entry of a bundle's index.
struct BundleEntry {
    uint32_t kind = 0;
    uint32_t bucket = 0;
    std::string name;
    uint64_t offset = 0;
    uint64_t length = 0;
    uint8_t hash[16] = {};
};

/// Whether `bytes` is a bundle of fragments rather than one module.
inline bool isProgramBundle(llvm::StringRef bytes) { return bytes.starts_with("ECOB"); }

/// Reads a bundle's index into `entries`, or returns an error message. Every
/// fragment must lie inside `bytes`.
inline std::string readBundleIndex(llvm::StringRef bytes, std::vector<BundleEntry> &entries) {
    size_t pos = 4;
    auto u32 = [&](uint32_t &out) {
        if (pos + 4 > bytes.size())
            return false;
        const auto *p = reinterpret_cast<const uint8_t *>(bytes.data() + pos);
        out = uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        pos += 4;
        return true;
    };
    auto u64 = [&](uint64_t &out) {
        uint32_t lo = 0, hi = 0;
        if (!u32(lo) || !u32(hi))
            return false;
        out = uint64_t(lo) | (uint64_t(hi) << 32);
        return true;
    };
    uint32_t version = 0, n = 0;
    if (!isProgramBundle(bytes) || !u32(version) || !u32(n))
        return "truncated bundle header";
    if (version != 1)
        return "unsupported bundle version " + std::to_string(version);
    entries.clear();
    entries.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        BundleEntry e;
        uint32_t nameLen = 0;
        if (!u32(e.kind) || !u32(e.bucket) || !u32(nameLen) || pos + nameLen > bytes.size())
            return "truncated bundle index";
        e.name = bytes.substr(pos, nameLen).str();
        pos += nameLen;
        if (!u64(e.offset) || !u64(e.length) || pos + 16 > bytes.size())
            return "truncated bundle index";
        std::memcpy(e.hash, bytes.data() + pos, 16);
        pos += 16;
        if (e.offset > bytes.size() || e.length > bytes.size() - e.offset)
            return "bundle fragment " + e.name + " lies outside the file";
        entries.push_back(std::move(e));
    }
    return "";
}

namespace detail {

inline double secondsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

/// Whether two top-level ops are the same op: same name, attributes, types and
/// regions, values inside regions matched up as the comparison walks them, and
/// locations ignored.
inline bool sameTopLevelOp(mlir::Operation *a, mlir::Operation *b) {
    llvm::DenseMap<mlir::Value, mlir::Value> map;
    return mlir::OperationEquivalence::isEquivalentTo(
        a, b,
        [&](mlir::Value l, mlir::Value r) {
            return mlir::success(l == r || map.lookup(l) == r);
        },
        [&](mlir::Value l, mlir::Value r) { map[l] = r; },
        mlir::OperationEquivalence::IgnoreLocations);
}

/// Splices the fragments of the bundle `bytes` into one module, as the file
/// comment describes; null after an error diagnostic on failure.
inline mlir::OwningOpRef<mlir::ModuleOp> loadBundle(llvm::StringRef bytes, llvm::StringRef bufferName,
                                                    const mlir::ParserConfig &config,
                                                    ProgramLoadStats &stats) {
    mlir::MLIRContext *context = config.getContext();
    mlir::Location fileLoc = mlir::FileLineColLoc::get(context, bufferName, 0, 0);
    std::vector<BundleEntry> entries;
    if (std::string err = readBundleIndex(bytes, entries); !err.empty()) {
        mlir::emitError(fileLoc) << err;
        return nullptr;
    }
    if (entries.empty()) {
        mlir::emitError(fileLoc) << "bundle has no fragments";
        return nullptr;
    }
    stats.bundle = true;
    stats.fragments = static_cast<unsigned>(entries.size());
    stats.bytes = bytes.size();

    mlir::ParserConfig fragmentConfig(context, /*verifyAfterParse=*/false);
    mlir::OwningOpRef<mlir::ModuleOp> merged;
    llvm::StringMap<mlir::Operation *> bySymbol;
    const auto symAttr = mlir::SymbolTable::getSymbolAttrName();
    for (const BundleEntry &e : entries) {
        auto t0 = std::chrono::steady_clock::now();
        mlir::Block block;
        llvm::MemoryBufferRef ref(bytes.substr(e.offset, e.length), e.name);
        if (mlir::failed(mlir::readBytecodeFile(ref, &block, fragmentConfig)) || block.empty()) {
            mlir::emitError(fileLoc) << "cannot read bundle fragment " << e.name;
            return nullptr;
        }
        auto fragment = llvm::dyn_cast<mlir::ModuleOp>(&block.front());
        if (!fragment || !llvm::hasSingleElement(block)) {
            mlir::emitError(fileLoc) << "bundle fragment " << e.name << " is not one module";
            return nullptr;
        }
        stats.parseSeconds += secondsSince(t0);

        auto t1 = std::chrono::steady_clock::now();
        if (!merged) {
            fragment->remove();
            merged = mlir::OwningOpRef<mlir::ModuleOp>(fragment);
            for (mlir::Operation &op : merged->getBody()->getOperations())
                if (auto name = op.getAttrOfType<mlir::StringAttr>(symAttr))
                    bySymbol.try_emplace(name.getValue(), &op);
        } else {
            mlir::Block *into = merged->getBody();
            for (mlir::Operation &op : llvm::make_early_inc_range(fragment.getBody()->getOperations())) {
                auto name = op.getAttrOfType<mlir::StringAttr>(symAttr);
                if (name) {
                    auto [it, inserted] = bySymbol.try_emplace(name.getValue(), &op);
                    if (!inserted) {
                        if (!sameTopLevelOp(it->second, &op)) {
                            mlir::emitError(fileLoc)
                                << "bundle fragments define the symbol " << name.getValue()
                                << " twice with different ops (the second in " << e.name << ")";
                            return nullptr;
                        }
                        op.erase();
                        ++stats.duplicates;
                        continue;
                    }
                }
                op.moveBefore(into, into->end());
            }
        }
        stats.mergeSeconds += secondsSince(t1);
    }
    if (config.shouldVerifyAfterParse()) {
        auto t2 = std::chrono::steady_clock::now();
        if (mlir::failed(mlir::verify(*merged)))
            return nullptr;
        stats.verifySeconds = secondsSince(t2);
    }
    return merged;
}

} // namespace detail

/// Loads the program in the main buffer of `sm` as one module: a bundle is
/// merged from its fragments, anything else is parsed as MLIR's parser does
/// (`mlir::parseSourceFile`). Verifies the result when `config` asks for it.
/// Returns null after a diagnostic on failure. `stats`, when given, receives
/// what the load measured.
inline mlir::OwningOpRef<mlir::ModuleOp> loadProgramModule(llvm::SourceMgr &sm,
                                                           const mlir::ParserConfig &config,
                                                           ProgramLoadStats *stats = nullptr) {
    ProgramLoadStats local;
    ProgramLoadStats &s = stats ? *stats : local;
    const llvm::MemoryBuffer *buffer = sm.getMemoryBuffer(sm.getMainFileID());
    if (buffer && isProgramBundle(buffer->getBuffer()))
        return detail::loadBundle(buffer->getBuffer(), buffer->getBufferIdentifier(), config, s);
    auto t0 = std::chrono::steady_clock::now();
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(sm, config);
    s.parseSeconds = detail::secondsSince(t0);
    s.bytes = buffer ? buffer->getBufferSize() : 0;
    return module;
}

/// `loadProgramModule` with the default parser config of `context` (verify
/// after parsing).
inline mlir::OwningOpRef<mlir::ModuleOp> loadProgramModule(llvm::SourceMgr &sm, mlir::MLIRContext *context,
                                                           ProgramLoadStats *stats = nullptr) {
    return loadProgramModule(sm, mlir::ParserConfig(context), stats);
}

} // namespace eco

#endif // ECO_PROGRAM_MODULE_H
