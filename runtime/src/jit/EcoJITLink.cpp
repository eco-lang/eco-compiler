//===- EcoJITLink.cpp - EcoJIT's JITLink layer on the code slab -----------===//

#include "EcoJITLink.h"

#include "llvm/ExecutionEngine/JITLink/JITLink.h"
#include "llvm/ExecutionEngine/Orc/EHFrameRegistrationPlugin.h"
#include "llvm/ExecutionEngine/Orc/Shared/AllocationActions.h"
#include "llvm/ExecutionEngine/Orc/Shared/WrapperFunctionUtils.h"
#include "llvm/Support/Memory.h"
#include "llvm/Support/Process.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <sys/mman.h>
#endif

using namespace llvm;
using namespace llvm::jitlink;
using namespace llvm::orc;

#if defined(__linux__)
// Functions of LLVM libunwind, declared here because its installed headers do not
// declare them.

/// Registers the FDE at address `fde`.
extern "C" void __unw_add_dynamic_fde(uintptr_t fde);
/// Removes the FDE that was registered at address `fde`.
extern "C" void __unw_remove_dynamic_fde(uintptr_t fde);
/// Registers the FDEs of the `.eh_frame` section at address `start`. It is not told
/// the size, so the section must end with a terminator.
extern "C" void __unw_add_dynamic_eh_frame_section(uintptr_t start);
/// Removes the FDEs of the section that was registered at address `start`.
extern "C" void __unw_remove_dynamic_eh_frame_section(uintptr_t start);
#endif

namespace eco::jit {

namespace {

/// Creates an error with the message `text`.
Error slabError(const std::string &text) {
    return make_error<StringError>(text, inconvertibleErrorCode());
}

/// Returns the size of a page in bytes.
uint64_t pageSize() { return sys::Process::getPageSizeEstimate(); }

/// Returns the smallest multiple of `a` that is at least `n`.
uint64_t roundUp(uint64_t n, uint64_t a) { return (n + a - 1) / a * a; }

/// One segment of an allocation: where it lies in the slab, and the protection that
/// the graph asks for.
struct Placed {
    uint8_t *p = nullptr;   ///< Memory of the slab, which owns it.
    uint64_t bytes = 0;
    MemProt prot = MemProt::None;
};

/// Returns whether `p` allows execution.
bool isExec(MemProt p) { return (p & MemProt::Exec) != MemProt::None; }

/// The deallocation actions of one finalised allocation. JITLink holds the address of
/// one as its handle on the allocation, and `SlabMemoryManager::deallocate` frees it.
struct Finalized {
    std::vector<shared::WrapperFunctionCall> deallocs;
};

/// The memory of one graph, from its allocation until it is finalised or abandoned.
///
/// JITLink allows the memory it writes to and the memory the code runs in to be
/// different. Here they are the same, so finalising copies nothing.
///
/// It refers to the slab, the record, the graph and the manager's count, all of which
/// must outlive it. Exactly one of `finalize` and `abandon` must be called.
class SlabInFlightAlloc final : public JITLinkMemoryManager::InFlightAlloc {
public:
    /// Creates the allocation of `G` with the segments `placed`. `record` may be null.
    ///
    /// `G` is kept rather than its allocation actions, because plugins may add actions
    /// until the memory is finalised. `codeInFlight` is null for a graph without code.
    /// Otherwise it is the manager's count of allocations with code that have not ended,
    /// in which this one is counted already.
    SlabInFlightAlloc(CodeSlab &slab, SlabLayout layout, LinkRecord *record,
                      std::vector<Placed> placed, LinkGraph &G, std::atomic<int> *codeInFlight)
        : slab_(slab), layout_(layout), record_(record), placed_(std::move(placed)), graph_(G),
          codeInFlight_(codeInFlight) {}

    void finalize(OnFinalizedFunction onFinalized) override {
        // The actions come after the final protections, so the unwinder is told of the
        // code only once it can run. `endCode` comes before either callback, which may
        // allocate the next graph.
        for (const Placed &s : placed_) {
            if (!protectFinal(s)) {
                endCode();
                onFinalized(slabError("cannot set the final protection of JIT memory"));
                return;
            }
        }
        endCode();
        auto deallocs = shared::runFinalizeActions(graph_.allocActions());
        if (!deallocs) {
            onFinalized(deallocs.takeError());
            return;
        }
        if (record_)
            record_->finalised(graph_.getName());
        auto *f = new Finalized{std::move(*deallocs)};
        onFinalized(JITLinkMemoryManager::FinalizedAlloc(ExecutorAddr::fromPtr(f)));
    }

    void abandon(OnAbandonedFunction onAbandoned) override {
        trapCode(slab_, layout_, placed_);
        endCode();
        onAbandoned(Error::success());
    }

    /// Fills the code among `placed` with bytes 0xcc and makes its pages executable, for a
    /// link that will not be completed. Earlier code can share those pages and must be
    /// able to run again. A failure to change the protection is ignored, as the link
    /// fails in any case.
    static void trapCode(CodeSlab &slab, SlabLayout layout, const std::vector<Placed> &placed) {
        for (const Placed &s : placed) {
            if (!isExec(s.prot) || s.bytes == 0)
                continue;
            std::memset(s.p, 0xcc, s.bytes);
            if (layout == SlabLayout::Packed)
                (void)slab.sealCode(s.p, s.bytes);
            else
                (void)sys::Memory::protectMappedMemory(
                    sys::MemoryBlock(s.p, roundUp(s.bytes, pageSize())),
                    sys::Memory::MF_READ | sys::Memory::MF_EXEC);
        }
    }

private:
    /// Takes this allocation out of the manager's count, so that another graph with code
    /// may be allocated. Does nothing the second time, or for a graph without code.
    void endCode() {
        if (codeInFlight_) {
            codeInFlight_->fetch_sub(1);
            codeInFlight_ = nullptr;
        }
    }

    /// Gives the segment `s` its final protection, and prepares the instruction cache if it
    /// is code. Returns false if the system refuses. Packed data stays writable.
    bool protectFinal(const Placed &s) {
        if (s.bytes == 0)
            return true;
        if (layout_ == SlabLayout::Packed) {
            // Read-only and writable data share pages, so read-only data stays writable too.
            return !isExec(s.prot) || slab_.sealCode(s.p, s.bytes);
        }
        unsigned flags = sys::Memory::MF_READ;
        if ((s.prot & MemProt::Write) != MemProt::None)
            flags |= sys::Memory::MF_WRITE;
        if (isExec(s.prot))
            flags |= sys::Memory::MF_EXEC;
        sys::MemoryBlock block(s.p, roundUp(s.bytes, pageSize()));
        if (sys::Memory::protectMappedMemory(block, flags))
            return false;
        if (isExec(s.prot))
            sys::Memory::InvalidateInstructionCache(s.p, s.bytes);
        return true;
    }

    CodeSlab &slab_;
    SlabLayout layout_;
    LinkRecord *record_;   ///< Null if nothing is to be recorded.
    std::vector<Placed> placed_;
    LinkGraph &graph_;
    std::atomic<int> *codeInFlight_;   ///< Null without code, or once `endCode` has run.
};

/// The memory manager that `makeSlabJITLinkMemoryManager` returns.
class SlabMemoryManager final : public JITLinkMemoryManager {
public:
    /// Creates a manager with the arguments of `makeSlabJITLinkMemoryManager`.
    SlabMemoryManager(CodeSlab &slab, SlabLayout layout, LinkRecord *record)
        : slab_(slab), layout_(layout), record_(record) {}

    void allocate(const JITLinkDylib *, LinkGraph &G, OnAllocatedFunction onAllocated) override {
        BasicLayout layout(G);
        // Two graphs with code must not be in progress together: finalising one seals
        // pages that the other may still be writing to, and in a link window the slab
        // would hand out room on a sealed page as if it were writable.
        bool hasCode = false;
        for (auto &kv : layout.segments())
            hasCode |= isExec(kv.first.getMemProt()) &&
                       kv.second.ContentSize + kv.second.ZeroFillSize > 0;
        if (hasCode && codeInFlight_.fetch_add(1) != 0) {
            codeInFlight_.fetch_sub(1);
            return onAllocated(slabError("graph " + G.getName() + ": another graph with code is "
                                         "still being linked (two graphs with code in flight, "
                                         "CGEN_105)"));
        }
        std::vector<Placed> placed;
        auto fail = [&](std::string text) {
            SlabInFlightAlloc::trapCode(slab_, layout_, placed);
            if (hasCode)
                codeInFlight_.fetch_sub(1);
            onAllocated(slabError(text));
        };
        if (layout_ == SlabLayout::Pages) {
            uint64_t total = 0;
            for (auto &kv : layout.segments())
                total += roundUp(kv.second.ContentSize + kv.second.ZeroFillSize, pageSize());
            sys::MemoryBlock block = slab_.allocate(total == 0 ? 1 : total);
            if (!block.base())
                return fail(slab_.exhaustedMessage(total));
            auto *next = static_cast<uint8_t *>(block.base());
            for (auto &kv : layout.segments()) {
                BasicLayout::Segment &seg = kv.second;
                const uint64_t n = seg.ContentSize + seg.ZeroFillSize;
                seg.Addr = ExecutorAddr::fromPtr(next);
                seg.WorkingMem = reinterpret_cast<char *>(next);
                std::memset(next + seg.ContentSize, 0, seg.ZeroFillSize);
                placed.push_back({next, n, kv.first.getMemProt()});
                next += roundUp(n, pageSize());
            }
        } else {
            for (auto &kv : layout.segments()) {
                BasicLayout::Segment &seg = kv.second;
                const uint64_t n = seg.ContentSize + seg.ZeroFillSize;
                const unsigned align = (unsigned)std::max<uint64_t>(seg.Alignment.value(), 1);
                const bool exec = isExec(kv.first.getMemProt());
                uint8_t *p = exec ? slab_.allocateCode(n, align) : slab_.allocateData(n, align);
                if (!p)
                    return fail(slab_.exhaustedMessage(n));
                seg.Addr = ExecutorAddr::fromPtr(p);
                seg.WorkingMem = reinterpret_cast<char *>(p);
                std::memset(p + seg.ContentSize, 0, seg.ZeroFillSize);
                placed.push_back({p, n, kv.first.getMemProt()});
            }
        }
        if (Error err = layout.apply()) {
            SlabInFlightAlloc::trapCode(slab_, layout_, placed);
            if (hasCode)
                codeInFlight_.fetch_sub(1);
            return onAllocated(std::move(err));
        }
        onAllocated(std::make_unique<SlabInFlightAlloc>(slab_, layout_, record_, std::move(placed),
                                                        G, hasCode ? &codeInFlight_ : nullptr));
    }

    void deallocate(std::vector<FinalizedAlloc> allocs, OnDeallocatedFunction onDeallocated) override {
        Error err = Error::success();
        for (FinalizedAlloc &a : allocs) {
            auto *f = a.release().toPtr<Finalized *>();
            err = joinErrors(std::move(err), shared::runDeallocActions(f->deallocs));
            delete f;
        }
        onDeallocated(std::move(err));
    }

private:
    CodeSlab &slab_;       ///< Must outlive the manager.
    SlabLayout layout_;
    LinkRecord *record_;   ///< Null if nothing is to be recorded; else it must outlive the manager.
    /// The number of allocations with code that are neither finalised nor abandoned. It is 0
    /// or 1, except for a moment while a further one is being refused.
    std::atomic<int> codeInFlight_{0};
};

/// Returns whether `name` is the name of the stack map section, in ELF or Mach-O.
bool isStackMapSection(StringRef name) {
    return name == ".llvm_stackmaps" || name == "__LLVM_STACKMAPS,__llvm_stackmaps";
}

/// Returns whether `name` is the name of a section of initialisers, in ELF or Mach-O.
/// These are pointers to functions to call before the object is used. Nothing here
/// calls them.
bool isInitArraySection(StringRef name) {
    return name == ".init_array" || name.starts_with(".init_array.") ||
           name == "__DATA,__mod_init_func";
}

/// The plugin that keeps the stack map and initialiser sections, and describes each
/// graph in a `LinkRecord`, which must outlive it.
class LinkRecordPlugin final : public LinkGraphLinkingLayer::Plugin {
public:
    /// Creates a plugin that writes to `record` and keeps a reference to it.
    explicit LinkRecordPlugin(LinkRecord &record) : record_(record) {}

    void modifyPassConfig(MaterializationResponsibility &, LinkGraph &G,
                          PassConfiguration &config) override {
        record_.graphStarted(G.getName());
        // JITLink drops a block that no live symbol leads to, so each block of these
        // sections gets a live symbol of its own. The stack map is read as one run of
        // bytes, which several blocks need not form.
        config.PrePrunePasses.insert(config.PrePrunePasses.begin(), [](LinkGraph &G) -> Error {
            for (Section &sec : G.sections()) {
                const bool stackMaps = isStackMapSection(sec.getName());
                if (!stackMaps && !isInitArraySection(sec.getName()))
                    continue;
                std::vector<Block *> blocks(sec.blocks().begin(), sec.blocks().end());
                if (stackMaps && blocks.size() > 1)
                    return slabError("stack map section of " + G.getName() + " is not one block");
                for (Block *b : blocks)
                    G.addAnonymousSymbol(*b, 0, b->getSize(), /*IsCallable=*/false, /*IsLive=*/true);
            }
            return Error::success();
        });
        config.PostFixupPasses.push_back([this](LinkGraph &G) -> Error {
            record_.sectionsAllocated(G);
            return Error::success();
        });
    }

    Error notifyFailed(MaterializationResponsibility &) override { return Error::success(); }
    Error notifyRemovingResources(JITDylib &, ResourceKey) override { return Error::success(); }
    void notifyTransferringResources(JITDylib &, ResourceKey, ResourceKey) override {}

private:
    LinkRecord &record_;   ///< Must outlive the plugin.
};

/// Calls `fn` for each record of the `.eh_frame` bytes [p, end), up to the terminator,
/// which is a length word of 0. Returns whether a terminator was found.
///
/// `fn` receives the address of the record, whether it is an FDE, and the address of
/// the CIE that the FDE refers to, which is null if the record is a CIE. That last
/// address is computed and not checked.
///
/// The walk stops, and the result is false, at a record that runs past `end`, is too
/// short to hold its second word, or uses the 64-bit length form. `fn` has then been
/// called for the records before it.
template <typename Fn>
bool forEachEHRecord(const uint8_t *p, const uint8_t *end, Fn fn) {
    while (p + 4 <= end) {
        uint32_t len;
        std::memcpy(&len, p, 4);
        if (len == 0)
            return true;
        if (len == 0xffffffff || len < 4 || (uint64_t)(end - p) < 4 + (uint64_t)len)
            return false;
        uint32_t cieOff;
        std::memcpy(&cieOff, p + 4, 4);
        fn(p, cieOff != 0, cieOff ? p + 4 - cieOff : nullptr);
        p += 4 + len;
    }
    return false;
}

/// The counts that `ehFrameRegistrationCounts` returns, in the order of the members of
/// `EHFrameCounts`.
std::atomic<uint64_t> gSection{0}, gPerFDE{0}, gFdes{0}, gDeregistered{0};

} // namespace

JITLinkerKind defaultJITLinker() {
#if defined(__linux__) && defined(__x86_64__)
    return JITLinkerKind::JITLink;
#else
    return JITLinkerKind::RuntimeDyld;
#endif
}

Expected<JITLinkerKind> parseJITLinker(StringRef value) {
    if (value == "rtdyld")
        return JITLinkerKind::RuntimeDyld;
    if (value == "jitlink")
        return JITLinkerKind::JITLink;
    return slabError("ECO_JIT_LINKER is '" + value.str() + "'; expected 'rtdyld' or 'jitlink'");
}

Expected<JITLinkerKind> selectJITLinker(std::optional<JITLinkerKind> requested) {
    JITLinkerKind kind = defaultJITLinker();
    if (requested) {
        kind = *requested;
    } else if (const char *e = std::getenv("ECO_JIT_LINKER"); e && *e) {
        auto parsed = parseJITLinker(e);
        if (!parsed)
            return parsed.takeError();
        kind = *parsed;
    }
#if defined(_WIN32)
    if (kind == JITLinkerKind::JITLink)
        return slabError("ECO_JIT_LINKER=jitlink is not supported on Windows");
#elif !defined(__linux__)
    if (kind == JITLinkerKind::JITLink)
        return slabError("ECO_JIT_LINKER=jitlink is not supported on this platform yet "
                         "(plans/eco-run-jit-11-jitlink.md, step 6)");
#endif
    return kind;
}

const char *jitLinkerName(JITLinkerKind kind) {
    return kind == JITLinkerKind::JITLink ? "jitlink" : "rtdyld";
}

std::unique_ptr<JITLinkMemoryManager> makeSlabJITLinkMemoryManager(CodeSlab &slab,
                                                                   SlabLayout layout,
                                                                   LinkRecord *record) {
    return std::make_unique<SlabMemoryManager>(slab, layout, record);
}

void LinkRecord::begin(StringRef objectName) {
    objectName_ = objectName.str();
    graphs_.clear();
}

LinkRecord::Graph *LinkRecord::find(StringRef graphName) {
    for (Graph &g : graphs_)
        if (g.name == graphName)
            return &g;
    return nullptr;
}

Error LinkRecord::checkComplete(unsigned graphs) const {
    if (graphs_.size() != graphs) {
        std::string names;
        for (const Graph &g : graphs_)
            names += (names.empty() ? "" : ", ") + g.name;
        return slabError("a link materialised " + std::to_string(graphs_.size()) + " graphs (" +
                         names + "), expected " + std::to_string(graphs));
    }
    for (const Graph &g : graphs_)
        if (!g.record.finalised)
            return slabError((g.name.empty() ? objectName_ : g.name) + " was not finalised");
    return Error::success();
}

void LinkRecord::graphStarted(StringRef graphName) {
    graphs_.push_back(Graph{graphName.str(), ObjectRecord(), {}});
}

void LinkRecord::finalised(StringRef graphName) {
    if (Graph *g = find(graphName))
        g->record.finalised = true;
}

void LinkRecord::sectionsAllocated(LinkGraph &G) {
    Graph *g = find(G.getName());
    if (!g)
        return;
    const bool machO = G.getTargetTriple().isOSBinFormatMachO();
    for (Section &sec : G.sections()) {
        if (sec.blocks().empty())
            continue;
        SectionRange range(sec);
        g->record.sections.push_back({sec.getName().str(), range.getStart().getValue(),
                                      range.getSize(), isExec(sec.getMemProt())});
    }
    for (Symbol *sym : G.defined_symbols()) {
        if (!sym->hasName())
            continue;
        StringRef name = *sym->getName();
        if (machO)
            name.consume_front("_");
        g->symbols.push_back({name.str(), sym->getAddress().getValue(), sym->getSize(),
                              isExec(sym->getBlock().getSection().getMemProt())});
    }
}

EHFrameMode classifyEHFrameSection(const uint8_t *start, size_t size, size_t *fdeCount) {
    size_t fdes = 0;
    bool oneGroup = true;
    const uint8_t *lastCie = nullptr;
    bool terminated = forEachEHRecord(start, start + size,
                                      [&](const uint8_t *rec, bool isFDE, const uint8_t *cie) {
                                          if (!isFDE) {
                                              lastCie = rec;
                                              return;
                                          }
                                          ++fdes;
                                          if (cie != lastCie)
                                              oneGroup = false;
                                      });
    if (fdeCount)
        *fdeCount = fdes;
    return terminated && oneGroup ? EHFrameMode::Section : EHFrameMode::PerFDE;
}

Error registerEHFrameSection(const uint8_t *start, size_t size) {
#if defined(__linux__)
    size_t fdes = 0;
    if (classifyEHFrameSection(start, size, &fdes) == EHFrameMode::Section) {
        __unw_add_dynamic_eh_frame_section(reinterpret_cast<uintptr_t>(start));
        gSection.fetch_add(1);
    } else {
        forEachEHRecord(start, start + size, [](const uint8_t *rec, bool isFDE, const uint8_t *) {
            if (isFDE)
                __unw_add_dynamic_fde(reinterpret_cast<uintptr_t>(rec));
        });
        gPerFDE.fetch_add(1);
    }
    gFdes.fetch_add(fdes);
    return Error::success();
#else
    (void)start;
    (void)size;
    return slabError("eco's JITLink unwind registration is Linux only");
#endif
}

Error deregisterEHFrameSection(const uint8_t *start, size_t size) {
#if defined(__linux__)
    if (classifyEHFrameSection(start, size, nullptr) == EHFrameMode::Section) {
        __unw_remove_dynamic_eh_frame_section(reinterpret_cast<uintptr_t>(start));
    } else {
        forEachEHRecord(start, start + size, [](const uint8_t *rec, bool isFDE, const uint8_t *) {
            if (isFDE)
                __unw_remove_dynamic_fde(reinterpret_cast<uintptr_t>(rec));
        });
    }
    gDeregistered.fetch_add(1);
    return Error::success();
#else
    (void)start;
    (void)size;
    return slabError("eco's JITLink unwind registration is Linux only");
#endif
}

EHFrameCounts ehFrameRegistrationCounts() {
    return {gSection.load(), gPerFDE.load(), gFdes.load(), gDeregistered.load()};
}

} // namespace eco::jit

// The two actions that the unwind plugin attaches to a graph. The memory manager runs
// them in this process. `data` and `size` are an address range in ORC's serialised form
// (SPS), and the result is an `Error` in that form.

/// Registers the `.eh_frame` section in the given range with `registerEHFrameSection`.
extern "C" shared::CWrapperFunctionBuffer eco_jit_register_eh_frame_section(const char *data,
                                                                            size_t size) {
    return shared::WrapperFunction<shared::SPSError(shared::SPSExecutorAddrRange)>::handle(
               data, size,
               [](ExecutorAddrRange r) {
                   return eco::jit::registerEHFrameSection(r.Start.toPtr<const uint8_t *>(),
                                                           r.size());
               })
        .release();
}

/// Deregisters the `.eh_frame` section in the given range with `deregisterEHFrameSection`.
extern "C" shared::CWrapperFunctionBuffer eco_jit_deregister_eh_frame_section(const char *data,
                                                                              size_t size) {
    return shared::WrapperFunction<shared::SPSError(shared::SPSExecutorAddrRange)>::handle(
               data, size,
               [](ExecutorAddrRange r) {
                   return eco::jit::deregisterEHFrameSection(r.Start.toPtr<const uint8_t *>(),
                                                             r.size());
               })
        .release();
}

namespace eco::jit {

Error addEcoLinkPlugins(ExecutionSession &, ObjectLinkingLayer &layer, LinkRecord &record) {
#if defined(__linux__)
    layer.addPlugin(std::make_shared<LinkRecordPlugin>(record));
    layer.addPlugin(std::make_shared<EHFrameRegistrationPlugin>(
        ExecutorAddr::fromPtr(&eco_jit_register_eh_frame_section),
        ExecutorAddr::fromPtr(&eco_jit_deregister_eh_frame_section)));
    return Error::success();
#else
    (void)layer;
    (void)record;
    return slabError("eco's JITLink layer is Linux only (plans/eco-run-jit-11-jitlink.md)");
#endif
}

} // namespace eco::jit
