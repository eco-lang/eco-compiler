//===- EcoJITTypes.h - Linker-neutral JIT object events and hooks ---------===//
//
// The JIT links objects with RuntimeDyld or JITLink
// (plans/eco-run-jit-11-jitlink.md). What the rest of eco learns about a
// linked object, and the hooks it gets on compile threads, are described here
// without any LLVM type, so a listener (perf maps, crash reports, debugger
// registration, plans/eco-run-jit-15-tooling-and-release.md) works with either
// linker (M28, plans/eco-run-jit-05-lazy-engine.md Design 11).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TYPES_H
#define ECO_JIT_TYPES_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace eco::jit {

// The linker an `EcoJIT` links objects with (plans/eco-run-jit-11-jitlink.md;
// ECO_JIT_LINKER, `selectJITLinker` in EcoJITLink.h).
enum class JITLinkerKind : uint8_t { RuntimeDyld, JITLink };

/**
 * One symbol an object defines, at its final address.
 */
struct JitSymbol {
    std::string name;
    uint64_t address = 0, size = 0;
    bool code = false;          // in an executable section
};

/**
 * One object the engine made reachable: a linked unit, the data unit, or the
 * stub block (`<eco stub object>`), with its final ranges and symbols.
 */
struct JitObject {
    std::string name;
    std::vector<std::pair<uint64_t, uint64_t>> code, data;   // [start, end) ranges
    std::pair<uint64_t, uint64_t> initArray{0, 0};           // `.init_array`, [start, end)
    std::vector<JitSymbol> symbols;
};

/**
 * What the linker did for one object, recorded by the engine itself (not
 * through the linker's listener timing): every allocated section with its
 * final address, and whether unwind registration and finalisation ran. 11's
 * JITLink layer fills the same record from its link graph.
 */
struct ObjectRecord {
    struct Section {
        std::string name;
        uint64_t address = 0, size = 0;
        bool code = false;
    };
    std::vector<Section> sections;   // every allocated section of the one object
    bool unwindRegistered = false;   // registerEHFrames (RuntimeDyld) or the EH-frame plugin ran
    bool finalised = false;          // finalizeMemory ran: protections set, caches invalidated
};

/**
 * Told about each object the engine links or writes, once, before any slot
 * points into it.
 */
struct JitObjectListener {
    virtual ~JitObjectListener() = default;
    // Called on a compile thread (or the loading thread before main), one
    // object at a time, before any slot points into the object. The data
    // stays valid for the engine's life.
    virtual void objectLinked(const JitObject &object) = 0;
};

/**
 * Hooks on the engine's compile threads (15's shape). Null members are
 * skipped. They must not call into the engine, allocate on the Elm heap or
 * block (M33e).
 */
struct CompileThreadHooks {
    void (*threadStarted)() = nullptr;                       // first thing on a new compile thread
    void (*threadEnding)() = nullptr;                        // last thing before it ends
    // A name alive for the run: the unit's head function, or, around the one
    // piece of tier work that is no unit's, `kTierSplitFactsName` (EcoTiering.h).
    void (*unitBegins)(const char *rootFunction) = nullptr;
    void (*unitEnds)() = nullptr;                            // after publication, or failure
};

/**
 * Which units idle compile threads lower ahead of their first call
 * (plans/eco-run-jit-06-speculative-lowering.md, Design 5). `Default` is "not
 * given": `resolveSpeculatePolicy` turns it into the environment's or
 * `kDefaultSpeculatePolicy`.
 */
enum class SpeculatePolicy : uint8_t {
    Default,
    Off,    // nothing is lowered ahead
    Plan,   // every unit not yet started, in unit plan order
    Refs,   // the units the units called so far refer to, nearest the latest call first
            // (by any reference one step out, by direct calls beyond; closure-wrapper
            // units transparent: buildSpeculationRefs, EcoUnitPlan.h)
};

// Returns the policy's switch spelling: "off", "plan" or "refs" ("default"
// for Default).
inline const char *speculatePolicyName(SpeculatePolicy p) {
    switch (p) {
    case SpeculatePolicy::Default: return "default";
    case SpeculatePolicy::Off: return "off";
    case SpeculatePolicy::Plan: return "plan";
    case SpeculatePolicy::Refs: return "refs";
    }
    return "default";
}

// Parses a policy's switch spelling ("off", "plan" or "refs"); false for
// anything else.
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

/**
 * Why a compile thread is making a unit (15's crash report and tooling read
 * it through `currentLoweringReason()`).
 */
enum class LowerReason : uint8_t {
    Start,         // a start-up or pinned unit, before main
    Eager,         // a unit lowered before main in eager mode
    Demand,        // a first call
    Speculative,   // lowered ahead of any call, and held until one
    TierUp,        // a published unit lowered again at the tier-up level (HEAP_106)
};

} // namespace eco::jit

#endif // ECO_JIT_TYPES_H
