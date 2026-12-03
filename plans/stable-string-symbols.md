---
status: partial
updated: 2026-12-03
remaining: "Focused identity regressions are queued at the shared gate; rebuild slot metadata and run integrated Package 1 gates."
---

# Stable string data symbols

Replace encounter-order names for string literal and string-case data with
content-derived per-site symbols. Keep every allocation call, distinct data
address, distinct mutable literal cache slot, and the Empty constant unchanged.
The runtime also interns by data address, even with the literal-slot cache off.
Thus equal-content globals must not be deduplicated.

Keys frame content, owning function symbol, and site kind, plus the owner-local
same-content occurrence. Unrelated earlier content does not change this ordinal.
LLVM SHA-256 produces 64 lowercase hex digits with full canonical-key collision
checks, never discovery-order suffixes. Malformed UTF-8 has a separate byte frame.
Source ownership attributes come from the function, with explicit backend-link
ownership for legacy input lacking metadata. Names assume stable owner symbols.

Pre-materialization alone creates globals and changes lookup tables. Initializers
may be deferred into independent regions; parallel body lowering only reads names.
Occupied symbols are rejected rather than reused as data or ownership metadata.

Focused gates cover unrelated earlier insertion, Unicode, malformed bytes, embedded
NUL, duplicate content, string cases, metadata, and symbol clashes. Build and tests
run through the shared locked-build gate. No standalone full bootstrap is run.


The focused `ecoc` C++ build passes in `stable-strings-build-final.log` before the
small Globals.cpp slot-metadata hunk. Python regression syntax and `git diff
--check` pass. The identity run is queued at the shared locked gate; it has not
produced evidence yet. A baseline ecoc is absent at the requested fast-compile-v2
path, so the optional negative control requires building that target centrally.

Run after the integrated `ecoc` rebuild, without `--data-only`:

```sh
python3 test/codegen/stable_string_symbols.py --ecoc build/runtime/src/codegen/ecoc \
  --output-dir scripts/temp/stable-string-results
```
