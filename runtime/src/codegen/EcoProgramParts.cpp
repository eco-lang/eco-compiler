//===- EcoProgramParts.cpp - Lower a program part by part -----------------===//

#include "EcoProgramParts.h"

#include "EcoByteCodec.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "Passes.h"
#include "Passes/EcoSymbolGraph.h"
#include "Passes/EcoSymbolScan.h"
#include "Passes/EcoDeferredBodies.h"
#include "dialect/EcoDialect.h"
#include "dialect/EcoOps.h"

#include "mlir/AsmParser/AsmParser.h"
#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/Threading.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <set>
#include <atomic>
#include <chrono>

using namespace mlir;

namespace eco {

namespace {

constexpr llvm::StringLiteral kListChunks("eco.list_chunks");
constexpr llvm::StringLiteral kCafMemo("eco.caf_memo");
constexpr llvm::StringLiteral kCafPure("eco.caf_pure");

/// What a fragment defines, and what it names that it does not define.
struct PartSymbols {
    /// A function with a body.
    struct Defined {
        std::string type;   ///< As MLIR prints it.
        bool cafMemo = false;
    };
    llvm::StringMap<Defined> functions;
    llvm::StringSet<> others;          ///< The other symbols that it defines or declares.
    std::vector<std::string> outside;  ///< What it names and does not hold, sorted, each once.
    bool listChunks = false;           ///< Whether a function or the module carries `eco.list_chunks`.
    bool moduleListChunks = false;     ///< Whether the module does.
    std::string refusal;               ///< Why the fragment cannot be lowered alone, or empty.
};

/// The state of one fragment during `lowerProgramInParts`.
struct Part {
    OwningOpRef<ModuleOp> module;
    bool early = false;          ///< Whether `module` has been through step 2, and not only been parsed.
    PartKey digest{};            ///< Of the fragment's bytes and their number.
    PartSymbols symbols;
    UnwindExchange exchange;     ///< The facts from step 2.
    llvm::StringSet<> pureCafs;  ///< The constants defined here that `isPureCafBody` accepts after step 2.
    PartInterface interface;
    bool touched = false;        ///< Whether a function that it defines or names was chosen for the unwind rewrite.
    PartProducts products;
    symscan::ProgramScan scan;   ///< Of the symbols of `module` after step 4.
    std::string error;           ///< Why a step failed on it, or empty.
};

/// Returns the symbol name of `op`, or an empty string if it has none.
StringRef symbolName(Operation *op) {
    auto name = op->getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName());
    return name ? name.getValue() : StringRef();
}

/// Parses the fragment `entry` of `bytes`, without verifying it. Returns null, with a diagnostic, if it cannot be read.
OwningOpRef<ModuleOp> parsePart(StringRef bytes, const BundleEntry &entry, MLIRContext *context) {
    Block block;
    ParserConfig config(context, /*verifyAfterParse=*/false);
    llvm::MemoryBufferRef ref(bytes.substr(entry.offset, entry.length), entry.name);
    if (failed(readBytecodeFile(ref, &block, config)) || !llvm::hasSingleElement(block))
        return nullptr;
    auto module = dyn_cast<ModuleOp>(&block.front());
    if (!module)
        return nullptr;
    module->remove();
    return OwningOpRef<ModuleOp>(module);
}

/// Returns `type` as MLIR prints it.
std::string typeText(Type type) {
    std::string text;
    llvm::raw_string_ostream os(text);
    os << type;
    return text;
}

/// Returns what `module`, a fragment as it was parsed, defines and names.
PartSymbols collectSymbols(ModuleOp module) {
    PartSymbols s;
    s.listChunks = s.moduleListChunks = module->hasAttr(kListChunks);
    for (Operation &op : *module.getBody()) {
        // These depend on a table of all types in the program.
        if (isa<TypeTableOp>(op))
            s.refusal = "it has a type table";
        StringRef name = symbolName(&op);
        if (auto f = dyn_cast<func::FuncOp>(op)) {
            s.listChunks |= f->hasAttr(kListChunks);
            // All ones says that the program takes no flags.
            if (auto id = f->getAttrOfType<IntegerAttr>("eco.flags_type"); id && id.getValue().getZExtValue() != 0xFFFFFFFFu)
                s.refusal = "its flags type is a type id";
            if (!f.isExternal() && !f->hasAttr("is_kernel")) {
                s.functions[name] = {typeText(f.getFunctionType()), f->hasAttr(kCafMemo)};
                continue;
            }
        }
        if (name.empty())
            s.refusal = "it has a top-level op without a name";
        s.others.insert(name);
    }
    llvm::StringSet<> seen;
    module.walk([&](Operation *op) {
        symgraph::forEachSymbolRef(op, [&](SymbolRefAttr ref, bool) {
            StringRef name = ref.getRootReference().getValue();
            if (!s.functions.contains(name) && !s.others.contains(name) && seen.insert(name).second)
                s.outside.push_back(name.str());
        });
    });
    llvm::sort(s.outside);
    return s;
}

/// Declares the outside functions of `interface` in `module`, as its lowering expects them. Returns whether it could read
/// their types.
bool declareOutside(ModuleOp module, const PartInterface &interface) {
    OpBuilder b = OpBuilder::atBlockEnd(module.getBody());
    for (const PartInterface::Symbol &s : interface.symbols) {
        if (s.cls != PartInterface::Symbol::Function)
            continue;
        auto type = dyn_cast_or_null<FunctionType>(parseType(s.type, module.getContext()));
        if (!type)
            return false;
        auto f = func::FuncOp::create(b, module.getLoc(), s.name, type);
        f.setPrivate();
        if (s.cafMemo)
            f->setAttr(kCafMemo, b.getUnitAttr());
        if (s.cafPure)
            f->setAttr(kCafPure, b.getUnitAttr());
    }
    return true;
}

/// Runs the passes that `build` adds on `module`, without verifying in between. Returns whether they succeeded.
bool runPasses(ModuleOp module, llvm::function_ref<void(PassManager &)> build) {
    PassManager pm(module.getContext(), ModuleOp::getOperationName());
#ifndef ECO_LOWERING_VALIDATION
    pm.enableVerifier(false);
#endif
    build(pm);
    return succeeded(pm.run(module));
}

/// Calls `fn(i)` for each `i` below `n`, on the threads of `context`.
void forEachPart(MLIRContext &context, size_t n, llvm::function_ref<void(size_t)> fn) {
    parallelFor(&context, 0, n, [&](size_t i) { fn(i); });
}

/// Loads every dialect that the passes on a part depend on, which cannot be done once several threads run passes.
void loadPassDialects(MLIRContext &context, const EcoPipelineOptions &options) {
    PassManager pm(&context, ModuleOp::getOperationName());
    UnwindExchange unwind;
    PartProducts products;
    buildPartEarlyPipeline(pm, options, &unwind);
    buildPartLatePipeline(pm, &products);
    DialectRegistry registry;
    pm.getDependentDialects(registry);
    context.appendDialectRegistry(registry);
    context.loadAllAvailableDialects();
}

/// The version of the entries' formats and of what their keys cover. A change to either needs another one.
constexpr uint32_t kEntryVersion = 2;

/// Returns the digest of the bytes that `w` has been given.
PartKey digestOf(bytes::Writer &w) {
    const std::string s = w.take();
    return llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(s));
}

/// Returns the key of the entry `kind` of a fragment with the digest `fragment`, for a step that was told `context`.
PartKey entryKey(PartEntry kind, const PartKey &fragment, StringRef context) {
    bytes::Writer w;
    w.str("eco-program-part");
    w.u32(kEntryVersion);
    w.u8(static_cast<uint8_t>(kind));
    w.raw(StringRef(reinterpret_cast<const char *>(fragment.data()), fragment.size()));
    w.str(context);
    return digestOf(w);
}

/// Returns the strings of `set` in byte-wise order.
template <typename Map> std::vector<StringRef> sortedKeys(const Map &set) {
    std::vector<StringRef> keys;
    for (const auto &e : set)
        keys.push_back(e.getKey());
    llvm::sort(keys);
    return keys;
}

/// Appends the strings of `set` to `w`, sorted, for `readSet`.
void writeSet(bytes::Writer &w, const llvm::StringSet<> &set) {
    w.u32(static_cast<uint32_t>(set.size()));
    for (StringRef s : sortedKeys(set))
        w.str(s);
}

/// Reads what `writeSet` wrote into `set`.
void readSet(bytes::Reader &r, llvm::StringSet<> &set) {
    for (uint32_t n = r.count(4); n && r.ok(); --n)
        set.insert(r.str());
}

std::string encodeSymbols(const PartSymbols &s) {
    bytes::Writer w;
    w.u32(static_cast<uint32_t>(s.functions.size()));
    for (StringRef name : sortedKeys(s.functions)) {
        const PartSymbols::Defined &d = s.functions.find(name)->second;
        w.str(name);
        w.str(d.type);
        w.u8(d.cafMemo);
    }
    writeSet(w, s.others);
    w.u32(static_cast<uint32_t>(s.outside.size()));
    for (const std::string &name : s.outside)
        w.str(name);
    w.u8(s.listChunks);
    w.u8(s.moduleListChunks);
    w.str(s.refusal);
    return w.take();
}

/// Reads what `encodeSymbols` wrote into `s`, and returns whether that worked.
bool decodeSymbols(StringRef bytes, PartSymbols &s) {
    bytes::Reader r(bytes);
    for (uint32_t n = r.count(9); n && r.ok(); --n) {
        const std::string name = r.str();
        PartSymbols::Defined &d = s.functions[name];
        d.type = r.str();
        d.cafMemo = r.flag();
    }
    readSet(r, s.others);
    for (uint32_t n = r.count(4); n && r.ok(); --n)
        s.outside.push_back(r.str());
    s.listChunks = r.flag();
    s.moduleListChunks = r.flag();
    s.refusal = r.str();
    return r.atEnd();
}

/// Encodes what step 2 found out about `p`.
std::string encodeFacts(const Part &p) {
    bytes::Writer w;
    w.u32(static_cast<uint32_t>(p.exchange.candidates.size()));
    for (StringRef name : sortedKeys(p.exchange.candidates)) {
        w.str(name);
        w.u64(static_cast<uint64_t>(p.exchange.candidates.find(name)->second));
    }
    writeSet(w, p.exchange.barred);
    writeSet(w, p.exchange.called);
    writeSet(w, p.pureCafs);
    return w.take();
}

/// Reads what `encodeFacts` wrote into `p`, and returns whether that worked.
bool decodeFacts(StringRef bytes, Part &p) {
    bytes::Reader r(bytes);
    for (uint32_t n = r.count(12); n && r.ok(); --n) {
        const std::string name = r.str();
        p.exchange.candidates[name] = static_cast<int64_t>(r.u64());
    }
    readSet(r, p.exchange.barred);
    readSet(r, p.exchange.called);
    readSet(r, p.pureCafs);
    return r.atEnd();
}

/// Encodes the products and the lowered module of `p`. Returns an empty string if the module cannot be written.
std::string encodeLowered(const Part &p) {
    const PartProducts &x = p.products;
    bytes::Writer w;
    w.u32(static_cast<uint32_t>(x.descriptors.size()));
    for (const PartProducts::Descriptor &d : x.descriptors) {
        w.str(d.name);
        w.str(d.generic);
        w.str(d.target);
        w.u64(static_cast<uint64_t>(d.arity));
        w.u64(d.kinds);
        w.u8(d.resultKind);
    }
    w.u32(static_cast<uint32_t>(x.signatures.size()));
    for (const PartProducts::Signature &g : x.signatures) {
        w.u32(g.count);
        w.u64(g.kinds);
        w.u8(g.resultKind);
    }
    w.u32(static_cast<uint32_t>(x.leastCaptured.size()));
    for (StringRef name : sortedKeys(x.leastCaptured)) {
        w.str(name);
        w.u32(x.leastCaptured.find(name)->second);
    }
    w.u32(static_cast<uint32_t>(x.typeDescs.size()));
    for (const PartProducts::TypeDesc &d : x.typeDescs) {
        w.u64(d.key.first);
        w.u64(d.key.second);
        w.str(d.name);
    }
    w.u8(x.hasMain);
    w.u32(x.flagsType);
    w.str(x.flagsDesc);
    symscan::encodeScan(p.scan, w);
    std::string module;
    {
        llvm::raw_string_ostream os(module);
        BytecodeWriterConfig config("eco-program-part");
        if (failed(writeBytecodeToFile(*p.module, os, config)))
            return "";
    }
    // At a multiple of 8, as the bytecode reader wants it.
    std::string out = w.take();
    bytes::Writer head;
    head.u64(out.size());
    std::string all = head.take() + out;
    all.resize((all.size() + 7) / 8 * 8);
    return all + module;
}

/// Reads what `encodeLowered` wrote into `p`, leaving the bodies of the functions to `bodies`, and returns whether that worked. If not, `p.products` and `p.scan` must be reset.
bool decodeLowered(std::unique_ptr<llvm::MemoryBuffer> entry, MLIRContext *context, DeferredBodies &bodies, Part &p) {
    const StringRef bytes = entry->getBuffer();
    bytes::Reader head(bytes);
    const uint64_t size = head.u64();
    if (!head.ok() || size > bytes.size() - 8)
        return false;
    bytes::Reader r(bytes.substr(8, size));
    PartProducts &x = p.products;
    for (uint32_t n = r.count(29); n && r.ok(); --n) {
        PartProducts::Descriptor d;
        d.name = r.str();
        d.generic = r.str();
        d.target = r.str();
        d.arity = static_cast<int64_t>(r.u64());
        d.kinds = r.u64();
        d.resultKind = r.u8();
        x.descriptors.push_back(std::move(d));
    }
    for (uint32_t n = r.count(13); n && r.ok(); --n) {
        PartProducts::Signature g;
        g.count = r.u32();
        g.kinds = r.u64();
        g.resultKind = r.u8();
        x.signatures.push_back(g);
    }
    for (uint32_t n = r.count(8); n && r.ok(); --n) {
        const std::string target = r.str();
        x.leastCaptured[target] = r.u32();
    }
    for (uint32_t n = r.count(20); n && r.ok(); --n) {
        PartProducts::TypeDesc d;
        d.key.first = r.u64();
        d.key.second = r.u64();
        d.name = r.str();
        x.typeDescs.push_back(std::move(d));
    }
    x.hasMain = r.flag();
    x.flagsType = r.u32();
    x.flagsDesc = r.str();
    symscan::decodeScan(r, context, p.scan);
    if (!r.atEnd())
        return false;
    const uint64_t offset = (8 + size + 7) / 8 * 8;
    if (offset > bytes.size())
        return false;
    p.module = bodies.readModule(std::move(entry), offset, context);
    return static_cast<bool>(p.module);
}

} // namespace

std::string PartInterface::encode() const {
    bytes::Writer w;
    w.raw("ECOIFR");
    w.u8(listChunks);
    w.u32(static_cast<uint32_t>(symbols.size()));
    for (const Symbol &s : symbols) {
        w.str(s.name);
        w.u8(s.cls);
        w.str(s.type);
        w.u8(s.cafMemo);
        w.u8(s.cafPure);
        w.u64(static_cast<uint64_t>(s.unwindKind));
    }
    return w.take();
}

llvm::Expected<OwningOpRef<ModuleOp>> lowerProgramInParts(StringRef bytes, MLIRContext &context, PartStore *store,
                                                            PartsStats *stats,
                                                          std::shared_ptr<symscan::ProgramScan> scan) {
    PartsStats local;
    PartsStats &st = stats ? *stats : local;
    auto clock = std::chrono::steady_clock::now();
    auto lap = [&](double &into) {
        into += detail::secondsSince(clock);
        clock = std::chrono::steady_clock::now();
    };
    auto refuse = [](const Twine &why) { return llvm::createStringError(llvm::inconvertibleErrorCode(), why); };

    EcoPipelineOptions options = closedWorldPipelineOptions();
    const bool complete = !scan;
    options.scan = scan ? std::move(scan) : std::make_shared<symscan::ProgramScan>();
    if (options.typeDescsTable)
        return refuse("type descriptors are to be lowered to a table");
    if (!isProgramBundle(bytes))
        return refuse("the program is not a bundle");
    std::vector<BundleEntry> entries;
    if (std::string err = readBundleIndex(bytes, entries); !err.empty())
        return refuse(err);
    if (entries.empty())
        return refuse("the bundle has no fragments");
    const size_t n = entries.size();
    st.parts = static_cast<unsigned>(n);
    loadPassDialects(context, options);

    std::vector<Part> parts(n);
    // Returns the error of the first part that has one.
    auto firstError = [&]() -> llvm::Error {
        for (size_t i = 0; i < n; ++i)
            if (!parts[i].error.empty())
                return refuse("fragment " + entries[i].name + ": " + parts[i].error);
        return llvm::Error::success();
    };

    std::atomic<unsigned> symbolHits{0}, factHits{0}, loweredHits{0}, parsed{0};
    // Returns the entry `kind` of the store under `key`, or null.
    auto find = [&](PartEntry kind, const PartKey &key) {
        return store ? store->load(kind, key) : std::unique_ptr<llvm::MemoryBuffer>();
    };
    // Parses fragment `i` into `parts[i].module`. Returns false, with the error set, if it cannot be read.
    auto parse = [&](size_t i) {
        Part &p = parts[i];
        p.early = false;
        p.module = parsePart(bytes, entries[i], &context);
        ++parsed;
        if (!p.module)
            p.error = "it cannot be read";
        else
            // Until the late passes have run: a verification between passes then accepts the type descriptors of
            // other fragments. Step 1 refuses a name that no fragment defines, before any pass runs.
            (*p.module)->setAttr(kProgramFragmentAttrName, UnitAttr::get(&context));
        return static_cast<bool>(p.module);
    };

    // Step 1.
    forEachPart(context, n, [&](size_t i) {
        Part &p = parts[i];
        const StringRef fragment = bytes.substr(entries[i].offset, entries[i].length);
        const PartKey content = llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(fragment));
        bytes::Writer w;
        w.raw(StringRef(reinterpret_cast<const char *>(content.data()), content.size()));
        w.u64(fragment.size());
        p.digest = digestOf(w);
        const PartKey key = entryKey(PartEntry::Symbols, p.digest, "");
        if (auto entry = find(PartEntry::Symbols, key)) {
            if (decodeSymbols(entry->getBuffer(), p.symbols)) {
                ++symbolHits;
                p.error = p.symbols.refusal;
                return;
            }
            p.symbols = PartSymbols();
        }
        if (!parse(i))
            return;
        p.symbols = collectSymbols(*p.module);
        p.error = p.symbols.refusal;
        if (store)
            store->store(PartEntry::Symbols, key, encodeSymbols(p.symbols));
    });
    if (llvm::Error err = firstError())
        return std::move(err);
    bool listChunks = false;
    llvm::StringMap<PartSymbols::Defined> functions;
    llvm::StringSet<> others;
    for (Part &p : parts) {
        listChunks |= p.symbols.listChunks;
        for (auto &f : p.symbols.functions) {
            auto [it, inserted] = functions.try_emplace(f.getKey(), f.getValue());
            if (!inserted && (it->second.type != f.getValue().type || it->second.cafMemo != f.getValue().cafMemo))
                return refuse("two fragments define " + f.getKey() + " differently");
        }
        for (auto &o : p.symbols.others)
            others.insert(o.getKey());
    }
    for (size_t i = 0; i < n; ++i) {
        Part &p = parts[i];
        p.interface.listChunks = listChunks;
        for (const std::string &name : p.symbols.outside) {
            PartInterface::Symbol s;
            s.name = name;
            if (auto it = functions.find(name); it != functions.end()) {
                s.type = it->second.type;
                s.cafMemo = it->second.cafMemo;
            } else if (others.contains(name)) {
                s.cls = PartInterface::Symbol::Other;
            } else {
                return refuse("fragment " + entries[i].name + " names " + name + ", which nothing defines");
            }
            p.interface.symbols.push_back(std::move(s));
        }
    }
    lap(st.parse);

    // Step 2.
    forEachPart(context, n, [&](size_t i) {
        Part &p = parts[i];
        const PartKey key = entryKey(PartEntry::Facts, p.digest, p.interface.encode());
        if (auto entry = find(PartEntry::Facts, key)) {
            if (decodeFacts(entry->getBuffer(), p)) {
                ++factHits;
                return;
            }
            p.exchange = UnwindExchange();
            p.pureCafs.clear();
        }
        if (!p.module && !parse(i))
            return;
        if (!declareOutside(*p.module, p.interface)) {
            p.error = "the type of an outside function cannot be read";
            return;
        }
        p.exchange.listChunks = listChunks;
        if (!runPasses(*p.module, [&](PassManager &pm) { buildPartEarlyPipeline(pm, options, &p.exchange); })) {
            p.error = "the early passes failed";
            return;
        }
        for (auto f : p.module->getOps<func::FuncOp>())
            if (!f.isExternal() && f->hasAttr(kCafMemo) && isPureCafBody(f))
                p.pureCafs.insert(f.getSymName());
        p.early = true;
        if (store)
            store->store(PartEntry::Facts, key, encodeFacts(p));
    });
    if (llvm::Error err = firstError())
        return std::move(err);
    lap(st.early);

    // Step 3.
    llvm::StringMap<int64_t> candidates, chosen;
    llvm::StringSet<> barred, called, pureCafs;
    for (Part &p : parts) {
        for (auto &c : p.exchange.candidates)
            candidates[c.getKey()] = c.getValue();
        for (auto &s : p.exchange.barred)
            barred.insert(s.getKey());
        for (auto &s : p.exchange.called)
            called.insert(s.getKey());
        for (auto &s : p.pureCafs)
            pureCafs.insert(s.getKey());
    }
    for (auto &c : candidates)
        if (called.contains(c.getKey()) && !barred.contains(c.getKey()))
            chosen[c.getKey()] = c.getValue();
    for (Part &p : parts) {
        for (PartInterface::Symbol &s : p.interface.symbols) {
            if (s.cls != PartInterface::Symbol::Function)
                continue;
            s.cafPure = s.cafMemo && pureCafs.contains(s.name);
            if (auto it = chosen.find(s.name); it != chosen.end()) {
                s.unwindKind = it->second;
                p.touched = true;
            }
        }
        for (auto &c : p.exchange.candidates)
            if (auto it = chosen.find(c.getKey()); it != chosen.end()) {
                PartInterface::Symbol s;
                s.name = c.getKey().str();
                s.cls = PartInterface::Symbol::Own;
                s.unwindKind = it->second;
                p.interface.symbols.push_back(std::move(s));
                p.touched = true;
            }
        llvm::sort(p.interface.symbols, [](const auto &a, const auto &b) { return a.name < b.name; });
        st.interfaceBytes += p.interface.encode().size();
        st.rerun += p.touched;
    }
    lap(st.exchange);

    // Step 4.
    auto bodies = std::make_shared<DeferredBodies>();
    std::vector<PartKey> loweredKeys(n);
    forEachPart(context, n, [&](size_t i) {
        Part &p = parts[i];
        const PartKey key = loweredKeys[i] = entryKey(PartEntry::Lowered, p.digest, p.interface.encode());
        if (auto entry = find(PartEntry::Lowered, key)) {
            if (decodeLowered(std::move(entry), &context, *bodies, p)) {
                ++loweredHits;
                return;
            }
            p.module = nullptr;
            p.products = PartProducts();
            p.scan = {};
            p.early = false;
        }
        if (p.touched || !p.early) {
            // A module that step 1 parsed and step 2 did not need can be used.
            if ((!p.module || p.early) && !parse(i))
                return;
            if (!declareOutside(*p.module, p.interface)) {
                p.error = "the type of an outside function cannot be read";
                return;
            }
            UnwindExchange unwind;
            unwind.listChunks = listChunks;
            unwind.apply = true;
            for (const PartInterface::Symbol &s : p.interface.symbols)
                if (s.unwindKind >= 0)
                    unwind.chosen[s.name] = s.unwindKind;
            if (!runPasses(*p.module, [&](PassManager &pm) { buildPartEarlyPipeline(pm, options, &unwind); })) {
                p.error = "the early passes failed";
                return;
            }
        } else {
            llvm::StringSet<> pure;
            for (const PartInterface::Symbol &s : p.interface.symbols)
                if (s.cafPure)
                    pure.insert(s.name);
            for (auto f : p.module->getOps<func::FuncOp>())
                if (f.isExternal() && pure.contains(f.getSymName()))
                    f->setAttr(kCafPure, UnitAttr::get(&context));
        }
        if (listChunks)
            (*p.module)->setAttr(kListChunks, UnitAttr::get(&context));
        if (!runPasses(*p.module, [&](PassManager &pm) { buildPartLatePipeline(pm, &p.products); })) {
            p.error = "the late passes failed";
            return;
        }
        if (!p.symbols.moduleListChunks)
            (*p.module)->removeAttr(kListChunks);
        (*p.module)->removeAttr(kProgramFragmentAttrName);
        p.scan = symscan::scanProgram(*p.module, /*serial=*/true);
        if (store)
            if (std::string entry = encodeLowered(p); !entry.empty())
                store->store(PartEntry::Lowered, key, std::move(entry));
    });
    st.symbolHits = symbolHits;
    st.factHits = factHits;
    st.loweredHits = loweredHits;
    st.parsed = parsed;
    if (llvm::Error err = firstError())
        return std::move(err);
    lap(st.late);

    st.loweredKeys = llvm::BLAKE3::hash(
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(loweredKeys.data()), n * sizeof(PartKey)));

    // Step 5.
    bodies->index();
    {
        // Copies of a definition are compared below, so those must be complete.
        llvm::DenseMap<StringAttr, Operation *> first;
        std::vector<Operation *> copies;
        for (Part &p : parts)
            for (auto f : p.module->getOps<LLVM::LLVMFuncOp>()) {
                if (!p.scan.defines(f.getSymNameAttr()))
                    continue;
                auto [it, inserted] = first.try_emplace(f.getSymNameAttr(), f);
                if (inserted)
                    continue;
                if (it->second)
                    copies.push_back(it->second);
                it->second = nullptr;
                copies.push_back(f);
            }
        std::atomic<bool> unread{false};
        forEachPart(context, copies.size(), [&](size_t i) {
            if (!bodies->ensure(copies[i]))
                unread = true;
        });
        if (unread)
            return refuse("the body of a function cannot be read");
    }
    OwningOpRef<ModuleOp> program = ModuleOp::create((*parts[0].module).getLoc());
    (*program)->setAttrs((*parts[0].module)->getAttrDictionary());
    Block *into = program->getBody();
    llvm::StringMap<Operation *> bySymbol;
    std::vector<PartProducts> products;
    for (size_t i = 0; i < n; ++i) {
        for (Operation &op : llvm::make_early_inc_range(parts[i].module->getBody()->getOperations())) {
            StringRef name = symbolName(&op);
            // The declaration of another part's function gives way to the definition.
            if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op); f && !parts[i].scan.defines(f.getSymNameAttr()) && functions.contains(name)) {
                bodies->forget(f);
                continue;
            }
            if (!name.empty()) {
                auto [it, inserted] = bySymbol.try_emplace(name, &op);
                if (!inserted) {
                    if (!detail::sameTopLevelOp(it->second, &op))
                        return refuse("fragment " + entries[i].name + " has another " + name + " than an earlier one");
                    ++st.duplicates;
                    bodies->forget(&op);
                    continue;
                }
            }
            op.moveBefore(into, into->end());
        }
        products.push_back(std::move(parts[i].products));
    }
    // Of the scans of one name, that of the definition counts. Equal copies have equal scans.
    size_t scanned = 0;
    for (const Part &p : parts)
        scanned += p.scan.symbols.size();
    options.scan->symbols.reserve(scanned);
    options.scan->bodies = bodies;
    for (Part &p : parts)
        for (auto &s : p.scan.symbols) {
            auto [it, inserted] = options.scan->symbols.try_emplace(s.first, std::move(s.second));
            if (!inserted && s.second.defined && !it->second.defined)
                it->second = std::move(s.second);
        }
    lap(st.splice);

    // Step 6.
    if (failed(linkProgramParts(*program, products, *options.scan)))
        return refuse("the parts cannot be linked");
    lap(st.link);
    if (!runPasses(*program, [&](PassManager &pm) { buildProgramPipeline(pm, options); }))
        return refuse("the passes over the whole program failed");
    if (complete && !bodies->ensureAll())
        return refuse("the body of a function cannot be read");
    lap(st.program);
    return std::move(program);
}

std::string bundleOfOperations(ModuleOp module) {
    std::vector<std::string> parts;
    for (Operation &op : *module.getBody()) {
        auto isKernel = [](Operation *o) {
            if (auto l = dyn_cast_or_null<LLVM::LLVMFuncOp>(o))
                return l.isExternal();
            auto f = dyn_cast_or_null<func::FuncOp>(o);
            return f && (f.isExternal() || f->hasAttr("is_kernel"));
        };
        OwningOpRef<ModuleOp> part = ModuleOp::create(module.getLoc());
        (*part)->setAttrs(module->getAttrDictionary());
        std::set<std::string> kernels;
        op.walk([&](Operation *o) {
            symgraph::forEachSymbolRef(o, [&](SymbolRefAttr ref, bool) {
                if (isKernel(module.lookupSymbol(ref.getRootReference())))
                    kernels.insert(ref.getRootReference().str());
            });
        });
        for (const std::string &k : kernels)
            part->getBody()->push_back(module.lookupSymbol(k)->clone());
        if (!isKernel(&op))
            part->getBody()->push_back(op.clone());
        else if (kernels.empty())
            part->getBody()->push_back(op.clone());
        std::string bytes;
        llvm::raw_string_ostream os(bytes);
        (void)writeBytecodeToFile(*part, os);
        parts.push_back(std::move(bytes));
    }
    std::string head("ECOB");
    auto put = [&](uint64_t v, int width) {
        for (int i = 0; i < width; ++i)
            head.push_back(char(v >> (8 * i)));
    };
    auto pad = [](std::string &s) { s.resize((s.size() + 7) / 8 * 8); };
    size_t indexSize = 12;
    for (size_t i = 0; i < parts.size(); ++i)
        indexSize += 12 + std::to_string(i).size() + 16 + 16;
    size_t offset = (indexSize + 7) / 8 * 8;
    put(1, 4);
    put(parts.size(), 4);
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string name = std::to_string(i);
        put(0, 4);
        put(0, 4);
        put(name.size(), 4);
        head += name;
        put(offset, 8);
        put(parts[i].size(), 8);
        head.append(16, '\0');
        offset += (parts[i].size() + 7) / 8 * 8;
    }
    pad(head);
    for (std::string &part : parts) {
        pad(part);
        head += part;
    }
    return head;
}

} // namespace eco
