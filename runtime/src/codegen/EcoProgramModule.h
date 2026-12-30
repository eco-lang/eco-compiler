//===- EcoProgramModule.h - Load the front end's output as one module -----===//
//
// The compiler's front end may write a program in either of two forms, and this
// loader turns both into the same thing, one MLIR module. Code that runs after
// it does not have to know which form the program came in.
//
// The first form is a single MLIR module, as text or bytecode, which MLIR's own
// parser reads. The second is a *bundle*: a file that starts with the bytes
// "ECOB" and holds an index followed by *fragments*, each of them the bytecode
// of one MLIR module with a part of the program's top-level ops. The front end
// can cache the fragments separately. Its Elm module
// `Compiler.GenerateMlir.Bundle` writes the format that `readBundleIndex` reads,
// and the two must be changed together.
//
// Two facts about fragments decide how a bundle is merged:
//
//   - A fragment may not be valid alone, because it may refer to a symbol that
//     only another fragment defines. Fragments are therefore parsed without being
//     verified, and only the merged module can be verified.
//   - Several fragments may carry a copy of the same op, such as a kernel
//     function's declaration or a lambda. When a later fragment repeats a
//     symbol, the first op is kept and the later one dropped, provided that the
//     two are equal apart from their locations. If they differ, the load fails.
//     The front end does not compare a lambda that it generates with a copy in a
//     fragment that it takes from its cache, and leaves that check to this
//     loader.
//
// The ops of the merged module are in the order of the index, and within a
// fragment in the fragment's order. The module's own attributes are those of
// the first fragment; the attributes of the other fragments' modules are
// dropped.
//
// The loader opens no file and reads only the buffer it is given. The JIT caches
// programs under a key that covers the bytes of that buffer, and an input read
// from anywhere else could change the program without changing the key.
//
// Everything is defined in this header, so a tool that already links MLIR's
// parser can use it without linking another library.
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

/// Measurements of one call of `loadProgramModule`: what the input was, and how
/// long each step took.
///
/// For a single module only `bytes` and `parseSeconds` are measured.
struct ProgramLoadStats {
    bool bundle = false;
    unsigned fragments = 0;
    unsigned duplicates = 0; ///< Ops dropped because an equal op was already in the merged module.
    uint64_t bytes = 0;      ///< The size of the whole input, a bundle's index included.
    double parseSeconds = 0; ///< For a single module, includes the time spent verifying it.
    double mergeSeconds = 0;
    double verifySeconds = 0;
};

/// One entry of a bundle's index, which describes one fragment.
///
/// `kind`, `name` and `bucket` together identify the part of the program that
/// the front end put in the fragment. Merging uses `name` only to say in
/// diagnostics which fragment is meant, and `kind`, `bucket` and `hash` not at
/// all.
struct BundleEntry {
    uint32_t kind = 0;
    uint32_t bucket = 0;
    std::string name;
    uint64_t offset = 0;   ///< In bytes, from the start of the bundle.
    uint64_t length = 0;   ///< In bytes.
    uint8_t hash[16] = {}; ///< The front end's hash of the fragment's bytes. Nothing here checks it.
};

/// Returns whether `bytes` starts with the four bytes that mark a bundle. The
/// rest is not looked at, so a damaged bundle is still recognised as one.
inline bool isProgramBundle(llvm::StringRef bytes) { return bytes.starts_with("ECOB"); }

/// Replaces the contents of `entries` with the index of the bundle `bytes`, in
/// the order of the file. Returns an empty string on success and an error
/// message otherwise.
///
/// The bundle starts with "ECOB", a version, which must be 1, and the number of
/// entries. Each entry is a kind, a bucket, the length of the name, the name,
/// an offset, a length and a 16-byte hash. The offset and the length are 64 bits
/// wide and the other numbers 32, all little-endian. The front end pads with zero
/// bytes so that each fragment starts at a multiple of 8, which is not checked
/// here.
///
/// It is an error if `bytes` is not a bundle of version 1, if it ends before the
/// index does, or if a fragment does not lie wholly inside it. The fragments
/// themselves are not read. After an error in the header `entries` is unchanged;
/// after a later one it holds the entries before the bad one.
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

/// Returns the time from `t0` until now, in seconds.
inline double secondsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

/// Returns whether `a` and `b` are equal in everything but their locations, as
/// `mlir::OperationEquivalence` compares ops, regions included. Neither may be
/// null.
///
/// The two ops define different SSA values, so a value defined inside `a`
/// counts as equal to the one the comparison has paired it with in `b`.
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

/// Merges the fragments of the bundle `bytes` into one module, or emits an error
/// diagnostic and returns null.
///
/// Of `config`, only the context and whether to verify are used. `bufferName` is
/// the file name that the loader's own diagnostics give as their location.
///
/// A repeated symbol is looked for only from the second fragment on. If the first
/// fragment defines a symbol twice, both ops are kept, and merging does not report
/// it.
///
/// The number of duplicates and the parse and merge times are added to those in
/// `stats`. `verifySeconds` is set only if the merged module is verified and found
/// valid, and the other members are set. If the index cannot be read or is empty,
/// `stats` is left unchanged; after a later failure it holds what had been
/// measured until then.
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

/// Loads the program in the main buffer of `sm`, which must have one, as a single
/// module. A bundle is merged from its fragments, and anything else is parsed by
/// `mlir::parseSourceFile`. The result is verified if `config` asks for it.
///
/// On failure, emits an error diagnostic through the context of `config` and
/// returns null. The module must not outlive that context. For a bundle, the
/// context and the choice to verify are all that is used of `config`; resource
/// parsers attached to it are not called.
///
/// `stats` may be null. Otherwise it receives what the load measured, and it must
/// be freshly made: some members are added to and others are left alone. After a
/// failure it may be filled in only partly.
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

/// Loads the program as the other overload does, with a default parser
/// configuration for `context`, which means that the result is verified.
/// `context` must not be null, and the module must not outlive it.
inline mlir::OwningOpRef<mlir::ModuleOp> loadProgramModule(llvm::SourceMgr &sm, mlir::MLIRContext *context,
                                                           ProgramLoadStats *stats = nullptr) {
    return loadProgramModule(sm, mlir::ParserConfig(context), stats);
}

} // namespace eco

#endif // ECO_PROGRAM_MODULE_H
