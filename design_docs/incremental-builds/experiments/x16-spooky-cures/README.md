# X16: cures for the spooky relations (2026-12-27)

Evidence for `../../15-curing-spooky-relations.md`. The work was done in `/tmp/fix`, which is not kept. **The scripts still carry `/tmp/fix`, `/tmp/rel` and `/tmp/ic` paths.**
The patches are prototypes against the tree of that date. Some hold test switches and statistics; **do not merge them as they are.** Where a report and document 15 disagree, document 15 is the later one.

| Folder | What it is |
|---|---|
| `patches/all-front-end.patch` | Every front-end cure in one compiler (the one that was measured) |
| `patches/all-back-end.patch` | Every back-end cure, each behind a switch: `ECO_CURES=47,47b,48,49u,49s,50l,55,56`. `47b` is the fix for bug B1 |
| `patches/<track>-r<row>.patch` | One cure alone. `a-r30` is R27 (and R31), `b-spine` is R37 (b), `r77` is R77 |
| `reports/` | a: type storage. b: shared functions. c: function values. d: back end. e: caller-made versions and constants |
| `cases/`, `scripts/` | Test programs and tools. `cases_all.py` runs every case before and after; `speed.py` times compilers in turn (`speed.jsonl` holds the results) |
| `bugs/` | One program per bug, B1 to B8. A file must be renamed to its module name before it is compiled |
