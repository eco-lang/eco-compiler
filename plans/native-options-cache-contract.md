---
status: partial
updated: 2026-12-03
remaining: "Observe final bootstrap, E2E, source-cache isolation, cache parity, linker and benchmark gates."
---

# Native options and cache contracts

Route backend cache/split policy through EcoConfig and per-job native options. Native policy must not
invalidate source artifacts. Diagnostic switches are observational and excluded from semantic stamps.
Preserve CLI > environment > project JSON > defaults. Reject unverifiable whole-MLIR signatures rather
than reuse a stale artifact. Keep guest argument and exit-status handling distinct from compiler errors.

The shared native-options contract is published in the external coordination notes. Package 2 owns the
cache implementation; Package 4 owns EcoBackendJob and split-option forwarding. This package owns C ABI,
kernel settings transport, CLI and build registration. Linux linker defaults change only with measured
link-phase evidence and stackmap/PIE/output-profile correctness.

Required gates: option precedence/hash regressions, source-cache stability, corrupt/stale signature
misses, guest arguments/status, all output profiles, bootstrap Stage 4b/8c, elm-tests, full E2E and
cache-enabled/disabled byte parity. Build and benchmark commands use the shared locked-build gate.


The previous whole-MLIR signature records source timestamps and dependency versions, but neither
compiler-content identity nor MLIR integrity. It cannot reject same-timestamp input replacement or
corrupted MLIR reliably, so this implementation removes its reuse path. This is a correctness fix
with an expected warm no-op frontend cost, not a claimed latency win. Reintroducing it requires a
complete content/producer/dependency proof and atomic artifact-plus-signature publication.

The native bridge preserves all guest exit statuses through a private readiness file. The child
publishes readiness only after compilation/materialization/initialization succeeds and immediately
before guest entry, so exit code 255 is not repurposed as a compiler error. The parent owns and
removes the unique file. No second mutator, fork, or global mutable compiler policy is introduced.


Linux linker evidence traces the BFD default to c14565e6: LLD rejects absolute stackmap
relocations in PIE unless text relocations are permitted. This is separate from the later
runtime-text layout script (4e531fff), supported by both BFD and LLD. Dev ELF outputs select
LLD and explicitly permit loader relocations with `-z notext`; they retain the allocated
stackmap section and existing placement/KEEP scripts. Release/static choices remain
conservative. The pinned LLVM distribution on this host contains no LLD executable, so the
same discovery checks its tools directory first and then the host PATH. Changes stay partial
until allocation-heavy GC-root checks, full E2E and the native fixed point pass.


A prelinked universal runtime object is not retained: doc 11 section 5.2 records no BFD
benefit from archives/grouped relocatable links, and no residual post-LLD cost has yet been
measured. Current application-dependent lazy extraction, selective whole-archive, constructor
order and COMDAT/weak resolution are not equivalent to forcing every member into an ET_REL.
The runtime-placement script also selects archive members, not a replacement plain object.
A future measured experiment must preserve those semantics and key resolved input contents,
order, profile, scripts and linker identity in the existing verified store.
