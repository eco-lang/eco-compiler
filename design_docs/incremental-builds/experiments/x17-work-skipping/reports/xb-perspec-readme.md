xb-perspec: S2, deciding per spec and per pass. See REPORT.md and CHANGED.md.
Source: p/src (pre-rebase). Binary of exactly this source: p/bin/s7.

SWITCH: the "pm" bits in the test config (cfg/*.json)
  base.json   full build that stores the facts of both schemes
  never.json  parts and rounds, never give up (128+4)
  s2.json     S2 (256+4 = 260)
  s2v.json    S2 with the slice check (+512 = 772): slow, for finding bugs
  s2wb.json   S2 with write-back (+64 = 324); s2wbv.json adds the check
Do not use both schemes with write-back on one cache.

RUN
  Type check, no lock:   bash ../kit/check.sh <absolute path of p> [lines]
  Timed edits:           batch.sh <compiler> <prefix> edit:cfg ...
                         close.sh is the final batch (output close.out, logs p/log/t7-*).
                         Compiles the compiler: hold the build lock (hold.sh). Never wrap it in timeout.
  Small programs:        small.py    (no lock)
  Random programs:       fuzz.py     (no lock)
  Chains of edits:       chain.py    (no lock; env PMB, MULTI, J, STEPS)
  Four former failures:  small/keep; output replay-s7.out

The base cache (p/stuff) was deleted to save space; the base run of close.sh makes it again.
KNOWN: x12-e4 crashes with S2 (REPORT.md section 8).
