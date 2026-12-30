---
status: not-started
updated: 2026-12-28
---

# `eco make` reuses machine code

**Status of this plan:** a quick outline of the idea. It gets its details after the experiment.

**Idea:** `eco run` keeps the machine code of each unit and runs LLVM only for units that changed. `eco make` throws all of it away after each build. Let it use the same method, with larger pieces.

**Gain:** building the compiler takes 54.7 s in LLVM, 4.5 s in the passes before it and 2.2 s in the linker (measured), also after a one-line edit. Most of the 54.7 s could go (estimate).

## What exists already
- `cloneUnitModule` (`EcoSplit.cpp`) cuts out one unit whose text depends only on its members and what they refer to.
- `EcoUnitDigest` makes the digest of a unit. `EcoRunCache` and `EcoUnitCache` store objects, with rules for settings, compiler version and damaged entries.
- The LLVM step (`runEcoBackend`) is shared by both.
- The objects themselves are probably not shareable: the JIT's can hold counters and places to switch to better code. So the cache entries stay separate.

## The idea in steps
1. **Experiment first,** behind an environment variable. One piece per output unit of the front end: about 550 for the compiler, where `eco make` now makes 48. Measure on a quiet machine:
   - How long does it take to link about 550 objects?
   - How many pieces change after each of the 27 edits of the edits gate? Small functions are copied into the pieces that call them, so an edit may reach further than its own unit.
   - A clean build and the speed of the finished program. Suggested limits: 5 % and 1 % slower.
2. **Pieces that depend only on their contents.** Today functions are dealt out by size, and one small edit moves 91 % of them to another piece (measured). Take the piece from the output unit instead. Constant data goes by name, not to its first user.
3. **Store and look up** the objects by digest, settings and compiler version, with the JIT's code.
4. **Link** the stored and the new objects.

## Not in this plan
- The 4.5 s of passes before LLVM. `eco run` does these per part too, so that could follow later.
- The JVM back end, which reuses nothing today.
- Grouping by whole module: `List` alone is 22 % of the work and would hold up all the others.

## Tests
- A warm build gives the same executable, byte for byte, as a clean one, over the 27 edits.
- A damaged or missing entry is ignored. `--no-cache` still works.

## Stop if
- Linking takes back most of the gain, or a one-function edit changes many pieces (say more than 20) and the cause cannot be removed.

## Open question
- Is it needed? `eco run` serves the edit loop already. This helps whoever waits for `eco make` itself.
