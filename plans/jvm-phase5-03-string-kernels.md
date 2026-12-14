---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 03: kernels on EStr

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H3, H4, H7). Needs 02. The native
kernel is the specification for each function (RA §7 lists which accessor each uses).

Three owners, disjoint files:

- **A — elm/core:** `String` (all 37 entries, plus the new `unconsChar`, `unconsRest`, `charFrom`,
  `restFrom` of H9 as public kernels), `Char`, `Debug`/`Printer` string output, `Utils.append`,
  `List`/`JsArray` entries that build strings, the string twins (`foldl`/`foldr` typed variants).
  `slice`, `uncons`, `left`, `right`, `dropLeft`, `dropRight`, `startsWith`, `endsWith`, `cons`,
  `append`, `join`, `length`, `fromInt`, `fromFloat`, `fromList`, `toList`, `foldl`, `foldr`,
  `any`, `all`, `map`, `filter`, `reverse`, `split`, `indexes`, `contains`, `trim*`, `toInt`,
  `toFloat`, `toUpper`, `toLower`, `pad*`, `lines`, `words` work on `EStr` without converting.
- **B — parsing and data:** `Parser` kernels (read rope leaf by leaf or flatten once, as native),
  `Json` (decode from bytes or `EStr`; encode to `EStrBuilder`), `Regex` (JDK regex over the
  `CharSequence`; results as slices), `Url`, `Bytes` encode/decode string (H7), `Utf8` helpers.
- **C — platform and io:** file read/write, stdout/stderr, HTTP, sockets, ports, flags, env/args,
  process, `Time`, html: bytes straight to and from `EStr` (H7); `Rt.str` only where a JDK API
  needs a `java.lang.String`.

Then (owner A, after B and C report): remove `java.lang.String` acceptance from `Rt.str` and
friends outside check mode's error path; the check becomes always-on cheap assertions where free.

## Done when

Full E2E tier, stress, fixtures, self-tests, kernel ABI pass; no kernel on the self-compile's hot
list (JFR) converts a string to `java.lang.String`; T-LEX holds through the real kernels.

## As built (2026-12-13)

The kernels of groups A (elm/core), B (parsing and data) and C (platform and io) work on `EStr`/`ERope`
through `EStrs`, and `java.lang.String` acceptance is removed (`Rt.isStr` throws, H8 step 4). The four
fusion entries `unconsChar`, `unconsRest`, `charFrom` and `restFrom` are public kernels of
`eco.kernel.elm.String`. Text at byte edges goes through `EStrs.fromUtf8`/`fromUtf8Strict`/`writeUtf8` and
`eco.kernel.io.stream.Utf8Text` (JVM_STR_006). Self-tests: `StringKernelEStrTest`, `StringDualTest`,
`PlatformTextTest`, `TextCodecEStrTest` and the existing kernel tests; all gates pass (report §2).

Not done:

- A zero-copy read accessor of `Bytes` for file writes: writing an Elm String to a file encodes it into a
  fresh array.
- `fromUtf8Strict` (`Bytes.Decode.string`) always copies all-ASCII input.
- Rope readers flatten instead of walking segments side by side (as plan 01).
