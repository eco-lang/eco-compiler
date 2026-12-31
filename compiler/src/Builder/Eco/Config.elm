module Builder.Eco.Config exposing
    ( load, loadForJar, Source
    , Setting, CliFlag, subset, diagnostics, retired
    , unknownWords
    )

{-| The compiler's tuning settings can be set per project, in a file, per run, in
the environment, and per build, on the command line, and this module gathers
them into one `EcoConfig`. `Compiler.Config` owns that type: what each setting
means, its default, and which settings put a token in the `Config.hash` cache
key.

The settings start from the build mode's defaults, `Config.default` in
optimized mode and `Config.devDefaults` in dev mode (see `Terminal.Make`),
and then come from three places, applied in this order, a later one winning
over an earlier one. The first is a JSON file, `eco-config.json` in the
project root or a file named with `--config`, which can set any key that
`Config.decoderWith` reads. Values read from the file go through `Config.clamp`,
and its warnings are printed. The second is the environment, and the third is
the command line. Both set the commonly used settings of `subset`, each through
an `ECO_*` variable or a flag. The environment also sets the reports and
validators of `diagnostics`, which have no flag.

A variable whose value is blank is ignored. One with a value its setting does
not accept is ignored with a warning on stderr. A variable listed in `retired`
is not read, and prints a warning that names what to use instead, even when its
value is blank. Words are matched after trimming whitespace and ignoring case,
and numbers after trimming. A switch is on for `1`, `true`, `yes` or `on`, and
off for `0`, `false`, `no` or `off`.

@docs load, loadForJar, Source
@docs Setting, CliFlag, subset, diagnostics, retired
@docs unknownWords

-}

import Builder.File as File
import Builder.Reporting.Exit as Exit
import Compiler.Config as Config exposing (EcoConfig, InlineConfig)
import Compiler.Json.Decode as D
import System.IO as IO exposing (FilePath)
import Task exposing (Task)
import Utils.Main as Utils
import Utils.Task.Extra as Task


{-| Returns the configuration for a project rooted at `root`, built in four
layers, a later one winning over an earlier one: `modeDefaults`, the build
mode's defaults (`Config.default` for optimized mode, `Config.devDefaults` for
dev mode); the settings read from a configuration file; the environment's
settings; and the command line's.

The file is `source.configPath` when given, and `root/eco-config.json`
otherwise. A key the file leaves out keeps `modeDefaults`' value
(`Config.decoderWith`). If the default file does not exist, `modeDefaults` is
used without comment, but a missing explicit file fails with
`Exit.MakeConfigNotFound`. A file that cannot be read fails with
`Exit.MakeFileIO`, and one that cannot be decoded with `Exit.MakeBadConfig`. The
settings read go through `Config.clamp`, whose warnings are printed on stderr.
The environment gives warnings too, as the module docstring describes.

-}
load : EcoConfig -> Source -> FilePath -> Task Exit.Make EcoConfig
load modeDefaults source root =
    loadWithFile modeDefaults source root
        |> Task.map Tuple.first


{-| Returns the configuration of a `.jar` build: `load`'s, with every
`Config.jvmProfile` setting forced to its value afterwards, so that nothing
the user sets can switch one back and `Config.hash` sees the forced values.

A forced setting that the configuration file sets explicitly to the other
value is overridden with a warning on stderr, not an error, so a file tuned for
native output still builds a jar. The environment and the command line set
none of the profile's settings.

-}
loadForJar : EcoConfig -> Source -> FilePath -> Task Exit.Make EcoConfig
loadForJar modeDefaults source root =
    loadWithFile modeDefaults source root
        |> Task.andThen
            (\( cfg, maybeFile ) ->
                (case maybeFile of
                    Just ( path, contents ) ->
                        List.foldl
                            (\setting acc ->
                                case D.fromByteString (keyProbe setting.key) contents of
                                    Ok (Just userValue) ->
                                        if userValue /= setting.value then
                                            acc
                                                |> Task.andThen
                                                    (\_ ->
                                                        warn
                                                            ("eco: ignoring "
                                                                ++ setting.key
                                                                ++ "="
                                                                ++ boolText userValue
                                                                ++ " from "
                                                                ++ path
                                                                ++ " for .jar output (the JVM backend needs "
                                                                ++ boolText setting.value
                                                                ++ ")."
                                                            )
                                                    )

                                        else
                                            acc

                                    _ ->
                                        acc
                            )
                            (Task.succeed ())
                            Config.jvmProfile

                    Nothing ->
                        Task.succeed ()
                )
                    |> Task.map (\_ -> Config.forJvm cfg)
            )


{-| Returns `load`'s configuration, with the path and contents of the
configuration file it read, if any.
-}
loadWithFile : EcoConfig -> Source -> FilePath -> Task Exit.Make ( EcoConfig, Maybe ( FilePath, String ) )
loadWithFile modeDefaults source root =
    loadBase modeDefaults source.configPath root
        |> Task.andThen
            (\( base, maybeFile ) ->
                applyEnvOverrides base
                    |> Task.map (\cfg -> ( List.foldl (\set c -> set c) cfg source.commandLine, maybeFile ))
            )


{-| The settings of a configuration file that take one of a few words and that decide what a build keeps for the next one and what it checks of it:
the dotted key, the words in a sentence, and whether a value is one of them. A value that is none of them fails the build (`Exit.MakeBadConfigValue`):
with the default in its place, a build that was asked to check something would check nothing and say nothing.
-}
wordSettings : List ( String, String, String -> Bool )
wordSettings =
    [ ( "names.facts", "off, on, predict, verify, partial or skip", \value -> Config.factsUseFromString value /= Nothing )
    , ( "names.unitCache", "off, on or verify", \value -> Config.unitCacheFromString value /= Nothing )
    , ( "names.specState", "off, on or verify", \value -> Config.unitCacheFromString value /= Nothing )
    ]


{-| Returns each setting that takes one of a few words and that the configuration file with these contents sets to none of them: the dotted key, the
value in the file, and the words that the setting takes. `load` fails the build for the first of them (`Exit.MakeBadConfigValue`).
-}
unknownWords : String -> List ( String, String, String )
unknownWords contents =
    List.filterMap (unknownWord contents) wordSettings


{-| Returns the key, the value and the words of a setting of `wordSettings` that the configuration file with these contents sets to none of its words.
-}
unknownWord : String -> ( String, String, String -> Bool ) -> Maybe ( String, String, String )
unknownWord contents ( key, expects, known ) =
    case D.fromByteString (wordProbe (String.split "." key)) contents of
        Ok (Just value) ->
            if known value then
                Nothing

            else
                Just ( key, value, expects )

        _ ->
            Nothing


{-| Produces a decoder for the string at the path of object keys `names`, which gives `Nothing` when a key on the way is missing.
-}
wordProbe : List String -> D.Decoder Never (Maybe String)
wordProbe names =
    case names of
        [] ->
            D.map Just D.string

        name :: rest ->
            D.optionalField name (wordProbe rest) Nothing


{-| Produces a decoder for the Bool at the dotted `key` of a configuration file,
which gives `Nothing` when the file does not set it.
-}
keyProbe : String -> D.Decoder x (Maybe Bool)
keyProbe key =
    nestedProbe (String.split "." key)


{-| Produces a decoder for the Bool at the path of object keys `names`, which
gives `Nothing` when a key on the way is missing.
-}
nestedProbe : List String -> D.Decoder x (Maybe Bool)
nestedProbe names =
    case names of
        [] ->
            D.map Just D.bool

        name :: rest ->
            D.optionalField name (nestedProbe rest) Nothing


{-| Returns `true` or `false`, as JSON writes `b`.
-}
boolText : Bool -> String
boolText b =
    if b then
        "true"

    else
        "false"


{-| Returns the configuration read from the file `load` describes, its omitted
keys filled from `modeDefaults`, with that file's path and contents, or
`modeDefaults` and `Nothing` when the default file does not exist, before any
environment override.
-}
loadBase : EcoConfig -> Maybe FilePath -> FilePath -> Task Exit.Make ( EcoConfig, Maybe ( FilePath, String ) )
loadBase modeDefaults maybeExplicit root =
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
                            Task.succeed ( modeDefaults, Nothing )

                else
                    (File.readUtf8OrError path |> Task.mapError Exit.MakeFileIO)
                        |> Task.andThen
                            (\contents ->
                                case D.fromByteString (Config.decoderWith modeDefaults) contents of
                                    Ok cfg ->
                                        case unknownWords contents of
                                            ( key, value, expects ) :: _ ->
                                                Task.throw (Exit.MakeBadConfigValue path key value expects)

                                            [] ->
                                                finishWithWarnings cfg
                                                    |> Task.map (\clamped -> ( clamped, Just ( path, contents ) ))

                                    Err err ->
                                        Task.throw (Exit.MakeBadConfig path err)
                            )
            )


{-| What the command line says about a build's settings: the `--config` file, if
one is named, and the settings given as flags, each as the change it makes.
`load` applies those changes in order, after the environment's.
-}
type alias Source =
    { configPath : Maybe FilePath
    , commandLine : List (EcoConfig -> EcoConfig)
    }


{-| One setting that the environment, or both the environment and the command
line, can set.

`flag` is its command-line flag, or `Nothing` for an environment-only
diagnostic, and `env` its variable. `key` names the place it has in
`eco-config.json`, or the places when it sets several keys. `expects` says in
words what a value may be, and `examples` gives a few values. `parse` turns a
value into the change it makes, or `Nothing` when the value is not one it
accepts.

-}
type alias Setting =
    { flag : Maybe CliFlag
    , env : String
    , key : String
    , expects : String
    , examples : List String
    , parse : String -> Maybe (EcoConfig -> EcoConfig)
    }


{-| The command-line flag of a setting: its name without the leading `--`, whether
it is a switch that takes no value and turns its setting on, a short name for
its value (`level` in `--opt-level=<level>`, unused for a switch), and the
text `--help` shows for it.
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


{-| The commonly used settings, which the environment and the command line can
both set:

  - `--opt-level` / `ECO_OPT_LEVEL`: `native.optLevel`, 0 to 3. `-O` is a
    short alias of the flag.
  - `--split-codegen` / `ECO_SPLIT_CODEGEN`: `native.splitCodegen`, 0 or more.
  - `--parallel-opt` / `ECO_PARALLEL_OPT`: `native.parallelOpt`, `none`, `dev`
    or `cgu`.
  - `--mono-engine` / `ECO_MONO_ENGINE`: `mono.engine`, `subst`, `solver` or
    `diff`.
  - `--mono-lss` / `ECO_MONO_LSS`: `mono.lss.enabled`, on or off. The flag takes
    a value.
  - `--mono-lss-report` / `ECO_REPORT_LSS`: `mono.lss.report`. The flag is a
    switch that turns it on; the variable can also turn it off.
  - `--inline-threshold` / `ECO_INLINE_THRESHOLD`: `inline.preMonoThreshold`,
    `inline.postMonoThreshold` and `inline.etaThreshold` together, 0 or more.
  - `--inline-report` / `ECO_REPORT_INLINE`: `inline.report`, as
    `--mono-lss-report`.
  - `--borrow` / `ECO_BORROW`: `borrow.enabled`; `rc` turns it on with
    `borrow.reify` `rc`, on turns it on with `off`, and off turns it off and
    leaves `borrow.reify` as it was.
  - `--incremental` / `ECO_INCREMENTAL`: `incremental`, on or off. The flag takes
    a value, because the default differs between builds and a switch could only
    turn it on.

-}
subset : List Setting
subset =
    [ intSetting (valueFlag "opt-level" "level" "The LLVM optimization level of native output, 0 to 3 (default 0 in dev mode, 2 with --optimize). -O is short for it: -O1 or -O 1.") "ECO_OPT_LEVEL" "native.optLevel" 0 (Just 3) [ "0", "1", "2", "3" ] (\n cfg -> updateNative (\nc -> { nc | optLevel = n }) cfg)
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
    , boolSetting (valueFlag "mono-lss" "on-or-off" "Lambda-set specialization, on or off (default off in dev mode, on with --optimize).") "ECO_MONO_LSS" "mono.lss.enabled" (\b -> updateLss (\lss -> { lss | enabled = b }))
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
    , boolSetting (valueFlag "incremental" "on-or-off" "Keep caches that make the next build faster, on or off (default off with --optimize, on in dev mode and for eco run). Off compiles everything once, fastest; the output is the same either way.")
        "ECO_INCREMENTAL"
        "incremental"
        (\b cfg -> { cfg | incremental = b })
    ]


{-| The reports and validators that the environment sets and the command line
does not: a report or census has a variable `ECO_REPORT_<NAME>`, and a validator
`ECO_VALIDATE_<NAME>`.

Each is a switch, except `ECO_REPORT_CTOR`, which is the path that the table of
`repr.census` is written to; `0` turns that census off. `ECO_REPORT_CTOR` and
`ECO_REPORT_STAGING` also add tags to the MLIR, as `Config.ReprConfig` and
`Config.MonoConfig` describe. Turning on `ECO_REPORT_BORROW` or
`ECO_VALIDATE_BORROW` turns on `borrow.enabled` too, which they need, and
turning one off leaves `borrow.enabled` as it was.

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


{-| Names of variables that set nothing, each with the advice given when one of
them is set: the variables to use instead, or the key to set in
`eco-config.json`.
-}
retired : List ( String, String )
retired =
    List.map (\( old, new ) -> ( old, "use " ++ new ))
        [ ( "ECO_MONO_LSS_REPORT", "ECO_REPORT_LSS" )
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
            [ ( "ECO_MONO_LSS_MAX_SPECS", "mono.lss.maxSpecsPerGlobal" )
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


{-| Builds a switch setting, in which `set` applies the value `parseBool` reads.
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


{-| Builds an integer setting, which accepts an integer from `low` to `high`, or
with no upper bound when `high` is `Nothing`.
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


{-| Returns `cfg` with `f` applied to its settings of the garbage collection
before linking.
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
