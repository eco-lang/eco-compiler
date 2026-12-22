//===- eco_jit_link_bench.cpp - JITLink against RuntimeDyld, per unit -----===//
//
// eco-jit-link-bench: lowers a program's objects as the lazy engine does and
// links them one by one under one linker, printing time, memory and stack per
// link (plans/eco-run-jit-11-jitlink.md, step 0). A measuring tool; not
// shipped.
//
//   eco-jit-link-bench emit -O<0..3> [--unit-max-ops=<n>] [--split-data=<n>]
//                           [--function-sections=0|1] [--threads=<n>] <in.mlir> <out-dir>
//   eco-jit-link-bench link --linker=rtdyld|jitlink [--memory=packed|pages] [--via=bench|ecojit]
//                           [--stack-kib=<n>] [--one-lookup] [--tag=<text>]
//                           [--per-object=<file>] <dir>
//
// `emit` writes `<out-dir>/NNNNNN-<kind>.o` (kind data, init, main, pinned or
// unit) in the lazy engine's link order, `functions.txt` (the program's
// functions in stub order) and `manifest.tsv`. `link` writes the stub block
// into a fresh code slab, defines its symbols and the JIT symbol table, then
// links every object in that order on a thread of its own: `rtdyld` through
// the shipped `EcoJIT::linkObject`, `jitlink` through the tool's own engine
// built from EcoJITLink.h (the packed or the page-granular slab layout), or,
// with --via=ecojit, through the shipped `EcoJIT` on JITLink. All add each
// object's stack map section to a private stack map, as the engine does.
//
//===----------------------------------------------------------------------===//

#include "CodeSlab.h"
#include "EcoJIT.h"
#include "EcoJITLink.h"
#include "EcoJitResolver.h"
#include "EcoLazyEngine.h"
#include "EcoProgramLoader.h"
#include "EcoStubBlock.h"
#include "JitSymbolTable.h"
#include "RuntimeSymbols.h"

#include "allocator/StackMap.hpp"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"

#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#ifndef ECO_LLVM_ASSERTIONS
#define ECO_LLVM_ASSERTIONS "unknown"
#endif

using namespace llvm;
using namespace llvm::orc;

namespace {

[[noreturn]] void die(const std::string &text) {
    std::fprintf(stderr, "eco-jit-link-bench: %s\n", text.c_str());
    std::exit(1);
}

struct ManifestRow {
    std::string file, kind;
    unsigned members = 0;
    uint64_t ops = 0;
    unsigned defined = 0, undefined = 0;
    uint64_t stackMapBytes = 0;
    std::vector<std::string> anchors;
};

std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

// Counts of an object file: defined non-local symbols, undefined symbols, the
// stack map section's size, and the defined global names.
struct ObjectFacts {
    unsigned defined = 0, undefined = 0;
    uint64_t stackMapBytes = 0;
    std::vector<std::string> globals;
};

ObjectFacts objectFacts(MemoryBufferRef buffer) {
    ObjectFacts f;
    auto obj = object::ObjectFile::createObjectFile(buffer);
    if (!obj)
        die("not an object file: " + toString(obj.takeError()));
    for (const object::SymbolRef &sym : (*obj)->symbols()) {
        Expected<uint32_t> flags = sym.getFlags();
        Expected<StringRef> name = sym.getName();
        if (!flags || !name) {
            if (!flags) consumeError(flags.takeError());
            if (!name) consumeError(name.takeError());
            continue;
        }
        if (name->empty())
            continue;
        if (*flags & object::SymbolRef::SF_Undefined) {
            ++f.undefined;
        } else if (*flags & object::SymbolRef::SF_Global) {
            ++f.defined;
            f.globals.push_back(name->str());
        }
    }
    for (const object::SectionRef &sec : (*obj)->sections()) {
        Expected<StringRef> name = sec.getName();
        if (!name) {
            consumeError(name.takeError());
            continue;
        }
        if (*name == ".llvm_stackmaps" || *name == "__llvm_stackmaps")
            f.stackMapBytes += sec.getSize();
    }
    return f;
}

//===----------------------------------------------------------------------===//
// emit
//===----------------------------------------------------------------------===//

int emit(int argc, char **argv) {
    unsigned level = 2, threads = 8, splitData = 0;
    bool functionSections = true;
    std::string in, out;
    for (int i = 0; i < argc; ++i) {
        StringRef a(argv[i]);
        if (a.size() == 3 && a.starts_with("-O") && a[2] >= '0' && a[2] <= '3')
            level = (unsigned)(a[2] - '0');
        else if (a.consume_front("--unit-max-ops="))
            ::setenv("ECO_JIT_UNIT_MAX_OPS", a.str().c_str(), 1);
        else if (a.consume_front("--split-data=")) {
            if (a.getAsInteger(10, splitData))
                die("--split-data takes a number of globals per data object");
        } else if (a == "--function-sections=0" || a == "--function-sections=1")
            functionSections = a.back() == '1';
        else if (a.consume_front("--threads=")) {
            if (a.getAsInteger(10, threads) || threads == 0)
                die("--threads takes a positive number");
        } else if (a.starts_with("-"))
            die("emit: unknown option " + a.str());
        else if (in.empty())
            in = a.str();
        else if (out.empty())
            out = a.str();
        else
            die("emit: one input and one output directory");
    }
    if (in.empty() || out.empty())
        die("emit needs <in.mlir> <out-dir>");
    if (std::error_code ec = sys::fs::create_directories(out))
        die("cannot create " + out + ": " + ec.message());

    auto file = MemoryBuffer::getFile(in);
    if (!file)
        die("cannot read " + in + ": " + file.getError().message());
    eco::jit::LoadOptions lo;
    lo.optLevel = level;
    auto prepared = eco::jit::prepareLoweringModule(std::move(*file), lo);
    if (!prepared)
        die(toString(prepared.takeError()));
    const eco::UnitPlan planCopy = prepared->plan;
    prepared->lowering.functionSections = functionSections;
    prepared->lowering.dataSliceGlobals = 0;   // --split-data slices here, for every linker
    // The call form for every linker: the engines below link without the
    // host's TLS offsets (CGEN_104 is measured by eco-run, not here).
    prepared->lowering.jitInlineTls = false;

    // An engine that never starts: it only builds and lowers unit modules.
    eco::EcoJITOptions jo;
    jo.codeSlabBytes = 64ull << 20;
    jo.linker = eco::jit::JITLinkerKind::RuntimeDyld;
    auto jit = eco::EcoJIT::create(jo);
    if (!jit)
        die(toString(jit.takeError()));
    eco::jit::LazyEngineOptions eo;
    eo.threads = 1;
    eo.eager = true;
    auto engine = eco::jit::LazyEngine::create(std::move(prepared->context),
                                               std::move(prepared->module),
                                               std::move(prepared->plan), prepared->lowering,
                                               std::move(*jit), std::move(eo));
    if (!engine)
        die(toString(engine.takeError()));
    eco::jit::LazyEngine &e = **engine;
    const eco::UnitPlan &plan = planCopy;
    const uint32_t units = (uint32_t)plan.units.size();

    // The lazy engine's link order: data, init, main, pinned, then the rest.
    // With --split-data the data unit is several objects (`part` >= 0).
    struct Item {
        uint32_t first;
        std::string second;
        int part = -1;
    };
    std::vector<Item> order;
    std::vector<char> placed(units, 0);
    if (splitData == 0) {
        order.push_back({e.dataUnitId(), "data"});
    } else {
        auto whole = e.buildDataUnitModule();
        if (!whole)
            die(toString(whole.takeError()));
        unsigned defined = 0;
        for (auto g : (*whole)->getOps<mlir::LLVM::GlobalOp>())
            defined += g.getValue() || !g.getInitializerRegion().empty();
        whole->release()->erase();
        for (unsigned p = 0, n = eco::dataSliceCount(defined, splitData); p < n; ++p)
            order.push_back({e.dataUnitId(), "data", (int)p});
    }
    for (auto [root, kind] : {std::pair<const char *, const char *>{"__eco_init_globals", "init"},
                              {"eco_main", "main"}}) {
        auto it = plan.index.byName.find(root);
        if (it == plan.index.byName.end())
            continue;
        uint32_t u = plan.index.functions[it->second].unit;
        if (!placed[u]) {
            placed[u] = 1;
            order.push_back({u, kind, -1});
        }
    }
    for (uint32_t u = 0; u < units; ++u)
        if (!placed[u] && plan.units[u].pinned) {
            placed[u] = 1;
            order.push_back({u, "pinned", -1});
        }
    for (uint32_t u = 0; u < units; ++u)
        if (!placed[u])
            order.push_back({u, "unit", -1});

    std::vector<std::unique_ptr<eco::jit::HeldUnit>> held(order.size());
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::string firstError;
    std::mutex errorMutex;
    auto work = [&] {
        for (size_t k; (k = next.fetch_add(1)) < order.size() && !failed.load();) {
            llvm::Expected<eco::jit::HeldUnit> h = [&]() -> llvm::Expected<eco::jit::HeldUnit> {
                if (order[k].part < 0)
                    return e.produceHeld(order[k].first, nullptr);
                auto m = e.buildDataUnitModule(splitData, (unsigned)order[k].part);
                if (!m)
                    return m.takeError();
                auto lowered = eco::lowerUnitModule(**m, e.request(e.dataUnitId()));
                m->release()->erase();
                if (!lowered)
                    return lowered.takeError();
                eco::jit::HeldUnit held;
                held.lowered = std::move(*lowered);
                return std::move(held);
            }();
            if (!h) {
                std::lock_guard<std::mutex> lock(errorMutex);
                if (!failed.exchange(true))
                    firstError = "unit " + std::to_string(order[k].first) + ": " +
                                 toString(h.takeError());
                else
                    consumeError(h.takeError());
                return;
            }
            held[k] = std::make_unique<eco::jit::HeldUnit>(std::move(*h));
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back(work);
    for (std::thread &t : pool)
        t.join();
    if (failed)
        die(firstError);

    std::ofstream manifest(out + "/manifest.tsv");
    manifest << "file\tkind\tmembers\tops\tdefined\tundefined\tstackmap_bytes\tanchors\n";
    for (size_t k = 0; k < order.size(); ++k) {
        char name[32];
        std::snprintf(name, sizeof name, "%06zu-%s.o", k, order[k].second.c_str());
        const eco::LoweredUnit &lu = held[k]->lowered;
        std::ofstream o(out + "/" + name, std::ios::binary);
        o.write(lu.object->getBufferStart(), (std::streamsize)lu.object->getBufferSize());
        if (!o)
            die(std::string("cannot write ") + name);
        ObjectFacts f = objectFacts(lu.object->getMemBufferRef());
        const bool isData = order[k].first == e.dataUnitId();
        const unsigned members = isData ? 0 : (unsigned)plan.units[order[k].first].members.size();
        const uint64_t ops = isData ? 0 : plan.units[order[k].first].ops;
        std::string anchors;
        for (const std::string &b : lu.bodies)
            anchors += (anchors.empty() ? "" : ",") + b;
        manifest << name << '\t' << order[k].second << '\t' << members << '\t' << ops << '\t'
                 << f.defined << '\t' << f.undefined << '\t' << f.stackMapBytes << '\t'
                 << (anchors.empty() ? "-" : anchors) << '\n';
    }
    std::ofstream functions(out + "/functions.txt");
    for (const eco::IndexedFunction &fn : plan.index.functions)
        functions << fn.name << '\n';
    std::printf("eco-jit-link-bench: emitted %zu objects (%u units, %zu functions, cap %u) into %s\n",
                order.size(), units, plan.index.functions.size(), plan.maxOps, out.c_str());
    return 0;
}

//===----------------------------------------------------------------------===//
// link
//===----------------------------------------------------------------------===//

/**
 * One linker behind the same three calls.
 */
struct BenchEngine {
    virtual ~BenchEngine() = default;
    virtual eco::jit::CodeSlab &slab() = 0;
    // Defines the stub block's symbols.
    virtual Error defineStubs(ArrayRef<std::pair<std::string, uint64_t>> stubs,
                              ArrayRef<std::pair<std::string, uint64_t>> slots) = 0;
    // Links one object (one lookup of `anchors`, or of every defined global).
    virtual Error link(std::unique_ptr<MemoryBuffer> object, ArrayRef<std::string> anchors) = 0;
    // Links the data unit's slices (configurations B-D): all added, then one
    // lookup of every global they define, since slices refer to each other.
    virtual Error linkDataSlices(std::vector<std::unique_ptr<MemoryBuffer>> slices) = 0;
    // Adds every object first, then looks up every anchor once (information only).
    virtual Error linkAllInOneLookup(std::vector<std::unique_ptr<MemoryBuffer>> objects,
                                     std::vector<std::string> anchors) = 0;
    virtual unsigned stackMapSections() const = 0;
};

// The shipped engine, EcoJIT, on either linker.
class EcoJITEngine final : public BenchEngine {
public:
    EcoJITEngine(Elm::StackMap &map, eco::jit::JITLinkerKind kind) {
        eco::EcoJITOptions o;
        o.codeSlabBytes = eco::jit::kDefaultCodeSlabBytes;
        o.stackMap = &map;
        o.linker = kind;
        auto j = eco::EcoJIT::create(o);
        if (!j)
            die(toString(j.takeError()));
        jit_ = std::move(*j);
        if (Error err = eco::registerRuntimeSymbols(*jit_))
            die(toString(std::move(err)));
    }
    eco::jit::CodeSlab &slab() override { return jit_->codeSlab(); }
    Error defineStubs(ArrayRef<std::pair<std::string, uint64_t>> stubs,
                      ArrayRef<std::pair<std::string, uint64_t>> slots) override {
        if (Error err = jit_->defineAbsolute(stubs, true))
            return err;
        return jit_->defineAbsolute(slots, false);
    }
    Error link(std::unique_ptr<MemoryBuffer> object, ArrayRef<std::string> anchors) override {
        auto r = jit_->linkObject(std::move(object), anchors);
        return r ? Error::success() : r.takeError();
    }
    Error linkAllInOneLookup(std::vector<std::unique_ptr<MemoryBuffer>>,
                             std::vector<std::string>) override {
        return make_error<StringError>("--one-lookup: EcoJIT links one object per lookup only",
                                       inconvertibleErrorCode());
    }
    Error linkDataSlices(std::vector<std::unique_ptr<MemoryBuffer>> slices) override {
        auto r = jit_->linkDataObjects(std::move(slices));
        return r ? Error::success() : r.takeError();
    }
    unsigned stackMapSections() const override { return jit_->stackMapSectionCount(); }

private:
    std::unique_ptr<eco::EcoJIT> jit_;
};

// A bound of the slab bytes linking `obj` takes: every loaded section at its
// alignment, a stub and a GOT entry per relocation, three pages.
uint64_t linkBound(const object::ObjectFile &obj) {
    uint64_t bytes = 3 * sys::Process::getPageSizeEstimate();
    for (const object::SectionRef &sec : obj.sections()) {
        bytes += 32 * (uint64_t)std::distance(sec.relocation_begin(), sec.relocation_end());
        bytes += sec.getSize() + std::max<uint64_t>(sec.getAlignment().value(), 16);
    }
    return bytes;
}

class JitlinkEngine final : public BenchEngine {
public:
    JitlinkEngine(Elm::StackMap &map, eco::jit::SlabLayout layout) : map_(map) {
        auto s = eco::jit::CodeSlab::create(eco::jit::kDefaultCodeSlabBytes);
        if (!s)
            die(toString(s.takeError()));
        slab_ = std::move(*s);
        auto tmb = JITTargetMachineBuilder::detectHost();
        if (!tmb)
            die(toString(tmb.takeError()));
        auto dl = tmb->getDefaultDataLayoutForTarget();
        if (!dl)
            die(toString(dl.takeError()));
        JitlinkEngine *self = this;
        auto j = LLJITBuilder()
                     .setJITTargetMachineBuilder(std::move(*tmb))
                     .setDataLayout(*dl)
                     .setObjectLinkingLayerCreator(
                         [self, layout](ExecutionSession &es, jitlink::JITLinkMemoryManager &)
                             -> Expected<std::unique_ptr<ObjectLayer>> {
                             auto l = std::make_unique<ObjectLinkingLayer>(
                                 es, eco::jit::makeSlabJITLinkMemoryManager(*self->slab_, layout,
                                                                            &self->record_));
                             if (Error err = eco::jit::addEcoLinkPlugins(es, *l, self->record_))
                                 return std::move(err);
                             return std::unique_ptr<ObjectLayer>(std::move(l));
                         })
                     .setPlatformSetUp(setUpInactivePlatform)
                     .setProcessSymbolsJITDylibSetup([](LLJIT &J) -> Expected<JITDylibSP> {
                         return &J.getExecutionSession().createBareJITDylib(
                             "<eco: no process symbols>");
                     })
                     .create();
        if (!j)
            die(toString(j.takeError()));
        jit_ = std::move(*j);
        jit_->getExecutionSession().setErrorReporter([this](Error err) {
            std::lock_guard<std::mutex> lock(errorsMutex_);
            errors_.push_back(toString(std::move(err)));
        });
        MangleAndInterner mangle(jit_->getExecutionSession(), jit_->getDataLayout());
        SymbolMap table;
        auto add = [&](const eco::jit::SymbolEntry *entries, size_t n) {
            for (size_t i = 0; i < n; ++i)
                table[mangle(entries[i].name)] = ExecutorSymbolDef(
                    ExecutorAddr::fromPtr(entries[i].address), JITSymbolFlags::Exported);
        };
        add(eco::jit::kArchiveSymbols, eco::jit::kArchiveSymbolCount);
        add(eco::jit::kLibcSymbols, eco::jit::kLibcSymbolCount);
        add(eco::jit::kEngineSymbols, eco::jit::kEngineSymbolCount);
        if (Error err = jit_->getMainJITDylib().define(absoluteSymbols(std::move(table))))
            die(toString(std::move(err)));
    }
    ~JitlinkEngine() override {
        if (!sections_.empty())
            map_.removeSections(sections_.data(), sections_.size());
        jit_.reset();
        slab_.reset();
    }
    eco::jit::CodeSlab &slab() override { return *slab_; }
    Error defineStubs(ArrayRef<std::pair<std::string, uint64_t>> stubs,
                      ArrayRef<std::pair<std::string, uint64_t>> slots) override {
        MangleAndInterner mangle(jit_->getExecutionSession(), jit_->getDataLayout());
        SymbolMap map;
        for (const auto &[n, a] : stubs)
            map[mangle(n)] = ExecutorSymbolDef(ExecutorAddr(a),
                                               JITSymbolFlags::Exported | JITSymbolFlags::Callable);
        for (const auto &[n, a] : slots)
            map[mangle(n)] = ExecutorSymbolDef(ExecutorAddr(a), JITSymbolFlags::Exported);
        return jit_->getMainJITDylib().define(absoluteSymbols(std::move(map)));
    }

    // The plan's Design 2 `linkObject` on JITLink: the capacity check, one
    // tracker, one lookup, the record, the stack map section.
    Error link(std::unique_ptr<MemoryBuffer> object, ArrayRef<std::string> anchors) override {
        const std::string name = object->getBufferIdentifier().str();
        auto parsed = object::ObjectFile::createObjectFile(object->getMemBufferRef());
        if (!parsed)
            return parsed.takeError();
        const uint64_t need = linkBound(**parsed);
        if (need > slab_->freeBytes())
            return make_error<StringError>(slab_->exhaustedMessage(need), inconvertibleErrorCode());
        if (std::string e = slab_->prepareLink(need); !e.empty()) {
            (void)slab_->endLink();
            return make_error<StringError>(e, inconvertibleErrorCode());
        }
        std::vector<std::string> names(anchors.begin(), anchors.end());
        if (names.empty())
            names = objectFacts(object->getMemBufferRef()).globals;
        parsed->reset();
        record_.begin(name);
        auto &jd = jit_->getMainJITDylib();
        ResourceTrackerSP tracker = jd.createResourceTracker();
        auto fail = [&](Error err) -> Error {
            std::string text = name + ": " + toString(std::move(err));
            {
                std::lock_guard<std::mutex> lock(errorsMutex_);
                for (const std::string &e : errors_)
                    text += "; " + e;
                errors_.clear();
            }
            if (Error r = tracker->remove())
                text += "; " + toString(std::move(r));
            (void)slab_->endLink();
            return make_error<StringError>(text, inconvertibleErrorCode());
        };
        if (Error err = jit_->addObjectFile(tracker, std::move(object)))
            return fail(std::move(err));
        auto &es = jit_->getExecutionSession();
        MangleAndInterner mangle(es, jit_->getDataLayout());
        SymbolLookupSet set;
        for (const std::string &n : names)
            set.add(mangle(n));
        auto r = es.lookup(makeJITDylibSearchOrder(&jd, JITDylibLookupFlags::MatchAllSymbols),
                           std::move(set));
        if (!r)
            return fail(r.takeError());
        if (Error err = record_.checkComplete())
            return fail(std::move(err));
        if (!slab_->endLink())
            return fail(make_error<StringError>("cannot make JIT code executable",
                                                inconvertibleErrorCode()));

        for (const eco::jit::ObjectRecord::Section &sec : record_.graphs()[0].record.sections) {
            if ((sec.name != ".llvm_stackmaps" && sec.name != "__LLVM_STACKMAPS,__llvm_stackmaps") ||
                sec.size == 0)
                continue;
            std::string error;
            auto id = map_.addSection(reinterpret_cast<const uint8_t *>(sec.address), sec.size,
                                      Elm::StackMap::Ownership::Borrow, 0, &error);
            if (id == 0)
                return fail(make_error<StringError>("its stack map section was refused: " + error,
                                                    inconvertibleErrorCode()));
            sections_.push_back(id);
        }
        return Error::success();
    }

    Error linkDataSlices(std::vector<std::unique_ptr<MemoryBuffer>> slices) override {
        uint64_t need = 0;
        std::vector<std::string> names;
        for (auto &o : slices) {
            auto parsed = object::ObjectFile::createObjectFile(o->getMemBufferRef());
            if (!parsed)
                return parsed.takeError();
            need += linkBound(**parsed);
            auto g = objectFacts(o->getMemBufferRef()).globals;
            names.insert(names.end(), g.begin(), g.end());
        }
        if (need > slab_->freeBytes())
            return make_error<StringError>(slab_->exhaustedMessage(need), inconvertibleErrorCode());
        if (std::string e = slab_->prepareLink(need); !e.empty()) {
            (void)slab_->endLink();
            return make_error<StringError>(e, inconvertibleErrorCode());
        }
        const unsigned count = (unsigned)slices.size();
        record_.begin("<data unit slices>");
        auto &jd = jit_->getMainJITDylib();
        ResourceTrackerSP tracker = jd.createResourceTracker();
        auto fail = [&](Error err) -> Error {
            std::string text = "data slices: " + toString(std::move(err));
            if (Error r = tracker->remove())
                text += "; " + toString(std::move(r));
            (void)slab_->endLink();
            return make_error<StringError>(text, inconvertibleErrorCode());
        };
        for (auto &o : slices)
            if (Error err = jit_->addObjectFile(tracker, std::move(o)))
                return fail(std::move(err));
        auto &es = jit_->getExecutionSession();
        MangleAndInterner mangle(es, jit_->getDataLayout());
        SymbolLookupSet set;
        for (const std::string &n : names)
            set.add(mangle(n));
        auto r = es.lookup(makeJITDylibSearchOrder(&jd, JITDylibLookupFlags::MatchAllSymbols),
                           std::move(set));
        if (!r)
            return fail(r.takeError());
        if (Error err = record_.checkComplete(count))
            return fail(std::move(err));
        if (!slab_->endLink())
            return fail(make_error<StringError>("cannot make JIT code executable",
                                                inconvertibleErrorCode()));
        return Error::success();
    }

    Error linkAllInOneLookup(std::vector<std::unique_ptr<MemoryBuffer>> objects,
                             std::vector<std::string> anchors) override {
        auto &jd = jit_->getMainJITDylib();
        for (auto &o : objects)
            if (Error err = jit_->addObjectFile(jd, std::move(o)))
                return err;
        auto &es = jit_->getExecutionSession();
        MangleAndInterner mangle(es, jit_->getDataLayout());
        SymbolLookupSet set;
        for (const std::string &n : anchors)
            set.add(mangle(n));
        auto r = es.lookup(makeJITDylibSearchOrder(&jd, JITDylibLookupFlags::MatchAllSymbols),
                           std::move(set));
        return r ? Error::success() : r.takeError();
    }
    unsigned stackMapSections() const override { return (unsigned)sections_.size(); }

private:
    Elm::StackMap &map_;
    std::unique_ptr<eco::jit::CodeSlab> slab_;
    eco::jit::LinkRecord record_;
    std::unique_ptr<LLJIT> jit_;
    std::vector<uint64_t> sections_;
    std::mutex errorsMutex_;
    std::vector<std::string> errors_;
};

uint64_t residentKiB() {
    std::ifstream statm("/proc/self/statm");
    uint64_t size = 0, resident = 0;
    statm >> size >> resident;
    return resident * (uint64_t)sysconf(_SC_PAGESIZE) / 1024;
}

// Runs `body` on a thread with a stack of `bytes`, painted first; returns the
// stack's high-water mark below the thread's entry, in bytes.
uint64_t runOnPaintedStack(size_t bytes, const std::function<void()> &body) {
    void *mem = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        die("cannot map the link thread's stack");
    std::memset(mem, 0xA5, bytes);
    struct Arg {
        const std::function<void()> *body;
        uintptr_t entrySp;
    } arg{&body, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (pthread_attr_setstack(&attr, mem, bytes) != 0)
        die("pthread_attr_setstack failed");
    pthread_t t;
    auto entry = [](void *p) -> void * {
        auto *a = static_cast<Arg *>(p);
        volatile char here = 0;
        a->entrySp = reinterpret_cast<uintptr_t>(&here);
        (*a->body)();
        return nullptr;
    };
    if (pthread_create(&t, &attr, entry, &arg) != 0)
        die("cannot start the link thread");
    pthread_join(t, nullptr);
    pthread_attr_destroy(&attr);
    auto *lo = static_cast<const uint8_t *>(mem);
    const uint8_t *p = lo;
    while (p < lo + bytes && *p == 0xA5)
        ++p;
    const uint64_t high = arg.entrySp > (uintptr_t)p ? arg.entrySp - (uintptr_t)p : 0;
    munmap(mem, bytes);
    return high;
}

double percentile(std::vector<double> v, double q) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    size_t i = (size_t)std::ceil(q * (double)v.size()) - 1;
    return v[std::min(i, v.size() - 1)];
}

int link(int argc, char **argv) {
    std::string linker, tag = "-", perObject, dir, memory = "packed", via = "bench";
    size_t stackKiB = 8192;
    bool oneLookup = false;
    for (int i = 0; i < argc; ++i) {
        StringRef a(argv[i]);
        if (a.consume_front("--linker="))
            linker = a.str();
        else if (a.consume_front("--memory="))
            memory = a.str();
        else if (a.consume_front("--via="))
            via = a.str();
        else if (a.consume_front("--stack-kib=")) {
            if (a.getAsInteger(10, stackKiB) || stackKiB < 64)
                die("--stack-kib takes a number of KiB, at least 64");
        } else if (a == "--one-lookup")
            oneLookup = true;
        else if (a.consume_front("--tag="))
            tag = a.str();
        else if (a.consume_front("--per-object="))
            perObject = a.str();
        else if (a.starts_with("-"))
            die("link: unknown option " + a.str());
        else if (dir.empty())
            dir = a.str();
        else
            die("link: one directory");
    }
    if (dir.empty() || (linker != "rtdyld" && linker != "jitlink"))
        die("link needs --linker=rtdyld|jitlink and <dir>");
    if (memory != "packed" && memory != "pages")
        die("--memory takes packed or pages");
    if (via != "bench" && via != "ecojit")
        die("--via takes bench or ecojit");
    // Several graphs in flight at once share pages of packed code: one graph's
    // finalisation would seal a page another is still fixing up.
    if (oneLookup && (linker != "jitlink" || memory != "pages"))
        die("--one-lookup needs --linker=jitlink --memory=pages (packed code allows one link at a time)");
    if (linker == "rtdyld" && memory != "packed")
        die("--memory applies to jitlink only (rtdyld is the engine's packed slab)");

    std::vector<eco::IndexedFunction> functions;
    {
        std::ifstream f(dir + "/functions.txt");
        for (std::string line; std::getline(f, line);) {
            eco::IndexedFunction fn;
            fn.name = line;
            functions.push_back(std::move(fn));
        }
    }
    std::vector<ManifestRow> rows;
    {
        std::ifstream f(dir + "/manifest.tsv");
        std::string line;
        std::getline(f, line);
        while (std::getline(f, line)) {
            auto c = split(line, '\t');
            if (c.size() != 8)
                die("bad manifest line: " + line);
            ManifestRow r;
            r.file = c[0];
            r.kind = c[1];
            r.members = (unsigned)std::stoul(c[2]);
            r.ops = std::stoull(c[3]);
            r.defined = (unsigned)std::stoul(c[4]);
            r.undefined = (unsigned)std::stoul(c[5]);
            r.stackMapBytes = std::stoull(c[6]);
            if (c[7] != "-")
                r.anchors = split(c[7], ',');
            rows.push_back(std::move(r));
        }
    }
    if (functions.empty() || rows.empty())
        die("no functions or objects in " + dir);
    std::vector<std::unique_ptr<MemoryBuffer>> objects;
    for (const ManifestRow &r : rows) {
        auto b = MemoryBuffer::getFile(dir + "/" + r.file);
        if (!b)
            die("cannot read " + r.file);
        objects.push_back(std::move(*b));
    }

    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();

    Elm::StackMap privateMap;
    std::unique_ptr<BenchEngine> engine;
    if (linker == "rtdyld")
        engine = std::make_unique<EcoJITEngine>(privateMap, eco::jit::JITLinkerKind::RuntimeDyld);
    else if (via == "ecojit" && memory == "packed")
        engine = std::make_unique<EcoJITEngine>(privateMap, eco::jit::JITLinkerKind::JITLink);
    else
        engine = std::make_unique<JitlinkEngine>(
            privateMap, memory == "pages" ? eco::jit::SlabLayout::Pages : eco::jit::SlabLayout::Packed);

    std::vector<double> ms(rows.size(), 0);
    double stubsMs = 0;
    std::string failure;
    std::unique_ptr<eco::jit::StubBlock> stubs;
    // The stub block, on this thread: the same work under both linkers
    // (recorded, not judged), outside the links' stack measurement.
    {
        auto t0 = std::chrono::steady_clock::now();
        auto s = eco::jit::StubBlock::create(engine->slab(), functions, 0, (uint32_t)functions.size(),
                                             reinterpret_cast<const void *>(&__eco_jit_resolver));
        if (!s)
            die("stub block: " + toString(s.takeError()));
        stubs = std::move(*s);
        std::vector<std::pair<std::string, uint64_t>> stubSyms, slotSyms;
        for (uint32_t i = 0; i < functions.size(); ++i) {
            stubSyms.push_back({functions[i].name, stubs->stubAddress(i)});
            slotSyms.push_back({"__eco_slot." + functions[i].name, stubs->slotAddress(i)});
        }
        if (Error err = engine->defineStubs(stubSyms, slotSyms))
            die("stub symbols: " + toString(std::move(err)));
        stubsMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                      .count();
    }
    const uint64_t rssBefore = residentKiB();
    const uint64_t stackHigh = runOnPaintedStack(stackKiB * 1024, [&] {
        if (oneLookup) {
            std::vector<std::string> anchors;
            for (size_t k = 0; k < rows.size(); ++k) {
                std::vector<std::string> a = rows[k].anchors;
                if (a.empty())
                    a = objectFacts(objects[k]->getMemBufferRef()).globals;
                anchors.insert(anchors.end(), a.begin(), a.end());
            }
            auto t = std::chrono::steady_clock::now();
            if (Error err = engine->linkAllInOneLookup(std::move(objects), std::move(anchors)))
                failure = "one lookup: " + toString(std::move(err));
            ms[0] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                        .count();
            return;
        }
        size_t first = 0;
        size_t slices = 0;
        while (slices < rows.size() && rows[slices].kind == "data")
            ++slices;
        if (slices > 1) {
            // The split data unit: one batch, its time on the first slice.
            std::vector<std::unique_ptr<MemoryBuffer>> batch;
            for (size_t k = 0; k < slices; ++k)
                batch.push_back(std::move(objects[k]));
            auto t = std::chrono::steady_clock::now();
            Error err = engine->linkDataSlices(std::move(batch));
            ms[0] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                        .count();
            if (err) {
                failure = toString(std::move(err));
                return;
            }
            first = slices;
        }
        for (size_t k = first; k < rows.size(); ++k) {
            auto t = std::chrono::steady_clock::now();
            Error err = engine->link(std::move(objects[k]), rows[k].anchors);
            ms[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                        .count();
            if (err) {
                failure = rows[k].file + ": " + toString(std::move(err));
                return;
            }
        }
    });
    const uint64_t rssAfter = residentKiB();
    if (!failure.empty())
        die("link failed: " + failure);

    double upfront = 0, sum = 0, dataMs = 0;
    std::vector<double> unitMs;
    unsigned und = 0, withStackMaps = 0;
    for (size_t k = 0; k < rows.size(); ++k) {
        und = std::max(und, rows[k].undefined);
        withStackMaps += rows[k].stackMapBytes > 0;
        if (rows[k].kind == "unit") {
            sum += ms[k];
            unitMs.push_back(ms[k]);
        } else {
            upfront += ms[k];
        }
        if (rows[k].kind == "data")
            dataMs += ms[k];
    }
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    const eco::jit::EHFrameCounts eh = eco::jit::ehFrameRegistrationCounts();
    const unsigned sections = engine->stackMapSections();
    std::printf("eco-jit-link-bench: tag=%s linker=%s%s assertions=%s objects=%zu units=%zu "
                "upfront_ms=%.3f stubs_ms=%.3f data_ms=%.3f unit_sum_ms=%.3f unit_mean_ms=%.3f "
                "unit_p50_ms=%.3f unit_p99_ms=%.3f unit_max_ms=%.3f slab_bytes=%llu "
                "rss_peak_kib=%ld rss_link_kib=%lld stack_kib=%.1f stackmaps=%u eh_section=%llu "
                "eh_perfde=%llu und_max=%u\n",
                tag.c_str(), linker.c_str(),
                linker == "jitlink" && memory == "pages"  ? "-pages"
                : linker == "jitlink" && via == "ecojit" ? "-ecojit"
                                                          : "",
                ECO_LLVM_ASSERTIONS,
                rows.size(), unitMs.size(), upfront, stubsMs, dataMs, sum,
                unitMs.empty() ? 0.0 : sum / (double)unitMs.size(), percentile(unitMs, 0.50),
                percentile(unitMs, 0.99), percentile(unitMs, 1.0),
                (unsigned long long)engine->slab().usedBytes(), ru.ru_maxrss,
                (long long)rssAfter - (long long)rssBefore, (double)stackHigh / 1024.0, sections,
                (unsigned long long)eh.section, (unsigned long long)eh.perFDE, und);
    if (!perObject.empty()) {
        std::ofstream f(perObject);
        for (size_t k = 0; k < rows.size(); ++k)
            f << rows[k].file << ' ' << rows[k].kind << ' ' << ms[k] << '\n';
    }
    if (!oneLookup && sections != withStackMaps)
        die("stack map sections " + std::to_string(sections) + " != objects with stack maps " +
            std::to_string(withStackMaps));
    stubs.reset();   // deregisters its FDE from slab memory
    engine.reset();
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2)
        die("usage: eco-jit-link-bench emit|link ...");
    std::string cmd = argv[1];
    if (cmd == "emit")
        return emit(argc - 2, argv + 2);
    if (cmd == "link")
        return link(argc - 2, argv + 2);
    die("unknown subcommand " + cmd);
}
