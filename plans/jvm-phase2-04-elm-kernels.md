---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 04: Java ports of the `elm-kernel-cpp` packages

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (E1, E6, E12). Research:
`design_docs/jvm-backend/kernels-and-platform.md §1.5` (§2 per-package notes, appendices), `RA-kernels.tsv` (one row per function with
C++ file:line and signature).

## Rules for every package

- A port of the C++ file, function by function, with the C++ file:line in a comment.
- Class `eco.kernel.elm.<Module>`, `public static` methods named as the symbol's `<name>`
  (typed-variant suffixes included), descriptors from the MLIR declaration.
- D4 representation; `Empty` for empty string/list/Nothing; closures only through
  `Closure.apply`; no recursion proportional to input size.
- Asynchronous kernels use the platform API (sub-plan 02) only.
- Self-tests under `jvm/test/kernel/`, cases mined from the suites' `-- CHECK:` lines.
- Done = self-tests pass, ABI script resolves every symbol the suite's corpus declares, and the
  package's E2E suites pass through the runner (counts reported; failures bucketed).

## Work packages

| WP | Package | Classes | Validating suites | Notes |
|---|---|---|---|---|
| A | elm/bytes | `Bytes` + `eco.kernel.elm.bytes.*` | elm-bytes, eco-elm-bytes | Byte buffers immutable once published; encoders/decoders as native interpreters; endianness, UTF-8 width, float32 rules exact. Needs 01's decode switch for programs to lower |
| B | elm/json | `Json` + `eco.kernel.elm.json.*` | elm-json, eco-elm-json | `Json.Value` representation, decoder trees, error messages text-exact, number parsing/printing as native, `Json.Encode` indentation, object key order |
| C | elm/regex | `Regex` + `eco.kernel.elm.regex.*` | elm-regex | Own engine: ECMAScript flavour over UTF-16 units with the native backtracking budget; `java.util.regex` is not used. Read the native engine and port its algorithm |
| D | elm/time, elm/url, elm/parser, elm/file, elm/browser stubs | `Time`, `Url`, `Parser`, `File`, `Browser` | elm-time, elm-url, elm-parser | Time manager (`Time.now`, `here`, `every`) on the platform; zone handling as native (POSIX `TZ`); parser primitives exact on UTF-16 |
| E | elm/virtual-dom, elm/html | `VirtualDom` (replaces the stub), `eco.kernel.elm.html.*` | elm-html, eco-system Dom tests | Node representation and the HTML writer as native serialises them |
| F | elm/http | `Http` + `eco.kernel.elm.http.*` | elm-http | Http effect manager, tracking/progress, timeouts, cancel; client on `java.net.http` or sockets with behaviour as native (redirects, headers, error mapping); honours the test CA bundle and proxy variables |
| G | core remainder | additions to existing classes | elm-core, elm-conformance | Every `RA-kernels.tsv` core row still marked unported; shared hash kernels (FNV, bitmap, SeqDict trie) bit-exact with native |

A, B, C, D (sync parts), E and G start in wave 1. F and D's managers start when sub-plan 02
publishes its API.

## Owner and files

One agent per work package, each owning its classes and self-tests. Shared additions to
`eco.runtime` go through the lowering/runtime owner; platform additions through sub-plan 02's
owner.

## As built (2026-12-13)

Done: every `elm-kernel-cpp` package has a Java port in `jvm/kernel/src/eco/kernel/elm/` (205 `Elm_Kernel_*`
declarations of the e2e and stress tiers resolve). Lines and the suites that validate each package (2026-12-13
whole-tier run, all PASS):

| WP | Package | Java lines | Suites |
|---|---|---|---|
| A | elm/bytes (`Bytes`, `bytes/`: ElmBytes, Encoder, decoders) | 925 | elm-bytes 91, eco-elm-bytes 35 |
| B | elm/json (`Json`, `json/`: JsonValue, parser, writer, decoders, PortBridge) | 2,164 | elm-json 32, eco-elm-json 6 |
| C | elm/regex (`Regex`, `regex/`: a port of SRELL 4.140) | 7,273 | elm-regex 5, eco-elm-regex 2; RegexTest against a native oracle corpus |
| D | elm/time (manager, POSIX TZ), url, parser, file, browser, debugger | 1,690 | elm-time 4, elm-url 3, elm-parser 40 |
| E | elm/virtual-dom and the HTML writer (`VirtualDom`, `html/`), with eco/system's `Dom` | 1,231 | elm-html 4, the eco-system Dom tests |
| F | elm/http (`Http`, `http/`) on `eco.kernel.io.httpclient` | 4,595 | elm-http 28 |
| G | elm/core remainder (`Basics`, `String`, `List`, `JsArray`, `Utils`, `Debug`, ...) | 2,395 | elm 659, elm-core 109, elm-conformance 69, eco-elm 178, eco-elm-core 8 |

Deviation from the plan: WP F's client is not `java.net.http` but `CurlEasy`, our own HTTP/1.1 client that
behaves as the libcurl easy handle the native kernels configure (JVM_IO_009). Invariants: JVM_KERN_002,
JVM_KERN_003, JVM_REP_007, JVM_REP_008. Documented differences (Bytes over 2 GiB, `Regex.infinity`, regex
`reorder_piece` and search at the end, `Time.every` start order, `posixrules`, HTTP client limits) are in the
table of `design_docs/theory/backend/jvm-backend.md`.
