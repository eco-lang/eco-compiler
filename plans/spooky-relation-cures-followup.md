---
status: not-started
updated: 2026-12-28
---

# Spooky relations: follow-up outline

What `spooky-relation-cures.md` leaves out: the rest of R29 and R42, and the related R34, R35 and R60. The R numbers are those of `design_docs/incremental-builds/14-relations-between-units.md`. Start after that plan is done.

Each item gets its own detailed plan when its turn comes. Suggested order: 1 to 7; 7 is independent of the rest.

1. **R29, the third cause of lost types.** Nine functions in the compiler still lose one; seven pass a `Bytes` decoder of a `Maybe` where the type is unknown.
   - Find it with the verifier of step 17 of `spooky-relation-cures.md` on the compiler itself, make a small program, fix it.
   - Done when no meet with an unknown type is left. The next item needs this.
2. **R29, the C++ kernels.** One `Regex.find` anywhere still changes how `Maybe String` is stored everywhere.
   - First answer: does any helper build `Nothing` without knowing its type? What if the short forms are switched off?
   - Kernels that return a `Maybe` themselves (`String.uncons`, `Bytes.decode`, ..): convert at the call.
   - Kernels with a `Maybe` inside something (`Regex`, `Http`, `Tls`, `FileSystem`, ..; about 20 C++ files): one shared helper to build and read a `Maybe`, then file by file, with a script that rejects direct construction.
   - Done when the kernel question is gone from `KernelVisible`. **Fallback:** treat the fixed kernel list as always used, which is stable but stores `Maybe String` the long way everywhere.
3. **R42, the other 70 % of fast lambda calls.** The lambda's home takes functions, so it has several versions.
   - Design needed: a copy that can be named from the lambda alone, such as one compiled for "any function".
   - Measure its cost on a prototype before deciding. Doing it by giving up fast calls loses 62 % of them, so that is not an option.
4. **R35, names that carry the caller.** Captures by position, no type when the caller is not generic, lambdas numbered per call. Cures the `rename` case and what R19 leaves.
5. **R34, versions made for someone else.** Put each version in the unit of the module that asks for it, or in small units. Affects caching, so measure build times.
6. **R60, how `eco make` and the JVM group code.** Group by module. Worth doing only once `eco make` reuses machine code.
7. **A destructured function used at two types** (a bug, found 2026-12-28; not a relation). `let ( get, _ ) = ( .a, 1 ) in ( get r, get s )` with `r` and `s` of two record types crashes, also in the compiler before `spooky-relation-cures.md`. That plan fixed the case of one type.
   - The uses of `get` carry the variables of the pattern, not fresh ones, so two uses clash. Give each use its own variables in the typed optimizer, then make one copy of the value per type, as for a `let` of a function.
   - Test: `get` at two record types, both against stock Elm.

**Optional:** if R45 proves slow, let the plain function keep its body, or make no workers for tiny functions. Both are decided from the function alone, so neither is spooky.
