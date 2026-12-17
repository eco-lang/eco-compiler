---
status: done
updated: 2026-12-16
---

# eco 0.3.0 explorations 07: the markdown kernel

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md`.

This is the outline's A4, under decision D3 (md4c natively, commonmark-java on the JVM,
differences from `marked` as `eco-divergence` tests). It depends on 01 (folder, module list, JVM
binding rows, test projects, `eco/system` in `test/eco-divergence`, the kernel-wiring checklist
in `plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md`). Plan 05 (test kernels)
reads the nodes this kernel builds through `HtmlAsJson` (contract M8 below). Nothing else depends
on it.

## Goal

`Markdown.toHtml` and `Markdown.toHtmlWith` work natively and on the JVM. The kernel parses the
markdown with a CommonMark parser (md4c natively, commonmark-java on the JVM) and builds an
ordinary virtual-dom tree, which `Html.Dom.htmlToString` (natively the C++ `HtmlWriter`) prints.
For the inputs where CommonMark and `marked` 0.3 agree, the printed HTML is the text `marked`
produces; every difference found is an `eco-divergence` test. The two backends print the same
bytes for every input (JVM_KERN_002). The JS target keeps the package's own kernel.

## Current state

### The package

- `elm-explorations/markdown` 1.0.0 is in neither cache (`~/.eco/0.2.0/packages`,
  `~/.elm/0.19.1/packages`); the source was read from GitHub (tag `1.0.0`, commit `329ee2e`,
  `https://github.com/elm-explorations/markdown/zipball/1.0.0/`). License `BSD-3-Clause`;
  dependencies `elm/core`, `elm/html`.
- `src/Markdown.elm`:
  - `toHtml : List (Attribute msg) -> String -> Html msg`, `toHtml = toHtmlWith defaultOptions`;
  - `type alias Options = { githubFlavored : Maybe { tables : Bool, breaks : Bool },
    defaultHighlighting : Maybe String, sanitize : Bool, smartypants : Bool }`;
  - `defaultOptions = { githubFlavored = Just { tables = False, breaks = False },
    defaultHighlighting = Nothing, sanitize = True, smartypants = False }`;
  - `toHtmlWith : Options -> List (Attribute msg) -> String -> Html msg`,
    `toHtmlWith = Elm.Kernel.Markdown.toHtml` (an alias: the kernel takes 3 arguments, MONO_037).
- `src/Elm/Kernel/Markdown.js` (21,405 bytes). Header: `import Elm.Kernel.VirtualDom exposing
  (custom, doc)`, `import Maybe exposing (isJust)`.
  - `_Markdown_toHtml = F3(function(options, factList, rawMarkdown) { return
    _VirtualDom_custom(factList, { __options: options, __markdown: rawMarkdown },
    _Markdown_render, _Markdown_diff); })`: a virtual-dom **custom** node (a widget).
  - `_Markdown_render(model)` creates a `div` with `_VirtualDom_doc.createElement('div')` and
    sets `div.innerHTML = _Markdown_marked(model.__markdown,
    _Markdown_formatOptions(model.__options))`.
  - `_Markdown_marked` is `marked` (Copyright 2011-2014 Christopher Jeffrey, MIT, commit
    `cd2f6f5b7091154c5526e79b5f3bfb4d15995a51`), minified inside an IIFE.
  - `_Markdown_formatOptions` gives marked `{ highlight: toHighlight, gfm: gfm, tables: gfm &&
    gfm.tables, breaks: gfm && gfm.breaks, sanitize, smartypants }` where `gfm =
    options.githubFlavored.a` (the `Just` payload, or `undefined` for `Nothing`). `toHighlight`
    calls `hljs.highlight` only if a global `hljs` knows the language; otherwise it returns the
    code unchanged, and then marked's `Renderer.prototype.code` changes nothing. So without
    highlight.js (node, and every eco target) **`defaultHighlighting` has no effect**.
- `marked`'s output shapes (`Renderer.prototype.*` in the bundle):

  | Element | Output |
  |---|---|
  | code, with lang | `<pre><code class="lang-` + escape(lang) + `">` + escape(code) + `\n</code></pre>\n` |
  | code, no lang | `<pre><code>` + escape(code) + `\n</code></pre>` (no final newline) |
  | blockquote | `<blockquote>\n` + body + `</blockquote>\n` |
  | html | the raw HTML |
  | heading | `<hN id="` + raw.toLowerCase().replace(/[^\w]+/g, "-") + `">` + text + `</hN>\n` (`raw` is the heading's source text) |
  | hr | `<hr>\n` |
  | list | `<ul>\n` or `<ol>\n` + items + `</ul>\n` / `</ol>\n` |
  | listitem | `<li>` + text + `</li>\n` |
  | paragraph | `<p>` + text + `</p>\n` |
  | table | `<table>\n<thead>\n` + header + `</thead>\n<tbody>\n` + body + `</tbody>\n</table>\n` |
  | tablerow | `<tr>\n` + cells + `</tr>\n` |
  | tablecell | `<th>` or `<td>`, with ` style="text-align:` + align + `"` when aligned, + content + `</th>\n` / `</td>\n` |
  | strong, em, codespan, del | `<strong>`, `<em>`, `<code>`, `<del>` around the text |
  | br | `<br>` |
  | link | `<a href="` + href + `"` (+ ` title="` + title + `"`) + `>` + text + `</a>`; with `sanitize`, a href whose protocol (after decoding, non-word characters removed, lower-cased) starts `javascript:`, `vbscript:` or `data:` gives `""`, dropping the link and its text |
  | image | `<img src="` + href + `" alt="` + text + `"` (+ title) + `>` |
  | text | the text |

  `escape` replaces `&` (not an existing entity, unless `encode`), `<`, `>`, `"` and `'`
  (`&#39;`). `smartypants` replaces, in order, `---` by `—`, `--` by `–`, an opening `'`
  (after start, `-`, `—`, `/`, `(`, `[`, `{`, `"` or whitespace) by `‘`, other `'` by `’`, an
  opening `"` (after start, `-`, `—`, `/`, `(`, `[`, `{`, `‘` or whitespace) by `“`, other `"`
  by `”`, `...` by `…`. With `sanitize`, an HTML block is lexed as a paragraph and inline HTML is
  escaped; with `gfm` off there are no fenced code blocks, no strikethrough, no tables and no
  bare-URL autolinks.

  Checked by running the `marked` embedded in `Markdown.js` under node (2026-12-16):
  - With `sanitize`, `<div>x</div>` as a block gives `<p>&lt;div&gt;x&lt;/div&gt;\n\n</p>\n`: the
    block's trailing newlines stay **inside** the `p`, and inline markdown in it is rendered
    (`<div>*x*</div>` gives `&lt;div&gt;<em>x</em>&lt;/div&gt;`).
  - An image's `alt` is the escaped **raw source** of the description (`![a *b*](u)` gives
    `alt="a *b*"`), not its plain text.
  - The heading id comes from the raw source too: `# Hello *World*` gives `id="hello-world-"`,
    `# Grüße & K` gives `id="gr-e-k"`.
  - A fence whose info string has more than one word (```` ```elm extra ````) is **not** a fenced
    code block in marked.
  - Indented code gives `<pre><code>x\ny\n</code></pre>` with no newline after.
  - A table with a header row and no body row (and a trailing newline) gets **one empty body
    row**, `<tr>\n<td></td>\n</tr>\n`; without the trailing newline it is not a table.
  - The sanitize check is `decodeURIComponent(unescape(href)).replace(/[^\w:]/g, "")` lower-cased;
    a decoding error also drops the link. `[t](javascript:alert(1))` gives `<p>)</p>`: marked's
    link ends at the first `)`, so a trailing `)` is left as text.
  - `&copy;` passes through unchanged; `'` is `&#39;` and `"` is `&quot;`.

### The virtual-dom on both backends

- Natively a `Html msg` value is a `Tag_Custom` with the layout of `Html.Dom.Node`
  (`elm-kernel/src/virtual-dom/VirtualDomLayout.hpp`, VDOM_001): `NODE_TEXT = 0` (field
  `TEXT_STRING`), `NODE_ELEMENT = 1` (`EL_NS` a `Maybe String`, `EL_TAG`, `EL_FACTS`, `EL_KIDS`),
  `NODE_KEYED_ELEMENT = 2`, `NODE_MAPPED = 3`; facts `FACT_ATTRIBUTE = 0` (`FACT_KEY`,
  `FACT_VALUE`), `FACT_ATTRIBUTE_NS = 1`, `FACT_PROPERTY = 2`, `FACT_STYLE = 3`, `FACT_EVENT = 4`.
  Every field is boxed. Builders: `Elm_Kernel_VirtualDom_node(tag, factList, kidList)` (namespace
  `Nothing`), `Elm_Kernel_VirtualDom_text(str)`, `Elm_Kernel_VirtualDom_attribute(key, value)`
  (`elm-kernel/src/virtual-dom/VirtualDomExports.cpp`). There is **no custom-node constructor**
  natively.
- The JVM uses the same layout: an `eco.runtime.Custom` built with `Shapes.custom(tag, fields...)`,
  constants in `elm-kernel/jvm/src/eco/kernel/elm/html/Layout.java`, builders `node`, `text`,
  `attribute` in `eco.kernel.elm.VirtualDom`; `Nothing` is `Empty.INSTANCE`.
- Serialisation: `Html.Dom.htmlToString` (eco/system, `system-kernel/src/Html/Dom.elm`) is the
  C++ `Elm::Kernel::VirtualDom::writeHtml` natively (`elm-kernel/src/virtual-dom/HtmlWriter.cpp`)
  and `eco.kernel.elm.html.HtmlWriter` on the JVM; the Elm `Html.Dom.toString` is the reference
  (VDOM_005: byte-equal, "All text and attribute values are escaped"). Text escapes `&`, `<`,
  `>`, `"`, `'` (as `&#039;`); attribute values `&`, `"`, `<`, `>`. A `style` **attribute** is
  written as given. A property other than the reflected ones (`innerHTML` included) is not
  written. `img`, `br` and `hr` are void elements.
- On the JS target, `Html.Dom.fromHtml` (`system-kernel/src/Eco/Kernel/Dom.js`, `_Dom_build`)
  turns a custom node into `Element Nothing "div" facts []` ("what VirtualDom.server.js
  renders"): the markdown is not rendered. elm/virtual-dom's `noInnerHtmlOrFormAction` renames a
  user's `innerHTML` property to `data-innerHTML`, natively too (`VirtualDomExports.cpp`).

### Build facts

- No third-party Java code exists in the runtime jar: `cmake/EcoJvm.cmake` says "no build tool,
  no third-party library"; `runtime/jvm/CMakeLists.txt` compiles every registered root with one
  `javac --release 27 -encoding UTF-8 -Xlint:all -Werror` and no `-cp`; the jar is STORED
  (`--no-compress`) because `eco make --output=x.jar` and `eco-jvmc --bundle-runtime` copy its
  entries verbatim into every program jar (`JarWriter.h` `readStoredJar`). The checks
  `check-jvm-array-access.sh`, `check-jvm-chunk-views.sh`, `check-jvm-cons-tail-writes.sh`,
  `check-jvm-no-ffm.sh` and `check-jvm-shape-access.sh` compile `runtime/jvm/src` and
  `*-kernel/jvm/src` themselves with `javac`.
- Vendored C in a kernel archive has a precedent: `system-kernel/CMakeLists.txt` compiles
  llhttp's C into `llhttp_objects` (an OBJECT library inside the archive).
  `check-kernel-c-symbols.sh` exempts `*.c.o` members.
- md4c: MIT (`Copyright © 2016-2026 Martin Mitáš`); tags `v0.6.0`, `release-0.5.3`,
  `release-0.5.2`. `src/` holds `md4c.c`/`md4c.h` (parser, SAX-like callbacks `enter_block`,
  `leave_block`, `enter_span`, `leave_span`, `text`; `int md_parse(const MD_CHAR*, MD_SIZE,
  const MD_PARSER*, void*)`), `md4c-html.c`/`.h` (an HTML renderer) and `entity.c`/`.h` (the
  HTML5 named-entity table). Flags include `MD_FLAG_TABLES`, `MD_FLAG_STRIKETHROUGH`,
  `MD_FLAG_NOHTML`, `MD_FLAG_PERMISSIVE*AUTOLINKS`, `MD_FLAG_HARD_SOFT_BREAKS`;
  `MD_DIALECT_COMMONMARK` is 0. Text kinds: `MD_TEXT_NORMAL`, `MD_TEXT_NULLCHAR`, `MD_TEXT_BR`,
  `MD_TEXT_SOFTBR`, `MD_TEXT_ENTITY`, `MD_TEXT_CODE`, `MD_TEXT_HTML`. List details carry
  `is_tight`; `MD_BLOCK_TD_DETAIL` carries `MD_ALIGN`.
- commonmark-java: BSD 2-clause ("Copyright (c) 2015, Robin Stocker"); latest tag
  `commonmark-parent-0.33.0`; supported on Java 11 and later; core has no dependencies;
  extensions are separate artifacts (`commonmark-ext-gfm-tables` `TablesExtension`,
  `commonmark-ext-gfm-strikethrough` `StrikethroughExtension`; `commonmark-ext-autolink` needs
  the separate library autolink-java). Core loads the resource
  `org/commonmark/internal/util/entities.txt`.

## Corrections to the outline

1. **`HtmlWriter` does not print `innerHTML`**, so the JS kernel's approach (a `div` whose
   `innerHTML` is the HTML text) cannot be copied: the kernel must build a real node tree (M1).
2. **Neither md4c nor commonmark-java has `smartypants`, heading ids or marked's output shapes.**
   eco renders the parse trees itself on both backends (M2, M3); md4c's own `md4c-html` renderer
   and commonmark-java's `HtmlRenderer` are not used.
3. **`defaultHighlighting` has no effect** in the JS kernel unless the page loads highlight.js;
   eco has no highlighter, so the option is read and ignored, which is what node shows (M5).
4. **"Record the output from node"** cannot use `run-elm-e2e.js` or the JS E2E target: neither can
   print a markdown node (stock Elm has no HTML serialiser; eco/system's JS `fromHtml` turns the
   widget into an empty `div`). The reference is `marked` itself, run by a small script (M7).
5. **commonmark-java is a new kind of dependency**: the first third-party Java code in the
   runtime jar. 01's corrections already add it to `LIBRARY_DEPENDENCIES.md`; this plan adds the
   build mechanism (M6).

## Design

- **M1. The kernel builds an ordinary virtual-dom tree.** `toHtml options facts markdown` returns
  `Element Nothing "div" facts kids`, where `facts` is the caller's attribute list as given (the
  JS widget puts the same facts on its `div`) and `kids` are `Element` and `Text` nodes built from
  the parse. No custom node, no `innerHTML`, no change to `Html.Dom` or VDOM_005. Adjacent text is
  merged into one `Text` node, and both backends build the same tree.
- **M2. One renderer specification, implemented twice.** The C++ walks md4c's callbacks and the
  Java walks commonmark-java's AST (a `Visitor`); each produces the same abstract tree, defined by
  this table, which follows marked's shapes (above) so that, where the parses agree,
  `htmlToString` prints marked's text:

  | Parse element | Tree (Text nodes `"\n"` where marked writes a newline) |
  |---|---|
  | paragraph | `p [inline]`, `"\n"` |
  | heading level N | `hN [id = slug] [inline]`, `"\n"`; slug = the heading's plain text, lower-cased (ASCII), every run of characters outside `[A-Za-z0-9_]` replaced by `-` |
  | thematic break | `hr`, `"\n"` |
  | block quote | `blockquote ["\n", blocks]`, `"\n"` |
  | bullet / ordered list | `ul` / `ol` `["\n", items]`, `"\n"`; an ordered list's start number is not written (marked ignores it) |
  | list item, tight | `li [inline of its paragraphs, other blocks]`, `"\n"` |
  | list item, loose | `li [blocks]`, `"\n"` |
  | code block with info | `pre [code [class = "lang-" ++ first word of info] [text]]`, `"\n"`, where text is the code without its final newline, then `"\n"`; marked accepts only a one-word info string, so a multi-word one is a divergence corner |
  | code block without info | `pre [code [text]]` (no `"\n"` after, as marked) |
  | HTML block | with `sanitize`: `p [inline of the block's text, trailing newlines kept]`, `"\n"` (marked lexes it as a paragraph, so inline markdown in it is rendered and the tags are escaped as text); without: `Text html` (escaped by the writer; see M4) |
  | table (only with tables) | `table ["\n", thead ["\n", tr], "\n", tbody ["\n", rows], "\n"]`, `"\n"`; `tr ["\n", cells]`, `"\n"`; cell `th` / `td` with `style = "text-align:left|center|right"` when aligned, then `"\n"`; `tbody` is written even with no body row (marked adds one empty row there: a divergence corner) |
  | emphasis, strong, code span, strikethrough | `em`, `strong`, `code`, `del` |
  | soft break | `Text "\n"`; with `breaks`, `br` |
  | hard break | `br` (no newline after, as marked) |
  | link | `a [href, title?] [inline]`; with `sanitize` and a `javascript:`, `vbscript:` or `data:` protocol (marked's test), nothing |
  | image | `img [src, alt = plain text of the description, title?]` (marked writes the raw source of the description: a divergence whenever it holds markup) |
  | inline HTML | `Text html` (escaped) |
  | entity | the decoded character(s) as text |
  | text | text, after `smartypants` when on (M3) |

  Attribute order within an element is the order of the table (`href` then `title`; `src`,
  `alt`, `title`); attributes are `Attribute` facts, so the writer escapes their values.
- **M3. `smartypants`** is marked's seven replacements, applied in marked's order to each merged
  run of plain text (not to code, not to raw HTML), with "start" meaning the start of that run.
- **M4. Options mapping.**
  - `githubFlavored = Just gfm`: strikethrough on; tables iff `gfm.tables`; soft breaks as `br`
    iff `gfm.breaks`. `Nothing`: plain CommonMark (fenced code blocks still work: a divergence).
  - `sanitize`: the link protocol check, and HTML blocks as paragraphs (table above). Raw HTML is
    **never** emitted raw by eco, with or without `sanitize`, because a tree node cannot hold raw
    markup and VDOM_005 forbids unescaped output; without `sanitize` this is a divergence (marked
    passes it through). md4c is called **without** `MD_FLAG_NOHTML`, so both parsers recognise
    HTML the same way (commonmark-java has no parse-time switch), and the renderer escapes it.
  - No bare-URL autolinks on either backend (no `MD_FLAG_PERMISSIVE*AUTOLINKS`, no autolink
    extension, so no autolink-java dependency): a divergence under `gfm`.
- **M5. `defaultHighlighting`** is read and ignored (correction 3). The code block's class comes
  from its info string only, as in marked without highlight.js.
- **M6. Vendoring.**
  - **md4c** `v0.6.0` (the newest tag on 2026-12-16; re-check at implementation and record the
    commit) under `elm-explorations-kernel/vendor/md4c/`: `md4c.c`, `md4c.h`, `entity.c`,
    `entity.h` (for entity decoding), `LICENSE.md`, and a `README.md` naming the tag, commit and
    the files taken. Compiled as an OBJECT library `eco_md4c` (C, `-fvisibility=hidden` where
    supported) whose objects go into `ElmExplorations_Markdown`, as llhttp's go into its archive.
  - **commonmark-java** (the newest release tag, `commonmark-parent-0.33.0` today) under
    `elm-explorations-kernel/vendor/commonmark-java/`: the `src/main/java` trees of `commonmark`,
    `commonmark-ext-gfm-tables` and `commonmark-ext-gfm-strikethrough`, without `module-info.java`,
    plus core's `src/main/resources` (`entities.txt`), `LICENSE.txt` and a `README.md` (tag,
    commit, files taken). Package names are kept (`org.commonmark...`): eco programs contain no
    other Java, so nothing can clash.
  - **The JVM build mechanism** (new): `cmake/EcoJvm.cmake` gains
    `eco_jvm_add_vendor_sources(<src-root> [RESOURCES <res-root>])`, recording roots in a global
    property `ECO_JVM_VENDOR_SOURCE_ROOTS` (and `ECO_JVM_VENDOR_RESOURCE_ROOTS`).
    `runtime/jvm/CMakeLists.txt` compiles the vendor roots first, with `--release 27 -encoding
    UTF-8 -nowarn` (no `-Xlint:all -Werror`: third-party code is not held to eco's lint), into
    the same `classes` directory, copies the resource roots in, then compiles eco's roots with
    `-cp <classes>` and the existing flags. The five `check-jvm-*.sh` scripts that compile kernel
    sources must compile the vendor roots **first, into a separate directory**, and put that
    directory on `-cp` (not `-sourcepath`, which would compile vendor classes into `$tmp/classes`).
    Each of the five disassembles **every** class in its classes directory (`javap -c -p`, or
    `-v` for no-ffm), so vendor classes in it would be scanned and fail eco's rules; the other
    way is to restrict the scan to `eco/`. `check-jvm-kernel-boxing.sh` already limits itself to
    the prefixes `eco/kernel/,eco/runtime/` and needs no change.
  - The runtime jar grows by commonmark's classes, and so does every program jar made with
    `--bundle-runtime`. This is accepted for 0.3.0; trimming unused runtime classes from program
    jars is a separate question.
- **M7. The reference script.** `test/scripts/marked-reference.js` (node, no dependencies) reads
  `src/Elm/Kernel/Markdown.js` from the package cache, cuts out the `_Markdown_marked` IIFE (from
  `var _Markdown_marked = function() {` to the matching `}();`), evaluates it with `vm` to get
  `marked`, and prints `marked(src, opts)` for a markdown file and an options JSON
  (`{"githubFlavored": null | {"tables": b, "breaks": b}, "sanitize": b, "smartypants": b}`),
  mapped as `_Markdown_formatOptions` maps them, with a `highlight` function of two parameters
  that returns its code unchanged (what the kernel's `toHighlight` does without `hljs`). With
  `--compare <html>` it compares after one normalisation, `&#39;` → `&#039;` (the two escapes of
  `'`), and prints `same` or a diff. This is a development tool for writing tests; no gate runs it.
- **M8. Contract with 05 (`HtmlAsJson`).** Natively and on the JVM a markdown node is an
  `Element "div"` with ordinary children; on JS it is a custom node. `Test.Html` therefore sees
  the rendered markdown natively and on the JVM, and only the widget on JS. 05 must not assume a
  custom node exists natively.
- **M9. Compiler tables.** `Elm.Kernel.Markdown.toHtml` is
  `Inspects [ ( "elm/core:Maybe", "Maybe" ), ( "elm/virtual-dom:VirtualDom", "Node" ),
  ( "elm/virtual-dom:VirtualDom", "Attribute" ), <eco/system Html.Dom Node>, <eco/system
  Html.Dom Fact> ]`, the set `VirtualDom.node` and `VirtualDom.attribute` use (copy their exact
  keys from `Visibility.elm`): it reads the `Options` record (fields in alphabetical order:
  `defaultHighlighting`, `githubFlavored`, `sanitize`, `smartypants`; the inner record `breaks`,
  `tables`), the `Maybe`s in it, builds `Node`s and `Attribute` facts by the `Html.Dom` layout,
  and passes the caller's facts through. No new `kernelOwned` type (`Node` and `Attribute` are
  already listed). No facts, license or types rows.

## Steps

1. **Vendor md4c** (M6): fetch the pinned tag, copy the four source files and `LICENSE.md`, write
   `vendor/md4c/README.md`. In `elm-explorations-kernel/CMakeLists.txt`: `add_library(eco_md4c
   OBJECT vendor/md4c/md4c.c vendor/md4c/entity.c)` with
   `target_include_directories(eco_md4c PUBLIC vendor/md4c)`, `POSITION_INDEPENDENT_CODE ON`, and
   the warning flags relaxed for third-party C.
2. **Vendor commonmark-java** (M6) and add the JVM mechanism:
   - `cmake/EcoJvm.cmake`: `eco_jvm_add_vendor_sources`, with a header comment replacing "no
     third-party library" by the rule (vendored sources only, under a `vendor/` folder, with their
     license, compiled without eco's lint).
   - `runtime/jvm/CMakeLists.txt`: the two-step compile and the resource copy, before the twins
     step; `KernelTwins` still scans `eco/kernel/` only.
   - `elm-explorations-kernel/CMakeLists.txt`: `eco_jvm_add_vendor_sources(
     ${CMAKE_CURRENT_SOURCE_DIR}/vendor/commonmark-java/src RESOURCES
     ${CMAKE_CURRENT_SOURCE_DIR}/vendor/commonmark-java/resources)` under `ECO_JVM_BACKEND`.
   - The five `test/scripts/check-jvm-*.sh` scripts (`array-access`, `chunk-views`,
     `cons-tail-writes`, `no-ffm`, `shape-access`): compile the vendor roots into a separate
     directory and add it to `-cp`, as M6 describes, so the scan of `$tmp/classes` stays eco-only.
   - `elm-explorations-kernel/LIBRARY_DEPENDENCIES.md`: rows for md4c (C, MIT, native, version,
     path) and commonmark-java (Java, BSD-2-Clause, JVM, version, path, the three artifacts).
3. **Module wiring** (01 checklist): `Markdown` in `ECO_EXPLORATIONS_KERNEL_MODS`;
   `elm_explorations_module(Markdown src/markdown/MarkdownExports.cpp src/markdown/MarkdownTree.cpp
   $<TARGET_OBJECTS:eco_md4c>)` and `target_link_libraries(ElmExplorations_Markdown PRIVATE
   eco_md4c)` for the include path; the JVM row `{"Elm_Kernel_",
   "eco/kernel/explorations/markdown/", "", "", {"Markdown"}}` and its copies; a `// MAP:` case.
4. **Declaration** in `src/ExplorationsKernelExports.h`, section `Markdown`:
   `HPtr Elm_Kernel_Markdown_toHtml(HPtr options, HPtr factList, HPtr markdown);`
5. **Native parse to a plain C++ tree** (`src/markdown/MarkdownTree.hpp/.cpp`, no heap access):
   - `struct MdOptions { bool gfm, tables, breaks, sanitize, smartypants; }`.
   - `struct MdNode { enum Kind { Element, Text } kind; std::string tag; std::vector<std::pair<
     std::string, std::string>> attrs; std::string text; std::vector<MdNode> kids; }` (UTF-8).
   - `MdNode renderMarkdown(std::string_view utf8, const MdOptions&)`: calls `md_parse` with flags
     `MD_FLAG_STRIKETHROUGH` (gfm) and `MD_FLAG_TABLES` (tables), and callbacks that keep an
     explicit stack of open elements and apply M2's table (newline text nodes, tight/loose list
     items from `is_tight`, the heading slug from the heading's accumulated plain text, the code
     block's final-newline rule, HTML blocks and inline HTML as text, entity decoding through
     `entity.h` and numeric references, the sanitize link test, `breaks`). Merge adjacent text;
     run M3 on each merged run of plain text when `smartypants` is on. md4c's nesting is bounded
     by its own limits; the stack is explicit, so C++ depth does not grow with the document.
   - Unit-testable on its own (step 9).
6. **Native kernel** (`src/markdown/MarkdownExports.cpp`): read the options record per M9 (record
   fields by index, `Maybe` as `Nothing` or a `Just` custom with one boxed field; the Bools with
   `Export::decodeBoxedBool`, as `Elm_Kernel_Regex_fromStringWith` reads its options record);
   copy the markdown String to UTF-8 (the runtime's String-to-UTF-8 helper, as `HtmlWriter`'s
   `str` does); call `renderMarkdown`; build the heap tree bottom-up with an explicit work list,
   using `Elm_Kernel_VirtualDom_node`, `_text` and `_attribute` (or the same `alloc::custom`
   layout, VDOM_001), rooting each level's children in one `RootedSlots` buffer and the caller's
   `factList` across every allocation; return `node "div" factList kids`.
7. **Java twin** `elm-explorations-kernel/jvm/src/eco/kernel/explorations/markdown/Markdown.java`:
   `public static Object toHtml(Object options, Object factList, Object markdown)`; build a
   `Parser` with `StrikethroughExtension` (gfm) and `TablesExtension` (tables) per call (or a
   cached one per option set, `Parser` being thread-safe), parse, and walk the AST
   **iteratively** (`getFirstChild` / `getNext` with an explicit stack, not the recursive
   `Visitor`, whose depth would follow the document's nesting and can overflow the stack, while
   the native side is iterative) implementing M2/M3 into the same nodes with `VirtualDom.node`,
   `VirtualDom.text`, `VirtualDom.attribute`. Header comment: "port of MarkdownTree.cpp; outputs
   must be equal".
8. **Compiler tables and bookkeeping**: the `inspectingKernels` entry of M9 in `Visibility.elm`
   (comment citing `MarkdownExports.cpp`); the CSV row `Elm.Kernel.Markdown.toHtml`
   (`C++ Export` `yes`, `Inspects`, the five types of M9, body
   line, evidence); `python3 scripts/check-kernel-opaque.py` (Markdown.elm declares no type, so
   nothing new is expected).
9. **C++ unit test** `test/kernel/MarkdownTreeTest.cpp` and `.hpp`, as `RegexKernelTest` is wired:
   `#include "kernel/MarkdownTreeTest.hpp"` in `test/main.cpp`, a
   `registerMarkdownTreeTests(*s.kernelIsolated)` call beside `registerRegexKernelTests`
   (main.cpp ~708), the `.cpp` in the explicit source list of `test/CMakeLists.txt` (~213), and
   `elm-explorations-kernel/src` on the test target's include path (the archive is already
   whole-archived by 01's `eco_test_link_eco_system`). Cases: `renderMarkdown` over the M2 table,
   one per row, comparing a debug serialisation of `MdNode`; and the smartypants rules.
10. **Reference script** `test/scripts/marked-reference.js` (M7), with a usage header.
11. **E2E tests** (below). For each case: write it, run it natively, run `marked-reference.js
    --compare` on the native output; a `same` case stays in the render tests, a different one
    becomes a divergence test whose `-- DIVERGENCE:` line quotes marked's output.
12. **Docs**: `design_docs/elm-divergence.md`, a markdown section listing the divergence classes
    (raw HTML escaped, fences without gfm, no bare-URL autolinks, heading slugs from plain text,
    entities decoded, and any parse corners found); `system-kernel/src/Html/Dom.elm` needs no
    change.

13. **Third-party notices** (master ruling M12): write `THIRD_PARTY_NOTICES.md` at the repository
    root, holding the license text and copyright line of md4c, commonmark-java and SRELL (already
    vendored in `elm-kernel/vendor/`). Install it with the bundle (the root `CMakeLists.txt` install
    rules that ship `eco`) and add it to the runtime jar as `META-INF/THIRD_PARTY_NOTICES.md` (the jar
    assembly in `runtime/jvm/CMakeLists.txt`). Record the runtime jar's size before and after
    commonmark-java (index, Part 6, item 2).

## Tests

`test/eco-elm-explorations` (native JIT and AOT, JVM; on JS these tests carry `-- SKIP-JS:
markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom
serialises a widget as an empty div`). Each program is a `System.simpleProgram` printing
`Html.Dom.htmlToString` of each case with `Stream.logLine`, one labelled line per case (newlines
in the output escaped as `\n` by the program, so each case is one CHECK line):

1. `MarkdownBlocksTest.elm`: paragraphs, headings 1-6, hr, block quotes, tight and loose lists,
   ordered lists, fenced code with and without info, indented code.
2. `MarkdownInlineTest.elm`: emphasis, strong, code spans, links with and without titles, images,
   hard and soft breaks, backslash escapes, escaping of `<`, `&`, quotes.
3. `MarkdownOptionsTest.elm`: `defaultOptions`; gfm with tables (aligned and unaligned columns,
   empty body); gfm with breaks; strikethrough; `smartypants` (each of the seven rules);
   `sanitize` with a `javascript:` link; `defaultHighlighting = Just "elm"` (same output as
   without).
4. `MarkdownAttributesTest.elm`: the caller's facts on the outer `div` (`class`, `id`, a style,
   an event handler that is not written, `Html.map` around the node).
5. `MarkdownLargeTest.elm`: a generated document of a few thousand blocks and nested block
   quotes and lists (GC during construction); prints the output's length and a hash
   (`String.length`, a fold) rather than the text. Keep the nesting depth below both parsers'
   limits (md4c and commonmark-java cap nesting differently; a depth of 30 is safe) and note that
   `htmlToString` itself may recurse over the tree depth.

`test/eco-elm-explorations`, JS target only (`-- JS-ONLY:` with the reason; the JVM runner already
skips `JS-ONLY` tests, `test/scripts/jvm-e2e/directives.js`, so no `-- SKIP-JVM:`):

6. `MarkdownJsWidgetTest.elm`: pins that on JS `Html.Dom.htmlToString (Markdown.toHtml [class
   "md"] "# Hi")` is `<div class="md"></div>`.

`test/elm-explorations` (all five runners, recorded from stock Elm):

7. `MarkdownBuildsTest.elm`: builds several markdown nodes with each option set inside a
   `Platform.worker` and logs `built: N` (the kernel links and runs on every backend; nothing is
   serialised).

`test/eco-divergence` (native JIT and AOT, JVM), one test per difference found by step 11, each
with `-- DIVERGENCE: marked gives <its output>`; expected at least:

8. `MarkdownRawHtmlTest.elm` (sanitize off: eco escapes raw HTML), `MarkdownFencesWithoutGfmTest.elm`,
   `MarkdownBareUrlTest.elm`, `MarkdownHeadingSlugTest.elm` (`# Hello *World*`),
   `MarkdownEntityTest.elm` (`&copy;` printed as `©`), `MarkdownImageAltTest.elm` (`![a *b*](u)`:
   marked's `alt` is the raw source), and the parse corners that step 11 finds (lazy
   continuation, list indentation, emphasis edge cases, a multi-word fence info string, a
   header-only table, `[t](javascript:alert(1))`, an HTML block under `sanitize`).

Native and JVM share every CHECK line; a JVM-only difference is a bug in one of the two renderers
or a parser difference to fix in eco's layer (JVM_KERN_002), not a `SKIP-JVM`.

## Gates

Targeted only; each test command once, output to a file.

1. `cmake --build build --target test eco-boot-native` (md4c compiles into the archive).
2. `build/test/test --filter MarkdownTree 2>&1 | tee /tmp/unit_output.txt`.
3. `TEST_FILTER=Markdown cmake --build build --target check 2>&1 | tee /tmp/test_output.txt`.
4. `ECO_AOT_PACKAGES="elm-explorations eco-elm-explorations eco-divergence" TEST_FILTER=Markdown
   cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/aot_output.txt`.
5. `cmake --build build --target eco-jvm check-jvm` (the vendor compile, the twin table, the
   five scripts), then `TEST_FILTER=Markdown cmake --build build --target jvm-e2e-full 2>&1 | tee
   /tmp/jvm_output.txt`; then `run-jar-output-tests` once (program jars now carry commonmark).
6. `TEST_FILTER=Markdown cmake --build build --target run-js-e2e 2>&1 | tee /tmp/js_output.txt`.
7. `node test/scripts/run-elm-e2e.js --project elm-explorations --filter Markdown`.
8. `sh test/scripts/check-kernel-c-symbols.sh .` (md4c's symbols are in `*.c.o`, exempt).
9. If the release image is at hand: `--target eco` under `cmake --preset release` once, to check
   md4c builds under static musl.

## Unverified / risks

- **Parser agreement.** md4c and commonmark-java both aim at the CommonMark spec, but their
  agreement on every input, and on GFM tables and strikethrough, was not tested. A difference must
  be fixed in eco's renderer layer or documented on the JVM theory page (JVM_KERN_002); it is not
  a test skip.
- **Tight-list paragraphs.** How md4c reports paragraphs inside tight list items (it gives
  `is_tight` on the list) was not traced to the line; the renderer must produce marked's
  `<li>text</li>` either way.
- **smartypants chunking.** marked applies the rules to each inline text token, whose boundaries
  differ from a "merged run"; the "start of text" anchor can differ in corners (a quote right
  after an emphasis). Found differences become divergence tests.
- **Entity tables.** md4c's `entity.c` and commonmark-java's `entities.txt` must decode the same
  names; both claim the HTML5 list.
- **commonmark-java build.** The sources were not compiled under `--release 27`; core may need a
  resource-loading detail (the `entities.txt` path) or reflection that the jar layout breaks.
- **Program jar size** grows by commonmark's classes for every JVM program; not measured.
- **Third-party license notices.** md4c (MIT) and commonmark-java (BSD-2) both require their
  notice in binary distributions. The bundle and every program jar (commonmark is in the runtime
  jar) would carry their code without the notice; eco ships no notices today (SRELL is the
  existing case). Master ruling M12 (index): this plan adds `THIRD_PARTY_NOTICES.md` (md4c,
  commonmark-java, SRELL) to the bundle install and to the runtime jar's `META-INF/`, as part of
  the vendoring steps (step 13); confirmed by the user (U7).
- **`entity_lookup` is a global C name.** md4c's `entity.h` exports `entity_lookup`. It sits in a
  `*.c.o` member, which `check-kernel-c-symbols.sh` exempts, but it can clash with another
  library's symbol of that name at link time. Building md4c with `-fvisibility=hidden` does not
  hide it inside a static archive; renaming it with `-Dentity_lookup=eco_md4c_entity_lookup` on
  the OBJECT library would.
- **href and src are not filtered without `sanitize`.** As in marked, a `javascript:` link
  passes through when `sanitize = False`. This is the same behaviour, not a new hole, but the
  node tree makes it live markup on the native side as well.
- **Kernel-header imports.** The JS header imports `Elm.Kernel.VirtualDom exposing (custom,
  doc)`; natively neither symbol exists. 01 lists this risk; this plan's tests are the first to
  link a program that uses the Markdown kernel, so they settle it.

## Review (2026-12-16)

Adversarial review against the tree and against the real `marked` (extracted from the package's
`Markdown.js` and run under node); no eco code built or run.

Changed:
- Current state: added what node shows for marked's corners: HTML block under `sanitize`, image
  `alt`, heading ids, multi-word fence info, indented code, a header-only table, the
  sanitize-link test and `[t](javascript:alert(1))`.
- M2 table: the HTML-block row (`sanitize`) keeps the trailing newlines and renders inline
  markdown, as marked does. The image `alt`, multi-word fence and header-only-table rows are
  marked as divergence corners.
- M6 and step 2: the five `check-jvm-*.sh` scripts disassemble every class in their directory,
  so "scan only eco's classes, as today" was wrong. Vendor classes now go in a separate
  directory on `-cp`.
- M9 and step 8: the `Inspects` list is now the `VirtualDom.node`/`attribute` set (`Maybe`,
  VirtualDom `Node` and `Attribute`, `Html.Dom` `Node` and `Fact`).
- Step 7: an iterative AST walk instead of the recursive `Visitor`.
- Step 9: unit-test registration as `RegexKernelTest` is registered (header, `main.cpp`, explicit
  source list, include path).
- Test 5: bounded nesting depth.
- Test 6: `SKIP-JVM` dropped (`JS-ONLY` already skips on the JVM).
- Test 8: new divergence cases.
- Risks: license notices, `entity_lookup`, unfiltered hrefs without `sanitize`.
- There was no PROBLEM note. M1/M8 already follow master ruling M8.

Verified: the package (1.0.0, BSD-3, `toHtmlWith = Elm.Kernel.Markdown.toHtml`, JS header
imports, `formatOptions`), md4c v0.6.0 (files, MIT, flags, `MD_TEXT_*`, `is_tight`, `MD_ALIGN`,
`entity_lookup`), commonmark-java 0.33.0 (BSD-2, core has no dependencies, `module-info.java`,
the `entities.txt` path, the gfm-tables extension), `HtmlWriter` escaping and void elements, the
native and Java VirtualDom builders and `Layout`, `_Dom_build`'s custom-node rendering, and 05's
contract with this plan (consistent with M8).

Unverified: md4c vs commonmark-java agreement; whether commonmark builds under `--release 27`
with eco's jar layout; tight-list reporting in md4c; program-jar growth; parser nesting limits.

## Implementation notes (2026-12-16)

Implemented as planned. Files: `elm-explorations-kernel/vendor/md4c/` (v0.6.0, commit 7fc1815a, with
`README.md` and `eco.patch`), `elm-explorations-kernel/vendor/commonmark-java/` (commonmark-parent-0.33.0,
commit 9449f074; `src/`, `resources/`, `LICENSE.txt`, `README.md`, `eco.patch`),
`src/markdown/MarkdownTree.hpp/.cpp`, `src/markdown/MarkdownExports.cpp`,
`jvm/src/eco/kernel/explorations/markdown/Markdown.java`, `THIRD_PARTY_NOTICES.md` (repository root),
`test/scripts/marked-reference.js`, `test/kernel/MarkdownTreeTest.cpp/.hpp`, the E2E tests below, and the
wiring of steps 1-4 and 8. Where this differs from the plan:

- **The two parsers did not agree; both are patched so they do.** Comparing md4c with commonmark-java over
  the 652 CommonMark spec examples and ~37,000 generated documents (five option sets) found two md4c bugs
  against the spec (`<![CDATA[` taken as an HTML block of type 4; an indented `<...>` line continuing a
  paragraph starting an HTML block) and five places where commonmark-java differs from md4c (list
  tightness with a blank line inside an open code or HTML block in an item; GFM table continuation, start
  and header rules; code spans and `\|` in table cells; tilde flanking). md4c is patched for its two bugs,
  commonmark-java to md4c's behaviour for the rest; each vendor folder's `eco.patch` (reproducible with
  `patch -p1` on upstream) and `README.md` list them. One rendering difference is handled in the renderers:
  md4c writes the leading white space of code and HTML block lines as spaces, so `Markdown.java` expands
  leading tabs the same way. After that the comparison finds 0 differences. Both renderers also replace NUL
  by U+FFFD before parsing and strip trailing blanks of a tight item's inline text (md4c reports no
  paragraph there).
- **Step 1/3:** `eco_md4c` reaches the archive through `target_link_libraries(ElmExplorations_Markdown
  PRIVATE eco_md4c)` alone (an OBJECT library linked directly adds its objects; listing
  `$<TARGET_OBJECTS:eco_md4c>` too would add them twice). `entity_lookup` is renamed
  `eco_md4c_entity_lookup` by a PUBLIC compile definition, so MarkdownTree.cpp's calls follow. Warnings off
  (`-w`, `/w`), hidden visibility.
- **Step 9:** the unit test is a plain `Testing::TestSuite("MarkdownTree")`, registered as `HtmlAsJsonKernel`
  is (in-process, `initAllocatorScaled`), not under `kernelIsolated`; it includes by relative path, so the
  test target's include path is unchanged. Five cases: the M2 table (31 inputs, plus two that fail with upstream md4c and pin its patch), smartypants, heading ids
  and the sanitize test, the heap copy printed by HtmlWriter, and 4,000 paragraphs under repeated minor
  collections.
- **Tests:** `test/eco-elm-explorations/src/Markdown{Blocks,Inline,Options,Attributes,Large}Test.elm`
  (SKIP-JS), `MarkdownJsWidgetTest.elm` (JS-ONLY), and `MarkdownTestHtmlQueryTest.elm` (SKIP-JS: Test.Html
  queries a markdown node natively and on the JVM); `test/elm-explorations/src/MarkdownBuildsTest.elm`;
  15 divergence tests `test/eco-divergence/src/Markdown*Test.elm`. Every render-test CHECK line was
  compared with `marked` by `marked-reference.js`; the divergences found are RawHtml, FencesWithoutGfm,
  BareUrl, HeadingSlug, Entity, ImageAlt, MultiWordFence, HeaderOnlyTable, JavascriptLinkParens,
  StrongEmphasis, AdjacentBlockquotes, MixedLooseList, ListIndent, EmailAutolink (marked mangles the
  address with random references) and BackslashHardBreak. An HTML block under `sanitize` and lazy
  continuation agree with marked and are render cases. A header-only table: marked gives a paragraph (not
  "an empty row" as the M2 table says). `design_docs/elm-divergence.md` 4.13 lists them.
- **Runtime jar:** 2,805,510 bytes before, 3,261,755 after (+456,245: commonmark-java's classes and
  `entities.txt` 384,522, `Markdown.java`'s classes 26,124, the notices 5,161, the rest jar overhead). A
  program jar made with the runtime bundled (`eco make --output=app.jar`) is 3.29 MB and carries
  `META-INF/THIRD_PARTY_NOTICES.md`.
- **Gates run** (each once unless noted): `test eco-boot-native` built; `build/test/test --filter
  MarkdownTree` 5/5 (run three times: the first run failed on a wrong expectation in the test,
  `/javascript:x`, which marked drops too; the third after adding the two md4c-patch cases); `TEST_FILTER=Markdown` `full` (Visibility.elm changed): native JIT 27/27, JS
  E2E 2 passed / 6 skipped (so gate 6 ran inside it); AOT 22/22 (1 JS-ONLY skip); `eco-jvm` then
  `check-jvm` green (kernel table: 5 explorations modules in 4 rows; ABI 77/77; lowering 45/45);
  `jvm-e2e-full` filter Markdown 22/22 (1 skip); `run-jar-output-tests` 9/9; `run-elm-e2e.js --project
  elm-explorations --filter Markdown` 1/1; `check-kernel-c-symbols.sh` clean; the inventory agrees (1/1/1).
  The five `check-jvm-*.sh` scans (not part of `check-jvm`; run by hand): four OK; `check-jvm-array-access.sh`
  fails on 39 hits that predate this plan (Tensor, ElmTensor, MJS), none in markdown or vendor classes.
  `check-kernel-opaque.py` fails on two rows that predate this plan (webgl `WebGL.Texture` Bigger/Smaller).
  Not run: gate 9 (release preset, no release image here).
- **Build note:** `cmake --build build --target eco-jvm check-jvm` in one call races when the jar is out of
  date (`check-jvm` builds `jvm-runtime` in a nested ninja while the outer one builds it too); run them one
  after the other.

