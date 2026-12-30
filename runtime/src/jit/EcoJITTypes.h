//===- EcoJITTypes.h - Linker-neutral JIT object events and hooks ---------===//
//
// The JIT can link machine code with either of two LLVM linkers, and code that
// only watches the JIT, such as a crash reporter or a profiler's symbol map,
// should not depend on which one ran. This header describes what the JIT made,
// and the moments at which a host is told about it, without naming an LLVM
// type.
//
// The JIT works on units. A unit is normally one or more functions that are lowered together, which means compiled
// from the program's intermediate form to one object file. The data unit is the exception: it holds the program's
// global definitions and no functions, and it can be lowered to several object files. An object is then linked:
// placed in memory at its final address, with its references resolved. Compile threads do this work. Compiled code
// calls a function of another unit through the function's slot, a word that holds the address such a call jumps to,
// so linked code is normally reached only once its address has been stored there. A direct call to a function of the
// same unit goes straight to the body in the same object. The stub block holds the slots and the short pieces of code
// that calls through them need.
//
// `ObjectRecord` is what a linker reports to the engine about one object.
// `JitObject` is what the engine then reports to each `JitObjectListener`.
// `CompileThreadHooks` tells a host which thread is working on what. The two
// enumerations at the end say which units are lowered before they are needed,
// and why a unit is being worked on.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TYPES_H
#define ECO_JIT_TYPES_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace eco::jit {

/// The LLVM linker an `EcoJIT` links objects with.
enum class JITLinkerKind : uint8_t { RuntimeDyld, JITLink };

/// One symbol an object defines, at its final address.
struct JitSymbol {
    std::string name;
    uint64_t address = 0, size = 0;   ///< `size` is in bytes; 0 can mean that it is not known.
    /// The symbol names code. RuntimeDyld objects set it for function symbols,
    /// and JITLink objects for symbols in an executable section.
    bool code = false;
};

/// One linked object, or the stub block, with its final address ranges and
/// symbols.
///
/// The engine writes the stub block itself, and it is named
/// `<eco stub object>`. The addresses are plain numbers. They stay valid until
/// the engine is destroyed, however long this description of them is kept.
struct JitObject {
    std::string name;
    std::vector<std::pair<uint64_t, uint64_t>> code, data;   ///< [start, end) address ranges.
    std::pair<uint64_t, uint64_t> initArray{0, 0};           ///< `.init_array`, [start, end); {0, 0} if none.
    std::vector<JitSymbol> symbols;
};

/// What the linker did with one object: where it put the sections it placed in
/// memory, and which of the steps that make the object usable have run.
///
/// The engine reads it after a link to decide whether the object may be used.
struct ObjectRecord {
    /// One section of the object, at its final address.
    struct Section {
        std::string name;
        uint64_t address = 0, size = 0;
        bool code = false;   ///< The section is executable.
    };
    std::vector<Section> sections;
    /// The object's unwind data was handed to the unwinder. Under JITLink this
    /// is inferred from a process-wide count, so a registration by another
    /// engine during the link can set it, and it stays false for an object
    /// linked by `EcoJIT::linkDataObjects`.
    bool unwindRegistered = false;
    bool finalised = false;          ///< The object's memory has its final protection.
};

/// A receiver of the objects the engine links or writes.
///
/// `EcoJITOptions::objectListeners` registers listeners. The engine keeps plain
/// pointers to them and does not own them, so a listener must outlive the
/// engine's last link.
struct JitObjectListener {
    virtual ~JitObjectListener() = default;
    /// Receives one object. For a linked object, the call comes before the
    /// engine stores an address inside it in any slot. The engine can still
    /// refuse the object afterwards, and then no slot is given such an address.
    ///
    /// The call is made on the thread that links the object, or for the stub
    /// block on the thread that called `LazyEngine::start`. One `LazyEngine`
    /// makes these calls one at a time, but not always on the same thread.
    /// `object` is valid only during the call, so an implementation must copy
    /// whatever it keeps. An implementation must not make the engine link
    /// anything, because the engine can hold its link lock during the call. The
    /// program can be waiting for the call to return.
    virtual void objectLinked(const JitObject &object) = 0;
};

/// Functions a host supplies to follow the engine's threads and the work they
/// do. A null member is skipped.
///
/// The thread hooks run on compile threads and also on some of the engine's
/// other background threads, such as the one that looks for hot units. The unit
/// hooks run on compile threads only, and several threads can call them at
/// once.
///
/// A hook must not block, allocate on the Elm heap or call into the engine. The
/// exception is `currentLoweringReason`, which `unitBegins` may call.
struct CompileThreadHooks {
    void (*threadStarted)() = nullptr;                       ///< Called on a new thread, before its work.
    /// Called on the thread after its work. A thread that is parked for ever
    /// after a fatal error calls neither this nor `unitEnds`.
    void (*threadEnding)() = nullptr;
    /// Called when a thread begins a piece of work, normally lowering or linking
    /// a unit. A unit that is lowered and linked at different times gets a pair
    /// of calls for each.
    ///
    /// `rootFunction` is not null. It names the work: a unit's first function,
    /// `<data unit>`, a loop entry, or `kTierSplitFactsName` of `EcoTiering.h`.
    /// The string must not be used after the matching `unitEnds`, because a loop
    /// entry's name is freed then.
    void (*unitBegins)(const char *rootFunction) = nullptr;
    /// Called when that work ends. Work that runs out of memory can end without this call, and if it was work on a
    /// loop entry, the name given to `unitBegins` is freed all the same.
    void (*unitEnds)() = nullptr;
};

/// Which units compile threads lower ahead of their first call, while the
/// program runs.
///
/// Under `Plan` and `Refs`, units given to `UnitScheduler::seedSpeculation` come
/// first. How much is lowered ahead is limited, as `EcoSpeculation.h` describes.
enum class SpeculatePolicy : uint8_t {
    Default,   ///< No choice was made. `resolveSpeculatePolicy` replaces it with one of the others.
    Off,
    Plan,   ///< Units in the order of the unit plan.
    /// Units that linked units, or seeded units already lowered, refer to,
    /// directly or through other units. The first step follows every kind of
    /// reference, and later steps follow direct calls. A reference to a unit
    /// that holds only closure wrappers counts as a reference to the units those
    /// wrappers refer to. Among units reached from first calls, those reached
    /// from the latest come first, and among them the nearest. Units reached
    /// from a seeded unit that was lowered ahead come before those.
    Refs,
};

/// Returns the spelling of `p` on the command line, or "default" for `Default`,
/// which `parseSpeculatePolicy` does not accept. The string is a literal, valid
/// for the whole run.
inline const char *speculatePolicyName(SpeculatePolicy p) {
    switch (p) {
    case SpeculatePolicy::Default: return "default";
    case SpeculatePolicy::Off: return "off";
    case SpeculatePolicy::Plan: return "plan";
    case SpeculatePolicy::Refs: return "refs";
    }
    return "default";
}

/// Reads a policy from `text`, which must be "off", "plan" or "refs". Returns
/// false for anything else and leaves `out` unchanged.
inline bool parseSpeculatePolicy(const std::string &text, SpeculatePolicy &out) {
    if (text == "off") {
        out = SpeculatePolicy::Off;
        return true;
    }
    if (text == "plan") {
        out = SpeculatePolicy::Plan;
        return true;
    }
    if (text == "refs") {
        out = SpeculatePolicy::Refs;
        return true;
    }
    return false;
}

/// Why a compile thread is working on a unit.
///
/// `currentLoweringReason` returns the calling thread's reason, which is normally
/// `Start` on a thread that is doing no such work.
enum class LowerReason : uint8_t {
    /// Lowered before `main`, in a run that lowers other units on their first
    /// call. Start-up needs the unit, or it holds a function that cannot be
    /// called lazily.
    Start,
    Eager,         ///< Lowered before `main` because the run lowers every unit then.
    Demand,        ///< Needed by a first call. Linking a unit that was lowered ahead has this reason too.
    Speculative,   ///< Lowered ahead of any call. The object is kept, unlinked, until a first call needs it.
    /// The unit is compiled again at a higher optimisation level, or its object at that level comes from the unit
    /// cache. Work on an entry into one of its loops has this reason too, and so does the work named
    /// `kTierSplitFactsName`, although it compiles no unit.
    TierUp,
};

} // namespace eco::jit

#endif // ECO_JIT_TYPES_H
