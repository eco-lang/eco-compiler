---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 09: gates and measurement

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F7, F11, F12).

1. Burn-down: run every gate once per iteration, bucket failures by cause
   (`ClassCastException` at a typed site = a construction that bypassed the factory or a kind
   mismatch: find the constructing code and fix it at the root; never add a slow path without
   the master's ruling).
2. `jvm-bootstrap` fixed point; record stage times and peak memory against phase 2's
   (5:20 / 12.1 GiB for stage 2).
3. Benchmarks from `design_docs/jvm-backend/values-and-shapes.md §5.1` (record fold, list of Int, Dict Int Int) and the
   compiler allocation profile, before and after, same machine and options; report time,
   allocated bytes by class, jar size, class count, start-up time of a hello-world jar.
4. Lowering time and memory of `eco-jvmc` on the compiler module, against phase 2's 4 s.

Done when every gate passes and `design_docs/jvm-backend/README.md §6.3` holds the numbers.

## As built (2026-12-13)

The burn-down, bootstrap and measurement runs were done by the sub-plan 08 agent as it went (its gate
runs are the burn-down: no `ClassCastException` in any gate, no value needing two layouts); the close-out
agent then checked every quoted number against the raw logs and filled the gaps. Everything is in
`design_docs/jvm-backend/README.md §6.3`:

1. Burn-down: §1 (gates of the final binary), §8 (strictness and the factory census over the E2E tier),
   §12 (the close-out re-run on the final tree).
2. `jvm-bootstrap`: §2 (J2 5:05 / 10.1 GB and J2j 5:09 / 8.8 GB for 08 + T, against phase 2's 5:20 /
   12.1 GiB; RSS follows the collector's sizing), §12 (close-out run).
3. Benchmarks and the compiler allocation profile: §5 (time, allocated bytes by class 06 → 08 → 08 + T),
   §6 (the three micro-benchmarks), §3 (jar size, class counts, method sizes), §7 (hello-world start-up).
4. Lowering time and memory of `eco-jvmc` on M1: §4 and §10 (from the direct lowering through the bridge
   and the unstreamed conversion to the streamed pipeline: 3.8 s, 406 MB).

Added by the close-out: §9 (each number traced to its log; one mislabelled table fixed: the "top
allocators" were 08's, not the final build's), §10 (the bridge's byte identity, 2,096 of 2,390 inputs
identical and 294 rejected by both, and the conversion's size, 89.63% of the bridge's code), §11 (out of
scope, with numbers: closure application arrays 25.2% of the compiler's allocation, JsArray 10.9%, Bool,
wide layouts, closure-valued list callbacks, `Rt.getTag`, the list builder's doubling).
