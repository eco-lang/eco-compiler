---
status: not-started
updated: 2026-12-13
---

# JVM phase 5 — 11: close-out

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md).

1. Invariants: new `JVM_STR_*` rows (forms, Empty, thresholds, hash, literals, edges, no
   `java.lang.String` values), rows for uncons fusion, hash slots, array and string templates,
   equality split; rewrite JVM_REP rows that say String is `java.lang.String`; JVM_PROFILE_001.
2. Docs: `design_docs/jvm-backend/strings.md` (new), `profile.md`, `phase5-report.md`; theory
   `backend/jvm-backend.md` and the value-representation page; `docs/jvm-backend.md`,
   `docs/testing.md`; READMEs under `jvm/`.
3. `self-compile-performance.md`: an "after phase 5" section.
4. Front matter and "As built" notes on every `jvm-phase5-*` plan.
5. A list for the user: differences from native, anything not done, open decisions.
