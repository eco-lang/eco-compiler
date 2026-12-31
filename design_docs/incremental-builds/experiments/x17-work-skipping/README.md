# X17: skipping unchanged work (2026-12-28 and 29)

The investigation behind `plans/per-module-work-skipping.md`. Every prototype was a throwaway copy of the compiler
source outside the tree. None of this code is applied to the repository; the plan says what is built from it.

All times in the reports are from one machine, a container on a Xeon 6521P (24 CPUs, 15 GB), one run each.
Reports named `t*` and `w*` used the compiler source of before the rebase of 2026-12-28 (550 output units for the
workload); those named `x*` used the source after it (538 units). Numbers of the two are not comparable.

| Folder | What it holds |
|---|---|
| `reports/` | One report per question. `t1` to `t11`: single questions. `wa-merge`: the prototypes that worked, in one compiler. `wd-readcheck`: every read of a late pass logged and checked. `we-front`: the front of the global phase per module. `xa-rebase`: the merged compiler on the rebased source. `xb-perspec`: deciding per spec and per pass (built, rejected). `xc-state`: nodes of the state file by need. `xd-fronttail`: front, tail and a check without positions, with skipping. `*-changed.md` list the files a prototype changed, `*-readme.md` its switches and scripts. `t9-reads-list.md` is the list of 55 kinds of read. |
| `patches/` | `skipping-on-rebased-source.diff`: `xa-rebase` against the tree of 2026-12-28, 21:50. `front-tail-on-skipping.diff` and `state-nodes-by-need-on-skipping.diff`: `xd-fronttail` and `xc-state` against `xa-rebase`. `read-check-on-rebased-source.diff`: the check mode of `wd-readcheck`. Models to read, with the hacks their reports list. They are not meant to be applied. |
| `scripts/` | The kit that built and ran the prototypes (`setup.sh`, `build.sh`, `run.sh`, `check.sh`) and the test runners. They carry paths of the machine they ran on. |

The small test programs of the investigation are in `test/incremental/small/`.
