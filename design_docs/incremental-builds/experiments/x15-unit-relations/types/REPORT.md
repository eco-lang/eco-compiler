# Track types (main session), 2026-12-27. All MEASURED unless said otherwise.

Harness /tmp/rel/h.py; cases cases.py, output out.txt. Whole-compiler data: /tmp/ic/scale/dumps (base + 21 edits, clean builds).

## 1. Shape of a type, small program (T defines; Look takes apart; Pass, Wrap, Far, Eq only hold/forward/compare; List instances)
- custom type, any change of constructors (add, rename, reorder, field added, field type; opaque or not): .eci of T changes; importers that NAME constructors compile again, others not.
  Units: every unit holding a value of the type is generated again (incl. Far, which never imports T, and elm/core:List). Fragments of all pass-only units byte-IDENTICAL.
  Differ: T, the unit that takes it apart (only if tags/fields it uses move), the descriptor pool unit.
- inner type of an opaque type changes, T unedited: only Inner, T, pool. Good cut-off (nested types carry no layout).
- record alias, any change: every module that names the alias compiles again, .eci of ALL of them change (Eq, Far, Look, Pass, Wrap), every spec gets a new key, all fragments differ.
  rec-rename (field nobody reads): 18 of 18 changed functions differ only in hashes inside names. rec-add / rec-field-type: the pass-only functions differ in names + eco.logical_param_types only; that attribute has NO consumer (CGEN_065 says so; grep agrees).
- newtype-off (one-field wrapper gets a second field): pass-only functions really differ (i64 -> eco.value). True ABI change. Platform.Cmd/Sub units generated again, identical.
- enum gets a data constructor: pass-only identical; T unit identical, Look (inlined val) differs.

## 2. Compiler's own source (global.py, iso.py, waste.py)
units with changed key / of those byte-identical: nl-e5 6/4, r1 11/9, r2 12/6, x12-e5 1/1, x13-e3 1/1; all other edits 0 wasted. Pure over-wide keys: 21 of 252 changed-key units over 21 edits; 19 of 29 in constructor edits (nl-e5, r1, r2).
x12-e4 (field added to a widely used record): 138 units, 27,485 functions in them: 25,093 same, 2,373 only hashes in names, 2 names + annotation, 17 really differ, in 4 units. 799 of the renamed functions moved to another unit (bucket = hash of symbol).
  Renaming consistent: label refinement over the whole call graph pairs all 66,796 functions one to one (17 pinned).
Base program: 66,796 functions, 40,620 classes equal up to names; 39.2 % superfluous copies (26.9 % of printed text). Caveat: same source name only; type descriptor names masked.
Real differences elsewhere: x13-e4 185 of 189 are `call @A_f` -> `call @B_g` because an alias stopped being an alias (forwarding); x13-e5 inlined body; r3 inlined accessor; r2 null-word representation of Maybe Visibility reached Dict.get/member and Maybe.

## 3. Simulated names (levels.py, simulate.py), compiler's own program, 45,958 live specs
| name = function + | distinct | names whose specs have different code | of 1,331 renamed by x12-e4 kept and unambiguous | specs that could be shared |
|---|---|---|---|---|
| full type (today) | 45,958 | 0 | 0 | 0 |
| REC: type with every record written "record" | 43,846 | 73 (432 specs) | 1,314 | 1,753 |
| SLOT: also custom types and String as "pointer" (args kept) | 32,914 | 478 (4,214) | 1,299 | 9,308 |
| SHAPE: only arrows, lambda sets, how each value is passed | 25,517 | 582 (12,293) | 1,290 | - |
"kept" holds by construction (the name text has no record in it); lambda-set members are written with the same rule. "Different code" = different class in iso.py (names masked consistently). Simulation only; nothing built.
