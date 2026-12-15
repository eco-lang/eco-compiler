---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 08: runtime state

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G12). Research: `design_docs/jvm-backend/values-and-shapes.md` §6

1. From the run-time census after 03–07, list boxes attributed to Task payloads, MVar contents,
   port values, the model and messages, scheduler queues, Hashed, Dynamic.
2. Specialise the holders that appear on a hot path (typed payload variants or a `long` plus
   kind pair, as fits each class); leave the rest boxed.
3. Record in `test/jvm/box-allowlist.md` each holder left boxed, with its measured count per program.

Done when the census totals meet the master's acceptance item 3 or the remainder is itemised.

## As built (close-out, 2026-12-13)

G12 said "typed holders only where the census shows them on a hot path". The master widened it to every runtime
state holder (Task, MVar, ports, flags, model and messages, streams, `Hashed`, `Dynamic`, the generic readers), so
that the `-- BOXES:` tests, which pin exactly these holders at 0 natively, pass on the JVM: a `KSlot`/`Task.kind`
word plus a kind as natively (`design_docs/jvm-backend/values-and-shapes.md §6`, JVM_REP_009). Result: no box attributed to a
holder on the E2E and stress tiers, 33 of 33 BOXES tests within their bound (`design_docs/jvm-backend/strings-bytes-lists.md §4` §5, §6). The one
remainder of this round, `RJ SlotRow` in FlagsNativeTypesTest (F9), was closed by shape classes for every
type-table layout (JVM_SHAPE_003).
