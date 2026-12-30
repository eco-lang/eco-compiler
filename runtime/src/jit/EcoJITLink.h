//===- EcoJITLink.h - EcoJIT's JITLink layer on the code slab -------------===//
//
// JITLink is one of the two LLVM linkers that the JIT can place object files in
// memory with; the other is RuntimeDyld. On its own JITLink does not know the
// code slab, the one range of addresses that all JIT memory comes from
// (CodeSlab.h). It drops the sections that nothing refers to, and it does not
// report where it put things. This component supplies what is missing, and
// chooses between the two linkers.
//
// JITLink works on a *graph*, its form in memory of one object file. It drops
// the parts of the graph that nothing needs, asks a memory manager for memory,
// copies the contents there and resolves the references (the *fixups*). Then
// the memory is *finalised*: it gets its final protection, and the actions that
// plugins attached to the graph run. A link is one request to JITLink, and it
// can take in several graphs. The parts here fit into those steps:
//
// - `makeSlabJITLinkMemoryManager` makes the memory manager, which takes memory
//   from the code slab.
// - `addEcoLinkPlugins` installs two plugins. One keeps the stack maps, which
//   the garbage collector reads, and the initialisers, which are pointers to
//   functions to call before the object is used, although nothing refers to
//   them, and writes down what each graph became. The other registers the
//   object's unwind data, its `.eh_frame` section, with LLVM libunwind.
// - `LinkRecord` is where the first plugin and the memory manager write. The
//   caller reads it after the link.
//
// Unwind data tells an unwinder how to get from the frame of a function to the
// frame of its caller. It needs a registration of its own because the one LLVM
// supplies passes the start of the section to `__register_frame`. In LLVM
// libunwind that function takes one FDE, the record that describes one function.
// A section starts with a CIE, a record that FDEs share, so nothing would be
// registered.
//
// The caller must run one link at a time for each `LinkRecord`, which has no
// lock. A link may hold several graphs without code but only one with code:
// packed code of two graphs can share a page, and finalising one graph takes
// away the right to write to that page while the other may still need it.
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

/// Returns the linker to use when nothing else chooses one: JITLink on Linux
/// x86-64, RuntimeDyld elsewhere.
JITLinkerKind defaultJITLinker();
/// Reads a linker from `value`, which must be "rtdyld" or "jitlink". Anything
/// else, the empty string included, gives an error that names the environment
/// variable `ECO_JIT_LINKER`.
llvm::Expected<JITLinkerKind> parseJITLinker(llvm::StringRef value);
/// Returns the linker to use: `requested` if it holds a value, else the one that
/// the environment variable `ECO_JIT_LINKER` names, else `defaultJITLinker()`.
///
/// An empty variable counts as unset, and the variable is not read when
/// `requested` holds a value. Returns an error if the variable is read and
/// `parseJITLinker` refuses it, or if the choice is JITLink on a system other
/// than Linux.
llvm::Expected<JITLinkerKind> selectJITLinker(std::optional<JITLinkerKind> requested);
/// Returns the name of `kind` as `parseJITLinker` reads it. The string is a
/// literal, valid for the whole run.
const char *jitLinkerName(JITLinkerKind kind);

/// The most global definitions that one object of the data unit holds on average
/// under JITLink, unless the load options say otherwise. One object can hold
/// more, because a hash of its name decides which object a global goes to.
///
/// The data unit, which holds the program's globals, is cut up because the time
/// JITLink spends on a graph grows faster than its number of symbols when LLVM is
/// built with assertions.
constexpr unsigned kJITLinkDataSliceGlobals = 2000;

/// How the JITLink memory manager places a graph in the code slab. A graph is
/// placed as segments, each the sections that share a protection and a lifetime.
enum class SlabLayout {
    /// Executable segments come from `CodeSlab::allocateCode` and the others from
    /// `CodeSlab::allocateData`, so small graphs share pages. Finalising leaves
    /// all data writable, read-only sections included.
    Packed,
    /// Each graph gets one block from `CodeSlab::allocate`, with every segment on
    /// pages of its own and under its own protection. No link window may be open
    /// on the slab, as that function requires.
    Pages,
};

/// Creates a JITLink memory manager that takes all its memory from `slab`, placed
/// as `layout` says. It marks each graph in `record` as finalised once the graph's
/// finalisation has succeeded. `record` may be null, and then nothing is recorded.
///
/// The manager keeps `slab` and `record`, which must outlive it and every
/// allocation it made. Its functions call back before they return.
///
/// If the slab does not supply the memory, the link fails with the slab's
/// `exhaustedMessage`. A graph with code also fails while another graph with code
/// is allocated but neither finalised nor abandoned. In an open link window only
/// one graph with code may be linked, even if the first is finalised by then; the
/// manager does not check that. `CodeSlab::allocateCode` gives the reason.
///
/// No memory goes back to the slab. The code of a graph that is abandoned, or whose
/// allocation fails partway, is overwritten with bytes 0xcc, a breakpoint
/// instruction on x86-64. Deallocating only runs the graph's
/// deallocation actions, such as removing its unwind data from the unwinder.
std::unique_ptr<llvm::jitlink::JITLinkMemoryManager>
makeSlabJITLinkMemoryManager(CodeSlab &slab, SlabLayout layout, LinkRecord *record);

/// What is known of one link: a description of each graph that it started.
///
/// The caller calls `begin`, runs the link, and then calls `checkComplete` and
/// reads `graphs`. During the link the plugin that `addEcoLinkPlugins` installs and
/// the memory manager write to the record. It has no lock, so nothing else may
/// read or write it until the link has ended.
///
/// Graphs are found by name. If two graphs of a link have the same name, what is
/// recorded later all goes to the first, so `checkComplete` fails.
class LinkRecord {
public:
    /// One graph of the link.
    struct Graph {
        std::string name;                ///< The name JITLink gives the graph: the object's buffer identifier.
        ObjectRecord record;             ///< `unwindRegistered` is not set here.
        std::vector<JitSymbol> symbols;  ///< The symbols that the graph defines and that have a name.
    };

    /// Starts the record of a new link and forgets the previous one. It must be
    /// called before the link starts. If `checkComplete` reports that a graph without a
    /// name was not finalised, the error names `objectName` instead.
    void begin(llvm::StringRef objectName);
    /// Returns an error unless the link started exactly `graphs` graphs and all of
    /// them were finalised. The error lists the names of the graphs if their number
    /// is wrong, and otherwise names the first one that was not finalised.
    llvm::Error checkComplete(unsigned graphs = 1) const;
    /// Returns the graphs of the link, in the order they started, which need not be
    /// the order in which the caller added the objects. The reference is valid as
    /// long as this record. The elements are valid until the next `begin` or
    /// `graphStarted`.
    const std::vector<Graph> &graphs() const { return graphs_; }
    /// Returns the same graphs as the `const` overload, so that the caller can move
    /// their contents out.
    std::vector<Graph> &graphs() { return graphs_; }

    // Called during the link by the plugin and the memory manager.

    /// Adds an empty description of a graph that JITLink is about to link.
    void graphStarted(llvm::StringRef graphName);
    /// Records the sections of `G` that still have blocks and its named symbols, at
    /// their final addresses. `G` must have its memory. The extent of
    /// a section runs from its first block to the end of its last. Under Mach-O the
    /// leading underscore of a symbol's name is removed. Does nothing if no started
    /// graph has the name of `G`.
    void sectionsAllocated(llvm::jitlink::LinkGraph &G);
    /// Records that the graph's memory is finalised. Does nothing if no started graph
    /// has that name.
    void finalised(llvm::StringRef graphName);

private:
    /// Returns the first graph of that name, or null if there is none. The pointer is
    /// valid until `graphs_` changes.
    Graph *find(llvm::StringRef graphName);

    std::string objectName_;
    std::vector<Graph> graphs_;
};

/// Adds eco's two plugins to `layer`, for every link it makes from now on. On
/// systems other than Linux it adds nothing and returns an error.
///
/// The first plugin keeps the stack map section and the initialiser sections, such
/// as `.init_array`, although nothing in the object refers to them, and describes
/// each graph in `record`. A link fails if a graph's stack map section is in more
/// than one block. The second plugin registers each object's `.eh_frame` with
/// `registerEHFrameSection` when its memory is finalised, and removes it with
/// `deregisterEHFrameSection` when that memory is deallocated.
///
/// The first plugin keeps a reference to `record`, which must outlive `layer`. `es`
/// is not used.
llvm::Error addEcoLinkPlugins(llvm::orc::ExecutionSession &es,
                              llvm::orc::ObjectLinkingLayer &layer, LinkRecord &record);

/// How an `.eh_frame` section is registered with LLVM libunwind: with one call for
/// the whole section, or with one call for each of its FDEs.
enum class EHFrameMode { Section, PerFDE };
/// Returns how to register the `.eh_frame` section of `size` bytes at `start`.
///
/// The section can be registered as a whole if a terminator, a record of length 0,
/// follows its records within `size` bytes, and if each FDE refers to the CIE that
/// most recently precedes it. Otherwise the answer is `PerFDE`.
///
/// If `fdeCount` is not null, it receives the number of FDEs up to the terminator. If
/// there is none, it counts up to the end of the section, or up to the first record that
/// runs past the end or has a length that is not supported.
EHFrameMode classifyEHFrameSection(const uint8_t *start, size_t size, size_t *fdeCount);
/// Registers the `.eh_frame` section of `size` bytes at `start` with LLVM libunwind, in
/// the way that `classifyEHFrameSection` returns, and adds it to the counts. The
/// section must have its final contents, and must stay in place and unchanged until it
/// is deregistered.
///
/// On systems other than Linux it returns an error and does nothing. On Linux it always
/// succeeds, but it stops at a record that is malformed or uses the 64-bit length form,
/// and neither reports that record nor registers it and those after it.
llvm::Error registerEHFrameSection(const uint8_t *start, size_t size);
/// Undoes `registerEHFrameSection` for the same `start` and `size`. The section must still
/// be readable and have the same contents, because they are read again to find what
/// was registered. On Linux it always succeeds. On other systems it returns an error and
/// does nothing.
llvm::Error deregisterEHFrameSection(const uint8_t *start, size_t size);

/// Counts of the `.eh_frame` sections and FDEs that this process has registered, and of
/// the sections that it has deregistered, through the functions above, in all its
/// engines together.
struct EHFrameCounts {
    /// `section` counts the sections registered as a whole and `perFDE` those registered one
    /// FDE at a time. `fdes` counts the FDEs in both kinds, and `deregistered` the sections of
    /// both kinds that were deregistered.
    uint64_t section = 0, perFDE = 0, fdes = 0, deregistered = 0;
};
/// Returns the counts so far. Each is read on its own, so while another thread registers
/// a section they may not agree with each other.
EHFrameCounts ehFrameRegistrationCounts();

} // namespace eco::jit

#endif // ECO_JIT_LINK_H
