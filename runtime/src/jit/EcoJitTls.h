//===- EcoJitTls.h - Inline TLS for JIT code ------------------------------===//
//
// AOT code reaches two per-thread runtime words without a call, through
// initial-exec TLS: the nursery bump state `eco_tl_bump_state` (HEAP_034) and
// the shadow root-stack cursor `eco_tl_root_sp`. JIT code may do the same on
// a host where the words sit at link-time constant offsets from the thread
// pointer and the engine links with JITLink (CGEN_104 JitHostTls,
// plans/eco-run-jit-12-tls-fast-paths.md):
//
// - `hostTlsOffsets` reads the static linker's own offsets of the two words,
//   and `checkHostTlsOffsets` checks them on the calling thread.
// - `rewriteInlineTlsRelocations` turns each initial-exec reference of a unit
//   object (`R_X86_64_GOTTPOFF`, which JITLink rejects and RuntimeDyld binds
//   wrongly) into a plain GOT load (`R_X86_64_GOTPCREL`); the engine defines
//   both names as absolute symbols whose values are the offsets, so the GOT
//   slot holds the offset exactly as the static linker's would.
// - `decideHostTls` decides once per run whether the engine and the lowering
//   use the form (Linux x86-64 ELF, JITLink, not ECO_JIT_TLS=0).
//
// Everywhere else JIT code keeps the call form (`eco_bump_state()` and the
// `eco_gc_*stack_range*` calls, CGEN_103).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TLS_H
#define ECO_JIT_TLS_H

#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace eco {
struct EcoJITOptions;
}

namespace eco::jit {

// The static-TLS offsets of the two words, relative to the thread pointer
// (%fs:0).
struct HostTlsOffsets {
    int64_t bumpState = 0;   // eco_tl_bump_state
    int64_t rootSp = 0;      // eco_tl_root_sp
};

// Returns the host executable's own initial-exec offsets, or empty where there
// is no form (not x86-64 ELF, or a static musl build without
// ECO_JIT_TLS_MUSL).
std::optional<HostTlsOffsets> hostTlsOffsets();

// Reads only: returns an error unless thread pointer + offset is each word's
// address on the calling thread.
llvm::Error checkHostTlsOffsets(const HostTlsOffsets &offsets);

// Rewrites each accepted R_X86_64_GOTTPOFF against the two names (only
// `movq disp(%rip), %reg` with addend -4) into R_X86_64_GOTPCREL, and refuses
// every other relocation against them, every other thread-local relocation
// or symbol, and any definition of the two names, naming the object, the
// relocation type or definition, the symbol and the place. Returns the same
// buffer, uncopied, when there is nothing to rewrite (and for a buffer that
// is not an ELF64 little-endian x86-64 object); otherwise a patched copy.
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
rewriteInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer> object);

// For an engine without host TLS offsets (RuntimeDyld, macOS, Windows, a
// JITLink engine with the form off, any direct EcoJIT::create caller): refuses
// every relocation against the two names or against any thread-local symbol,
// every thread-local symbol and every thread-local section, naming them as
// `rewriteInlineTlsRelocations` does, so such an object can never link
// silently wrong (the 12 review's T2). Returns the same buffer otherwise.
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
refuseInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer> object);

// Lowering and linking must agree on inline TLS: an error unless
// `jitInlineTls` equals whether `hostTls` has offsets (loadProgram's check).
llvm::Error checkInlineTlsAgreement(bool jitInlineTls,
                                    const std::optional<HostTlsOffsets> &hostTls);

// Returns whether an engine built from `engine` may run inline-TLS objects,
// and with which offsets. `ecoJitTls` is the value of ECO_JIT_TLS (null when
// unset). When the result is empty, `offReason` (optional) gets the reason.
// Deterministic within a process.
std::optional<HostTlsOffsets> decideHostTlsWith(const eco::EcoJITOptions &engine,
                                                const char *ecoJitTls, std::string *offReason);
// decideHostTlsWith(engine, <ECO_JIT_TLS>, offReason), with ECO_JIT_TLS read
// once per process (exactly "0" turns the form off).
std::optional<HostTlsOffsets> decideHostTls(const eco::EcoJITOptions &engine,
                                            std::string *offReason);

} // namespace eco::jit

#endif // ECO_JIT_TLS_H
