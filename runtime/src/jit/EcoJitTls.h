//===- EcoJitTls.h - Inline TLS for JIT code ------------------------------===//
//
// To allocate, and to record an argument array for the collector, compiled code needs a word that the runtime keeps
// per thread. This component lets JIT code access the two words directly, where it would otherwise call runtime
// functions.
//
// The words are the thread-local variables `eco_tl_bump_state`, for allocating in the nursery, and
// `eco_tl_root_sp`, the cursor of the shadow root stack. *Inline TLS* is the direct access: the code gets the
// variable's offset from the thread pointer, and reaches the variable by adding the two. The alternative, the
// *call form*, calls `eco_bump_state` and the `eco_gc_*stack_range*` functions.
//
// Inline TLS rests on two facts:
//
// - In a supported host, each word is at the same offset from the thread pointer on every thread, because it is in
//   the block of thread-local storage that is laid out when the program starts. `hostTlsOffsets` reads the
//   offsets, and `checkHostTlsOffsets` tests them on the calling thread.
// - An x86-64 ELF object asks for such an offset with the relocation `R_X86_64_GOTTPOFF`, which names an entry of
//   the global offset table (GOT) that holds it. JITLink rejects that relocation, and RuntimeDyld binds it to a
//   wrong value without an error. `rewriteInlineTlsRelocations` therefore turns it into `R_X86_64_GOTPCREL`, which
//   names an ordinary GOT entry holding a symbol's value. `EcoJIT::registerSymbols` defines the two names as
//   absolute symbols whose values are the offsets, not addresses, so the entry holds the offset.
//
// Code lowered for inline TLS works only in an engine that has the offsets. `decideHostTls` makes the choice, and
// `checkInlineTlsAgreement` tests that lowering and engine made the same one. An engine without the offsets passes
// its objects through `refuseInlineTlsRelocations`, so that inline TLS in a 64-bit x86-64 ELF object is an error with
// either linker.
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

/// The distance in bytes from the thread pointer (the address held at `%fs:0`) to each of the two words. Adding one
/// to a thread's own thread pointer gives the address of that thread's word. The zeros of a default-made
/// object are placeholders.
struct HostTlsOffsets {
    int64_t bumpState = 0;   ///< The offset of `eco_tl_bump_state`.
    int64_t rootSp = 0;      ///< The offset of `eco_tl_root_sp`.
};

/// Returns the offsets that the running program itself uses for the two words, or empty if this build does not
/// support inline TLS. The supported builds are x86-64 ELF with glibc, and x86-64 ELF with static musl if it was
/// configured with `ECO_JIT_TLS_MUSL`. The offsets are not checked; `checkHostTlsOffsets` does that.
std::optional<HostTlsOffsets> hostTlsOffsets();

/// Returns an error unless adding `offsets` to the calling thread's thread pointer gives the addresses of that
/// thread's two words. It neither reads nor changes the words, and says nothing about any other thread. In a build
/// that does not support inline TLS it always returns an error.
llvm::Error checkHostTlsOffsets(const HostTlsOffsets &offsets);

/// Prepares `object` for an engine that has the host's offsets, by turning inline-TLS references to the two words from
/// `R_X86_64_GOTTPOFF` into `R_X86_64_GOTPCREL`. No instruction is changed.
///
/// Relocations are read from `SHT_REL` and `SHT_RELA` sections only. A reference is accepted only if its addend is -4,
/// it is in an executable section, and it is the displacement of `movq disp(%rip), %reg` or `addq disp(%rip), %reg`.
/// An error is returned for any other relocation in those sections against the two names, for a definition of either
/// name, for a relocation against any other thread-local symbol, for any other thread-local symbol, defined or not,
/// and for a thread-local section. The error names the object, what was found, the symbol or section, and the place.
/// An object that cannot be read is an error too.
///
/// Returns the same buffer if there is nothing to rewrite, which includes a buffer that is not a 64-bit
/// little-endian x86-64 ELF object. Otherwise the result is a patched copy with the same identifier. `object` must
/// not be null, and is destroyed on an error.
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
rewriteInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer> object);

/// Checks `object` for an engine that does not have the host's offsets, which code that uses inline TLS needs.
///
/// Returns an error for everything `rewriteInlineTlsRelocations` refuses, and also for the references it would
/// rewrite and for an undefined symbol with either of the two names. Otherwise returns the same buffer. A buffer that
/// is not a 64-bit little-endian x86-64 ELF object is returned unchecked. `object` must not be null, and is destroyed
/// on an error.
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
refuseInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer> object);

/// Returns an error unless lowering and engine agree on inline TLS. `jitInlineTls` is whether the code was lowered to
/// use it, and `hostTls` is what the engine is given, empty for an engine without it.
llvm::Error checkInlineTlsAgreement(bool jitInlineTls,
                                    const std::optional<HostTlsOffsets> &hostTls);

/// Returns the offsets to give an engine made from `engine`, or empty if its code must use the call form.
///
/// The result is empty if `ecoJitTls` is exactly "0", if the engine would not link with JITLink or its linker cannot
/// be chosen, if this build does not support inline TLS, or if the offsets failed `checkHostTlsOffsets`. `ecoJitTls`
/// stands for the value of the environment variable `ECO_JIT_TLS`, and is null when that is unset. `offReason` may be
/// null. If it is not, it receives the reason for an empty result, and is left alone otherwise.
///
/// Of `engine` only `linker` is used. `selectJITLinker` interprets it, so when it is empty the answer also depends on
/// `ECO_JIT_LINKER` at the time of the call. The offsets are read and checked once per process, on the first thread
/// whose call gets that far. A thread that is to run the code must check them for itself.
std::optional<HostTlsOffsets> decideHostTlsWith(const eco::EcoJITOptions &engine,
                                                const char *ecoJitTls, std::string *offReason);
/// Does what `decideHostTlsWith` does, `offReason` included, with the value of the environment variable `ECO_JIT_TLS`.
/// The variable is read once per process, so a later change to it has no effect.
std::optional<HostTlsOffsets> decideHostTls(const eco::EcoJITOptions &engine,
                                            std::string *offReason);

} // namespace eco::jit

#endif // ECO_JIT_TLS_H
