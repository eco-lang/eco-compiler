---
status: partial
updated: 2026-12-13
remaining: "ValueHash is about 4.1 s of the self-compile against the 2 s target (design_docs/jvm-backend/strings-bytes-lists.md §4 3.2); no work planned"
---

# JVM phase 5 — 06: hash intrinsics

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H5, H10). Research: RC (ops,
signatures, helper list, risks, test plan).

1. Java: `eco.runtime.HashOps` (or in `ValueHash`): `mixInt(JJ)J`, `mixFloat(JD)J`, `mixChar(JI)J`,
   `mixBool(JZ)J`, `mixBoolWord`, `mixString`, `mixHashed`, `mixMarker`, `finish(J)J`,
   `walk(JJLjava/lang/Object;I)J` (items and state packed; unpack with care for sign). Each a few
   dozen bytes. `ValueHash` without pattern switches, split under 325 bytes on the hot path.
2. Hash slot: `<Layout>$H` subclasses for layouts constructed with `hash_slot`; `FNV.hashed` /
   `eco.hashed.view` fill and read it; fill without recursion (explicit stack as native
   `fillSlots`); top-level-only rule.
3. C++: lower `eco.hash.mix`, `eco.hash.finish`, `eco.hash.walk` (two results), `eco.hashed.value`,
   `eco.hashed.view`, `hash_slot` constructs; `ECO_HASH_INLINE=0` honoured.
4. Fixtures: lowering `hash-mix`, `hash-walk`, `hashed-view`, `hashed-worker`; dialect `hash-ops`;
   a randomised self-test that chains, `walk` and slots equal `ValueHash` (including -0.0, Empty,
   negative ints, nested slotted objects).
5. Ask plan 05 for the flip; then the 33 hash E2E tests, the full tier, and bootstrap.

## Done when

The flags are on in the profile, all gates pass, and `Mono.hashChild`-style keys read a slot
(JFR: `ValueHash` under 2 s of the self-compile).

## As built (2026-12-13)

Built: `jvm/kernel/src/eco/kernel/eco/HashOps.java` (the typed helpers), `ValueHash` without pattern
switches (instanceof chains, split under 325 bytes), `runtime/src/codegen/jvm/EcoToJvmHash.cpp` (every
op, `ECO_HASH_INLINE=0` honoured), the `$H` subclasses in `EcoToJvmShapes.cpp` with the interface
`eco.runtime.HashSlot`, fixtures `hash`, `hash-mix`, `hash-walk`, `hashed-view`, `hashed-worker` and
dialect `hash-ops`, and `HashOpsTest` (randomised chains against the walker). The profile flip is in and
every gate passes with it, bootstrap included. Invariants JVM_HASH_001, JVM_HASH_002.

Differs from the plan: the slot is filled from one walk of the top-level object (no explicit-stack fill
of nested slots: the walker never trusts a nested slot anyway); `eco.hashed.view` fills the slot at once
instead of storing the compiler's 0. Only constructor layouts get `$H` subclasses. The runtime's fixed
constructor classes are all non-final.

Not met: the "done when" target of `ValueHash` under 2 s of the self-compile. `ValueHash` is 5.81% of the
final JFR run (about 4.1 s) and hashing as a whole 7.92% (about 5.6 s), unchanged from the first run
(`design_docs/jvm-backend/strings-bytes-lists.md §4` §3.2). No further work is planned in phase 5.
