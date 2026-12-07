# JSONTestSuite parsing corpus

Vendored test data: the 318 files of `test_parsing/` from Nicolas Seriot's JSONTestSuite
(https://github.com/nst/JSONTestSuite), MIT licence (`LICENSE`). Used only by the kernel unit test
`JsonKernel J8` (`test/kernel/JsonKernelTest.cpp`); nothing here is compiled, installed or bundled.

| Files | Source | sha256 of the archive | Fetched |
|---|---|---|---|
| `test_parsing/*.json`, `LICENSE` | https://github.com/nst/JSONTestSuite/archive/refs/heads/master.tar.gz | `8de9d8a03e96d7f242f8043341537594d20c922f35e972f089a0f4f345a9a1b0` | 2026-12-07 |

`expected.tsv` holds JavaScript's answers, recorded with node by `record.js` (its header says how): for
each file, its text as a String and either `REJECT` or `JSON.stringify(JSON.parse(text))`. The native
parser and writer (plans/json-value-native-representation.md) agree with all 318, so J8 has no exceptions.
