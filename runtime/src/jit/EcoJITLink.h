//===- EcoJITLink.h - EcoJIT's JITLink layer on the code slab -------------===//
//
// `EcoJIT` (EcoJIT.h) links objects with RuntimeDyld or with JITLink
// (plans/eco-run-jit-11-jitlink.md, CGEN_105). These are the JITLink pieces,
// also used by the measuring tool `eco-jit-link-bench` (not shipped):
//
// - The linker choice: `selectJITLinker` (ECO_JIT_LINKER=rtdyld|jitlink, or
//   the platform default).
// - A JITLink memory manager over the engine's one code slab (M19), in two
//   layouts: packed (code from the slab's bottom, data from its top, as the
//   RuntimeDyld engine packs, so small units share pages; the engine's) and
//   page granular (one page-aligned reservation per object, the plan's
//   Design 3; measured, not used by the engine).
// - `LinkRecord` and its plugin: what one link produced (per graph: sections,
//   symbols, `.init_array`, finalisation), read after the lookup returns, as
//   `EcoJIT::linkObject` reads its RuntimeDyld memory manager's record.
// - Unwind registration of each object's `.eh_frame` with LLVM libunwind
//   (`__unw_add_dynamic_eh_frame_section`, or one FDE at a time), through an
//   allocation action of LLVM's EH-frame plugin. LLVM's own registrar calls
//   `__register_frame` once per section, which registers nothing with LLVM
//   libunwind.
//
// Links are serialised by the caller and each is one lookup on the calling
// thread: `LinkRecord` belongs to the link in progress. With the packed
// layout two links must never be in flight at once: one graph's finalisation
// seals pages another may still be fixing up.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_LINK_H
#define ECO_JIT_LINK_H

#include "CodeSlab.h"
#include "EcoJITTypes.h"

#include "llvm/ExecutionEngine/JITLink/JITLinkMemoryManager.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco::jit {

class LinkRecord;

// The linker when neither the caller nor ECO_JIT_LINKER chooses one: JITLink
// on Linux x86-64; RuntimeDyld elsewhere (macOS until a Mac run verifies
// JITLink there, step 6; Windows always).
JITLinkerKind defaultJITLinker();
// "rtdyld" or "jitlink"; anything else is an error naming ECO_JIT_LINKER.
llvm::Expected<JITLinkerKind> parseJITLinker(llvm::StringRef value);
// `requested` if set; else ECO_JIT_LINKER if set and not empty; else
// `defaultJITLinker()`. JITLink where eco has no JITLink layer (Windows,
// macOS before its Mac run) is an error.
llvm::Expected<JITLinkerKind> selectJITLinker(std::optional<JITLinkerKind> requested);
// Returns "rtdyld" or "jitlink".
const char *jitLinkerName(JITLinkerKind kind);

// Global definitions per data-unit object under JITLink (step 0's
// configuration B): JITLink's per-graph cost grows faster than linearly in
// the defined symbols when LLVM is built with assertions.
constexpr unsigned kJITLinkDataSliceGlobals = 2000;

// How the JITLink memory manager places an object in the code slab.
enum class SlabLayout {
    Packed,   // each segment packed: code from the bottom, data from the top (05's packed slab)
    Pages,    // one page-aligned reservation per object, each segment on pages of its own
};

// Returns a JITLink memory manager that takes all its memory from `slab` in
// `layout`, and tells `record` (if not null) when an allocation is finalised.
// Allocations are finalised alone and synchronously; nothing is ever given
// back to the slab. A full slab fails the link with `exhaustedMessage`. At
// most one allocation with code may be between `allocate` and
// `finalize`/`abandon`: a second one fails (CGEN_105, two graphs with code
// never in flight).
std::unique_ptr<llvm::jitlink::JITLinkMemoryManager>
makeSlabJITLinkMemoryManager(CodeSlab &slab, SlabLayout layout, LinkRecord *record);

/**
 * What one JITLink link produced, read after its lookup returns. Written on
 * the linking thread by the plugin `addEcoLinkPlugins` installs and by the
 * memory manager; one link at a time.
 */
class LinkRecord {
public:
    // One graph of the link, by its name (the object's buffer identifier).
    struct Graph {
        std::string name;
        ObjectRecord record;             // sections, finalised; unwindRegistered by the engine
        std::vector<JitSymbol> symbols;  // defined named symbols at their final addresses
    };

    // Before `addObjectFile`: forgets the previous link.
    void begin(llvm::StringRef objectName);
    // "a link materialised <n> graphs (<names>)" unless exactly `graphs`
    // graphs were linked (1: one object per link); "<name> was not
    // finalised" if a graph's memory was not finalised.
    llvm::Error checkComplete(unsigned graphs = 1) const;
    // The graphs of the link, in the order they started.
    const std::vector<Graph> &graphs() const { return graphs_; }
    std::vector<Graph> &graphs() { return graphs_; }

    // Called by the plugin and the memory manager on the linking thread.
    void graphStarted(llvm::StringRef graphName);
    void sectionsAllocated(llvm::jitlink::LinkGraph &G);
    void finalised(llvm::StringRef graphName);

private:
    Graph *find(llvm::StringRef graphName);

    std::string objectName_;
    std::vector<Graph> graphs_;
};

// Adds to `layer`, in this order: the record plugin (keeps `.llvm_stackmaps`
// and `.init_array` alive through pruning and fills `record` after fixups),
// then the EH-frame plugin whose actions register each object's `.eh_frame`
// with LLVM libunwind. Linux only; elsewhere an error.
llvm::Error addEcoLinkPlugins(llvm::orc::ExecutionSession &es,
                              llvm::orc::ObjectLinkingLayer &layer, LinkRecord &record);

// How an `.eh_frame` section is registered: as a whole, when it ends with a
// terminator inside its bounds and every FDE refers to the CIE seen last;
// one FDE at a time otherwise. `fdeCount` (if not null) gets the FDE count.
enum class EHFrameMode { Section, PerFDE };
EHFrameMode classifyEHFrameSection(const uint8_t *start, size_t size, size_t *fdeCount);
llvm::Error registerEHFrameSection(const uint8_t *start, size_t size);
llvm::Error deregisterEHFrameSection(const uint8_t *start, size_t size);

// Registration totals since the process started.
struct EHFrameCounts {
    uint64_t section = 0, perFDE = 0, fdes = 0, deregistered = 0;
};
EHFrameCounts ehFrameRegistrationCounts();

} // namespace eco::jit

#endif // ECO_JIT_LINK_H
