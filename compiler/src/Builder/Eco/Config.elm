module Builder.Eco.Config exposing
    ( load, loadForMode, Source
    , Setting, CliFlag, subset, diagnostics, retired
    )

{-| The compiler's tuning settings can be set per project, in a file, per run, in
the environment, and per build, on the command line, and this module gathers
them into one `EcoConfig`. `Compiler.Config` owns that type: what each setting
means, its default, and which settings put a token in the `Config.hash` cache
key.

The settings come from three places, applied in this order, each overriding
what the one before gave. The first is a JSON file, `eco-config.json` in the
project root or a file named with `--config`, which can set every setting.
Values read from the file go through `Config.clamp`, which brings out-of-range
values back within bounds, and a warning is printed for each value it changed.
The second is the environment, and the third the `eco make` command line, which
set only the commonly used settings of `subset`, each under an `ECO_*` variable
and a flag of the same meaning. The environment also sets the reports and
validators of `diagnostics`, which change no generated code and have no flag.

A variable that is set to a value its setting does not accept prints a warning
on stderr and is ignored, and so is a blank one. A variable the compiler no
longer reads, a setting moved to the file or a diagnostic renamed, prints a
warning naming what replaced it. Words are matched after trimming whitespace and
ignoring case, and numbers after trimming. A switch is on for `1`, `true`, `yes`
or `on`, and off for `0`, `false`, `no` or `off`.

@docs load, loadForMode, Source
@docs Setting, CliFlag, subset, diagnostics, retired

-}

import Builder.File as File
import Builder.Reporting.Exit as Exit
import Compiler.Config as Config exposing (EcoConfig, InlineConfig)
import Compiler.Json.Decode as D
import System.IO as IO exposing (FilePath)
import Task exposing (Task)
import Utils.Main as Utils
import Utils.Task.Extra as Task


{-| Returns the configuration for a project rooted at `root`: the settings read from
a configuration file, with the environment's settings applied on top, and the
command line's on top of those.

The file is `source.configPath` when given, and `root/eco-config.json`
otherwise. If the default file does not exist, the built-in `Config.default` is
used without comment, but a missing explicit file fails with
`Exit.MakeConfigNotFound`. A file that cannot be read fails with
`Exit.MakeFileIO`, and one that cannot be decoded with `Exit.MakeBadConfig`. A
decoded file has its out-of-range values clamped, with a warning on stderr for
each. The environment's warnings are those the module docstring describes.

-}
load : Source -> FilePath -> Task Exit.Make EcoConfig
load =
    loadForMode True


{-| Like `load`, but disables optimization-only frontend passes (LSS,
post-monomorphization inlining, eta-expansion, bytes fusion, aggregate
promotion, constructor inlining, sret/psplit ABI rewrites) when `isOptimize` is
`False` (dev/debug builds) and no `eco-config.json` is present. `--optimize`
builds keep full `Config.default`, and explicit `ECO_*` / CLI overrides still
take precedence.
-}
loadForMode : Bool -> Source -> FilePath -> Task Exit.Make EcoConfig
loadForMode isOptimize source root =
    let
        fallback : EcoConfig
        fallback =
            if isOptimize then
                Config.default

            else
                let
                    defaultCfg =
                        Config.default

                    m =
                        defaultCfg.mono

                    lss =
                        m.lss

                    inl =
                        defaultCfg.inline

                    bf =
                        defaultCfg.bytesFusion
                in
                { defaultCfg
                    | mono = { m | engine = Config.EngineSolver, lss = { lss | enabled = False } }
                    , inline = { inl | postMono = False, etaExpand = False }
                    , bytesFusion = { bf | enabled = False }
                    , aggPromote = False
                    , ctorInline = False
                    , sretResults = False
                    , psplitParams = False
                    , sretFresh = False
                }
    in
    loadBase fallback source.configPath root
        |> Task.andThen applyEnvOverrides
        |> Task.map (\cfg -> List.foldl (\set c -> set c) cfg source.commandLine)


{-| Returns the configuration read from the file `load` describes, or
`fallback` when the default file does not exist, before any environment
override.
-}
loadBase : EcoConfig -> Maybe FilePath -> FilePath -> Task Exit.Make EcoConfig
loadBase fallback maybeExplicit root =
    let
        path : FilePath
        path =
            Maybe.withDefault (root ++ "/eco-config.json") maybeExplicit
    in
    (Utils.dirDoesFileExist path |> Task.mapError never)
        |> Task.andThen
            (\exists ->
                if not exists then
                    case maybeExplicit of
                        Just explicitPath ->
                            Task.throw (Exit.MakeConfigNotFound explicitPath)

                        Nothing ->
                            Task.succeed fallback

                else
                    (File.readUtf8OrError path |> Task.mapError Exit.MakeFileIO)
                        |> Task.andThen
                            (\contents ->
                                case D.fromByteString Config.decoder contents of
                                    Ok cfg ->
                                        finishWithWarnings cfg

                                    Err err ->
                                        Task.throw (Exit.MakeBadConfig path err)
                            )
            )


{-| Where a build's settings come from besides the environment: the `--config`
file, if one is named, and the settings given on the command line, each a
function that sets one, applied in order after the environment.
-}
type alias Source =
    { configPath : Maybe FilePath
    , commandLine : List (EcoConfig -> EcoConfig)
    }


{-| One setting that the environment, or both the environment and the command
line, can set.

`flag` is its `eco make` flag, or `Nothing` for an environment-only
diagnostic, and `env` its variable. `key` is where it lives in
`eco-config.json`, `expects` says in words what a value may be, and `examples`
gives a few values, for warnings and for the flag's error message. `parse`
turns a value into the change it makes, or `Nothing` when the value is not one
it accepts.

-}
type alias Setting =
    { flag : Maybe CliFlag
    , env : String
    , key : String
    , expects : String
    , examples : List String
    , parse : String -> Maybe (EcoConfig -> EcoConfig)
    }


{-| An `eco make` flag of a setting: its name without the leading `--`, whether
it is a switch that takes no value and turns its setting on, a short name for
its value (`level` in `--opt-level=<level>`, unused for a switch), and the
sentence `--help` shows for it.
-}
type alias CliFlag =
    { name : String
    , switch : Bool
    , value : String
    , help : String
    }


{-| Returns a flag that takes a value, named `value` in help.
-}
valueFlag : String -> String -> String -> Maybe CliFlag
valueFlag name value help =
    Just { name = name, switch = False, value = value, help = help }


{-| Returns a flag that is a switch.
-}
switchFlag : String -> String -> Maybe CliFlag
switchFlag name help =
    Just { name = name, switch = True, value = "", help = help }


{-| The commonly used settings, which the environment and the command line both
set, with the same meaning (plans/native-options-tidy-up.md):

  - `--opt-level` / `ECO_OPT_LEVEL`: `native.optLevel`, auto or 0 to 3. `-O` is a
    short alias of the flag.
  - `--split-codegen` / `ECO_SPLIT_CODEGEN`: `native.splitCodegen`, 0 or more.
  - `--parallel-opt` / `ECO_PARALLEL_OPT`: `native.parallelOpt`, `none`, `dev`
    or `cgu`.
  - `--object-cache` / `ECO_OBJECT_CACHE`: `native.cacheEnabled`, on or off.
  - `--mono-engine` / `ECO_MONO_ENGINE`: `mono.engine`, `subst`, `solver` or
    `diff`.
  - `--mono-lss` / `ECO_MONO_LSS`: `mono.lss.enabled`, a switch.
  - `--mono-lss-report` / `ECO_REPORT_LSS`: `mono.lss.report`. The flag is a
    switch that turns it on; the variable can also turn it off.
  - `--inline-threshold` / `ECO_INLINE_THRESHOLD`: `inline.preMonoThreshold`,
    `inline.postMonoThreshold` and `inline.etaThreshold` together, 0 or more.
  - `--inline-report` / `ECO_REPORT_INLINE`: `inline.report`, as
    `--mono-lss-report`.
  - `--borrow` / `ECO_BORROW`: `borrow.enabled`; `rc` turns it on with
    `borrow.reify` `rc`, and on turns it on with `off`.

-}
subset : List Setting
subset =
    [ { flag = valueFlag "opt-level" "level" "The LLVM optimization level: auto (default, dev/debug O0, optimize O2) or 0 to 3. -O is short for it: -O1 or -O 1."
      , env = "ECO_OPT_LEVEL"
      , key = "native.optLevel"
      , expects = "auto or 0 to 3"
      , examples = [ "auto", "0", "1", "2", "3" ]
      , parse =
            \raw ->
                (if String.toLower (String.trim raw) == "auto" then
                    Just -1

                 else
                    String.toInt (String.trim raw)
                        |> Maybe.andThen
                            (\n ->
                                if n >= 0 && n <= 3 then
                                    Just n

                                else
                                    Nothing
                            )
                )
                    |> Maybe.map (\n -> updateNative (\nc -> { nc | optLevel = n }))
      }
    , boolSetting (valueFlag "object-cache" "on-or-off" "Cache native object files, on (default) or off.") "ECO_OBJECT_CACHE" "native.cacheEnabled" (\b -> updateNative (\nc -> { nc | cacheEnabled = b }))
    , intSetting (valueFlag "split-codegen" "count" "How many partitions native output is split into and lowered in parallel: 0 chooses (default), 1 splits nothing.") "ECO_SPLIT_CODEGEN" "native.splitCodegen" 0 Nothing [ "0", "1", "8" ] (\n cfg -> updateNative (\nc -> { nc | splitCodegen = n }) cfg)
    , { flag = valueFlag "parallel-opt" "tier" "How native output split into partitions is optimized: none, dev (fastest, no inlining) or cgu (default)."
      , env = "ECO_PARALLEL_OPT"
      , key = "native.parallelOpt"
      , expects = "none, dev or cgu"
      , examples = [ "none", "dev", "cgu" ]
      , parse = Config.parallelOptFromString >> Maybe.map (\p -> updateNative (\nc -> { nc | parallelOpt = p }))
      }
    , { flag = valueFlag "mono-engine" "engine" "The monomorphizer: subst, solver (default) or diff."
      , env = "ECO_MONO_ENGINE"
      , key = "mono.engine"
      , expects = "subst, solver or diff"
      , examples = [ "subst", "solver", "diff" ]
      , parse = Config.monoEngineFromString >> Maybe.map (\e cfg -> updateMono (\m -> { m | engine = e }) cfg)
      }
    , boolSetting (valueFlag "mono-lss" "on-or-off" "Lambda-set specialization, on (default) or off.") "ECO_MONO_LSS" "mono.lss.enabled" (\b -> updateLss (\lss -> { lss | enabled = b }))
    , boolSetting (switchFlag "mono-lss-report" "Print a lambda-set specialization census on stderr.") "ECO_REPORT_LSS" "mono.lss.report" (\b -> updateLss (\lss -> { lss | report = b }))
    , intSetting (valueFlag "inline-threshold" "budget" "The size budget of the inliners and of eta expansion, 0 or more (default 10).")
        "ECO_INLINE_THRESHOLD"
        "inline.preMonoThreshold, inline.postMonoThreshold and inline.etaThreshold"
        0
        Nothing
        [ "10", "20" ]
        (\n -> updateInline (\i -> { i | preMonoThreshold = n, postMonoThreshold = n, etaThreshold = n }))
    , boolSetting (switchFlag "inline-report" "Print an inliner census on stderr.") "ECO_REPORT_INLINE" "inline.report" (\b -> updateInline (\i -> { i | report = b }))
    , { flag = valueFlag "borrow" "mode" "Borrow inference: on, off (default) or rc."
      , env = "ECO_BORROW"
      , key = "borrow.enabled and borrow.reify"
      , expects = "on, off or rc"
      , examples = [ "on", "off", "rc" ]
      , parse =
            \raw ->
                if String.toLower (String.trim raw) == "rc" then
                    Just (updateBorrow (\b -> { b | enabled = True, reify = Config.RRc }))

                else
                    parseBool raw
                        |> Maybe.map
                            (\on ->
                                if on then
                                    updateBorrow (\b -> { b | enabled = True, reify = Config.ROff })

                                else
                                    updateBorrow (\b -> { b | enabled = False })
                            )
      }
    ]


{-| The reports and validators, which the environment sets and the command line
does not: every report and census under `ECO_REPORT_<NAME>`, and every validator
under `ECO_VALIDATE_<NAME>` (plans/native-options-tidy-up.md). Each is a switch,
except `ECO_REPORT_CTOR`, which is the path `repr.census` writes its table to,
and is unset by a blank value or `0`. `ECO_REPORT_BORROW` and
`ECO_VALIDATE_BORROW` also switch borrow inference on when they switch on, since
it runs only for them.
-}
diagnostics : List Setting
diagnostics =
    [ boolSetting Nothing "ECO_REPORT_CSE" "cse.report" (\b -> updateCse (\c -> { c | report = b }))
    , boolSetting Nothing "ECO_REPORT_LIST" "list.report" (\b -> updateList (\l -> { l | report = b }))
    , boolSetting Nothing "ECO_REPORT_GC" "gc.report" (\b -> updateGc (\g -> { g | report = b }))
    , boolSetting Nothing "ECO_REPORT_BORROW" "borrow.report" (\b -> updateBorrow (\br -> { br | report = b, enabled = br.enabled || b }))
    , boolSetting Nothing "ECO_REPORT_CAF" "cafMemo.census" (\b -> updateCafMemo (\c -> { c | census = b }))
    , boolSetting Nothing "ECO_REPORT_HASHED" "hashedCensus" (\b cfg -> { cfg | hashedCensus = b })
    , boolSetting Nothing "ECO_REPORT_CONST_THUNKS" "constThunksReport" (\b cfg -> { cfg | constThunksReport = b })
    , boolSetting Nothing "ECO_REPORT_LSS_ARROW" "mono.lss.arrowCensus" (\b -> updateLss (\lss -> { lss | arrowCensus = b }))
    , boolSetting Nothing "ECO_REPORT_LSS_CONSTRAINTS" "mono.lss.qCensus" (\b -> updateLss (\lss -> { lss | qCensus = b }))
    , boolSetting Nothing "ECO_REPORT_ABI_CLONE" "mono.lss.census" (\b -> updateLss (\lss -> { lss | stamp = setStampCensus b lss.stamp }))
    , boolSetting Nothing "ECO_REPORT_STAGING" "mono.stagingReport" (\b -> updateMono (\m -> { m | stagingReport = b }))
    , boolSetting Nothing "ECO_REPORT_MONO_DIFF" "mono.diffDump" (\b -> updateMono (\m -> { m | diffDump = b }))
    , { flag = Nothing
      , env = "ECO_REPORT_CTOR"
      , key = "repr.census"
      , expects = "a path, or 0"
      , examples = [ "ctor-census.tsv" ]
      , parse =
            \raw ->
                let
                    path =
                        String.trim raw
                in
                Just
                    (updateRepr
                        (\r ->
                            { r
                                | census =
                                    if path == "0" then
                                        Nothing

                                    else
                                        Just path
                            }
                        )
                    )
      }
    , boolSetting Nothing "ECO_VALIDATE_MONO" "mono.validate" (\b -> updateMono (\m -> { m | validate = b }))
    , boolSetting Nothing "ECO_VALIDATE_REPR" "repr.validate" (\b -> updateRepr (\r -> { r | validate = b }))
    , boolSetting Nothing "ECO_VALIDATE_BORROW" "borrow.validate" (\b -> updateBorrow (\br -> { br | validate = b, enabled = br.enabled || b }))
    ]


{-| The variables the compiler read before plans/native-options-tidy-up.md and
reads no longer, each with what replaced it: a renamed variable, or the key to
set in `eco-config.json`.
-}
retired : List ( String, String )
retired =
    List.map (\( old, new ) -> ( old, "use " ++ new ))
        [ ( "ECO_OBJ_CACHE", "ECO_OBJECT_CACHE" )
        , ( "ECO_MONO_LSS_REPORT", "ECO_REPORT_LSS" )
        , ( "ECO_INLINE_REPORT", "ECO_REPORT_INLINE" )
        , ( "ECO_CSE_REPORT", "ECO_REPORT_CSE" )
        , ( "ECO_LIST_REPORT", "ECO_REPORT_LIST" )
        , ( "ECO_GC_REPORT", "ECO_REPORT_GC" )
        , ( "ECO_BORROW_REPORT", "ECO_REPORT_BORROW" )
        , ( "ECO_CAF_CENSUS", "ECO_REPORT_CAF" )
        , ( "ECO_HASHED_CENSUS", "ECO_REPORT_HASHED" )
        , ( "ECO_CONST_THUNK_REPORT", "ECO_REPORT_CONST_THUNKS" )
        , ( "ECO_MONO_LSS_ARROW_CENSUS", "ECO_REPORT_LSS_ARROW" )
        , ( "ECO_MONO_LSS_QCENSUS", "ECO_REPORT_LSS_CONSTRAINTS" )
        , ( "ECO_MONO_LSS_CENSUS", "ECO_REPORT_ABI_CLONE" )
        , ( "ECO_STAGING_REPORT", "ECO_REPORT_STAGING" )
        , ( "ECO_MONO_DIFF_DUMP", "ECO_REPORT_MONO_DIFF" )
        , ( "ECO_CTOR_CENSUS", "ECO_REPORT_CTOR" )
        , ( "ECO_MONO_VALIDATE", "ECO_VALIDATE_MONO" )
        , ( "ECO_REPR_VALIDATE", "ECO_VALIDATE_REPR" )
        , ( "ECO_DEV_OPT_O1", "ECO_OPT_LEVEL=1 with ECO_PARALLEL_OPT=dev" )
        ]
        ++ List.map (\( old, key ) -> ( old, "set " ++ key ++ " in eco-config.json" ))
            [ ( "ECO_MLIR_SPLIT", "native.splitCodegen=1 to disable splitting" )
            , ( "ECO_OBJ_CACHE_DIR", "native.cacheDirectory" )
            , ( "ECO_OBJ_CACHE_MAX_SIZE", "native.cacheMaxBytes" )
            , ( "ECO_SPLIT_MIN_FUNCS", "native.splitMinFunctions" )
            , ( "ECO_SPLIT_LPT", "native.splitLpt" )
            , ( "ECO_SPLIT_KEEP_LEAF_CAP_COPIES", "native.splitKeepLeafCapCopies" )
            , ( "ECO_SPLIT_IMPORT_LEAF_MAX_OPS", "native.splitImportLeafMaxOps" )
            , ( "ECO_SPLIT_SOLO_INLINE_THRESHOLD", "native.splitSoloInlineThreshold" )
            , ( "ECO_DARWIN_USE_CLANG", "native.darwinUseClang" )
            , ( "ECO_MONO_LSS_MAX_SPECS", "mono.lss.maxSpecsPerGlobal" )
            , ( "ECO_MONO_LSS_MAX_SET_SIZE", "mono.lss.maxSetSize" )
            , ( "ECO_MONO_LSS_INSTANCE_QUAL_MAX", "mono.lss.instanceQualMaxInstances" )
            , ( "ECO_SPEC_TYPE_NODE_LIMIT", "mono.limits.specTypeNodes" )
            , ( "ECO_SPEC_BREADTH_LIMIT", "mono.limits.specBreadth" )
            , ( "ECO_INLINE_HOF_THRESHOLD", "inline.hofThreshold" )
            , ( "ECO_INLINE_FPI", "inline.preMonoFixpointIterations and inline.postMonoFixpointIterations" )
            , ( "ECO_INLINE_PRE_MONO_FPI", "inline.preMonoFixpointIterations" )
            , ( "ECO_INLINE_POST_MONO_FPI", "inline.postMonoFixpointIterations" )
            , ( "ECO_INLINE_LOOPIFY", "inline.loopify" )
            , ( "ECO_ARITY_RAISE", "inline.arityRaise" )
            , ( "ECO_ARITY_RAISE_MIN_APPLIED", "inline.raiseAppliedShareMin" )
            , ( "ECO_INLINE_PARTIAL_HOF", "inline.partialHof" )
            , ( "ECO_INLINE_PRESERVE_SETS", "inline.preserveSets" )
            , ( "ECO_INLINE_PRUNE_DEAD", "inline.pruneDead" )
            , ( "ECO_INLINE_PRE_MONO", "inline.preMono" )
            , ( "ECO_INLINE_POST_MONO", "inline.postMono" )
            , ( "ECO_INLINE_ETA_EXPAND", "inline.etaExpand" )
            , ( "ECO_INLINE_ETA_ONLY", "inline.etaOnly" )
            , ( "ECO_INLINE_ALIAS_FORWARD", "inline.aliasForward" )
            , ( "ECO_INLINE_PRE_MONO_THRESHOLD", "inline.preMonoThreshold" )
            , ( "ECO_INLINE_POST_MONO_THRESHOLD", "inline.postMonoThreshold" )
            , ( "ECO_ETA_THRESHOLD", "inline.etaThreshold" )
            , ( "ECO_CAF_MEMO", "cafMemo.enabled" )
            , ( "ECO_CAF_HOIST", "cafMemo.hoist.enabled" )
            , ( "ECO_CAF_HOIST_MIN_NODES", "cafMemo.hoist.minNodes" )
            , ( "ECO_CAF_HOIST_MAX", "cafMemo.hoist.maxHoists" )
            , ( "ECO_CAF_DEDUPE", "cafMemo.dedupe" )
            , ( "ECO_LIST_CHUNKS", "list.chunks" )
            , ( "ECO_LIST_CONS_INTRINSIC", "list.consIntrinsic" )
            , ( "ECO_AGG_PROMOTE", "aggPromote" )
            , ( "ECO_CTOR_INLINE", "ctorInline" )
            , ( "ECO_SRET_RESULTS", "sretResults" )
            , ( "ECO_PSPLIT_PARAMS", "psplitParams" )
            , ( "ECO_SRET_TAILFUNC", "sretTailFuncs" )
            , ( "ECO_SRET_FRESH", "sretFresh" )
            , ( "ECO_STRING_LENGTH_OP", "stringLengthOp" )
            , ( "ECO_APPEND_SPLIT", "appendSplit" )
            , ( "ECO_STRING_ORDER_INTRINSIC", "stringOrderIntrinsic" )
            , ( "ECO_VALUE_EQ", "valueEq" )
            , ( "ECO_HASH_INTRINSIC", "hashIntrinsic" )
            , ( "ECO_HASHED_SPINE", "hashedSpine" )
            , ( "ECO_CONST_THUNKS", "constThunks" )
            , ( "ECO_KERNEL_GCLEAF_EMIT", "kernelGcLeaf" )
            , ( "ECO_KERNEL_FACTS_DCE", "inline.kernelFactsDce" )
            , ( "ECO_KERNEL_COST_CLASSES", "inline.kernelCostClasses" )
            , ( "ECO_KERNEL_COST_INLINE", "inline.kernelCostInline" )
            , ( "ECO_KERNEL_COST_GCLEAF", "inline.kernelCostGcLeaf" )
            , ( "ECO_KERNEL_COST_ALLOC", "inline.kernelCostAlloc" )
            , ( "ECO_KERNEL_COST_HOF", "inline.kernelCostHof" )
            , ( "ECO_CSE", "cse.enabled" )
            , ( "ECO_CSE_MIN_COST", "cse.minCost" )
            , ( "ECO_CSE_MAX_PER_DEF", "cse.maxPerDef" )
            , ( "ECO_HASH_CSE", "cse.hashMerge" )
            , ( "ECO_CALL_PURITY", "callPurityAttrs" )
            , ( "ECO_GC_PRE_LINK", "gc.preLink" )
            , ( "ECO_ERASE_WRAPPERS", "repr.eraseWrappers" )
            , ( "ECO_ERASE_UNBOXED", "repr.eraseUnboxed" )
            , ( "ECO_NULLABLE_MAYBE", "repr.nullableMaybe" )
            , ( "ECO_NULLABLE_USER", "repr.nullableUser" )
            , ( "ECO_TAGGED_UNIONS", "repr.taggedUnions" )
            , ( "ECO_KNOWN_CTOR_CASE", "repr.knownCtorCase" )
            , ( "ECO_SRET_CTORS", "repr.sretCtors" )
            ]


{-| Returns `cfg` with every variable of `subset` and `diagnostics` that is set
applied, in that order, after a warning for each variable of `retired` that is
set. A value that is blank is ignored, and one its setting does not accept is
ignored with a warning.
-}
applyEnvOverrides : EcoConfig -> Task Exit.Make EcoConfig
applyEnvOverrides cfg =
    let
        retiredWarnings =
            List.foldl
                (\( var, instead ) acc ->
                    acc
                        |> Task.andThen
                            (\_ ->
                                (Utils.envLookupEnv var |> Task.mapError never)
                                    |> Task.andThen
                                        (\maybeVal ->
                                            case maybeVal of
                                                Just _ ->
                                                    warn ("eco: " ++ var ++ " is no longer read; " ++ instead ++ ".")

                                                Nothing ->
                                                    Task.succeed ()
                                        )
                            )
                )
                (Task.succeed ())
                retired

        applyOne setting acc =
            acc
                |> Task.andThen
                    (\c ->
                        (Utils.envLookupEnv setting.env |> Task.mapError never)
                            |> Task.andThen
                                (\maybeVal ->
                                    case maybeVal of
                                        Nothing ->
                                            Task.succeed c

                                        Just raw ->
                                            if String.trim raw == "" then
                                                Task.succeed c

                                            else
                                                case setting.parse raw of
                                                    Just set ->
                                                        Task.succeed (set c)

                                                    Nothing ->
                                                        warn ("eco: ignoring " ++ setting.env ++ "=" ++ raw ++ " (expected " ++ setting.expects ++ ").")
                                                            |> Task.map (\_ -> c)
                                )
                    )
    in
    retiredWarnings
        |> Task.andThen (\_ -> List.foldl applyOne (Task.succeed cfg) (subset ++ diagnostics))


{-| Prints `msg` on stderr.
-}
warn : String -> Task x ()
warn msg =
    Task.io (IO.writeLn IO.stderr msg)


{-| Reads a switch: `Just True` for `1`, `true`, `yes` or `on`, `Just False` for
`0`, `false`, `no` or `off`, and `Nothing` for anything else.
-}
parseBool : String -> Maybe Bool
parseBool raw =
    let
        t =
            String.toLower (String.trim raw)
    in
    if List.member t [ "1", "true", "yes", "on" ] then
        Just True

    else if List.member t [ "0", "false", "no", "off" ] then
        Just False

    else
        Nothing


{-| A switch setting: `set` applies the value `parseBool` reads.
-}
boolSetting : Maybe CliFlag -> String -> String -> (Bool -> EcoConfig -> EcoConfig) -> Setting
boolSetting flag env key set =
    { flag = flag
    , env = env
    , key = key
    , expects = "1, true, yes or on, or 0, false, no or off"
    , examples = [ "1", "0" ]
    , parse = parseBool >> Maybe.map set
    }


{-| An integer setting, accepting an integer from `low` to `high`, or with no
upper bound when `high` is `Nothing`.
-}
intSetting : Maybe CliFlag -> String -> String -> Int -> Maybe Int -> List String -> (Int -> EcoConfig -> EcoConfig) -> Setting
intSetting flag env key low high examples set =
    let
        inRange n =
            n >= low && Maybe.withDefault True (Maybe.map (\h -> n <= h) high)
    in
    { flag = flag
    , env = env
    , key = key
    , expects =
        case high of
            Just h ->
                "an integer from " ++ String.fromInt low ++ " to " ++ String.fromInt h

            Nothing ->
                "an integer of " ++ String.fromInt low ++ " or more"
    , examples = examples
    , parse =
        \raw ->
            String.toInt (String.trim raw)
                |> Maybe.andThen
                    (\n ->
                        if inRange n then
                            Just (set n)

                        else
                            Nothing
                    )
    }


{-| Returns `cfg` with `f` applied to its native backend settings.
-}
updateNative : (Config.NativeConfig -> Config.NativeConfig) -> EcoConfig -> EcoConfig
updateNative f cfg =
    { cfg | native = f cfg.native }


{-| Returns `cfg` with `f` applied to its monomorphization settings.
-}
updateMono : (Config.MonoConfig -> Config.MonoConfig) -> EcoConfig -> EcoConfig
updateMono f cfg =
    { cfg | mono = f cfg.mono }


{-| Returns `cfg` with `f` applied to its lambda-set specialization settings.
-}
updateLss : (Config.LssConfig -> Config.LssConfig) -> EcoConfig -> EcoConfig
updateLss f =
    updateMono (\m -> { m | lss = f m.lss })


{-| Returns `cfg` with `f` applied to its inliner settings.
-}
updateInline : (InlineConfig -> InlineConfig) -> EcoConfig -> EcoConfig
updateInline f cfg =
    { cfg | inline = f cfg.inline }


{-| Returns `cfg` with `f` applied to its borrow-inference settings.
-}
updateBorrow : (Config.BorrowConfig -> Config.BorrowConfig) -> EcoConfig -> EcoConfig
updateBorrow f cfg =
    { cfg | borrow = f cfg.borrow }


{-| Returns `cfg` with `f` applied to its CSE settings.
-}
updateCse : (Config.CseConfig -> Config.CseConfig) -> EcoConfig -> EcoConfig
updateCse f cfg =
    { cfg | cse = f cfg.cse }


{-| Returns `cfg` with `f` applied to its list settings.
-}
updateList : (Config.ListConfig -> Config.ListConfig) -> EcoConfig -> EcoConfig
updateList f cfg =
    { cfg | list = f cfg.list }


{-| Returns `cfg` with `f` applied to its pre-link collection settings.
-}
updateGc : (Config.GcConfig -> Config.GcConfig) -> EcoConfig -> EcoConfig
updateGc f cfg =
    { cfg | gc = f cfg.gc }


{-| Returns `cfg` with `f` applied to its CAF memoization settings.
-}
updateCafMemo : (Config.CafMemoConfig -> Config.CafMemoConfig) -> EcoConfig -> EcoConfig
updateCafMemo f cfg =
    { cfg | cafMemo = f cfg.cafMemo }


{-| Returns `cfg` with `f` applied to its representation settings.
-}
updateRepr : (Config.ReprConfig -> Config.ReprConfig) -> EcoConfig -> EcoConfig
updateRepr f cfg =
    { cfg | repr = f cfg.repr }


{-| Returns `stamp` with `census` set to `b`.
-}
setStampCensus : Bool -> Config.LssStampConfig -> Config.LssStampConfig
setStampCensus b stamp =
    { stamp | census = b }


{-| Returns `cfg` after `Config.clamp`, printing each of its warnings on stderr.
-}
finishWithWarnings : EcoConfig -> Task Exit.Make EcoConfig
finishWithWarnings cfg =
    let
        ( clamped, warnings ) =
            Config.clamp cfg
    in
    List.foldl
        (\msg acc -> acc |> Task.andThen (\_ -> Task.io (IO.writeLn IO.stderr msg)))
        (Task.succeed ())
        warnings
        |> Task.map (\_ -> clamped)
