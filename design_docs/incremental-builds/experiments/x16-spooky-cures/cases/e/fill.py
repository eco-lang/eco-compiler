p='/tmp/fix/e/REPORT.md'; s=open(p).read()
def sub(a,b,n=1):
    global s
    assert s.count(a)==n,(a,s.count(a)); s=s.replace(a,b)
sub('@@TABLE@@','''| row | cure in one line | tried? result | what it costs | what is left |
|---|---|---|---|---|
| R45 | A function gets its workers because of its own body, never because somebody wants them. It may have both. | Yes. Both cases gone; 764 test programs the same | Output text +3.0 %. 3,086 workers that only their own shim calls, or nobody (197 before). Calls through a shim 1,809 -> 6,369 | none in the cases |
| R46 | A function may have `$hashed` beside the other workers. | Yes. Proved first, then gone; hash tests the same | Nothing in the compiler's own code | The first to hash a result adds a function to G's unit |
| R52 | No search. Call the kernel, or a forwarder named after the kernel and the layout. | Yes. Gone; 764 the same | +701 tiny functions, 625 old ones now unused; +0.2 % text | A pool unit gains the forwarder; an instance made for a function is still named by it |
| R53 | Name = module + content; made in that module's unit. | Yes. Gone; 764 the same | 297 -> 341 constants, +0.03 % text | none found |

All four together are in `e-all` (last section).''')
sub('@@R45SELF@@','''- The compiler's own code (MEASURED; `e/cnt.py`, `e/both.py`):

| | before | after |
|---|---|---|
| functions / text | 66,796 / 142.29 MB | 70,655 / 146.55 MB (+3.0 %) |
| `$sret` workers | 1,245 | 3,003 |
| `$psplit` workers | 70 | 2,160 |
| functions with both | 0 | 510 (their `$psplit` copies: 1.06 MB of text) |
| workers called by nobody but their shim, or by nobody | 197 | 3,086 |
| places that call a worker directly | 4,054 | 7,006 |
| places that call a shim | 1,809 | 6,369 |

  No function disappears. Following the calls from the entry points (my own script, not the back
  end), 119.2 MB of text is used before and 122.1 MB after (+2.4 %).
@@LINK@@''')
sub('''- *More hops.* A function that nobody calls in parts now costs one more call each time. The
  numbers above say how many there are. The coordinator should measure speed for this row.''','''- *More hops.* This is the real price. 2,637 of the 4,653 functions with a worker are only ever called
  the plain way, so each call takes one more step. 1,489 of those are tiny (under 15 lines of MLIR,
  such as `Tuple.first`). LLVM may inline some; I did not look. Speed must be measured for this row.''')
sub('''- One worker that takes *and* returns parts.''','''- **Try this next if the hops cost speed:** let the plain function keep its own body instead of being a
  shim. Then nobody pays a hop, and every version that nobody uses is dropped by the back end. Every
  choice still comes from the function alone. Price (ESTIMATE from the text sizes): the front end writes
  14.8 MB more; 410 functions are used both ways and stay twice, 1.9 MB. Not built.
- No worker for tiny functions: a rule about the function's own size is not spooky either. It would remove
  about half of the useless ones. Not built.
- One worker that takes *and* returns parts.''')
sub('- Warm equals clean in both. The programs print the same as with the unchanged compiler.','- Warm equals clean in both. The programs print the same as with the unchanged compiler (`psplit_gained`\n  only for the inputs 0, 1 and 2, because it is exponential in its input).')
sub('@@R53E2E@@','- All 764 test programs: same output, the same 18 CHECK failures.')
sub('@@R53SELF@@','''- The compiler's own code: 297 -> 341 constants, no numbers left, text 142.29 -> 142.33 MB. I replaced each
  constant's name by its body in both outputs: then all 66,499 other functions are *identical*. So the
  new key never joins two constants that differ, and no code changed but the names.''')
sub('- The compiler\'s own code has no `$hashed` worker at all today, so nothing can change there.','- The compiler\'s own code has no `$hashed` worker at all. Its output is the same, all 66,796 functions.')
sub('- One in four of the test programs (191): output *and* MLIR the same.','- One in four of the test programs (191) with this change alone: output *and* MLIR the same.')
sub('function can now have four versions; I ran one with three.','function can now have four versions (plain, `$sret`, `$psplit`, `$hashed`).')
sub('@@ALL@@','''## All four together: `e-all`

- Every case of the four rows again: warm equals clean, and only the units named above are redone.
  `hashed_lost` is better than with R46 alone: now G and X are not even made again, only Z (and `List`,
  which gets a new instance). MEASURED.
- The case programs print the same as with the unchanged compiler. All 764 test programs: same output, the
  same 18 CHECK failures. The hash tests: same output, same `$hashed` functions.
@@ALLSELF@@

**Not checked.** Speed. The elm-test suite. The JVM back end. Full hoisting (`cafMemo.hoist.enabled`).
The other test folders, except the hash and SeqDict tests of `eco-system`.''')
open(p,'w').write(s)
