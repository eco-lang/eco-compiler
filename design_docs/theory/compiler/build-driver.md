# The build driver

The build driver is the Elm code inside the compiler that takes a project on disk to a finished compile. It locks the project, finds its root, reads the settings, and loads or rebuilds the project details: the solved package dependencies, the built packages, and the recorded state of every local module. It then follows imports from the entry modules and compiles the modules in parallel, reusing a module's cached result unless its source file has changed or a module it imports has a changed interface. The output format, chosen once for the build, decides which compiled form every module and package is built in and what happens next. For JavaScript or HTML the driver hands the untyped graphs to the Elm generator. For an MLIR file or a native executable it loads the typed graphs, runs the whole-program steps and writes MLIR, and for a native executable it then lowers and links inside the same process. Everything the driver needs from the host, such as files, processes, network access and the garbage collector, goes through one input and output layer that has the same interface on every host, so the same Elm source runs when built by stock Elm, as JavaScript and as native code. That is what lets the compiler compile itself.

## What the driver owns

The driver decides what has to be rebuilt and leaves how to compile it to the compiler's phases. It owns the project on disk: where the caches are, which of them are still valid, which packages are needed and where they come from. It owns no phase. It calls the per-module compile and the whole-program step list and reimplements neither, so a build and the compiler's tests run the same middle end.

Two facts shape the rest. The driver is Elm code that an earlier build of the compiler compiles, starting from stock Elm, and stock Elm cannot touch files or start processes; that fact shapes the input and output layer. And a self-compile is large enough that cache size and peak memory decide whether it finishes; that fact shapes the cache format and the handoff to the native back end.

## How a build runs

```mermaid
flowchart LR
    cli[command line<br/>or JSON request] -- "flags" --> lock[lock project,<br/>find root,<br/>read settings]
    lock -- "settings and hash" --> det[project details:<br/>solve, verify,<br/>build packages]
    det -- "module states" --> build[crawl imports,<br/>compile in parallel]
    build -- "untyped graphs<br/>(JavaScript, HTML)" --> js[Elm JavaScript<br/>generator]
    build -- "typed graphs<br/>(MLIR, native)" --> gen[whole-program steps]
    gen -- "MLIR bytecode" --> out[MLIR file<br/>or in-process native link]
```

A build reaches the driver through one of two entry points. The command line initializes a project, builds it, installs and removes packages, bumps a package's version and shows the difference between two versions of a package. A second entry point reads JSON requests on standard input so that other tools can embed the compiler. Both parse their input and pass it to the same builder code. Much of the driver's source tree is support code inherited from the Elm toolchain, such as containers, zip handling and pretty printing, and has no design role of its own.

After the entry point, a build passes through three stages in order: project details, crawl and compile, then generation. All three read and write one cache on disk.

### Project details

The project details are the cached record of everything outside the project's own modules: the solved dependency versions, the built packages, and the last known state of each local module. The driver loads them, or regenerates them when they are missing or no longer valid. They stop being valid in these cases. The contents of `elm.json` or of a linked local package changed, by their hashes. The settings hash differs from the stored one, as [compiler.md](compiler.md) describes. Or the build asks for a different compiled form from the one the details hold: the typed graph for MLIR and native output, or the untyped graph for JavaScript.

A build writes only the form its output needs. Writing both on every build would add input and output that the build never reads back, and at the scale of a self-compile that cost matters. The price is a rule every reuse decision must keep: a cached package or module counts as reusable only if the artifact for the current form exists. Without that check, a cache written by a JavaScript build reaches a native build that finds no typed artifacts, and the build fails with a corrupt cache.

Eco's own library packages, the kernel package and the system package, are not in the public package registry. The driver finds them through a command line option that names a local package directory, and by looking beside the installed compiler. In both cases it treats the directory as read-only: it copies the package into the user's package cache, builds it there, and refreshes the copy when the source's fingerprint changes. The driver does not build in the source directory, because an installed compiler's directory may belong to root and cannot be written. An application can be marked as a kernel application, which lets it contain the kernel JavaScript that normally only kernel packages carry. The compiler is the reason: every self-compilation stage builds it as a kernel application, so that its kernel build root compiles kernel modules from their JavaScript source instead of only checking that they exist. A project file may name any 0.19 patch release of Elm, because the language is the same across patch releases.

### Crawl and compile

The driver crawls imports outward from the entry modules and starts a task for each module. Each task puts its result into a slot that one task fills and any number of tasks wait on, which the code calls an MVar. Import cycles are reported at the end of the crawl. The compile then runs every module at once: a module waits on the slots of the modules it imports and starts as soon as they are filled, so independent modules compile in parallel without a separate scheduler.

Reuse has early cutoff on interfaces: the exported names and types of a module. Each module's entry records the hash of its own interface and, for each import from the project, the hash of the interface it was compiled against, the names it asks that import for, and the hash of the part of the interface those names select. The module is recompiled when an import's interface has another hash and the part it asks for has another hash too. Editing a function body without changing its type therefore recompiles only that module, and so does exposing one more function that no importer writes. Comparing hashes, rather than the numbers of the builds in which things last changed, keeps the answer right however long an importer lagged behind: because it had errors, or because the last builds were of another entry point. The order of the checks is the design:

```text
crawl:
  content hash differs from the recorded one, or docs needed -> changed (parse again)
  otherwise                                                  -> cached
check, once the dependencies' results are in:
  some import's interface hash is not the recorded one,
    and neither is the hash of the part asked of it       -> recompile
  otherwise:
    cached, and this form's artifact exists (typed or untyped) -> reuse
    cached, but the artifact is missing                        -> recompile
    changed                                                    -> compile
after a compile:
  the new interface's bytes have the hash of the interface file -> its hash stays, importers are not recompiled
  otherwise write the interface                                 -> importers that ask for something that changed recompile
```

What a module asks for is found from its parsed source alone: every name written with an import's prefix, every name its `exposing` list has, and, for `exposing (..)`, every name written without a prefix. A list like that can be wrong, and a missed name would mean a stale module. So the list is not only used to compare. The module is compiled against the interfaces cut down to it, and the hash that is recorded is of those same cut-down interfaces. The compiler cannot use what it was not given, so a missed name shows at once as a name that is not found, in clean builds too. Any failure is followed by a second attempt against the whole interfaces, whose result counts. That gives error messages all the names to suggest from. If the second attempt succeeds, the list was wrong: the module is recorded without an asked part, and `--stats` counts it (`ASKED fallback=`), which the tests require to be 0. A clash that the cut hides would not show this way. It cannot occur, because a name is asked of every import that could offer it (CANON_007).

Checked against `compiler/src/Builder/Build.elm`. The source check reads every file and compares a hash of its bytes. Modification times and paths take no part, so a touched file, a file edited and changed back, and a project copied to another place compile nothing, and an edit that keeps the time is not missed. When a file is edited between the crawl and its compile, the entry records no hash, and the next build parses the file again. The "docs need" is whether the build needs the module's documentation. The artifact check is the rule from the previous section, applied per module.

Whether a compiled module's interface is new is decided on bytes as well. The new interface is encoded once, and its hash is compared with the hash of the file that the last compile left; the old file is not decoded. That is the same comparison that every later build makes through the entries, so it cannot disagree with them, and it can only err towards work: a file that says the same in other bytes is written again, and each importer is then decided by the part that it asks for (BUILD_008).

An entry is a claim about module files, and those are written one by one, before the entries are stored at the end of the compile. A build that is killed in between leaves files that no entry describes, and so does another build of the same folder that runs at the same time, since builds do not wait for each other. So an entry also holds the hash of the module's interface file and of its compiled graph, and each file is compared with it when it is read. The comparison costs little, because a file is hashed only when it is read anyway. A file with another hash, a damaged one and a missing one are all treated alike: the build starts again without the entry of that module, which is then compiled. Only the modules concerned are compiled again, and the user is told nothing, because nothing is wrong with the program (BUILD_006).

Only the per-module half is incremental. Monomorphization, global optimization and code generation each need the whole program to be correct, so they run in full on every build. Making them incremental is a design question of its own, and partial reuse of their results does not belong in the module compile.

### Generation

For native output the driver loads every package's typed artifacts, merges the modules compiled in this build with the cached typed graphs it reads back from disk, and runs the whole-program step list to a monomorphic program, then writes MLIR. The step list lives in the compiler, not in the driver, so the tests exercise exactly the steps a build runs. For JavaScript output the driver passes the untyped graphs and the entry points to the Elm generator, and the whole-program steps do not run.

A module that was compiled in this build is not taken as the compiler left it in memory. It is decoded from the bytes of its typed file, so that the rest of the build runs on the graph that a later build will read from that file. Those bytes are made once, where the file is written, and go on with the module: to the comparison that notes a module whose definitions only moved, to the hash that decides whether the build may end early, and to that decode. They are never read back from the file, which another build may have replaced. A build that writes no caches makes them when they are first needed (BUILD_007).

For a native executable the driver writes MLIR bytecode to a temporary file in the build directory and calls the C++ back end inside the same process to lower and link it. Just before that call, the driver asks the runtime for one major collection that returns freed memory to the operating system. Without it a self-compile comes close to exhausting a 15 GB machine: the front end's heap is mostly garbage by then, but the runtime never hands it back. The collection only helps if nothing still points at the dead data, so the driver avoids holding any. The progress channel carries results without their payloads, crawl slots are dropped after their last read, and MLIR is written in batches chained one after another.

The collection is requested as a Task. An explicit collection is a point where the mutator synchronizes with the collector, and the rule for explicit collections allows one only from a kernel's Task, at the moment the scheduler runs it, never from the middle of pure code.

Measured, collections at the boundaries between front-end phases do not lower the peak, and each costs one to four seconds, so the driver has none.

### The cache on disk

Every cached file for a project lives under one directory in the project root, named after the compiler version. A compiler never reads another version's cache, and a change to the artifact format comes with a version change, so a stale format is recompiled rather than misread. Packages are cached the same way under the user's home directory.

Per module the cache holds an interface file and one compiled graph, untyped or typed. The typed graph is the larger. Stored naively it would dominate a cold front-end run, mostly because the same types repeat throughout a module, so each typed file stores every distinct string and type once, in tables at the head of the file ([front-end.md](front-end.md) describes the format). A typed file also holds less than the graph in memory: fields that can be rebuilt are dropped, and come back as inert defaults on load.

Writes go to a temporary file that is then renamed into place, so a crash or a concurrent reader never sees half a file. No build is kept out of a cache directory that another one uses. Builds that run side by side in one directory each make the right output, because no file is trusted by its name alone, but they replace each other's files, and so compile more. An option gives each build its own subdirectory, which the end-to-end tests use. A native, MLIR or jar build of everything pays for these caches and gets nothing back, so the setting `incremental` decides whether one keeps them: off by default with `--optimize`, on otherwise and for `eco run`. The output is the same either way, so the setting has no part in the settings hash. A one-shot build still reads the module files an earlier build left, and changes none.

## Three hosts, one source

The compiler runs on three hosts. Stock Elm builds it first, and that build runs under Node. The compiler then builds itself as JavaScript with Eco's own kernels, and finally as native code. Fixed-point checks between the stages compare what successive compilers produce, so all three must behave alike.

Every host facility therefore goes through an Eco package whose functions end in kernels with JavaScript and C++ implementations: `eco/system` for files, the console, the environment, processes and HTTP, and `eco/kernel` for MVars, the garbage collector, hashing, crashes and the native back end. Eco compiles these packages directly. Stock Elm cannot compile kernel code outside Elm's own packages, so the stock-Elm build compiles generated copies of the modules the compiler imports, whose kernel references are placeholders, and a script then links the same JavaScript kernels into its output. All three hosts therefore run one implementation of each facility. The compiler still has two build roots, one for the stock-Elm build and one for the Eco build, because the two compile the packages in different forms.

A failure crosses the kernel boundary as a neutral tuple, such as a tag, a path and a message, which the package's Elm code turns into a typed error. A structured error record will not work there: the compiler decides how records are laid out, so kernel code cannot build one that matches.

The compiler's version is stamped into a file generated in the build tree from a checked-in baseline, so configuring a build never rewrites a tracked source file.

## Changing the build driver

A change fits when the driver still decides what to rebuild while the phases decide how, every host facility stays behind the paired modules, and every cache stays keyed so that a stale file is recompiled and never trusted. Driver changes must leave the emitted output byte-identical; plans for driver work state that as their gate. The self-compilation chain's fixed-point checks catch the most dangerous way to break it, a driver that makes output depend on the host or on the run.

### Examples of changes that fit the theory
- A command line option is threaded from the build command's flags to the build or generation code that reads it. Separate build directories, one-shot builds, the settings file and local packages all take this route.
- A host operation goes into `eco/system` (or, if only the compiler needs it, `eco/kernel`) with its JavaScript and C++ kernels in one change, failures reported as a neutral tuple; the stock-Elm build picks it up through the generated copies.
- A bundled package joins the list the driver probes beside the installation, and the install rules. The system package has this shape.
- A change to the typed artifact format bumps the format version and updates the artifact rules, and old caches recompile.
- A tunable value extends the settings record and contributes to the hash only if it changes generated artifacts.
- A more precise error goes through the driver's reporting module, so every command reports it the same way.

### Examples of changes that would break the theory
- Calling a host facility from compiler code other than through `eco/system` or `eco/kernel`, for example through a Node-only module, leaves the native stages with no way to perform it, so the self-compilation chain breaks. Add the operation to a package, with both kernels.
- Building a cache path by hand, instead of through the driver's path helpers for the current build directory, makes side-by-side builds share and corrupt one cache. Use the helpers.
- Reusing a cached module or package without checking that the artifact for the current form exists lets a JavaScript build's cache reach the native path. Keep the check in every reuse decision.
- A setting that changes artifacts but stays out of the hash leaves stale caches, and an unrelated setting in the hash forces cold builds. Decide the setting's hash contribution when it is added.
- Holding whole graphs in closures, channels or MVars across the handoff to the back end means the collection before linking frees nothing. Drop references at their last use.
- Making compiler code branch on what a collection reports. The report's times and memory figures are observations that vary from run to run, and the rule for explicit collections forbids Elm control flow from reading them. Output that depended on them could differ between runs, which the bootstrap's byte-for-byte fixed-point checks would reject. Treat the report as diagnostics only.
- Adding reuse of whole-program results inside the module build gives wrong programs, because those phases need the whole program. Treat incremental whole-program phases as their own design.

## References

Parent: [compiler.md](compiler.md).

Code:

- `compiler/src/Terminal/Main.elm`, `compiler/src/Terminal/Make.elm`: the command line, flags, output dispatch and the native handoff through `Eco.NativeDriver.lowerAndLink`. `compiler/src/Terminal/Run.elm`: the command line of `eco run` (split at the first `--`); `Terminal/Make.elm`'s output `Run` writes the program to a per-run hand-off file and, after the cache writes and `--stats`, hands it to eco-run through `Eco.NativeDriver.runJit`, which replaces the process (`plans/eco-run-jit-09-cli.md`, SYS_010 `ExecHandOver`). `compiler/src/API/Main.elm`: the JSON entry point.
- `compiler/src/Builder/Deps/Details.elm`: project details, dependency solving, package builds and cache validity (`needsTypedOpt`).
- `compiler/src/Builder/Build.elm`: crawl (`crawlWithTime`), parallel compile, the reuse checks (`checkDepsHelp`, `handleCachedWithArtifactCheck`), early cutoff (`RSame`, `RNew`), `fromExposed`, `fromPaths`, `OneShot`.
- `compiler/src/Builder/Generate.elm`: typed artifact loading, the call into `Compiler.Pipeline.Steps`, streaming MLIR output, and the JavaScript drivers.
- `compiler/src/Builder/Stuff.elm`: `eco-stuff/<version>` paths, the `*WithBuildDir` helpers, `withRootLockBuildDir`, `writeBytesAtomic`, `bundledPackages`. Per-module files `.eci` (interface), `.eco` (untyped), `.ecot` (typed), `.ecom` (a note that the module has only moved, `Builder/MovedModule.elm`); `d.dat` lists the modules, with the hashes of each one's source, `.eci` and artifact (format `Details.detailsFormatVersion`); package files `artifacts.dat` and `typed-artifacts.dat` under `~/.eco/<version>/packages/`. `compiler/src/Builder/Deps/TypedArtifacts.elm`: the layout of `typed-artifacts.dat` and the hash that stands for a package (ECOT_006).
- `compiler/src/Builder/Eco/Config.elm`: reads `eco-config.json` and the developer environment overrides. `compiler/src/Builder/GcPoints.elm`: `preLink` and `Eco.GC.majorGC`.
- `compiler/src/Builder/Reporting/Exit.elm`: error reports.
- `compiler/bin/index.js`: the loader of stage 1, which stock `elm make` builds and `compiler/scripts/post-process-stock-elm.js` links eco's JavaScript kernels into (`plans/stage1-direct-kernel-linking.md`).
- `compiler/src-version/`: the version baseline. `compiler/CMakeLists.txt`: the self-compilation stages and the `build-xhr` and `build-kernel` roots.
- Options: `--builddir`, `--no-cache`, `--incremental` (`Terminal/Make.elm`'s `incrementalByDefault`), `--config`, `--local-package`, `--kernel-package`.

Documents:

- `design_docs/incremental-builds/`: the incremental scheme and its limits.
- `compiler/README.md`: covers the compile phases but not the builder, caches or host layer.

Invariants (`design_docs/invariants.csv`): IO_ERR_001, IO_ERR_002, FORBID_IO_001 (host input and output), ECOT_001 to ECOT_003 (typed artifact format), BUILD_001 (module reuse), CANON_007 (what a module asks its imports for), GC_DET_001 and HEAP_076 (explicit collection).
