---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 04: higher-order kernels

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G8). Needs 02, 03, 06. Research:
`design_docs/jvm-backend/values-and-shapes.md` §8.1 (every callback kernel and variant by kind signature).

## Work

1. Every kernel that takes a callback calls the typed entry matching what it holds (element
   kinds from typed cells and arrays): `List`, `ListOps` (`sortWith`, closure-valued templates),
   `JsArray` (`map`, `indexedMap`, `foldl`, `foldr`, `initialize`…), `String` (`map`, `filter`,
   `foldl`, `foldr`, `any`, `all`), `Json` decoders, `Regex.replace`, `Bytes`, platform and
   manager taggers.
2. The typed variants that box internally today (at least 38 of 124) stop doing so.
3. Add to the runtime's typed entry set whatever signatures these need (with the 02 owner's
   contract).
4. Self-tests: each kernel with callbacks of matching and mismatching kinds (base fallback),
   results identical to before.

## Done when

The run-time census shows no boxes attributed to kernel callbacks on the E2E suite outside the
allow-list; all gates pass.

## Owner

One agent on the Java track.

## Outcome (2026-12-13)

Done; details and numbers in design_docs/jvm-backend/README.md §6.4. Every callback kernel calls
the typed entry of the kinds it holds (no signature had to be added to R); folds carry a boxed Int,
Float or Char accumulator raw. E2E census 56.7 M → 70,966 boxes; the callback causes (`KJ elm.String`,
`elm.JsArray`, `elm.Parser`, `elm.Json`, `elm.Bytes`, `S1` on callback paths, `RJ ListOps`) are 0
except one box per fold call returning its accumulator (155 in all). Tests:
jvm/test/kernel/CallbackKindsTest.java, KernelTwinsTest.java.
