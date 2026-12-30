//===- eco_jit_link_bench.cpp - JITLink against RuntimeDyld, per unit -----===//
//
// The JIT can link the object files of a program's units with either of two LLVM linkers, RuntimeDyld or JITLink
// (EcoJITLink.h). `eco-jit-link-bench` measures what linking costs with each, apart from the cost of lowering. It is a
// measuring tool that the build makes only on request. Nothing that it links is ever run.
//
// So that every measurement works on the same input, the tool has two subcommands. `emit` lowers a program once and
// writes its objects to a directory. `link` links the objects of such a directory with one linker in a new process,
// and prints the time, memory and stack that this took:
//
//   eco-jit-link-bench emit [-O<0..3>] [--unit-max-ops=<n>] [--split-data=<n>]
//                           [--function-sections=0|1] [--threads=<n>] <in.mlir> <out-dir>
//   eco-jit-link-bench link --linker=rtdyld|jitlink [--memory=packed|pages] [--via=bench|ecojit]
//                           [--stack-kib=<n>] [--one-lookup] [--tag=<text>]
//                           [--per-object=<file>] <dir>
//
// `emit` writes three things:
//
// - `NNNNNN-<kind>.o`, the objects, numbered in the order in which `link` links them. The kind is `data` for the
//   program's globals, `init` for the unit of `__eco_init_globals`, `main` for the unit of `eco_main` if that is
//   another one, `pinned` for the other units that the lazy engine compiles before `main` starts, and `unit` for the
//   rest. A unit is a group of functions that are lowered together (EcoUnitPlan.h).
// - `functions.txt`, the names of the program's functions, in the order of their stubs. A stub is the fixed address
//   through which a function is called (EcoStubBlock.h).
// - `manifest.tsv`, a heading and then one line of facts about each object, in the order of the numbers.
//
// `link` writes the stub block into a new code slab, the reserved address range from which a JIT engine takes its
// memory for code and data (CodeSlab.h), and defines the symbols of the stubs and of the JIT symbol table. Then it
// links the objects one after another, on one thread whose stack it can measure. There are three arrangements:
//
// - `--linker=rtdyld` uses the JIT's own engine, `eco::EcoJIT`, with RuntimeDyld. `--via` has no effect.
// - `--linker=jitlink --via=ecojit` uses `eco::EcoJIT` with JITLink.
// - `--linker=jitlink` alone uses `JitlinkEngine` below, an engine of the tool's own. It can also use the
//   page-granular layout (`--memory=pages`, `eco::jit::SlabLayout::Pages`), which `eco::EcoJIT` never does. With that
//   option `--via=ecojit` has no effect.
//
// Two options change how many objects a link takes in. `emit --split-data` can divide the globals among several
// objects, which `link` then links together. `eco::EcoJIT` refuses that with RuntimeDyld. `link --one-lookup` asks the
// linker for all objects in one request, which can fail (`JitlinkEngine::linkAllInOneLookup`). Except with
// `--one-lookup`, the stack map section of each code object goes to a stack map of the tool's own, because the JIT does
// that work in every link too.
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

/// Whether LLVM was built with assertions, which the result line reports: "ON" or "OFF" as the build defines it, and
/// "unknown" if it does not.
#ifndef ECO_LLVM_ASSERTIONS
#define ECO_LLVM_ASSERTIONS "unknown"
#endif

using namespace llvm;
using namespace llvm::orc;

namespace {

/// Prints `text` on stderr, after the name of the tool, and exits with status 1.
[[noreturn]] void die(const std::string &text) {
    std::fprintf(stderr, "eco-jit-link-bench: %s\n", text.c_str());
    std::exit(1);
}

/// One line of `manifest.tsv`: an object and what `emit` knew of it.
///
/// `members` and `ops` are the numbers of functions and of operations in the unit, and are 0 for a `data` object.
/// `defined`, `undefined` and `stackMapBytes` are those of `ObjectFacts`.
struct ManifestRow {
    std::string file, kind;
    unsigned members = 0;
    uint64_t ops = 0;
    unsigned defined = 0, undefined = 0;
    uint64_t stackMapBytes = 0;
    /// The names of the function bodies that the object defines, which are looked up to link it. If there are none, all
    /// its global symbols are looked up.
    std::vector<std::string> anchors;
};

/// Returns the parts of `s` between the separators `sep`, empty ones included. There is always at least one part.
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

/// What an object file defines and needs. Only symbols with a name count.
struct ObjectFacts {
    unsigned defined = 0, undefined = 0;  ///< Numbers of symbols. `defined` leaves out local ones.
    uint64_t stackMapBytes = 0;
    std::vector<std::string> globals;     ///< The names of the symbols that `defined` counts.
};

/// Returns the facts of the object file in `buffer`. Symbols and sections that cannot be read are left out. Ends the
/// process if `buffer` is not an object file.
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

/// Runs the subcommand `emit` with the `argc` arguments at `argv`, which start after the subcommand's name. Returns 0.
/// Ends the process with status 1 if an argument is wrong, if the program cannot be read or lowered, or if an object
/// file cannot be opened.
///
/// Without options the optimisation level is 2, 8 threads lower the units, each function gets a section of its own,
/// and the globals form one object. A failure to write `manifest.tsv` or `functions.txt` is not noticed, nor is one
/// that happens only when the file of an object is closed, which writes what is still in its buffer. `--unit-max-ops`
/// sets `ECO_JIT_UNIT_MAX_OPS` for this process, so an existing value of that variable counts if the option is not
/// given. `--split-data=<n>` puts <n> globals in a data object at most on average (`eco::dataSliceCount`), and 0 does
/// not divide them.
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
    prepared->lowering.dataSliceGlobals = 0;   // This function divides the data itself.
    // The code calls functions to reach thread-local variables. To reach them inline, it would have to be linked with
    // the host's thread-pointer offsets, which the engines of `link` do not have.
    prepared->lowering.jitInlineTls = false;

    // This engine is never started. It only builds and lowers the modules of units.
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

    // The objects to make, in link order. The data comes first, then the code that the lazy engine compiles before
    // `main` starts, then the rest. `first` is the number of the unit and `second` the kind. `part` is the number of
    // the data slice, or -1 for a whole unit.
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

    // Each thread takes the next object that nobody has taken, until none is left or one has failed.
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

/// An engine that `link` measures: a linker together with the code slab it links into.
///
/// The caller must make one call at a time, and must define the stubs before it links an object that refers to them.
struct BenchEngine {
    virtual ~BenchEngine() = default;
    /// Returns the code slab, which must stay valid as long as the engine.
    virtual eco::jit::CodeSlab &slab() = 0;
    /// Defines each name of `stubs` as a function and each name of `slots` as a variable, at the address beside it, for
    /// later links to refer to. Returns an error if a name is already defined.
    virtual Error defineStubs(ArrayRef<std::pair<std::string, uint64_t>> stubs,
                              ArrayRef<std::pair<std::string, uint64_t>> slots) = 0;
    /// Links `object`, by looking up `anchors`, or every global symbol it defines if `anchors` is empty. Adds its stack
    /// map section, if it has one, to the stack map that the engine was made with.
    virtual Error link(std::unique_ptr<MemoryBuffer> object, ArrayRef<std::string> anchors) = 0;
    /// Links the objects that the program's globals are divided among, with one lookup of every global symbol they
    /// define. They are linked together because they can refer to each other. An engine that cannot do that returns an
    /// error.
    virtual Error linkDataSlices(std::vector<std::unique_ptr<MemoryBuffer>> slices) = 0;
    /// Links `objects` with one lookup of `anchors`. An object of which `anchors` names no symbol may be left out
    /// without an error. Adds no stack map section. An engine that cannot do that returns an error.
    virtual Error linkAllInOneLookup(std::vector<std::unique_ptr<MemoryBuffer>> objects,
                                     std::vector<std::string> anchors) = 0;
    /// Returns how many stack map sections the engine has added to the stack map.
    virtual unsigned stackMapSections() const = 0;
};

/// The JIT's own engine, `eco::EcoJIT`, with either linker.
///
/// It keeps a pointer to the stack map, which must outlive it. Its destructor takes the sections it added out of the
/// map. `linkAllInOneLookup` always returns an error, and `linkDataSlices` does under RuntimeDyld. If `link` gets no
/// anchors and the object defines no global symbol, it does not link the object, and does not treat that as an error.
class EcoJITEngine final : public BenchEngine {
public:
    /// Creates an engine that links with `kind`, and defines the JIT symbol table in it. Ends the process if that
    /// fails.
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

/// Returns an estimate, meant to be high, of the bytes of slab that linking `obj` takes.
///
/// Every section counts with its size and the padding for its alignment, even one that is not loaded. Each relocation
/// adds 32 bytes, for a stub (a jump to a target out of reach) and for an entry in a table of addresses. Three pages
/// are added for the unused ends of pages.
uint64_t linkBound(const object::ObjectFile &obj) {
    uint64_t bytes = 3 * sys::Process::getPageSizeEstimate();
    for (const object::SectionRef &sec : obj.sections()) {
        bytes += 32 * (uint64_t)std::distance(sec.relocation_begin(), sec.relocation_end());
        bytes += sec.getSize() + std::max<uint64_t>(sec.getAlignment().value(), 16);
    }
    return bytes;
}

/// An engine of the tool's own that links with JITLink into a slab with either `eco::jit::SlabLayout`.
///
/// `link` repeats by hand the main steps of `eco::EcoJIT::linkObject`, so that the page-granular layout can be measured
/// too. When that function changes, this class must follow, or it measures something else. It leaves out the checks of
/// initialisers, thread-local references and unwind data, and tells no listeners. It also finds room with `linkBound`
/// instead of `eco::EcoJIT::slabNeed`.
///
/// `link` and `linkDataSlices` open a link window of the slab under either layout. When the window closes, all pages of
/// the link become executable and read-only under `Pages`, those of its data too. The code could not write to its
/// data then, but nothing linked here is run.
///
/// The engine keeps a reference to the stack map, which must outlive it. Its destructor takes the sections it added out
/// of the map and then frees the slab.
class JitlinkEngine final : public BenchEngine {
public:
    /// Creates an engine that places objects as `layout` says, and defines the JIT symbol table in it. A name that is
    /// neither there nor defined by the stubs or a linked object stays unresolved, because the process is not searched.
    /// LLVM's native target must have been initialised. Ends the process if anything fails.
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
        // The map reads the sections in the slab, so they leave it first.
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

    /// Fails if `object` defines no global symbol and `anchors` is empty. If it fails once the object has been added to
    /// the linker, it removes the object again, and the error includes what LLVM reported since the last such failure.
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

    /// Fails if one of the slices defines no global symbol. Adds no stack map section, and does not include the errors
    /// that LLVM reported in its own.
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

    /// Opens no link window and does not check beforehand that the objects fit. Fails if the linker starts an object
    /// with code while another one with code is not finished, whatever the layout.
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
    Elm::StackMap &map_;   ///< Receives the objects' stack map sections. Not owned; must outlive the engine.
    std::unique_ptr<eco::jit::CodeSlab> slab_;
    eco::jit::LinkRecord record_;   ///< The link in progress or the last one. `jit_` writes to it.
    std::unique_ptr<LLJIT> jit_;
    std::vector<uint64_t> sections_;   ///< The ids of the sections added to `map_`.
    /// Guards `errors_`, the errors that LLVM has reported and `link` has not yet put in an error of its own.
    std::mutex errorsMutex_;
    std::vector<std::string> errors_;
};

/// Returns how much of this process's memory is resident now, in KiB, or 0 on a system without `/proc/self/statm`.
uint64_t residentKiB() {
    std::ifstream statm("/proc/self/statm");
    uint64_t size = 0, resident = 0;
    statm >> size >> resident;
    return resident * (uint64_t)sysconf(_SC_PAGESIZE) / 1024;
}

/// Runs `body` on a new thread with a stack of `bytes`, waits for it, and returns how many bytes of stack it used below
/// the frame of the thread's first function.
///
/// The stack is filled with one byte value beforehand, and the lowest byte that has changed marks the depth. So the
/// result is too small if the deepest bytes written had that value, or if the thread reserved stack without writing
/// to it. Filling the stack also makes all of it resident, which counts in the process's peak. There is no guard page,
/// so a `body` that needs more stack can overwrite other memory of the process. Ends the process if the stack or the
/// thread cannot be made.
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

/// Returns the smallest element of `v` for which at least the fraction `q` of the elements are no larger than it, or 0
/// if `v` is empty. `q` must be greater than 0 and at most 1.
double percentile(std::vector<double> v, double q) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    size_t i = (size_t)std::ceil(q * (double)v.size()) - 1;
    return v[std::min(i, v.size() - 1)];
}

/// Runs the subcommand `link` with the `argc` arguments at `argv`, which start after the subcommand's name. Returns 0.
/// Ends the process with status 1 if an argument is wrong, if the directory cannot be read, or if a link fails. Without
/// options the memory is packed, the engine for JITLink is the tool's own, and the stack has 8192 KiB.
///
/// It prints one line of `name=value` pairs. These are not plain from their names:
///
/// - `upfront_ms` is the time of all objects that are not of kind `unit`, the data included, and `data_ms` the part
///   of it for the data. The `unit_` values cover the kind `unit` alone. `stubs_ms` is in neither.
/// - `slab_bytes` includes the stub block, and `rss_peak_kib` the measured stack, all of it.
/// - `rss_link_kib` is the growth of resident memory over all the links, and can be negative.
/// - `eh_section` and `eh_perfde` are the counts of `eco::jit::ehFrameRegistrationCounts`, which are 0 with
///   RuntimeDyld.
/// - `und_max` is the largest number of undefined symbols in one object.
///
/// With `--one-lookup`, and for data in several objects, one measured time stands for several objects. It is given to
/// the first of them, and the others get 0. `--per-object` writes the file name, kind and time in milliseconds of each
/// object to a file. After printing, except with `--one-lookup`, the process ends with status 1 if the engine did not
/// add one stack map section for each object that has one.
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
    // One lookup can have several objects in progress at once. Packed objects share pages of code, and finishing one
    // would take away the right to write to a page that another is still changing.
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
    // The stub block is made on this thread, so that it does not count in the stack measured for the links.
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
    stubs.reset();   // Before the engine, whose slab holds the unwind data that this deregisters.
    engine.reset();
    return 0;
}

} // namespace

/// Runs the subcommand that the first argument names, `emit` or `link`, with the arguments after it. Ends
/// the process with status 1 if there is none or it is another.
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
