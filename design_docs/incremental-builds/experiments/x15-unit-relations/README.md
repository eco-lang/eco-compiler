# X15: relations between compilation units (2026-12-27)

Evidence for `../../14-relations-between-units.md`. The work was done in `/tmp/rel`, which is not kept. **The scripts still carry `/tmp/rel` and `/tmp/ic` paths**
and need a compiler built from the tree of that date. Build outputs and the dumps of the compiler's own source are not here.
Where a report and document 14 disagree, document 14 is the later one.

| Folder or file | What it is |
|---|---|
| `BRIEF.md` | The brief the studies shared: kinds, marks, table format |
| `h.py` | Harness: `h.py CASES.py OUTDIR [case]` builds base, edit warm and edit clean, and lists what was redone and whether it differs |
| `front/`, `mono/`, `opt/`, `codegen/`, `backend/` | One study per stage: `REPORT.md` (ids `FE-`, `MO-`, `OP-`, `CG-`, `BE-`) and its test programs in `cases*.py` |
| `types/` | Changing the shape of a type; comparison of functions up to names over the whole compiler; simulated names (`levels.py`, `simulate.py`) |
| `hunt/` | Random edits, looking for relations the studies missed (ids `HU-`); `zoo/` is the program edited; `bugs3.py` holds the two local bugs. Its cases with `elm/bytes` need `hunt/h1.py` in place of `h.py` |
| `bug/` | `PortEchoStringTest` with the unused `aa : number -> number` that makes it crash (section 6 of document 14) |
| `cover.py` | Checks that every report row appears in document 14, and counts the relations |
