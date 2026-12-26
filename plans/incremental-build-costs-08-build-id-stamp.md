---
status: not-started
updated: 2026-12-26
---

# Part 08: the build id as the cache stamp

Part of `incremental-build-costs-00-master.md`.

## Aim

To name itself in the cache stamp, the compiler reads and hashes its whole executable on every
build that needs the stamp. That takes about 0.4 s, most of the time of a small project's build.
After this part it reads an id that the linker stored in the executable, which takes no measurable
time.

## What we know

M = measured, R = read in the code, E = estimated. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM,
container; single runs. The hash times are from a C++ copy of the code.

| Executable | Read and hash, as now | Hash through `mmap` | |
|---|---|---|---|
| a compiler made by `eco make --output=<exe>`, 138.6 MB | 371 to 402 ms | 122 to 132 ms | M |
| `eco` linked by CMake, 324.9 MB, with debug information | 806 ms | 274 ms | M |

The builds below were made with the 138.6 MB compiler:

| Build | Whole build | The phase that computes the hash | |
|---|---|---|---|
| 3 modules | 528 ms | 421 ms | M |
| 3 modules, `--no-cache` | 605 ms | 461 ms | M |
| the compiler after `nl-e1` | about 28 s | about 0.37 s of it is the hash | M |

- The value is `Eco.Hash.executableHash`, computed by `executableHashHex`
  (`eco-kernel/src/eco-kernel/Hash.cpp:210`). It is used in the stamp (`GenerateMlir/Slices.elm:132`)
  and compared with `""` in `Backend.unitCacheMode` (`GenerateMlir/Backend.elm:930`) and
  `SpecState.modeFor` (`Monomorphize/Solver/SpecState.elm:180`). `--no-cache` pays for it too (R).
- `eco-run` already does what is proposed. It is linked with `--build-id=sha1`
  (`runtime/src/jit/EcoRun.cmake:57`) and reads the note from its own mapped image
  (`noteBuildId` in `runtime/src/jit/EcoRunBuildId.cpp`).
- Two kinds of compiler executable exist. `eco` and `eco-quick`, linked by CMake
  (`eco_apply_unified_link`), already have a 20-byte build id on the dev image, because clang
  passes `--build-id` to the linker by default (M, `readelf -n`). A compiler made by
  `eco make --output=<exe>` has none (M): `EcoNativeDriver.cpp` calls the linker itself. The
  bootstrap's final `eco` is of the first kind; its stage compilers (`eco-2`, `eco-compiler`) are
  of the second.
- So the compiler that users and developers run already carries the id, and still reads and hashes
  its whole file: about 0.8 s at 324.9 MB, more than the builds above show.

## Design

`executableHashHex` returns the build id of the running executable if it has one, and otherwise the
hash of the file, as now but read through `mmap`.

- **Linux:** the `NT_GNU_BUILD_ID` note, a 20-byte hash that the linker computes from its whole
  output (`sha1` names the length; lld uses another hash function).
- **macOS:** `LC_UUID`, as `EcoRunBuildId.cpp` reads it. Not verified on a machine.
- **Windows, and executables without a note:** the hash of the file.

It is as sound as the hash of the file: any change to code or data changes the linker's output, and
so the id. Neither covers shared libraries that the executable loads. `strip` keeps the note, and
the code it names is the same. The one difference is a tool that patches the executable after
linking, which keeps the id.

Only `eco`, `eco-quick` and the static probe get the flag, through `eco_apply_unified_link`. On
the dev image the flag changes nothing today; it makes the id independent of the compiler driver's
default. On Linux the executables that `EcoNativeDriver.cpp` links get no id and use the fallback:
these are users' programs and the bootstrap's stage compilers, and their bytes stay as they are.
(On macOS the linker writes `LC_UUID` by default, so there they would take the id; not checked.)

JavaScript and the JVM keep returning `""`, which turns the caches off there. The stamp's inputs
keep their form, so `cacheFormatVersion` stays. The stamp's value changes once, as with every new
compiler, and the first build fills a new stamp folder.

CGEN_118 says the stamp holds "the compiler's executable". Change that to: "the compiler's build id,
or the hash of its executable when it has none".

## Steps

### BI1. One reader of the build id

- New header `runtime/src/platform/BuildIdNote.hpp`, with `toHex`, `noteBuildId`, the walk to the
  main program, and the macOS `imageUuid`, moved out of `EcoRunBuildId.cpp`, which then includes it.
  `eco-kernel` cannot use `EcoRunBuildId.cpp` itself, as that is part of `EcoRunDriver`
  (`EcoRun.cmake:36`). The functions leave an anonymous namespace for a header, so they become
  `inline`. `EcoKernel_Hash` already has `runtime/src` on its include path
  (`eco-kernel/CMakeLists.txt:145`).
- **Check:** `eco-run` builds, and a second run of one program still finds what the first stored
  under the folder named by `eco::run::buildId()`: the unit objects, the program set, and the
  fragment entries that lowering in parts keeps there (JITC_008, on by default since 2026-12-26).
  Where `--verbose` prints `lowered in parts: N, M of them from the cache`
  (`EcoProgramLoader.cpp`), M equals N.

### BI2. Use it, with `mmap` as the fallback

- `eco-kernel/src/eco-kernel/Hash.cpp`: split `executableHashHex` into the build id and
  `fileHashHex(path)`, declared in `Hash.hpp`. The latter maps the file on Linux and macOS; an
  empty file is hashed without mapping it, since `mmap` of length 0 fails. On Windows it keeps the
  read, into a buffer of the file's size.
- Comments: `Hash.hpp:62`, `KernelExports.h:157`, `eco-kernel/src/Eco/Hash.elm:67`, the title line
  of `Hash.cpp`, `GenerateMlir/Slices.elm:113-116`, and the docstrings of `Backend.unitCacheMode`
  and `SpecState.modeFor`. They promise the hash of the file; the new promise is a string that
  identifies the build. Its length may differ.
- **Check:** a new C++ test, `test/kernel/ExecutableHashTest.cpp` (beside
  `KernelExportsTest.cpp`), listed in `test/CMakeLists.txt:143` and `test/main.cpp`:
  - `fileHashHex` of a temporary file equals `bytes128Hex` of its bytes, also for an empty file,
    and a missing file gives `""`;
  - on Linux, with `test` linked with `LINKER:--build-id=sha1`: `executableHashHex()` equals
    `eco::run::buildId()` (`test` links `EcoRunDriver`, `test/CMakeLists.txt:388`), has 40 digits,
    and differs from `fileHashHex` of the running executable. "Not empty" would not do: the
    fallback is not empty either, so a note reader that is broken or never called would pass.

### BI3. Link `eco` with a build id

- `compiler/CMakeLists.txt:915`, `eco_apply_unified_link`: on Linux,
  `target_link_options(${target} PRIVATE "LINKER:--build-id=sha1")`, as `EcoRun.cmake:57` has it.
- `test/scripts/check-incremental-build.py`: a new option `--require-build-id`. On Linux it exits
  with an error if `readelf -n` shows no build id in `--eco`. Only the CMake uses pass it:
  `_incremental_build` (`compiler/CMakeLists.txt:1354`), which serves `incremental-build` and
  `bootstrap` and always gives `$<TARGET_FILE:eco>`. Without this a lost flag would only make
  builds slower, and nobody would notice. It cannot be unconditional: parts 03, 04 and 09 give the
  script compilers made by `eco make --output=<exe>`, which have no id.
- **Check:** with a freshly built `eco-quick`, `readelf -n` shows the id, and
  `strace -f -e trace=openat` of one build shows no open of the compiler's own executable (today
  it shows one). Two links of the same inputs give the same id, and a link after a change to the
  C++ runtime gives another and uses a new folder under `mlir-cache/`.
  `check-incremental-build.py --edits all` passes. Time the 3-module project once.

## Gates

- Baseline: before BI2, time the 3-module build once with the CMake-linked `eco` or `eco-quick`,
  and read its size again: 324.9 MB is of the tree before part 06 of the front-end series landed,
  which changed the back end that `eco` links.
  The numbers under "What we know" are of a compiler of the other kind and are not that baseline.
- After BI3 the phase that computes the hash is shorter by the hash's time: about 0.8 s for the
  324.9 MB `eco` (E, from the C++ copy), on every build of every project. A compiler made by
  `eco make --output=<exe>` takes the `mmap` fallback and saves about 0.25 s (E): the 3-module
  build then takes about 0.3 s in place of 0.53 s, and `nl-e1` about 0.25 s less of 28 s, which a
  single run may not show.
- All 27 corpus edits give the bytes of a clean build.
- Owed at the end, once, on the user's go: `cmake --build build --target full`, `bootstrap`, and the
  heap-validate run. The static musl release needs its own Docker build to show that the note is
  there and can be read.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| `dl_iterate_phdr` behaves differently in a static musl executable. | The release build above. If no note is found, the fallback still gives a right stamp. |
| The linker omits the note, or its id does not depend on the contents (`--build-id=uuid`). | The `readelf` check, and the two links of BI3. |
| The executable is patched after linking and keeps its id. | Not caught. Nothing in our packaging does it. |

No decision is needed. If the build id were not wanted, the `mmap` fallback alone would save about
0.25 s per build.

## Not in this plan

- Evaluating the stamp only when a cache is on. With a build id it costs nothing.
- Naming the compiler's build in `d.dat` (see part 07).
- Build ids in users' programs.
