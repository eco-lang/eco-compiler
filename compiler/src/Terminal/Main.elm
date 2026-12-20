module Terminal.Main exposing (main)

{-| The program behind the `eco` command: it says which subcommands exist, what
each one accepts, and which command module runs it.

A subcommand is described as a `Terminal.Terminal.Internal.Command`: its name,
help text, the argument and flag shapes shown in help, and a `run` function.
Those shapes only describe; they parse nothing. Parsing is done inside each
`run` by a chain of `Terminal.Terminal.Chomp` chompers, which reads the
positional arguments and flags, rejects any flag the command does not declare,
and hands the result to the command module's own `run`. So each flag appears
twice in this file, once in the declared flags for help and once in the
chomper chain, and the two lists are kept in step by hand. The exception is
`make`'s compiler-setting flags, which `Terminal.Make.addSettingFlags` and
`Terminal.Make.settingsChomper` both build from the one list
`Builder.Eco.Config.subset`.

The available commands are `init`, `make`, `run`, `install`, `uninstall`,
`bump` and `diff`. `test` is listed with them but is not run here: `main` hands
a command line that starts with `test` over to `eco-test` before
`Terminal.Terminal.app` sees it (`Terminal.Test`). `run` parses its own command
line in `Terminal.Run`, which splits it at the first `--` so that the program's
arguments are never taken for eco's, and checks with
`Eco.NativeDriver.runSupported` that this build may run programs before
anything is read or built. One further slot in the command list is
`Terminal.Terminal.disabled`, so it is neither listed nor runnable.

Some help text is worded as for the Elm compiler: the closing message points
to the Elm Slack.


# Program Entry

@docs main

-}

import Compiler.Elm.Version_Build as Version_Build
import Compiler.Reporting.Doc as D
import Eco.NativeDriver
import System.Exit as Exit
import System.IO as IO
import Task exposing (Task)
import Terminal.Bump as Bump
import Terminal.Diff as Diff
import Terminal.Init as Init
import Terminal.Install as Install
import Terminal.Make as Make
import Terminal.Run as Run
import Terminal.Terminal as Terminal
import Terminal.Terminal.Chomp as Chomp
import Terminal.Terminal.Error as Error
import Terminal.Terminal.Helpers as Terminal
import Terminal.Terminal.Internal as Terminal
import Terminal.Test as Test
import Terminal.Uninstall as Uninstall


{-| The program: hands `eco test …` over to `eco-test` (`Terminal.Test.forward`),
and otherwise runs the command line given to `eco` and then exits the process
with success.

The explicit exit is what ends the process; `System.IO.runOrHandOver` does not
stop by itself when the task finishes.

-}
main : IO.Program
main =
    IO.runOrHandOver Test.forward
        (app
            |> Task.andThen (\() -> Exit.exitSuccess)
        )


{-| The command-line application: the greeting, the closing message, and the
registered commands, with one disabled slot.
-}
app : Task Never ()
app =
    Terminal.app intro
        outro
        [ Terminal.enabled test
        , Terminal.enabled init
        , Terminal.enabled make
        , Terminal.enabled run
        , Terminal.enabled install
        , Terminal.enabled uninstall
        , Terminal.enabled bump
        , Terminal.enabled diff
        , Terminal.disabled
        ]


{-| The greeting shown above the list of commands, naming the user-facing Eco
version and recommending the Elm guide.
-}
intro : D.Doc
intro =
    D.vcat
        [ D.fillSep
            [ D.fromChars "Hi,"
            , D.fromChars "thank"
            , D.fromChars "you"
            , D.fromChars "for"
            , D.fromChars "trying"
            , D.fromChars "out"
            , D.green (D.fromChars "Eco")
            , D.green (D.fromChars Version_Build.userFacing)
                |> D.a (D.fromChars ".")
            , D.fromChars "I hope you like it!"
            ]
        , D.fromChars ""
        , D.black (D.fromChars "-------------------------------------------------------------------------------")
        , D.black (D.fromChars "I highly recommend working through <https://guide.elm-lang.org> to get started.")
        , D.black (D.fromChars "It teaches many important concepts, including how to use `eco` in the terminal.")
        , D.black (D.fromChars "-------------------------------------------------------------------------------")
        ]


{-| The closing message shown below the list of commands, suggesting the Elm Slack
for help.
-}
outro : D.Doc
outro =
    D.fillSep <|
        (List.map D.fromChars <|
            String.words <|
                "Be sure to ask on the Elm slack if you run into trouble! Folks are friendly and happy to help out. They hang out there because it is fun, so be kind to get the best results!"
        )



-- ====== INIT ======


{-| The `init` command, which takes no arguments and the `--package` and `--yes`
switches, and runs `Terminal.Init.run`.
-}
init : Terminal.Command
init =
    let
        summary : String
        summary =
            "Start an Elm project. It creates a starter elm.json file and provides a link explaining what to do from there."

        details : String
        details =
            "The `init` command helps start Elm projects:"

        example : D.Doc
        example =
            reflow
                "It will ask permission to create an elm.json file, the one thing common to all Elm projects. It also provides a link explaining what to do from there."

        initFlags : Terminal.Flags
        initFlags =
            Terminal.flags
                |> Terminal.more (Terminal.onOff "package" "Creates a starter elm.json file for a package project.")
                |> Terminal.more (Terminal.onOff "yes" "Reply 'yes' to all automated prompts.")
    in
    Terminal.Command
        { name = "init"
        , summary = Terminal.Common summary
        , details = details
        , example = example
        , args = Terminal.noArgs
        , flags = initFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    chunks
                    [ Chomp.chompExactly (Chomp.pure ())
                    ]
                    (Chomp.pure Init.Flags
                        |> Chomp.apply (Chomp.chompOnOffFlag "package")
                        |> Chomp.apply (Chomp.chompOnOffFlag "yes")
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags initFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Init.run args flags)
        }



-- ====== TEST ======


{-| The `test` command, as `eco --help` lists it. Its `run` is reached only
when `main`'s dispatch did not hand the command line over, which it always does
for a first argument `test`; it then says so and exits with failure.
-}
test : Terminal.Command
test =
    let
        summary : String
        summary =
            "Run the tests of an Elm project with eco-test, which takes elm-test-rs's options. See `eco test --help`."

        details : String
        details =
            "The `test` command runs eco-test, installed next to eco, with the arguments that follow it:"

        example : D.Doc
        example =
            stack
                [ D.green (D.fromChars "eco test") |> D.indent 4
                , reflow "This builds and runs every test exposed by the modules in tests/."
                , D.green (D.fromChars "eco test --help") |> D.indent 4
                , reflow "This shows eco-test's own options."
                ]
    in
    Terminal.Command
        { name = "test"
        , summary = Terminal.Common summary
        , details = details
        , example = example
        , args = Terminal.zeroOrMore Terminal.elmFile
        , flags = Terminal.noFlags
        , run =
            \_ ->
                Ok
                    (IO.writeLn IO.stderr "eco test: the command line was not handed over to eco-test."
                        |> Task.andThen (\() -> Exit.exitFailure)
                    )
        }



-- ====== MAKE ======


{-| The `make` command, which takes zero or more `.elm` files and runs
`Terminal.Make.run`.

The help for `--output` lists `.o`, `.so` and `.node` endings, but
`Terminal.Make.parseOutput` tells apart only `.html`, `.js`, `.mlir` and a null
device; any other non-empty name, those three included, is taken as a native
executable target. `--local-package` may be given more than once.

-}
make : Terminal.Command
make =
    let
        details : String
        details =
            "The `make` command compiles Elm code into JS, HTML, MLIR or a native executable:"

        example : D.Doc
        example =
            stack
                [ reflow "For example:"
                , D.green (D.fromChars "eco make src/Main.elm") |> D.indent 4
                , reflow
                    "This tries to compile an Elm file named src/Main.elm, generating an index.html file if possible."
                , D.green (D.fromChars "eco make src/Main.elm --output=app") |> D.indent 4
                , reflow
                    ("This builds a native executable in dev mode, which compiles fastest. Add --optimize for "
                        ++ "optimized mode, which builds the fastest program and refuses uses of `Debug`; "
                        ++ "add --debug next to --optimize to allow them. Settings given in eco-config.json, "
                        ++ "ECO_* variables or flags override the defaults of either mode."
                    )
                ]

        makeFlags : Terminal.Flags
        makeFlags =
            Terminal.flags
                |> Terminal.more
                    (Terminal.onOff "debug"
                        ("JavaScript: turn on the time-travelling debugger. It allows you to rewind and replay events. "
                            ++ "The events can be imported/exported into a file, which makes for very precise bug reports! "
                            ++ "Native and MLIR output: with --optimize, allow uses of `Debug` in an optimized build."
                        )
                    )
                |> Terminal.more
                    (Terminal.onOff "optimize"
                        ("Turn on optimizations to make code smaller and faster. For example, the compiler renames "
                            ++ "record fields to be as short as possible and unboxes values to reduce allocation. "
                            ++ "Native and MLIR output: build in optimized mode instead of dev mode, and refuse uses of `Debug` "
                            ++ "unless --debug is also given."
                        )
                    )
                |> Terminal.more (Terminal.onOff "sourcemaps" "Add source maps to resulting JavaScript code.")
                |> Terminal.more
                    (Terminal.flag "output"
                        Make.output
                        ("Specify the output file. The ending picks the format: .js (JavaScript), .html (HTML page), "
                            ++ ".mlir (MLIR dump), .o (object file), .so (shared library), .node (Node.js addon + .js shim), "
                            ++ "any other name (native executable), or /dev/null (typecheck only)."
                        )
                    )
                |> Terminal.more
                    (Terminal.flag "report"
                        Make.reportType
                        ("You can say --report=json to get error messages as JSON. "
                            ++ "This is only really useful if you are an editor plugin. Humans should avoid it!"
                        )
                    )
                |> Terminal.more
                    (Terminal.flag "docs"
                        Make.docsFile
                        ("Generate a JSON file of documentation for a package. Eventually it will be possible to preview docs "
                            ++ "with `reactor` because it is quite hard to deal with these JSON files directly."
                        )
                    )
                |> Terminal.more
                    (Terminal.flag "exposed-types"
                        Make.exposedTypesFile
                        ("Write a JSON file listing the exposed values of the named modules, with their types. "
                            ++ "Used by eco-test to find the tests; the build's output is written as usual."
                        )
                    )
                |> Terminal.more
                    (Terminal.onOff "Xpackage-errors"
                        "Show full compilation errors when a package dependency fails to compile (experimental)."
                    )
                |> Terminal.more
                    (Terminal.flag "builddir"
                        Make.buildDir
                        ("Specify a subdirectory under eco-stuff/<version>/ for build artifacts. "
                            ++ "Enables parallel builds with different builddirs to avoid cache conflicts. "
                            ++ "Dev-mode native builds keep theirs in its dev/ folder, so the name dev is reserved."
                        )
                    )
                |> Terminal.more
                    (Terminal.flag "kernel-package"
                        Make.kernelPackage
                        "Give the application kernel privileges under the specified package name (e.g. eco/compiler)."
                    )
                |> Terminal.more
                    (Terminal.flag "local-package"
                        Make.localPackage
                        "Resolve a package dependency from a local filesystem path (e.g. eco/kernel=../eco-kernel). May be given more than once."
                    )
                |> Terminal.more
                    (Terminal.onOff "text-mlir"
                        "Output MLIR in text format instead of binary bytecode (for debugging)."
                    )
                |> Terminal.more
                    (Terminal.onOff "refresh-registry"
                        "Force re-check of the package registry, ignoring the 30-minute cache."
                    )
                |> Terminal.more
                    (Terminal.flag "config"
                        Make.configFlag
                        "Path to an eco-config.json with tunable compiler settings (default: eco-config.json beside elm.json)."
                    )
                |> Terminal.more
                    (Terminal.onOff "stats"
                        "Collect front-end timing stats (per-phase wall-clocks and per-module crawl/check/build histograms) and print a summary to stderr at the end."
                    )
                |> Terminal.more
                    (Terminal.onOff "no-cache"
                        "Do not write per-module caches (.eci/.eco/.ecot) or the local build state (d.dat); the next build sees nothing compiled by this one."
                    )
                |> Make.addSettingFlags
    in
    Terminal.Command
        { name = "make"
        , summary = Terminal.Uncommon
        , details = details
        , example = example
        , args = Terminal.zeroOrMore Terminal.elmFile
        , flags = makeFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    (Chomp.expandShortFlags Make.shortFlags chunks)
                    [ Chomp.chompMultiple (Chomp.pure identity) Terminal.elmFile Terminal.parseElmFile
                    ]
                    (Chomp.pure (\debug_ optimize_ withSourceMaps_ output_ report_ docs_ exposedTypes_ showPackageErrors_ buildDir_ kernelPackage_ localPackage_ textMlir_ refreshRegistry_ configPath_ stats_ noCache_ settings_ -> Make.Flags { debug = debug_, optimize = optimize_, withSourceMaps = withSourceMaps_, output = output_, report = report_, docs = docs_, exposedTypes = exposedTypes_, showPackageErrors = showPackageErrors_, buildDir = buildDir_, kernelPackage = kernelPackage_, localPackage = localPackage_, textMlir = textMlir_, refreshRegistry = refreshRegistry_, configPath = configPath_, stats = stats_, noCache = noCache_, settings = settings_ })
                        |> Chomp.apply (Chomp.chompOnOffFlag "debug")
                        |> Chomp.apply (Chomp.chompOnOffFlag "optimize")
                        |> Chomp.apply (Chomp.chompOnOffFlag "sourcemaps")
                        |> Chomp.apply (Chomp.chompNormalFlag "output" Make.output Make.parseOutput)
                        |> Chomp.apply (Chomp.chompNormalFlag "report" Make.reportType Make.parseReportType)
                        |> Chomp.apply (Chomp.chompNormalFlag "docs" Make.docsFile Make.parseDocsFile)
                        |> Chomp.apply (Chomp.chompNormalFlag "exposed-types" Make.exposedTypesFile Make.parseExposedTypesFile)
                        |> Chomp.apply (Chomp.chompOnOffFlag "Xpackage-errors")
                        |> Chomp.apply (Chomp.chompNormalFlag "builddir" Make.buildDir Make.parseBuildDir)
                        |> Chomp.apply (Chomp.chompNormalFlag "kernel-package" Make.kernelPackage Make.parseKernelPackage)
                        |> Chomp.apply (Chomp.chompRepeatableFlag "local-package" Make.localPackage Make.parseLocalPackage)
                        |> Chomp.apply (Chomp.chompOnOffFlag "text-mlir")
                        |> Chomp.apply (Chomp.chompOnOffFlag "refresh-registry")
                        |> Chomp.apply (Chomp.chompNormalFlag "config" Make.configFlag Make.parseConfig)
                        |> Chomp.apply (Chomp.chompOnOffFlag "stats")
                        |> Chomp.apply (Chomp.chompOnOffFlag "no-cache")
                        |> Chomp.apply Make.settingsChomper
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags makeFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Make.run args flags)
        }



-- ====== RUN ======


{-| The `run` command, which takes one `.elm` file, the flags of
`Terminal.Run.flags` and, after `--`, the program's arguments, and runs
`Terminal.Make.run` with the output `Make.Run` (plans/eco-run-jit-09-cli.md).
A bad command line is reported with a note about `--` where one helps
(`Terminal.Run.errorNote`).
-}
run : Terminal.Command
run =
    let
        summary : String
        summary =
            "Compile an Elm program and run it at once, without writing an executable. Arguments after -- go to the program."

        details : String
        details =
            "The `run` command compiles an Elm program and runs it in memory:"

        example : D.Doc
        example =
            stack
                [ reflow "Arguments for the program go after --, so the whole command line is:"
                , D.green (D.fromChars "eco run <elm-file> [flags] [-- <program arguments>]") |> D.indent 4
                , reflow "For example:"
                , D.green (D.fromChars "eco run src/Main.elm") |> D.indent 4
                , reflow "This compiles src/Main.elm in dev mode, which compiles fastest, and runs it. The program's output, input, exit status and signals are its own: eco prints nothing of its own unless compiling fails, apart from one line on stderr when packages have to be downloaded."
                , D.green (D.fromChars "eco run src/Main.elm --optimize -- input.txt --verbose") |> D.indent 4
                , reflow "This builds in optimized mode, which builds the fastest program and refuses uses of `Debug` (add --debug to allow them), and runs it with the arguments input.txt and --verbose. Everything after -- goes to the program, flags included. Settings in eco-config.json, ECO_* variables or flags override either mode's defaults, as for `eco make`; ECO_* runtime variables apply to the compiler too, which runs first."
                , reflow "The program sees the .elm path as its first argument and eco-run as its applicationPath, so it cannot start itself again; build it with `eco make` for that."
                , reflow "eco-run compiles each part of the program to machine code the first time it is called. In both modes, at the mode's default level, it starts at -O0 and compiles the hot parts again at -O2 in the background; --optimize chooses only how the compiler builds the program. With ECO_RUN_TIER=off every part is compiled once: at -O0 in dev mode, at -O2 in optimized mode. Another level given with --opt-level is used for every part. --split-codegen and --parallel-opt apply to `eco make` only; `eco run` accepts and ignores them."
                ]
    in
    Terminal.Command
        { name = "run"
        , summary = Terminal.Common summary
        , details = details
        , example = example
        , args = Terminal.require1 Terminal.elmFile
        , flags = Run.flags
        , run =
            \chunks ->
                case Run.parse chunks of
                    Ok ( path, flags ) ->
                        Ok (refuseOrRun path flags)

                    Err err ->
                        Ok (Error.exitWithErrorNote err (Run.errorNote err))
        }


{-| Runs `eco run` on `path`, or, where `eco run` is not supported (Windows,
when built with ECO_RUN_WINDOWS=OFF), writes the reason to stderr and exits 1
before anything is read or built.
-}
refuseOrRun : String -> Make.Flags -> Task Never ()
refuseOrRun path flags =
    Eco.NativeDriver.runSupported
        |> Task.map (\() -> Nothing)
        |> Task.onError (\reason -> Task.succeed (Just reason))
        |> Task.andThen
            (\refusal ->
                case refusal of
                    Nothing ->
                        Make.run [ path ] flags

                    Just reason ->
                        IO.writeLn IO.stderr reason
                            |> Task.andThen (\_ -> Exit.exitFailure)
            )



-- ====== INSTALL ======


{-| The `install` command, which takes no argument or one package name and the
`--test`, `--yes` and `--refresh-registry` switches, and runs
`Terminal.Install.run`.
-}
install : Terminal.Command
install =
    let
        details : String
        details =
            "The `install` command fetches packages from <https://package.elm-lang.org> for use in your project:"

        example : D.Doc
        example =
            stack
                [ reflow
                    "For example, if you want to get packages for HTTP and JSON, you would say:"
                , [ D.fromChars "eco install elm/http"
                  , D.fromChars "eco install elm/json"
                  ]
                    |> D.vcat
                    |> D.green
                    |> D.indent 4
                , reflow
                    "Notice that you must say the AUTHOR name and PROJECT name! After running those commands, you could say `import Http` or `import Json.Decode` in your code."
                , reflow
                    "What if two projects use different versions of the same package? No problem! Each project is independent, so there cannot be conflicts like that!"
                ]

        installArgs : Terminal.Args
        installArgs =
            Terminal.oneOf
                [ Terminal.require0
                , Terminal.require1 Terminal.package
                ]

        installFlags : Terminal.Flags
        installFlags =
            Terminal.flags
                |> Terminal.more (Terminal.onOff "test" "Install as a test-dependency.")
                |> Terminal.more (Terminal.onOff "yes" "Reply 'yes' to all automated prompts.")
                |> Terminal.more (Terminal.onOff "refresh-registry" "Force re-check of the package registry, ignoring the 30-minute cache.")
    in
    Terminal.Command
        { name = "install"
        , summary = Terminal.Uncommon
        , details = details
        , example = example
        , args = installArgs
        , flags = installFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    chunks
                    [ Chomp.chompExactly (Chomp.pure Install.NoArgs)
                    , Chomp.chompExactly
                        (Chomp.pure Install.Install
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.package Terminal.parsePackage
                                        |> Chomp.map (\arg -> func arg)
                                )
                        )
                    ]
                    (Chomp.pure Install.Flags
                        |> Chomp.apply (Chomp.chompOnOffFlag "test")
                        |> Chomp.apply (Chomp.chompOnOffFlag "yes")
                        |> Chomp.apply (Chomp.chompOnOffFlag "refresh-registry")
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags installFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Install.run args flags)
        }



-- ====== UNINSTALL ======


{-| The `uninstall` command, which takes no argument or one package name and the
`--yes` switch, and runs `Terminal.Uninstall.run`.
-}
uninstall : Terminal.Command
uninstall =
    let
        details : String
        details =
            "The `uninstall` command removes packages your project:"

        example : D.Doc
        example =
            stack
                [ reflow
                    "For example, if you want to remove the HTTP and JSON packages, you would say:"
                , [ D.fromChars "eco uninstall elm/http"
                  , D.fromChars "eco uninstall elm/json"
                  ]
                    |> D.vcat
                    |> D.green
                    |> D.indent 4
                ]

        uninstallArgs : Terminal.Args
        uninstallArgs =
            Terminal.oneOf
                [ Terminal.require0
                , Terminal.require1 Terminal.package
                ]

        uninstallFlags : Terminal.Flags
        uninstallFlags =
            Terminal.flags
                |> Terminal.more (Terminal.onOff "yes" "Reply 'yes' to all automated prompts.")
    in
    Terminal.Command
        { name = "uninstall"
        , summary = Terminal.Uncommon
        , details = details
        , example = example
        , args = uninstallArgs
        , flags = uninstallFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    chunks
                    [ Chomp.chompExactly (Chomp.pure Uninstall.NoArgs)
                    , Chomp.chompExactly
                        (Chomp.pure Uninstall.Uninstall
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.package Terminal.parsePackage
                                        |> Chomp.map (\arg -> func arg)
                                )
                        )
                    ]
                    (Chomp.pure Uninstall.Flags
                        |> Chomp.apply (Chomp.chompOnOffFlag "yes")
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags uninstallFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Uninstall.run args flags)
        }



-- ====== BUMP ======


{-| The `bump` command, which takes no arguments and no flags, and runs
`Terminal.Bump.run`.
-}
bump : Terminal.Command
bump =
    let
        details : String
        details =
            "The `bump` command figures out the next version number based on API changes:"

        example : D.Doc
        example =
            reflow <|
                "Say you just published version 1.0.0, but then decided to remove a function. "
                    ++ "I will compare the published API to what you have locally, figure out that it is a MAJOR change, "
                    ++ "and bump your version number to 2.0.0. I do this with all packages, "
                    ++ "so there cannot be MAJOR changes hiding in PATCH releases in Elm!"
    in
    Terminal.Command
        { name = "bump"
        , summary = Terminal.Uncommon
        , details = details
        , example = example
        , args = Terminal.noArgs
        , flags = Terminal.noFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    chunks
                    [ Chomp.chompExactly (Chomp.pure ())
                    ]
                    (Chomp.pure ()
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags Terminal.noFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Bump.run args flags)
        }



-- ====== DIFF ======


{-| The `diff` command, which takes no flags and runs `Terminal.Diff.run`.

Its arguments are tried in this order: none (`CodeVsLatest`), one version
(`CodeVsExactly`), two versions (`LocalInquiry`), or a package and two versions
(`GlobalInquiry`).

-}
diff : Terminal.Command
diff =
    let
        details : String
        details =
            "The `diff` command detects API changes:"

        example : D.Doc
        example =
            stack
                [ reflow
                    "For example, to see what changed in the HTML package between versions 1.0.0 and 2.0.0, you can say:"
                , D.fromChars "eco diff elm/html 1.0.0 2.0.0" |> D.green |> D.indent 4
                , reflow
                    "Sometimes a MAJOR change is not actually very big, so this can help you plan your upgrade timelines."
                ]

        diffArgs : Terminal.Args
        diffArgs =
            Terminal.oneOf
                [ Terminal.require0
                , Terminal.require1 Terminal.version
                , Terminal.require2 Terminal.version Terminal.version
                , Terminal.require3 Terminal.package Terminal.version Terminal.version
                ]
    in
    Terminal.Command
        { name = "diff"
        , summary = Terminal.Uncommon
        , details = details
        , example = example
        , args = diffArgs
        , flags = Terminal.noFlags
        , run =
            \chunks ->
                Chomp.chomp Nothing
                    chunks
                    [ Chomp.chompExactly (Chomp.pure Diff.CodeVsLatest)
                    , Chomp.chompExactly
                        (Chomp.pure Diff.CodeVsExactly
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.version Terminal.parseVersion
                                        |> Chomp.map (\arg -> func arg)
                                )
                        )
                    , Chomp.chompExactly
                        (Chomp.pure Diff.LocalInquiry
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.version Terminal.parseVersion
                                        |> Chomp.map (\arg -> func arg)
                                )
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.version Terminal.parseVersion
                                        |> Chomp.map (\arg -> func arg)
                                )
                        )
                    , Chomp.chompExactly
                        (Chomp.pure Diff.GlobalInquiry
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.package Terminal.parsePackage
                                        |> Chomp.map (\arg -> func arg)
                                )
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.version Terminal.parseVersion
                                        |> Chomp.map (\arg -> func arg)
                                )
                            |> Chomp.andThen
                                (\func ->
                                    Chomp.chompArg (List.length chunks) Terminal.version Terminal.parseVersion
                                        |> Chomp.map (\arg -> func arg)
                                )
                        )
                    ]
                    (Chomp.pure ()
                        |> Chomp.andThen
                            (\value ->
                                Chomp.checkForUnknownFlags Terminal.noFlags
                                    |> Chomp.map (\_ -> value)
                            )
                    )
                    |> Tuple.second
                    |> Result.map (\( args, flags ) -> Diff.run args flags)
        }



-- ====== HELPERS ======


{-| Stacks `docs` vertically with a blank line between each pair.
-}
stack : List D.Doc -> D.Doc
stack docs =
    List.intersperse (D.fromChars "") docs |> D.vcat


{-| Builds a paragraph from the words of `string`, breaking lines between words
where the next word would not fit.
-}
reflow : String -> D.Doc
reflow string =
    String.words string |> List.map D.fromChars |> D.fillSep
