# md4c (vendored)

The CommonMark parser of the native markdown kernel (`Elm.Kernel.Markdown.toHtml`,
`elm-explorations-kernel/src/markdown/`), plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md (M6).

- Upstream: https://github.com/mity/md4c
- Version: tag `v0.6.0`, commit `7fc1815a5eeba2af7d6120a76202bf59f3b6e6e4` (fetched 2026-12-16 as
  `https://codeload.github.com/mity/md4c/tar.gz/refs/tags/v0.6.0`, sha256
  `4d151298125a81da3b2efa2e0eed8bdb7a9318569804e4fa4d7a2375ab83ef70`; the newest tag that day).
- License: MIT, `LICENSE.md` (Copyright © 2016-2026 Martin Mitáš); also in the repository's
  `THIRD_PARTY_NOTICES.md`, which ships with the bundle.
- Files taken: `src/md4c.c`, `src/md4c.h`, `src/entity.c`, `src/entity.h`, `LICENSE.md`. Not taken: the
  HTML renderer (`md4c-html.c`; eco renders md4c's callbacks itself), `md2html`, the tests.

Built by `elm-explorations-kernel/CMakeLists.txt` as the OBJECT library `eco_md4c` (C, warnings off,
hidden visibility, `entity_lookup` renamed `eco_md4c_entity_lookup` so it cannot clash with another
library's symbol), whose objects go into the archive `ElmExplorations_Markdown`
(`check-kernel-c-symbols.sh` exempts `*.c.o` members).

## Local patch

`eco.patch` (apply with `patch -p1` in a copy of upstream's `src/`) changes `md4c.c` in two places. Both
are md4c bugs against CommonMark found by comparing md4c with commonmark-java (the JVM backend's parser,
`../commonmark-java`) over the CommonMark spec examples and random documents; eco's two backends must
build the same tree (JVM_KERN_002), and here commonmark-java follows the specification:

1. **HTML block type 4.** md4c tests `ISASCII` after `<!`, so `<![CDATA[` became a type 4 block (ended by
   the first line holding `>`) instead of type 5 (ended by `]]>`). Now `ISALPHA`, as the spec says.
2. **Indented HTML block start.** A line indented by four or more columns that continues a paragraph
   reached the HTML block check, so `a\n\t<!-- x -->` started an HTML block. Now the check requires an
   indentation below four columns, as the other block starts do.

The other differences between the two parsers are resolved on the commonmark-java side
(`../commonmark-java/README.md`).
