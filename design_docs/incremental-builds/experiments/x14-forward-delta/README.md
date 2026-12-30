# X14: running the global phase on a change (2026-12-27)

Evidence for `../../13-forward-delta-global-phase.md`. The work was done in `/tmp/ic`, which is not kept. **The scripts still
carry `/tmp/ic` paths** and need a compiler built from the tree of that date; the 13 GB of dumps and stores are not here.
Where a report and document 13 disagree, document 13 is the later one: it includes the corrections of the two reviews.

| Folder or file | What it is |
|---|---|
| `reports/trace.md` | What a small edit repeats today, per phase, with file:line; the A/B experiment |
| `reports/passes.md` | Every whole-program step, classed by what a delta form needs; hidden channels between specs |
| `reports/literature.md` | Literature review, with the sources that could not be opened |
| `reports/toy.md`, `toy/` | The test compiler: clean, digest, forward-delta and naive engines; random edits; planted faults; the proof |
| `reports/scale.md`, `engine/`, `edits/`, `cal/`, `dump-additions.diff` | Replay on the compiler's own data, three extra edits (r1 to r3), the timings in Elm, the added dumps |
| `reports/alternatives.md`, `lazy-fingerprint.patch` | Cutoffs, server, threads, profile; the prototype of step 0. **The test suites were not run on the patch** |
| `reports/review-sound.md`, `channels/` | Soundness review, with small programs that show each channel |
| `reports/review-cost.md`, `tools/ab.*` | Cost review, with the paired timings of the prototype |
| `tools/run.py`, `state.py`, `selfcmp.py` | The A/B edits, a decoder of the state and definitions files, comparison of self-compiles |
