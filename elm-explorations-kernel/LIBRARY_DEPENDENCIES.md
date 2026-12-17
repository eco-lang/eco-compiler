# elm-explorations Kernel Library Dependencies

This document summarizes the third-party libraries the elm-explorations kernels use, natively (C and
C++) and on the JVM (Java). `CMakeLists.txt` in this directory is the authoritative source for the
native build; the JVM sources join `eco-runtime.jar` through `eco_jvm_add_sources`
(`cmake/EcoJvm.cmake`).

## Chosen Libraries

| Category | Library | Side | License | Notes |
|----------|---------|------|---------|-------|
| **Markdown** | md4c 0.6.0 (C) | native | MIT | `vendor/md4c/` (`md4c.c`, `md4c.h`, `entity.c`, `entity.h`), with a two-hunk local patch (`vendor/md4c/eco.patch`, `README.md`); built as the OBJECT library `eco_md4c` into `ElmExplorations_Markdown`, warnings off, `entity_lookup` renamed `eco_md4c_entity_lookup` |
| **Markdown** | commonmark-java 0.33.0 (Java) | JVM | BSD-2-Clause | `vendor/commonmark-java/`: the `commonmark`, `commonmark-ext-gfm-tables` and `commonmark-ext-gfm-strikethrough` artifacts as source (packages `org.commonmark.*`), plus core's `entities.txt`, with a local patch (`vendor/commonmark-java/eco.patch`, `README.md`); compiled into `eco-runtime.jar` without eco's lint (`eco_jvm_add_vendor_sources`, `cmake/EcoJvm.cmake`) |

Both notices are in `THIRD_PARTY_NOTICES.md` at the repository root (master ruling M12), installed with the
bundle as `share/eco/THIRD_PARTY_NOTICES.md` and carried by the runtime jar (and so by every program jar
made with the runtime bundled) as `META-INF/THIRD_PARTY_NOTICES.md`.

---

## Summary by Module

| Module | Package | Functions | Libraries Used |
|--------|---------|-----------|----------------|
| **MJS** | linear-algebra | 86 | None. The formulas are ported from the package's `MJS.js` (MIT); its notice is in the headers of `src/linear-algebra/MJSExports.cpp` and `jvm/.../linearalgebra/MJS.java` |
| **WebGL** | webgl | 17 (+ `shader`) | None. Behaviour from the package's `WebGL.js` (BSD-3-Clause), reduced to decision D2 (nothing renders); new code (`src/webgl/WebGLExports.cpp`, `jvm/.../webgl/WebGL.java`); links `ElmKernel_VirtualDom` (the canvas node). `shader` is called by the compiler for a `[glsl| |]` literal, not named in the package |
| **Texture** | webgl | 2 | None. `load` fails with `LoadError` (no IO), `size` is unreachable (`unsupportedNatively`); new code (`src/webgl/TextureExports.cpp`, `jvm/.../webgl/Texture.java`); links `ElmKernel_Scheduler` |
| **Test** | test | 1 | None. Behaviour from the package's `Test.js` (BSD-3-Clause); new code (`src/test/TestExports.cpp`, `jvm/.../test/Test.java`) |
| **HtmlAsJson** | test | 4 | None. Behaviour from `HtmlAsJson.js` and elm/virtual-dom (BSD-3-Clause); new code; links `ElmKernel_Json` (Json.Value building) |
| **Markdown** | markdown | 1 | md4c (native, `src/markdown/MarkdownTree.cpp`), commonmark-java (JVM, `jvm/.../markdown/Markdown.java`); the output shapes follow the package's `marked` (MIT, in its `Markdown.js`), re-implemented, not copied |
| **Benchmark** | benchmark | 2 | None. Behaviour from the package's `Benchmark.js` (BSD-3-Clause); new code (`src/benchmark/BenchmarkExports.cpp`, `jvm/.../benchmark/Benchmark.java`); calls only the runtime (Task binding, scheduler, `callClosureK`) |

The function counts are the inventory's (`scripts/explorations-kernel-inventory.py`): the
`Elm.Kernel.<Module>.<name>` references in each package's Elm sources.

---

## Build System Integration

Each module is a static library (`ElmExplorations_<Module>`) defined in `CMakeLists.txt` with
`elm_explorations_module()`. Include directories are `src/`, `elm-kernel/src`, `runtime/src` and
`runtime/src/platform`. A module links `PRIVATE` only the `ElmKernel_<X>` archives whose symbols it
calls; vendored C (`vendor/`, `*.c.o` members) is exempt from `check-kernel-c-symbols.sh`.
