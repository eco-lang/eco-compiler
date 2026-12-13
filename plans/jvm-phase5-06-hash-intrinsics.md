---
status: partial
updated: 2026-12-13
remaining: "the profile flip (plan 05, H16), then bootstrap and the JFR ValueHash measurement with the flags on"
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
