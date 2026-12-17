# commonmark-java (vendored)

The CommonMark parser of the JVM markdown kernel (`eco.kernel.explorations.markdown.Markdown`,
`elm-explorations-kernel/jvm/src/`), plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md (M7).

- Upstream: https://github.com/commonmark/commonmark-java
- Version: tag `commonmark-parent-0.33.0`, commit `9449f074e418c26c4a4473c27c874b4d025f3742` (fetched
  2026-12-16 as the tag's tarball, sha256 `7784827e2af26395350939fb946fe1c95824149aca002ebfc80e1e22150c2269`).
- License: BSD 2-Clause, `LICENSE.txt` (Copyright (c) 2015, Robin Stocker); also in the repository's
  `THIRD_PARTY_NOTICES.md`, which the runtime jar carries as `META-INF/THIRD_PARTY_NOTICES.md`.
- Files taken, merged into one source tree `src/`: `src/main/java/org/**` of the modules `commonmark`,
  `commonmark-ext-gfm-tables` and `commonmark-ext-gfm-strikethrough` (no `module-info.java`: the runtime jar
  is a class-path jar). `resources/` holds the one resource the parser reads,
  `org/commonmark/internal/util/entities.txt`. Not taken: the HTML and Markdown renderers' tests, the other
  extensions, the build files.

Built by `runtime/jvm/CMakeLists.txt` from the roots that `eco_jvm_add_vendor_sources` registers
(`cmake/EcoJvm.cmake`): compiled first, into their own class directory, without eco's `-Xlint:all -Werror`;
eco's sources then compile against them. The `check-jvm-*.sh` scans do not inspect these classes: the scans
compile the vendor tree into a separate directory used only as class path.

## Local patch

`eco.patch` (apply with `patch -p1` to the merged tree) makes commonmark-java parse as md4c 0.6.0
(`../md4c`) does where the two differ. eco's two backends must build the same tree for the same input
(JVM_KERN_002); the parity was checked over the CommonMark spec examples and ~37,000 random documents
under several option sets (0 differences). Every changed place carries an `eco patch` comment.

1. **List tightness** (`internal/ListBlockParser.java`, `internal/ListItemParser.java`,
   `internal/HtmlBlockParser.java`). A blank line inside an open fenced code block, indented code block or
   HTML block that sits directly in a list item does not make the list loose, as in md4c. Upstream counts
   it. (`blankLineAbsorbed`, `HtmlBlockParser.absorbsBlankLine`.)
2. **Table continuation** (`ext/gfm/tables/internal/TableBlockParser.java`, `tryContinue`). A table ends
   at a blank line, a line indented by four or more columns, a thematic break, or the start of a block
   quote or list item; any other line is a row, with or without a pipe, and no lazy continuation. Upstream
   ends the table at a line without a pipe and starts other blocks inside it differently.
3. **Table start** (same file, `Factory.tryStart`). Only a paragraph of exactly one line (counting the
   lines that became link reference definitions, `ParagraphParser.ecoLineCount`) can become the header, a
   delimiter row that also starts a list item (`- ...`) is a list item, and the header needs neither a pipe
   nor the delimiter row's cell count. The header's cells are padded or cut to the delimiter row's count
   (`parseInlines`).
4. **Cell boundaries** (same file, `split`). A pipe inside a code span is no boundary, and `\|` stays an
   escape for inline parsing, as md4c's cell boundaries. Upstream splits at every unescaped pipe and turns
   `\|` into `|`.
5. **Strikethrough marks** (`internal/InlineParserImpl.java`, `scanDelimiters`). A run of one or two
   tildes opens after white space, punctuation or the start and closes before white space, punctuation or
   the end, md4c's rule; a longer run does neither. Upstream uses the emphasis flanking rules.

Differences resolved on the md4c side instead are in `../md4c/README.md`. Differences between the
kernels' rendering of the two trees are handled in `Markdown.java` (a tight item's paragraph is spliced;
leading tabs of code and HTML block lines expand to spaces as md4c writes them).
