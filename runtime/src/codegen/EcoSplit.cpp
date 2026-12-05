//===- EcoSplit.cpp - Partition in MLIR, translate and lower in parallel --===//
//
// The split has to agree with the partition-worker mode of `runEcoBackend`
// about one case. An exported `$cap` that nothing takes the address of is
// called only by direct calls whose types match. Every partition holding a
// copy of it sees the same body after the same expansions, so the `$cap`
// prepass marks it for inlining in all of them or in none. Such a function is
// therefore exported *late*: its owner exports it only if it survives the
// prepass. If it was deleted, every importer must have inlined its copies too,
// and `lowerMlirSplit` checks that after the workers join.
//
//===----------------------------------------------------------------------===//
#include "EcoSplit.h"
#include "EcoArtifactCache.h"
#include "EcoUnitPlan.h"
#include "LoweringStats.h"

#include "Passes/EcoCapHoistCore.h"
#include "Passes/EcoSymbolGraph.h"
#include "Passes/EcoParallel.h"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"

#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace mlir;

namespace eco {

namespace {

// Returns whether environment variable `n` is exactly `0`.
bool envZero(const char *n) {
    const char *e = ::getenv(n);
    return e && e[0] == '0' && e[1] == '\0';
}
// Returns whether environment variable `n` is set, not empty and not `0`.
bool envOn(const char *n) {
    const char *e = ::getenv(n);
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

// Returns the `$cap` prepass's instruction threshold, from
// `ECO_CAP_INLINE_MAX_INSTS` or 64 by default. At 0 no import copies are made.
// It repeats `runCapInlinePrepass`'s reading of the variable; the two must
// change together.
unsigned capInlineMaxInsts() {
    if (const char *e = ::getenv("ECO_CAP_INLINE_MAX_INSTS"))
        return (unsigned)strtoul(e, nullptr, 10);
    return 64;
}

// Appends the passthrough entry `key`=`value` to `op`.
void addPassthroughValue(Operation *op, StringRef key, StringRef value) {
    Builder b(op->getContext());
    SmallVector<Attribute> pt;
    if (auto a = op->getAttrOfType<ArrayAttr>("passthrough"))
        pt.append(a.begin(), a.end());
    pt.push_back(b.getArrayAttr({b.getStringAttr(key), b.getStringAttr(value)}));
    op->setAttr("passthrough", b.getArrayAttr(pt));
}

// Returns whether `op` carries the passthrough `gc-leaf-function`.
bool isGcLeafOp(Operation *op) {
    if (auto pt = op->getAttrOfType<ArrayAttr>("passthrough"))
        for (Attribute a : pt)
            if (auto s = dyn_cast<StringAttr>(a);
                s && s.getValue() == "gc-leaf-function")
                return true;
    return false;
}

// Returns the `eco-cap-*` entries of `op`'s `passthrough` attribute as one
// string, sorted, so that two ops' facts can be compared for equality.
std::string capFacts(Operation *op) {
    std::vector<std::string> facts;
    if (auto pt = op->getAttrOfType<ArrayAttr>("passthrough"))
        for (Attribute a : pt) {
            if (auto s = dyn_cast<StringAttr>(a)) {
                if (s.getValue().starts_with("eco-cap-"))
                    facts.push_back(s.getValue().str());
            } else if (auto kv = dyn_cast<ArrayAttr>(a)) {
                if (kv.size() == 2)
                    if (auto k = dyn_cast<StringAttr>(kv[0]))
                        if (k.getValue().starts_with("eco-cap-"))
                            if (auto v = dyn_cast<StringAttr>(kv[1]))
                                facts.push_back(k.getValue().str() + "=" +
                                                v.getValue().str());
            }
        }
    std::sort(facts.begin(), facts.end());
    std::string out;
    for (auto &f : facts)
        out += f + ";";
    return out;
}

// Removes every valueless entry `key` from `op`'s `passthrough` attribute.
void dropPassthrough(Operation *op, StringRef key) {
    auto pt = op->getAttrOfType<ArrayAttr>("passthrough");
    if (!pt)
        return;
    SmallVector<Attribute> keep;
    for (Attribute a : pt)
        if (!(isa<StringAttr>(a) && cast<StringAttr>(a).getValue() == key))
            keep.push_back(a);
    op->setAttr("passthrough", ArrayAttr::get(op->getContext(), keep));
}

// Zero-allocation raw_ostream that feeds written bytes straight into SHA256.
class SHA256OStream : public llvm::raw_ostream {
    llvm::SHA256 &hasher_;
    uint64_t pos_ = 0;
    void write_impl(const char *ptr, size_t size) override {
        hasher_.update(llvm::ArrayRef<uint8_t>(
            reinterpret_cast<const uint8_t *>(ptr), size));
        pos_ += size;
    }
    uint64_t current_pos() const override { return pos_; }
public:
    explicit SHA256OStream(llvm::SHA256 &h) : hasher_(h) { SetUnbuffered(); }
};

// Returns whether the object cache is active for a job with `options`: not
// when `options.cache.enabled` is false, when `ECO_OBJ_CACHE` is `0` (an
// off switch kept for scripts that predate the typed option; it can only
// disable), or when a diagnostic or census switch needs the backend passes
// to run. Diagnostics force misses; they never change a key.
bool objCacheActiveImpl(const EcoBackendOptions &options) {
    if (!options.cache.enabled || envZero("ECO_OBJ_CACHE"))
        return false;
    static const char *const kBypassEnv[] = {
        "ECO_CALL_CENSUS",      "ECO_PAP_HISTO",         "ECO_GCFREE_PLAN_STATS",
        "ECO_OPT_PASS_TIMES",   "ECO_CAP_INLINE_DEBUG",  "ECO_MLIR_SPLIT_OWNERS",
        "ECO_REACH_VALIDATE",   "ECO_CAPHOIST_VALIDATE", "ECO_SYMREF_VALIDATE",
        "ECO_GCFREE_LEAF_DUMP", "ECO_GCFREE_ALL_DUMP",   "ECO_ALLOC_HOIST_DUMP",
        "ECO_DUMP_LOWERED_MLIR",
    };
    for (const char *k : kBypassEnv)
        if (envOn(k))
            return false;
    return true;
}

// Returns the store root for `options`: `options.cache.directory`, else
// `ECO_OBJ_CACHE_DIR`, else `~/.cache/eco/obj`, else a directory under the
// system temporary directory. Storage location only; never part of a key.
std::string objCacheDirImpl(const EcoBackendOptions &options) {
    if (!options.cache.directory.empty())
        return options.cache.directory;
    if (const char *e = ::getenv("ECO_OBJ_CACHE_DIR"); e && *e)
        return std::string(e);
    if (const char *h = ::getenv("HOME"); h && *h) {
        llvm::SmallString<256> p(h);
        llvm::sys::path::append(p, ".cache", "eco", "obj");
        return std::string(p);
    }
    llvm::SmallString<256> tmp;
    llvm::sys::path::system_temp_directory(/*erasedOnReboot=*/true, tmp);
    llvm::sys::path::append(tmp, "eco-obj-cache");
    return std::string(tmp);
}

// Returns this process's handle on the object store for `options`, or null
// when the cache is off or its directory cannot be created. One handle per
// store root, opened on first use with that use's size budget; its lease
// directory goes when the process exits normally, and otherwise at the next
// eviction pass after the process is gone.
artifact::Store *processStore(const EcoBackendOptions &options) {
    if (!objCacheActiveImpl(options))
        return nullptr;
    static std::mutex mu;
    static std::map<std::string, std::unique_ptr<artifact::Store>> stores;
    std::string root = objCacheDirImpl(options);
    std::lock_guard<std::mutex> g(mu);
    auto it = stores.find(root);
    if (it == stores.end()) {
        artifact::StoreOptions o;
        o.root = root;
        o.maxBytes = options.cache.maxBytes;
        it = stores.emplace(root, artifact::Store::open(std::move(o))).first;
    }
    return it->second.get();
}

// Feeds the semantic (non-storage) backend options into a key: the split
// policy decides partition contents, import copies and inline thresholds.
template <typename Feed>
void feedSemanticOptions(Feed &&feed, const EcoBackendOptions &o) {
    feed("split-min-functions=" + std::to_string(o.splitMinFunctions));
    feed(std::string("split-lpt=") + (o.splitLpt ? "1" : "0"));
    feed(std::string("split-keep-leaf-cap-copies=") +
         (o.splitKeepLeafCapCopies ? "1" : "0"));
    feed("split-import-leaf-max-ops=" + std::to_string(o.splitImportLeafMaxOps));
    feed("split-solo-inline-threshold=" +
         std::to_string(o.splitSoloInlineThreshold));
}

// The first list of a unit object's payload, naming its format.
constexpr const char *kUnitMetaTag = "eco-unit-meta-1";
// The first list of an object stored whole (not split), with no side reports.
constexpr const char *kWholeObjectTag = "eco-whole-object-1";

// Encodes the side reports of partition `pi`, made for unit `unitId`, as an
// object payload.
std::string encodeUnitMeta(StringRef unitId, const PartitionWorkerInfo &pi) {
    return artifact::encodeStringLists(
        {{kUnitMetaTag, unitId.str()}, pi.deletedLate, pi.markedSurvivors,
         pi.gcReport.stampedDefs, pi.gcReport.allDefs, pi.gcReport.leafDecls});
}

// Decodes `encodeUnitMeta`'s output into `pi`'s side reports. Returns false,
// leaving `pi` unchanged, unless `payload` is a well-formed encoding for
// `unitId`.
bool decodeUnitMeta(StringRef payload, StringRef unitId,
                    PartitionWorkerInfo &pi) {
    auto lists = artifact::decodeStringLists(payload, 6);
    if (!lists || (*lists)[0].size() != 2 || (*lists)[0][0] != kUnitMetaTag ||
        (*lists)[0][1] != unitId)
        return false;
    pi.deletedLate = std::move((*lists)[1]);
    pi.markedSurvivors = std::move((*lists)[2]);
    pi.gcReport.stampedDefs = std::move((*lists)[3]);
    pi.gcReport.allDefs = std::move((*lists)[4]);
    pi.gcReport.leafDecls = std::move((*lists)[5]);
    return true;
}

// Appends `line` to the file `ECO_REPORT_OBJ_CACHE` names, if set. The report
// is diagnostic only; nothing reads it back.
void reportObjCache(const std::string &text) {
    const char *p = ::getenv("ECO_REPORT_OBJ_CACHE");
    if (!p || !*p)
        return;
    static std::mutex mu;
    std::lock_guard<std::mutex> g(mu);
    std::ofstream os(p, std::ios::app);
    os << text;
}

// The cross-partition checks every set of partition objects must pass,
// whether lowered now or reused: B4 (no importer kept a marked copy of a body
// its owner deleted) and the (X) gc-leaf join. `info` holds each partition's
// side reports.
llvm::Error checkPartitionReports(std::vector<PartitionWorkerInfo> &info) {
    llvm::StringSet<> deleted;
    for (auto &pi : info)
        for (auto &d : pi.deletedLate)
            deleted.insert(d);
    for (auto &pi : info)
        for (auto &sv : pi.markedSurvivors)
            if (deleted.contains(sv))
                return llvm::createStringError(
                    std::errc::invalid_argument,
                    "EcoSplit B4: partition %u kept a marked copy of '%s', "
                    "whose owner deleted the body",
                    pi.index, sv.c_str());
    std::vector<GcLeafPartitionReport> reports;
    reports.reserve(info.size());
    for (auto &pi : info)
        reports.push_back(pi.gcReport);
    return joinPartitionGcLeafReports(reports);
}

const std::string &backendProducerFingerprintImpl() {
    static const std::string fp = [] {
        llvm::SHA256 h;
        auto feed = [&](StringRef s) {
            h.update(s);
            h.update(StringRef("\0", 1));
        };
        feed("eco-obj-v3");
        static int anchor = 0;
        std::string exe = llvm::sys::fs::getMainExecutable(
            "eco", reinterpret_cast<void *>(&anchor));
        feed(exe);
        llvm::sys::fs::file_status st;
        if (!exe.empty() && !llvm::sys::fs::status(exe, st)) {
            feed(std::to_string(st.getSize()));
            auto mt = st.getLastModificationTime().time_since_epoch().count();
            feed(std::to_string(mt));
        }
        feed(llvm::sys::getDefaultTargetTriple());
        feed(kEcoTargetCPU);
        feed(kEcoTargetFeatures);
#if defined(__APPLE__) && defined(ECO_MACOS_MIN)
        feed(ECO_MACOS_MIN);
#endif
#ifdef ECO_LOWERING_VALIDATION
        feed("val=1");
#else
        feed("val=0");
#endif
        static const char *const kCodegenEnv[] = {
            "ECO_GCFREE_LEAF",
            "ECO_ALLOC_HOIST",
            "ECO_FP_LEAF",
            "ECO_INLINE_BUMP_STATE",
            "ECO_TLS_ROOT_STACK",
            "ECO_SAT_FAST",
            "ECO_VALUE_EQ_INLINE",
            "ECO_CAP_INLINE_MAX_INSTS",
            "ECO_CAP_INLINE_GCFREE_ONLY",
            "ECO_CAP_INLINE_LIST",
            "ECO_SPIKE_THUNK_FOLD",
            "ECO_MLIR_CSE",
            "ECO_MLIR_FOLD",
            "ECO_REACH_MLIR",
            "ECO_CMPCASE",
            "ECO_UNCONS_FUSION",
            "ECO_LIST_MAP_EXPAND",
            "ECO_HASH_INLINE",
            "ECO_ORDER_FROM_SIGN",
            "ECO_STRLIT_CACHE",
            "ECO_VALUE_EQ_STRCASE",
        };
        for (const char *k : kCodegenEnv) {
            const char *v = ::getenv(k);
            feed(k);
            feed(v ? v : "");
        }
        return llvm::toHex(h.final(), /*LowerCase=*/true);
    }();
    return fp;
}

// The identity metadata of contract-stable-ids.txt revision 1, on each
// generated definition.
constexpr const char *kAttrUnitId = "eco.unit_id";
constexpr const char *kAttrSymbolId = "eco.symbol_id";
constexpr const char *kAttrOwner = "eco.owner";
constexpr const char *kAttrIdentityVersion = "eco.identity_version";
constexpr const char *kIdentityVersion = "1";

// Returns the store key of partition `mod`'s object: a SHA-256 over the
// store layout, the producer fingerprint, every job setting a partition
// worker's output depends on, the LLVM module name `moduleName` (it reaches
// the object's `STT_FILE` symbol), the partition's export lists, and the
// module's bytecode, which carries every fact copied onto its declarations
// and import copies. Every variable-length field is length-prefixed, so
// distinct inputs never feed the same bytes. Returns nothing if the module
// cannot be serialized.
std::optional<artifact::Key>
computePartitionKey(ModuleOp mod, StringRef moduleName,
                    const EcoBackendJob &base, const PartitionWorkerInfo &pi) {
    llvm::SHA256 hasher;
    auto feed = [&](StringRef s) {
        std::string len = std::to_string(s.size());
        hasher.update(len);
        hasher.update(StringRef(":", 1));
        hasher.update(s);
    };
    feed("eco-unit-key-v1");
    feed(artifact::kLayoutDir);
    feed(backendProducerFingerprintImpl());
    feed(std::to_string(static_cast<unsigned>(base.optLevel)));
    feed(std::to_string(static_cast<unsigned>(base.parallelOpt)));
    feed(base.capClosedWorld ? "1" : "0");
    feed(base.needsFramePointerAttr ? "1" : "0");
    feed(base.rs4gcAfterOpt ? "1" : "0");
    feedSemanticOptions(feed, base.options);
    feed(moduleName);
    feed(std::to_string(pi.exports.size()));
    for (const auto &e : pi.exports)
        feed(e);
    feed(std::to_string(pi.exportsLate.size()));
    for (const auto &e : pi.exportsLate)
        feed(e);
    feed("bytecode");
    SHA256OStream shaOs(hasher);
    mlir::BytecodeWriterConfig cfg("eco-unit-v1");
    if (failed(mlir::writeBytecodeToFile(mod, shaOs, cfg)))
        return std::nullopt;
    return artifact::Key::parse(
        llvm::toHex(hasher.final(), /*LowerCase=*/true));
}

// The clock the split's timings use.
using Clock = std::chrono::steady_clock;
// Returns the seconds elapsed since `t`.
double secs(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

/**
 * The partitions of a module, with what each must export; each vector has
 * one entry per partition.
 */
struct SplitPlan {
    // Which unit policy made the partitions (`EcoUnitPlan.h`), or `lpt`.
    std::string policy;
    // Each partition's unit id and LLVM module name.
    std::vector<std::string> unitIds, moduleNames;
    // Each partition's function operation count, for scheduling.
    std::vector<uint64_t> ops;
    std::vector<OwningOpRef<ModuleOp>> mods;
    // Owned functions another partition declares or copies, other than those
    // in `exportsLate`.
    std::vector<std::vector<std::string>> exports;
    // Owned functions to export only if they survive the owner's prepass.
    std::vector<std::vector<std::string>> exportsLate;
};

// Partitions `src` into its units (`EcoUnitPlan.h`), or with `lpt` into
// `lptCount` partitions by longest-processing-time scheduling, as
// `EcoSplit.h`'s file comment describes, making `$cap` import copies only
// when `imports` is set, and leaf import copies of at most `leafMaxOps` ops
// only when it is above 0. When `soloThreshold` is above 0, every definition
// of a solo callee in the partitions, owned or copied, gets
// `function-inline-threshold` set to it. `lptCount` must be at least 1.
// `src` is not changed. Returns an error if a definition's identity
// metadata is inconsistent or a declaration or copy fails the fact check.
// With `ECO_MLIR_SPLIT_STATS` set to a value other than empty or `0`, prints
// a summary of the split to stderr.
llvm::Expected<SplitPlan> buildPartitions(ModuleOp src, unsigned lptCount,
                                          bool imports, unsigned leafMaxOps,
                                          unsigned soloThreshold, bool lpt) {
    auto T0 = Clock::now();
    MLIRContext *ctx = src.getContext();
    symgraph::Graph g = symgraph::build(src, /*keepUnusedAddressOf=*/true);
    const size_t n = g.nodes.size();

    // Op counts of the defined functions (the LPT cost).
    std::vector<uint32_t> defFns;
    for (uint32_t i = 0; i < n; ++i)
        if (g.nodes[i].isFunc && g.nodes[i].isDef)
            defFns.push_back(i);
    std::vector<uint64_t> cost(n, 0);
    eco::forEachChunk(ctx, defFns.size(), [&](size_t lo, size_t hi) {
        for (size_t k = lo; k < hi; ++k) {
            uint32_t i = defFns[k];
            uint64_t c = 1;
            g.nodes[i].op->walk([&](Operation *) { ++c; });
            cost[i] = c;
        }
    });

    // Ownership: each defined symbol's unit, or with `lpt` its LPT
    // partition. Neither depends on the object cache, so cache on and off
    // give identical binaries; units do not depend on the worker count.
    std::vector<int> owner(n, -1);
    SplitPlan plan;
    unsigned N = 0;
    int linkPart = 0;
    if (!lpt) {
        units::PlanInput in;
        in.symbols.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            units::SymbolFacts &f = in.symbols[i];
            Operation *op = g.nodes[i].op;
            f.name = g.nodes[i].name.getValue().str();
            f.isDef = g.nodes[i].isDef;
            f.isFunc = g.nodes[i].isFunc;
            f.cost = cost[i];
            if (!f.isDef)
                continue;
            auto attr = [&](StringRef k) -> std::optional<StringRef> {
                if (auto a = op->getAttrOfType<StringAttr>(k))
                    return a.getValue();
                return std::nullopt;
            };
            auto unitId = attr(kAttrUnitId);
            auto version = attr(kAttrIdentityVersion);
            if (!unitId && !version)
                continue;
            // Identity metadata is all or nothing per definition, and must
            // name this very symbol (contract-stable-ids.txt revision 1).
            if (!unitId || !version || *version != kIdentityVersion ||
                unitId->empty())
                return llvm::createStringError(
                    std::errc::invalid_argument,
                    "EcoSplit: '%s' carries incomplete or unknown identity "
                    "metadata (%s=%s, %s=%s)",
                    f.name.c_str(), kAttrUnitId,
                    unitId ? unitId->str().c_str() : "<none>",
                    kAttrIdentityVersion,
                    version ? version->str().c_str() : "<none>");
            if (auto sid = attr(kAttrSymbolId); sid && *sid != f.name)
                return llvm::createStringError(
                    std::errc::invalid_argument,
                    "EcoSplit: '%s' carries %s '%s'", f.name.c_str(),
                    kAttrSymbolId, sid->str().c_str());
            f.unitId = unitId->str();
            if (auto o = attr(kAttrOwner))
                f.ownerKey = o->str();
        }
        in.outBegin = g.outBegin;
        in.outTarget = g.outTarget;
        in.extraRoots = g.extraRoots;
        for (Operation &op : *src.getBody())
            if (!op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName()) &&
                !isa<LLVM::ModuleFlagsOp>(op))
                in.hasNonSymbolOps = true;
        units::UnitPlan up = units::planUnits(in);
        N = static_cast<unsigned>(up.unitIds.size());
        if (N == 0) {
            // Nothing defined at all: one empty link unit keeps the shape.
            up.unitIds.push_back(units::kLinkUnitId);
            up.linkUnit = 0;
            N = 1;
        }
        owner = std::move(up.unitOf);
        linkPart = up.linkUnit;
        plan.policy = up.policy;
        plan.unitIds = std::move(up.unitIds);
    } else {
        N = lptCount;
        std::vector<uint32_t> order = defFns;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (cost[a] != cost[b])
                return cost[a] > cost[b];
            return g.nodes[a].name.getValue() < g.nodes[b].name.getValue();
        });
        using Load = std::pair<uint64_t, unsigned>;
        std::priority_queue<Load, std::vector<Load>, std::greater<Load>> heap;
        for (unsigned p = 0; p < N; ++p)
            heap.push({0, p});
        for (uint32_t f : order) {
            Load l = heap.top();
            heap.pop();
            owner[f] = (int)l.second;
            heap.push({l.first + cost[f], l.second});
        }
        // Globals: the owner of their first already-placed referrer in
        // module order, else 0.
        for (uint32_t i = 0; i < n; ++i) {
            if (owner[i] < 0)
                continue;
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if (g.nodes[t].isGlobal && g.nodes[t].isDef && owner[t] < 0)
                    owner[t] = owner[i];
            }
        }
        for (uint32_t i = 0; i < n; ++i)
            if (g.nodes[i].isDef && owner[i] < 0)
                owner[i] = 0;
        plan.policy = "lpt";
        for (unsigned p = 0; p < N; ++p)
            plan.unitIds.push_back("eco.lpt:" + std::to_string(p) + "/" +
                                   std::to_string(N));
    }
    // With no link unit, non-symbol operations and their references have no
    // home; the planner guarantees one whenever such operations exist.
    const bool hasLink = linkPart >= 0;
    for (const auto &id : plan.unitIds)
        plan.moduleNames.push_back(units::unitModuleName(id));
    plan.ops.assign(N, 0);
    for (uint32_t i : defFns)
        plan.ops[owner[i]] += cost[i];

    auto isCap = [&](uint32_t i) {
        return g.nodes[i].isFunc && g.nodes[i].isDef &&
               g.nodes[i].name.getValue().ends_with("$cap");
    };

    // Solo callees (plan 08 §2d): GC-free functions other than `main` with
    // exactly one direct call site in the module, no address taken and no
    // reference from a non-symbol operation. In the whole module LLVM inlines
    // such a callee at almost any size, because it is local and the call is
    // its last use; in a partition it is often exported, which loses that
    // bonus, so its definitions get an explicit inline threshold instead.
    std::vector<char> solo(n, 0);
    if (soloThreshold > 0) {
        std::vector<int> caller(n, -1);
        std::vector<char> bad(n, 0);
        for (uint32_t t : g.extraRoots)
            bad[t] = 1;
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if (symgraph::takesAddress(g.outKind[e]) || t == i ||
                    caller[t] >= 0 || !g.nodes[i].isFunc ||
                    !g.nodes[i].isDef)
                    bad[t] = 1;
                else
                    caller[t] = (int)i;
            }
        std::vector<uint32_t> cand;
        for (uint32_t t = 0; t < n; ++t)
            if (!bad[t] && caller[t] >= 0 && g.nodes[t].isFunc &&
                g.nodes[t].isDef && isGcLeafOp(g.nodes[t].op) &&
                g.nodes[t].name.getValue() != "main")
                cand.push_back(t);
        // One call site, not just one calling function.
        eco::forEachChunk(ctx, cand.size(), [&](size_t lo, size_t hi) {
            for (size_t k = lo; k < hi; ++k) {
                uint32_t t = cand[k];
                unsigned sites = 0;
                g.nodes[caller[t]].op->walk([&](LLVM::CallOp c) {
                    if (auto cal = c.getCalleeAttr())
                        if (cal.getAttr() == g.nodes[t].name)
                            ++sites;
                });
                solo[t] = sites == 1;
            }
        });
    }

    // Per-partition membership: 1 = owned, 2 = import copy, 3 = declaration.
    std::vector<std::vector<uint8_t>> role(N, std::vector<uint8_t>(n, 0));
    for (uint32_t i = 0; i < n; ++i)
        if (owner[i] >= 0)
            role[owner[i]][i] = 1;

    // Small GC-free functions, the leaf import candidates (plan 08 P). A leaf
    // `$cap` is a `$cap` import, never a leaf one.
    auto isSmallLeaf = [&](uint32_t i) {
        return leafMaxOps > 0 && g.nodes[i].isFunc && g.nodes[i].isDef &&
               !isCap(i) && cost[i] <= leafMaxOps &&
               isGcLeafOp(g.nodes[i].op);
    };

    // Imports: the closure over direct-call edges into `$cap` bodies owned
    // elsewhere (AlwaysInliner inlines recursively), only when the prepass
    // will run, and into small leaf functions (the -O2 inliner is recursive
    // too) when `leafMaxOps` is above 0.
    std::vector<uint64_t> importCount(N, 0), leafImportCount(N, 0);
    if (imports || leafMaxOps > 0) {
        parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
            std::vector<uint32_t> work;
            auto visit = [&](uint32_t src) {
                for (uint32_t e = g.outBegin[src]; e < g.outBegin[src + 1];
                     ++e) {
                    uint32_t t = g.outTarget[e];
                    if ((g.outKind[e] & symgraph::Call) && role[p][t] == 0 &&
                        ((imports && isCap(t)) || isSmallLeaf(t))) {
                        role[p][t] = 2;
                        work.push_back(t);
                    }
                }
            };
            for (uint32_t i = 0; i < n; ++i)
                if (role[p][i] == 1)
                    visit(i);
            while (!work.empty()) {
                uint32_t t = work.back();
                work.pop_back();
                ++(isCap(t) ? importCount : leafImportCount)[p];
                visit(t);
            }
        });
    }

    // Declarations: everything an owned definition or an import copy names
    // that the partition does not hold. Non-symbol top-level ops go to 0.
    parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
        for (uint32_t i = 0; i < n; ++i) {
            if (role[p][i] != 1 && role[p][i] != 2)
                continue;
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if (role[p][t] == 0)
                    role[p][t] = 3;
            }
        }
        if (hasLink && (int)p == linkPart)
            for (uint32_t t : g.extraRoots)
                if (role[p][t] == 0)
                    role[p][t] = 3;
    });

    // Exports: owned functions some other partition declares or imports
    // (an un-inlined import copy is dropped back to a declaration).
    std::vector<std::vector<char>> exported(N);
    for (unsigned p = 0; p < N; ++p)
        exported[p].assign(n, 0);
    for (unsigned p = 0; p < N; ++p)
        for (uint32_t i = 0; i < n; ++i)
            if ((role[p][i] == 2 || role[p][i] == 3) && owner[i] >= 0 &&
                g.nodes[i].isFunc)
                exported[owner[i]][i] = 1;

    // A `$cap` with no address-taking in-edge is exported late (file comment).
    std::vector<char> addressTaken(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e)
            if (symgraph::takesAddress(g.outKind[e]))
                addressTaken[g.outTarget[e]] = 1;
    for (uint32_t t : g.extraTakes)
        addressTaken[t] = 1;

    // The one whole-module expansion gate: a reference to
    // `eco_enable_list_chunks` from any symbol becomes the `eco-list-chunks`
    // module flag in every partition.
    bool listChunks = false;
    {
        int ce = g.lookup(StringAttr::get(ctx, "eco_enable_list_chunks"));
        if (ce >= 0)
            for (uint32_t e = 0; e < g.outTarget.size() && !listChunks; ++e)
                if (g.outTarget[e] == (uint32_t)ce)
                    listChunks = true;
    }

    std::vector<Operation *> nonSymbol;
    for (Operation &op : *src.getBody())
        if (!op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName()))
            nonSymbol.push_back(&op);

    // Test hook: drop `eco-cap-covered` from the declarations / copies
    // of one symbol, or of every symbol with `*`, so that tests can see the
    // fact check fail.
    const char *faultCovered = ::getenv("ECO_SPLIT_FAULT_DROP_COVERED");
    auto faultHits = [&](StringRef name) {
        return faultCovered &&
               (StringRef(faultCovered) == "*" || name == faultCovered);
    };

    plan.mods.resize(N);
    plan.exports.resize(N);
    plan.exportsLate.resize(N);
    std::vector<std::string> s6(N);
    parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
        OpBuilder b(ctx);
        ModuleOp m = ModuleOp::create(src.getLoc());
        for (NamedAttribute na : src->getAttrs())
            if (na.getName() != SymbolTable::getSymbolAttrName())
                m->setAttr(na.getName(), na.getValue());
        b.setInsertionPointToEnd(m.getBody());
        for (uint32_t i = 0; i < n; ++i) {
            Operation *op = g.nodes[i].op;
            switch (role[p][i]) {
            case 1: {
                Operation *c = b.clone(*op);
                if (solo[i])
                    addPassthroughValue(c, "function-inline-threshold",
                                        std::to_string(soloThreshold));
                break;
            }
            case 2: {
                Operation *c = b.clone(*op);
                if (solo[i])
                    addPassthroughValue(c, "function-inline-threshold",
                                        std::to_string(soloThreshold));
                cast<LLVM::LLVMFuncOp>(c).setLinkage(
                    LLVM::Linkage::AvailableExternally);
                if (faultHits(g.nodes[i].name.getValue()))
                    dropPassthrough(c, caphoist::kAttrCovered);
                if (capFacts(c) != capFacts(op) && s6[p].empty())
                    s6[p] = g.nodes[i].name.getValue().str();
                break;
            }
            case 3: {
                Operation *d = op->cloneWithoutRegions();
                if (auto f = dyn_cast<LLVM::LLVMFuncOp>(d)) {
                    f.setLinkage(LLVM::Linkage::External);
                    f.setVisibility_(LLVM::Visibility::Default);
                    if (faultHits(g.nodes[i].name.getValue()))
                        dropPassthrough(d, caphoist::kAttrCovered);
                    if (capFacts(d) != capFacts(op) && s6[p].empty())
                        s6[p] = g.nodes[i].name.getValue().str();
                } else if (auto gv = dyn_cast<LLVM::GlobalOp>(d)) {
                    gv.removeValueAttr();
                    gv.setLinkage(LLVM::Linkage::External);
                    gv.setVisibility_(LLVM::Visibility::Default);
                }
                m.getBody()->push_back(d);
                break;
            }
            default:
                break;
            }
        }
        bool sawFlags = false;
        for (Operation *op : nonSymbol) {
            if (auto mf = dyn_cast<LLVM::ModuleFlagsOp>(op)) {
                auto c = cast<LLVM::ModuleFlagsOp>(b.clone(*mf));
                if (listChunks && !sawFlags) {
                    SmallVector<Attribute> flags(c.getFlags().begin(),
                                                 c.getFlags().end());
                    flags.push_back(LLVM::ModuleFlagAttr::get(
                        ctx, LLVM::ModFlagBehavior::Warning,
                        StringAttr::get(ctx, "eco-list-chunks"),
                        StringAttr::get(ctx, "1")));
                    c.setFlagsAttr(ArrayAttr::get(ctx, flags));
                }
                sawFlags = true;
            } else if (hasLink && (int)p == linkPart) {
                b.clone(*op);
            }
        }
        if (listChunks && !sawFlags)
            LLVM::ModuleFlagsOp::create(b,
                src.getLoc(),
                ArrayAttr::get(ctx, {LLVM::ModuleFlagAttr::get(
                                        ctx, LLVM::ModFlagBehavior::Warning,
                                        StringAttr::get(ctx, "eco-list-chunks"),
                                        StringAttr::get(ctx, "1"))}));
        plan.mods[p] = OwningOpRef<ModuleOp>(m);
        for (uint32_t i = 0; i < n; ++i)
            if (exported[p][i]) {
                if (isCap(i) && !addressTaken[i])
                    plan.exportsLate[p].push_back(
                        g.nodes[i].name.getValue().str());
                else
                    plan.exports[p].push_back(g.nodes[i].name.getValue().str());
            }
    });

    // The fact check is an error in every build type, not an assertion.
    for (unsigned p = 0; p < N; ++p)
        if (!s6[p].empty())
            return llvm::createStringError(
                std::errc::invalid_argument,
                "EcoSplit: partition %u's declaration or copy of '%s' does "
                "not carry its owner's eco-cap facts (01 S6)",
                p, s6[p].c_str());

    // Plan 08 S0/S1 census: with `ECO_MLIR_SPLIT_OWNERS` set to a path, writes
    // one line per defined function: name, owner, op count, `leaf` when it
    // carries `gc-leaf-function` (else `gc`), and the partitions holding an
    // import copy of it.
    if (const char *path = ::getenv("ECO_MLIR_SPLIT_OWNERS"); path && *path) {
        std::ofstream os(path);
        for (uint32_t i : defFns) {
            bool leaf = isGcLeafOp(g.nodes[i].op);
            os << g.nodes[i].name.getValue().str() << ' '
               << plan.unitIds[owner[i]] << ' '
               << cost[i] << ' ' << (leaf ? "leaf" : "gc") << ' ';
            bool any = false;
            for (unsigned p = 0; p < N; ++p)
                if (role[p][i] == 2) {
                    os << (any ? "," : "") << p;
                    any = true;
                }
            os << (any ? "\n" : "-\n");
        }
    }

    if (envOn("ECO_MLIR_SPLIT_STATS")) {
        uint64_t imin = UINT64_MAX, imax = 0, isum = 0, decls = 0, exps = 0,
                 lsum = 0, lmax0 = 0;
        for (unsigned p = 0; p < N; ++p) {
            imin = std::min(imin, importCount[p]);
            imax = std::max(imax, importCount[p]);
            isum += importCount[p];
            lsum += leafImportCount[p];
            lmax0 = std::max(lmax0, leafImportCount[p]);
            exps += plan.exports[p].size();
            for (uint32_t i = 0; i < n; ++i)
                decls += role[p][i] == 3;
        }
        std::vector<uint64_t> load(N, 0);
        for (uint32_t i : defFns)
            load[owner[i]] += cost[i];
        uint64_t lmin = *std::min_element(load.begin(), load.end());
        uint64_t lmax = *std::max_element(load.begin(), load.end());
        llvm::errs() << "[mlir-split] policy=" << plan.policy << " units=" << N
                     << " defined=" << defFns.size()
                     << " imports(min/avg/max)=" << imin << "/" << isum / N
                     << "/" << imax << " leafImports(avg/max)=" << lsum / N
                     << "/" << lmax0 << " solo="
                     << std::count(solo.begin(), solo.end(), 1)
                     << " exports=" << exps
                     << " decls=" << decls << " ops(min/max)=" << lmin << "/"
                     << lmax << " chunks=" << listChunks
                     << " build=" << secs(T0) << "s\n";
    }
    return std::move(plan);
}

} // namespace

unsigned mlirSplitPartitionCount(ModuleOp module, const EcoBackendJob &job) {
    if (envZero("ECO_MLIR_SPLIT"))
        return 1;
    if (job.kind != BackendKind::EmitObjectFile || job.rs4gcAfterOpt ||
        (job.optLevel != llvm::CodeGenOptLevel::None &&
         job.parallelOpt != ParallelOpt::Cgu &&
         job.parallelOpt != ParallelOpt::Dev) ||
        !module.getContext()->isMultithreadingEnabled())
        return 1;
    unsigned defined = 0;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        defined += !f.isExternal();
    return choosePartitionCountForCount(defined, job.splitCodegen,
                                        job.splitEligible,
                                        job.options.splitMinFunctions);
}

llvm::Error lowerMlirSplit(ModuleOp module, const EcoBackendJob &base,
                           unsigned workers, EcoBackendResult *result) {
    MLIRContext *ctx = module.getContext();
    // Registered once, before any worker translates concurrently.
    registerBuiltinDialectTranslation(*ctx);
    registerLLVMDialectTranslation(*ctx);

    const bool imports =
        base.optLevel != llvm::CodeGenOptLevel::None && capInlineMaxInsts() != 0;
    const bool useCgu = base.optLevel != llvm::CodeGenOptLevel::None &&
                        base.parallelOpt == ParallelOpt::Cgu;

    SplitPlan plan;
    {
        std::unique_ptr<LoweringStats::Scope> s;
        if (base.stats)
            s = std::make_unique<LoweringStats::Scope>(
                *base.stats, "  EcoSplit build (parallel clone)");
        auto planOr = buildPartitions(
            module, workers, imports,
            useCgu ? base.options.splitImportLeafMaxOps : 0,
            useCgu ? base.options.splitSoloInlineThreshold : 0,
            base.options.splitLpt);
        if (!planOr)
            return planOr.takeError();
        plan = std::move(*planOr);
    }
    const unsigned N = static_cast<unsigned>(plan.mods.size());

    // The source module is no longer needed: destroy its body off the
    // critical path. The partitions are independent clones; attributes and
    // types live in the shared context.
    std::thread teardown([module]() mutable {
        for (Operation &op : llvm::make_early_inc_range(*module.getBody())) {
            op.dropAllReferences();
            op.erase();
        }
    });

    artifact::Store *store = base.preRS4GCDumpPath.empty() &&
                                     base.postRS4GCDumpPath.empty()
                                 ? processStore(base.options)
                                 : nullptr;
    std::atomic<unsigned> cacheHits{0}, cacheRejected{0};

    // Per-partition output paths. With the store, a hit is this process's
    // verified private link to the cached object and a miss is a scratch
    // file in the store's lease directory, published once lowered; both are
    // owned temporaries the caller removes after linking. Without it,
    // partition 0 goes to `base.objectFilePath` and the rest to temporaries.
    std::vector<std::string> paths(N);
    std::vector<std::string> ownedTemp(N);
    std::vector<PartitionWorkerInfo> info(N);
    std::vector<std::string> errs(N);
    std::vector<std::string> reportLines(N);
    std::atomic<unsigned> failures{0};
    for (unsigned i = 0; i < N; ++i) {
        info[i].index = i;
        info[i].exports = std::move(plan.exports[i]);
        info[i].exportsLate = std::move(plan.exportsLate[i]);
    }
    // Lowers unit `i` into `paths[i]`, or reuses its cached object.
    auto lowerUnit = [&](unsigned i) {
        const std::string &moduleName = plan.moduleNames[i];
        std::optional<artifact::Key> key;
        const char *outcome = "uncached";
        auto T0 = Clock::now();
        if (store) {
            key = computePartitionKey(*plan.mods[i], moduleName, base,
                                      info[i]);
            if (key) {
                auto r = store->lookupObject(*key);
                if (auto *hit = std::get_if<artifact::ObjectHit>(&r)) {
                    if (decodeUnitMeta(hit->payload, moduleName, info[i])) {
                        paths[i] = hit->path;
                        ownedTemp[i] = hit->path;
                        plan.mods[i] = nullptr;
                        ++cacheHits;
                        reportLines[i] = plan.unitIds[i] + "\thit\t" +
                                         key->hex() + "\t" +
                                         std::to_string(plan.ops[i]) + "\t" +
                                         std::to_string(secs(T0)) + "\n";
                        return;
                    }
                    // A verified entry this build cannot read was made
                    // by another payload format; lower and replace it.
                    llvm::sys::fs::remove(hit->path);
                    outcome = "miss-payload";
                } else {
                    const auto &m = std::get<artifact::Miss>(r);
                    if (m.reason == artifact::MissReason::Rejected)
                        ++cacheRejected;
                    outcome = m.reason == artifact::MissReason::Absent
                                  ? "miss"
                                  : artifact::missReasonName(m.reason);
                }
            }
        }
        if (i == 0 && !store) {
            paths[i] = base.objectFilePath;
        } else {
            std::optional<std::string> scratch;
            if (store && key)
                scratch = store->createScratchFile(moduleName);
            if (scratch) {
                paths[i] = *scratch;
            } else {
                llvm::SmallString<256> p;
                if (auto ec = llvm::sys::fs::createTemporaryFile(
                        "eco-part", "o", p)) {
                    errs[i] =
                        "Could not create temp object file: " + ec.message();
                    ++failures;
                    return;
                }
                paths[i] = p.str().str();
            }
            ownedTemp[i] = paths[i];
        }
        llvm::LLVMContext lctx;
        std::unique_ptr<llvm::Module> lm;
        {
            std::unique_ptr<LoweringStats::Scope> s;
            if (base.stats)
                s = std::make_unique<LoweringStats::Scope>(
                    *base.stats, "  partition translate (sum over workers)");
#ifdef ECO_LOWERING_VALIDATION
            constexpr bool kDisableLLVMVerify = false;
#else
            constexpr bool kDisableLLVMVerify = true;
#endif
            lm = translateModuleToLLVMIR(*plan.mods[i], lctx, moduleName,
                                         kDisableLLVMVerify);
            plan.mods[i] = nullptr; // free this partition's MLIR now
        }
        if (!lm) {
            errs[i] = "translation failed for partition " +
                      std::to_string(i);
            ++failures;
            return;
        }
        // The C entry wrapper owns `main`.
        if (llvm::Function *mf = lm->getFunction("main"))
            mf->setName("eco_main");
        if (hasReachabilityStamp(*lm))
            if (auto err = finishReachability(*lm, {}, /*partition=*/true)) {
                errs[i] = llvm::toString(std::move(err));
                ++failures;
                return;
            }
        auto tm = createEcoTargetMachine(*lm,
                                         static_cast<unsigned>(base.optLevel));
        if (!tm) {
            errs[i] = "createEcoTargetMachine failed for partition " +
                      std::to_string(i);
            ++failures;
            return;
        }
        EcoBackendJob job = base;
        job.tm = tm.get();
        job.objectFilePath = paths[i];
        job.splitEligible = true; // keeps the parallel tier
        job.splitCodegen = 1;     // ... but never split again
        job.partition = &info[i];
        EcoBackendResult r;
        if (auto err = runEcoBackend(*lm, job, &r)) {
            errs[i] = "partition " + std::to_string(i) + ": " +
                      llvm::toString(std::move(err));
            ++failures;
            return;
        }
        // Published as soon as it is lowered (doc 11 §4.2): the key
        // covers everything the object depends on, so it is valid even
        // if another partition or the link fails.
        if (store && key)
            store->publishObject(*key, paths[i],
                                 encodeUnitMeta(moduleName, info[i]));
        reportLines[i] = plan.unitIds[i] + "\t" + outcome + "\t" +
                         (key ? key->hex() : std::string("-")) + "\t" +
                         std::to_string(plan.ops[i]) + "\t" +
                         std::to_string(secs(T0)) + "\n";
    };
    // A bounded pool: units are many, workers are `workers`. Each worker
    // takes the next unit, largest first, so the biggest units do not
    // straggle at the end. Which worker lowers a unit never affects its
    // bytes.
    std::vector<unsigned> order(N);
    for (unsigned i = 0; i < N; ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) {
        return plan.ops[a] > plan.ops[b];
    });
    std::atomic<unsigned> next{0};
    const unsigned poolSize = std::max(1u, std::min(workers, N));
    std::vector<std::thread> threads;
    threads.reserve(poolSize);
    for (unsigned w = 0; w < poolSize; ++w)
        threads.emplace_back([&] {
            for (unsigned k; (k = next.fetch_add(1)) < N;) {
                setPartitionIndex((int)order[k]);
                lowerUnit(order[k]);
            }
            setPartitionIndex(-1);
        });
    {
        std::unique_ptr<LoweringStats::Scope> s;
        if (base.stats)
            s = std::make_unique<LoweringStats::Scope>(
                *base.stats, "  parallel lower drain (post-split wait)");
        for (auto &t : threads)
            t.join();
    }
    teardown.join();
    std::vector<std::string> owned;
    for (auto &f : ownedTemp)
        if (!f.empty())
            owned.push_back(std::move(f));
    {
        std::string rep;
        for (auto &l : reportLines)
            rep += l;
        reportObjCache(rep);
    }
    if (store) {
        if (envOn("ECO_MLIR_SPLIT_STATS"))
            llvm::errs() << "[obj-cache] hits=" << cacheHits.load() << "/" << N
                         << " rejected=" << cacheRejected.load()
                         << " dir=" << store->options().root << "\n";
    }

    auto removeOwned = [&] {
        for (auto &f : owned)
            llvm::sys::fs::remove(f);
    };
    if (failures.load()) {
        removeOwned();
        for (auto &e : errs)
            if (!e.empty())
                return llvm::createStringError(std::errc::io_error, "%s",
                                               e.c_str());
    }
    // B4 and the gc-leaf join run over every partition's reports, reused or
    // fresh, so a hit is checked exactly as a cold build would be.
    if (auto err = checkPartitionReports(info)) {
        removeOwned();
        return err;
    }
    if (::getenv("ECO_REPORT_OBJ_CACHE")) {
        // What the checks ran over, so a test can see that reused side
        // reports equal freshly computed ones.
        std::string all;
        for (unsigned i = 0; i < N; ++i)
            all += plan.unitIds[i] + "\n" + encodeUnitMeta(plan.moduleNames[i], info[i]);
        reportObjCache("checks\t" + std::to_string(N) + "\t" +
                       std::to_string(cacheHits.load()) + "\t" +
                       artifact::Key::sha256Of(all).hex() + "\t" + plan.policy +
                       "\n");
    }
    if (store)
        store->prune();
    if (result) {
        result->objectFiles = std::move(paths);
        result->ownedTempFiles = std::move(owned);
    }
    return llvm::Error::success();
}

bool objCacheActive(const EcoBackendOptions &options) {
    return objCacheActiveImpl(options);
}

std::string objCacheDir(const EcoBackendOptions &options) {
    return objCacheDirImpl(options);
}

const std::string &backendProducerFingerprint() {
    return backendProducerFingerprintImpl();
}

std::string computeBackendManifestHash(llvm::StringRef inputBytes,
                                       bool objOnly, unsigned optLevel,
                                       unsigned splitCodegen,
                                       unsigned parallelOpt,
                                       bool capClosedWorld,
                                       const EcoBackendOptions &options) {
    llvm::SHA256 h;
    auto feed = [&](StringRef s) {
        h.update(s);
        h.update(StringRef("\0", 1));
    };
    feed("eco-manifest-v2");
    feed(artifact::kLayoutDir);
    feed(backendProducerFingerprintImpl());
    feed(objOnly ? "obj" : "exe");
    feed(std::to_string(optLevel));
    feed(std::to_string(splitCodegen));
    feed(std::to_string(parallelOpt));
    feed(capClosedWorld ? "1" : "0");
    feedSemanticOptions(feed, options);
    h.update(inputBytes);
    return llvm::toHex(h.final(), /*LowerCase=*/true);
}

namespace {
// A manifest's payload: whether its objects are partitions with side reports
// (which a hit re-checks) or one whole-module object.
constexpr const char *kManifestSplit = "split";
constexpr const char *kManifestWhole = "whole";
} // namespace

bool lookupBackendManifest(llvm::StringRef manifestHash,
                           std::vector<std::string> &objectFiles,
                           const EcoBackendOptions &options) {
    artifact::Store *store = processStore(options);
    auto key = artifact::Key::parse(manifestHash);
    if (!store || !key)
        return false;
    auto r = store->lookupManifest(*key);
    if (auto *m = std::get_if<artifact::Miss>(&r)) {
        reportObjCache(std::string("manifest\t") +
                       artifact::missReasonName(m->reason) + "\t" +
                       key->hex() + "\n");
        return false;
    }
    auto &hit = std::get<artifact::ManifestHit>(r);
    auto reject = [&](StringRef why) {
        for (auto &o : hit.objects)
            llvm::sys::fs::remove(o.path);
        store->purgeManifest(*key);
        reportObjCache("manifest\trejected\t" + key->hex() + "\t" + why.str() +
                       "\n");
        return false;
    };
    if (hit.payload == kManifestSplit) {
        // Re-run the cross-partition checks over the stored side reports,
        // as the build that published the manifest did.
        std::vector<PartitionWorkerInfo> info(hit.objects.size());
        for (size_t i = 0; i < hit.objects.size(); ++i) {
            info[i].index = static_cast<unsigned>(i);
            auto lists = artifact::decodeStringLists(hit.objects[i].payload, 6);
            if (!lists || (*lists)[0].size() != 2 ||
                (*lists)[0][0] != kUnitMetaTag ||
                !decodeUnitMeta(hit.objects[i].payload, (*lists)[0][1], info[i]))
                return reject("object payload is not a unit report");
        }
        if (auto err = checkPartitionReports(info))
            return reject(llvm::toString(std::move(err)));
    } else if (hit.payload != kManifestWhole) {
        return reject("unknown manifest payload");
    }
    objectFiles.clear();
    for (auto &o : hit.objects)
        objectFiles.push_back(std::move(o.path));
    reportObjCache("manifest\thit\t" + key->hex() + "\n");
    if (envOn("ECO_MLIR_SPLIT_STATS"))
        llvm::errs() << "[manifest-cache] HIT objects=" << objectFiles.size()
                     << "\n";
    return true;
}

void storeBackendManifest(llvm::StringRef manifestHash,
                          const std::vector<std::string> &objectFiles,
                          const EcoBackendOptions &options) {
    artifact::Store *store = processStore(options);
    auto key = artifact::Key::parse(manifestHash);
    if (!store || !key || objectFiles.empty())
        return;
    std::vector<artifact::Key> keys;
    keys.reserve(objectFiles.size());
    size_t known = 0;
    for (const auto &path : objectFiles) {
        if (auto k = store->keyOfPath(path)) {
            keys.push_back(*k);
            ++known;
            continue;
        }
        // An object the store did not make (the whole-module path, possibly
        // split by `llvm::SplitModule`): store it under the hash of its
        // content.
        auto buf = llvm::MemoryBuffer::getFile(path, /*IsText=*/false,
                                               /*RequiresNullTerminator=*/false);
        if (!buf)
            return;
        auto k = artifact::Key::sha256Of("eco-whole-object-v1\n" +
                                         (*buf)->getBuffer().str());
        if (!store->publishObject(
                k, path, artifact::encodeStringLists({{kWholeObjectTag}})))
            return;
        keys.push_back(k);
    }
    // A manifest mixes no kinds: every object is a partition or none is.
    if (known != 0 && known != keys.size())
        return;
    store->publishManifest(*key, keys,
                           known != 0 ? kManifestSplit : kManifestWhole);
    store->prune();
}

void purgeBackendManifest(llvm::StringRef manifestHash,
                          const EcoBackendOptions &options) {
    artifact::Store *store = processStore(options);
    auto key = artifact::Key::parse(manifestHash);
    if (store && key)
        store->purgeManifest(*key);
}

} // namespace eco
