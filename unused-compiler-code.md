# Unused code in the compiler (reminder, 2026-12-17)

A note to look into later: most of the compiler's compiled code is never called in a run, and
some of it may be fat that can be trimmed.

## What was measured

From the `eco-run` unit logs taken during the speculation-prediction study. The compiler's MLIR
(`eco-compiler-boot.mlir`) is 81,357 functions in 74,265 JIT units.

| Compiler job | Units called | Share |
|---|---|---|
| `--help` | 150 | 0.2 % |
| `make --optimize` of Hello | 9,036 | 12 % |
| Self-compile | 14,420 | 19 % |

By kind of unit, on the self-compile:

| Kind | In the plan | Called | Share called |
|---|---|---|---|
| Closure wrappers | 42,775 | 3,311 | 8 % |
| Ordinary functions | 16,727 | 6,547 | 39 % |
| Lambdas | 12,029 | 3,779 | 31 % |
| Top-level constants | 1,421 | 447 | 31 % |

## Things to look into

1. **Closure wrappers.** Codegen emits 2–6 wrappers per closure target (17,008 targets). At most
   one per target is ever called, and 13,727 targets never use any, because fully applied calls
   go straight to the function. Wrappers are 58 % of all units. Can they be generated only where
   a closure is actually created with that calling shape, or shared?
2. **Monomorphized copies.** Generic functions exist once per type they are used at. `Dict`
   units near called code are only 30 % called, `List` 51 %. How many copies are there per source
   function, and are some identical after lowering and mergeable?
3. **Core pipeline stages are mostly idle too.** Share of units near called code that are called:
   parser 25 %, mono optimization 27 %, monomorphize 31 %, MLIR generation 40 %, type checker
   41 %, lexer 43 %. Is this lambdas and helpers in `case` arms the compiler's own source never
   exercises, or code that nothing can reach in practice?
4. **Statically reachable, never run in a build.** Other commands (`repl`, `install`, `publish`,
   `diff`), the JavaScript and JVM outputs, package downloading and error rendering are all
   linked in. This is expected, but its size is unmeasured.

The reasons in 2–4 are inferences; only the counts are measured. See also
`plans/dead-code-report.md` (2026-11-04), which audited statically dead items, a different
question from this one.

## How to pin it down without new runs

The logs and scripts are in `/tmp/ecorun/pred/` (copy of the write-ups and scripts in
`/home/dev/ecorun-keep/ecorun-pred.tgz`; the raw logs are scratch and may be gone). An analysis
over them can count specialization copies per source function and classify the uncalled units
by module and by the kind of reference that reaches them.
