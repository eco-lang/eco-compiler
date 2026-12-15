# P6-06 measurements (2026-12-15)

Regression fixes after the phase 6 close-out (plans/jvm-phase6-04-chunked-lists.md, As built "regression fixes
(P6-06)"; design_docs/jvm-backend/phase6-report.md §9). Tools: eco-jvmc `10ab650e5506af05363524b5e4fa7d70`,
eco-runtime.jar `9717ae0d336532a3794fd896fb2eaa7c`.

- `results.json`, `run-full.log`, `foreign-full.log`: the whole suite, one process per workload and mode
  (`run-rows.sh <tools> <out> ALL`, PROCESSES=1, STEADY_ONLY=0), compared with `../phase6-final/results.json`.
- `results-rows-n5.json` (P6-06 tools) and `results-rows-n5-A.json` (phase-6 tools): the four regressed rows,
  unicode-string and the list rows, five processes each.
- `ab-*.json`: alternating-process A/B checks (`ab.py`): `abs`/`abd`, `ab2*`, `ab3*`, `ab4*` the full-suite
  rows more than 10% slower; `wf*` word-freq bisection and diagnosis; `th1`, `uni*` the chunk thresholds; `rev*`
  list-reverse and sexpr (outlined, stripped, pre-S1).
- `selfcompile.tsv`: 3 alternating J2 (front end) and J2jar (full) cold runs.
