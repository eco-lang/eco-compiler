module Builder.Eco.FEStats exposing
    ( Handle
    , PhaseName(..), ModuleStage(..)
    , init, finalize, disabled, isEnabled
    , withPhase, withPhaseLazy, withModuleStage, recordDetails, countAskedFallback
    , prettyPrint
    )

{-| The `--stats` flag of a build asks where the front end spent its time, and
this module collects and prints those figures.

Two kinds of measurement are kept. A _phase_ is one of the whole steps of the
pipeline, from the dependency check to MLIR generation, and gets one duration.
It can also have _detail lines_, the times of its own steps, which its caller
measures and hands to `recordDetails`. A _module stage_ is one of three
per-module steps (crawl, check, build), and gets a histogram over the modules it
ran for: how many samples fell in each duration bucket, their count, sum,
minimum and maximum, and the five slowest modules. One count is kept beside the
times: how often a module compiled only against the whole interfaces of its
imports, not against the parts it asks for (`countAskedFallback`). A phase or module stage is
timed by the wall clock from the start of its task to its success, so the time
includes any the task spent waiting, and a task that fails is not recorded.

A `Handle` says where the figures go. With a disabled one, tasks run untimed and
nothing is recorded or printed. An enabled one keeps the figures in an `MVar`
that each recording takes and puts back, so recordings made from concurrent
threads do not overwrite one another.

A run is timed from `init` to `finalize`, and `prettyPrint` then writes the
report to stderr. The report also shows how much of that time no phase covers.

@docs Handle
@docs PhaseName, ModuleStage
@docs init, finalize, disabled, isEnabled
@docs withPhase, withPhaseLazy, withModuleStage, recordDetails, countAskedFallback
@docs prettyPrint

-}

import Array exposing (Array)
import Bytes.Decode
import Bytes.Encode
import Dict exposing (Dict)
import System.IO as IO exposing (MVar)
import Task exposing (Task)
import Time
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== PUBLIC TYPES ======


{-| Where the timing figures of one run go, if anywhere.

`Disabled` records and prints nothing; the wrappers run their task without
timing it. `Enabled` holds the figures recorded so far.

-}
type Handle
    = Disabled
    | Enabled (MVar State)


{-| A handle that records nothing.
-}
disabled : Handle
disabled =
    Disabled


{-| Tells whether the handle records figures, so that a caller can skip work that
only a report needs.
-}
isEnabled : Handle -> Bool
isEnabled handle =
    case handle of
        Disabled ->
            False

        Enabled _ ->
            True


{-| One of the front-end phases that are each timed as a whole. A phase can also
carry detail lines, the times of its own steps (`recordDetails`).

Each has a label in the report: `PhaseDeps` is the dependency check, `PhaseLocal`
is parse / check / build, `PhaseLoad` is typed graph load, `PhaseIds` is id
assignment, `PhasePreMono` is pre-mono passes, `PhaseMono` is monomorphization,
`PhaseRepresentation` is representation, `PhaseInlineSimplify` is inline +
simplify, `PhaseGlobalOpt` is global optimization, `PhaseCensus` is post-opt
census and `PhaseMlir` is MLIR codegen. `PhaseEndEarly` is the look at the kept output
before anything is loaded, and `PhaseKeep` the writing of the kept output
(`Compiler.Pipeline.KeptOutput`).

-}
type PhaseName
    = PhaseDeps
    | PhaseLocal
    | PhaseLoad
    | PhaseIds
    | PhasePreMono
    | PhaseCensus
    | PhaseMono
    | PhaseRepresentation
    | PhaseInlineSimplify
    | PhaseGlobalOpt
    | PhaseMlir
    | PhaseEndEarly
    | PhaseFacts
    | PhaseKeep


{-| One of the three per-module steps, each of which gets its own per-module
histogram.

In `Builder.Build`, `Crawl` times finding a module and crawling its source file,
if it has one, including the wait for the imports whose crawl it starts. `Check`
times getting a module's result from its crawl status, including any wait for its
imports' results and any compilation of the module. `Build` times that
compilation alone, so a module reused from the cache has no sample in it. A file
given to the build that lies outside the source directories is not timed by any
of the three.

-}
type ModuleStage
    = Crawl
    | Check
    | Build



-- ====== INTERNAL STATE ======


{-| Everything an enabled handle has recorded: the run's start and end times, the
start and end of each phase that has succeeded, one histogram per module stage
that has had a sample, the detail lines given for a phase, each a label and a
duration in milliseconds, and the count of `countAskedFallback`. `startMs` and `endMs` are milliseconds since the epoch.
`phases` and `details` are keyed by `phaseOrd`, and `modules` by `stageOrd`.

`endMs` equals `startMs` until `finalize` is called.

-}
type alias State =
    { startMs : Int
    , endMs : Int
    , phases : Dict Int PhaseStats
    , modules : Dict Int Histogram
    , details : Dict Int (List ( String, Int ))
    , askedFallbacks : Int
    }


{-| The start and end of one phase, in milliseconds since the epoch.
-}
type alias PhaseStats =
    { startMs : Int
    , endMs : Int
    }


{-| A summary of the samples of one module stage, with durations in
milliseconds.

`buckets` holds `numBuckets` counts, indexed as `bucketOf` describes. `minMs`
and `maxMs` are 0 while `count` is 0. `topSlow` is at most `topSlowCap` module
names with their durations, slowest first.

-}
type alias Histogram =
    { buckets : Array Int
    , count : Int
    , sumMs : Int
    , minMs : Int
    , maxMs : Int
    , topSlow : List ( String, Int )
    }


{-| A histogram with no samples.
-}
emptyHistogram : Histogram
emptyHistogram =
    { buckets = Array.repeat numBuckets 0
    , count = 0
    , sumMs = 0
    , minMs = 0
    , maxMs = 0
    , topSlow = []
    }


{-| The number of histogram buckets: twelve bounded by `bucketUpperEdge` and one
for everything longer.
-}
numBuckets : Int
numBuckets =
    13


{-| Returns the inclusive upper edge, in milliseconds, of bounded bucket `idx`:
10 times 2 to the power `idx`, so 10, 20, 40 up to 20480 for bucket 11. Bucket
12 has no upper edge.
-}
bucketUpperEdge : Int -> Int
bucketUpperEdge idx =
    10 * (2 ^ idx)


{-| Returns the bucket a duration of `ms` milliseconds falls in: the first
bucket whose upper edge is at least `ms`, so 10 ms or less (negative included)
is bucket 0, and more than 20480 ms is the last bucket, 12.
-}
bucketOf : Int -> Int
bucketOf ms =
    bucketOfHelp ms 0


{-| Returns the first bucket from `idx` onwards that `ms` falls in, or the last
bucket.
-}
bucketOfHelp : Int -> Int -> Int
bucketOfHelp ms idx =
    if idx >= numBuckets - 1 then
        numBuckets - 1

    else if ms <= bucketUpperEdge idx then
        idx

    else
        bucketOfHelp ms (idx + 1)


{-| The number of slowest modules each stage histogram keeps.
-}
topSlowCap : Int
topSlowCap =
    5



-- ====== INIT / FINALIZE ======


{-| Creates a handle: one that records nothing when `enabled` is `False`, and
otherwise one with nothing recorded yet whose run starts now.
-}
init : Bool -> Task Never Handle
init enabled =
    if enabled then
        Time.now
            |> Task.andThen
                (\now ->
                    let
                        startMs =
                            Time.posixToMillis now

                        state =
                            { startMs = startMs
                            , endMs = startMs
                            , phases = Dict.empty
                            , modules = Dict.empty
                            , details = Dict.empty
                            , askedFallbacks = 0
                            }
                    in
                    Utils.newMVar stateEncoder state
                        |> Task.map Enabled
                )

    else
        Task.succeed Disabled


{-| Records now as the end of the run, which is what the report's total is
measured to. A later call replaces the earlier end.
-}
finalize : Handle -> Task Never ()
finalize handle =
    case handle of
        Disabled ->
            Task.succeed ()

        Enabled mvar ->
            Time.now
                |> Task.andThen
                    (\now ->
                        modifyState mvar
                            (\state ->
                                { state | endMs = Time.posixToMillis now }
                            )
                    )



-- ====== PHASE WRAPPER ======


{-| Runs `task` as `phase`. With an enabled handle it first writes
`Starting <phase label>...` to stderr, and records the time from just after
that line to the task's success as the phase's duration, replacing any earlier
duration for the same phase. A task that fails records nothing.

Any work done while building `task` happens before the call and is not timed;
`withPhaseLazy` times it too.

-}
withPhase : Handle -> PhaseName -> Task x a -> Task x a
withPhase handle phase task =
    case handle of
        Disabled ->
            task

        Enabled mvar ->
            Task.io (IO.writeLn IO.stderr ("Starting " ++ phaseLabel phase ++ "..."))
                |> Task.andThen (\_ -> Task.io Time.now)
                |> Task.andThen
                    (\beforePosix ->
                        task
                            |> Task.andThen
                                (\result ->
                                    Task.io Time.now
                                        |> Task.andThen
                                            (\afterPosix ->
                                                Task.io
                                                    (modifyState mvar
                                                        (recordPhase phase
                                                            (Time.posixToMillis beforePosix)
                                                            (Time.posixToMillis afterPosix)
                                                        )
                                                    )
                                                    |> Task.map (\_ -> result)
                                            )
                                )
                    )


{-| Runs the task `thunk` builds as `phase`, as `withPhase` does, except that
`thunk` is called inside the timed step, so the work of building the task is
billed to the phase.

`thunk` is called in a task step of its own even when the handle is disabled.

-}
withPhaseLazy : Handle -> PhaseName -> (() -> Task x a) -> Task x a
withPhaseLazy handle phase thunk =
    case handle of
        Disabled ->
            Task.succeed () |> Task.andThen thunk

        Enabled mvar ->
            Task.io (IO.writeLn IO.stderr ("Starting " ++ phaseLabel phase ++ "..."))
                |> Task.andThen (\_ -> Task.io Time.now)
                |> Task.andThen
                    (\beforePosix ->
                        thunk ()
                            |> Task.andThen
                                (\result ->
                                    Task.io Time.now
                                        |> Task.andThen
                                            (\afterPosix ->
                                                Task.io
                                                    (modifyState mvar
                                                        (recordPhase phase
                                                            (Time.posixToMillis beforePosix)
                                                            (Time.posixToMillis afterPosix)
                                                        )
                                                    )
                                                    |> Task.map (\_ -> result)
                                            )
                                )
                    )


{-| Records the detail lines of `phase`: the times, in milliseconds, of the
steps it is made of, in report order, replacing any earlier ones. Does
nothing with a disabled handle.
-}
recordDetails : Handle -> PhaseName -> List ( String, Int ) -> Task Never ()
recordDetails handle phase lines =
    case handle of
        Disabled ->
            Task.succeed ()

        Enabled mvar ->
            modifyState mvar (\state -> { state | details = Dict.insert (phaseOrd phase) lines state.details })


{-| Counts one module that did not compile against the parts of its imports'
interfaces that it asks for, and did against the whole ones. That is a fault of
`Compiler.Canonicalize.ImportUse` (CANON\_007), so the count is 0 in a correct
compiler. The module itself is good. Does nothing with a disabled handle.
-}
countAskedFallback : Handle -> Task Never ()
countAskedFallback handle =
    case handle of
        Disabled ->
            Task.succeed ()

        Enabled mvar ->
            modifyState mvar (\state -> { state | askedFallbacks = state.askedFallbacks + 1 })


{-| Records a phase as running from `startMs` to `endMs`, replacing any earlier
record for it.
-}
recordPhase : PhaseName -> Int -> Int -> State -> State
recordPhase phase startMs endMs state =
    { state
        | phases =
            Dict.insert (phaseOrd phase)
                { startMs = startMs, endMs = endMs }
                state.phases
    }



-- ====== PER-MODULE RECORDING ======


{-| Runs `task` as module stage `stage` of module `name`. With an enabled handle
the time to the task's success is added as one sample to that stage's
histogram; a task that fails records nothing.
-}
withModuleStage : Handle -> ModuleStage -> String -> Task x a -> Task x a
withModuleStage handle stage name task =
    case handle of
        Disabled ->
            task

        Enabled _ ->
            Task.io Time.now
                |> Task.andThen
                    (\startPosix ->
                        task
                            |> Task.andThen
                                (\result ->
                                    Task.io Time.now
                                        |> Task.andThen
                                            (\endPosix ->
                                                Task.io (recordModule handle stage name startPosix endPosix)
                                                    |> Task.map (\_ -> result)
                                            )
                                )
                    )


{-| Adds one sample for module `name` to `stage`'s histogram, lasting from
`startPosix` to `endPosix`, or 0 ms if the end is before the start. Does
nothing with a disabled handle.
-}
recordModule : Handle -> ModuleStage -> String -> Time.Posix -> Time.Posix -> Task Never ()
recordModule handle stage name startPosix endPosix =
    case handle of
        Disabled ->
            Task.succeed ()

        Enabled mvar ->
            let
                dtMs =
                    max 0 (Time.posixToMillis endPosix - Time.posixToMillis startPosix)
            in
            modifyState mvar (addModuleSample stage name dtMs)


{-| Returns `state` with a sample of `dtMs` milliseconds for module `name` added
to `stage`'s histogram.
-}
addModuleSample : ModuleStage -> String -> Int -> State -> State
addModuleSample stage name dtMs state =
    let
        key =
            stageOrd stage

        prior =
            Maybe.withDefault emptyHistogram (Dict.get key state.modules)

        bucket =
            bucketOf dtMs

        updatedBuckets =
            Array.set bucket (1 + Maybe.withDefault 0 (Array.get bucket prior.buckets)) prior.buckets

        updated =
            { buckets = updatedBuckets
            , count = prior.count + 1
            , sumMs = prior.sumMs + dtMs
            , minMs =
                if prior.count == 0 then
                    dtMs

                else
                    min prior.minMs dtMs
            , maxMs =
                if prior.count == 0 then
                    dtMs

                else
                    max prior.maxMs dtMs
            , topSlow = insertTopSlow ( name, dtMs ) prior.topSlow
            }
    in
    { state | modules = Dict.insert key updated state.modules }


{-| Returns `existing`, a slowest-first list, with `entry` added and cut to
`topSlowCap` entries.
-}
insertTopSlow : ( String, Int ) -> List ( String, Int ) -> List ( String, Int )
insertTopSlow entry existing =
    List.take topSlowCap (insertDescending entry existing)


{-| Returns the slowest-first `list` with `entry` inserted ahead of the first entry
no slower than it, so it goes before entries of equal duration.
-}
insertDescending : ( String, Int ) -> List ( String, Int ) -> List ( String, Int )
insertDescending (( _, ms ) as entry) list =
    case list of
        [] ->
            [ entry ]

        (( _, existingMs ) as head) :: rest ->
            if ms >= existingMs then
                entry :: list

            else
                head :: insertDescending entry rest



-- ====== PRETTY-PRINT ======


{-| Writes the report to stderr, or nothing with a disabled handle.

The report has a row for each phase, with its duration or `(not run)`, followed
by the phase's detail lines. Then come a one-line summary of each module stage
that has samples, the time no phase covers, and the total from `init` to the last
`finalize`, which is 0 without a `finalize`. Then comes each of those stages'
histogram in full with its slowest modules, and last the line
`ASKED fallback=<n>` with the count of `countAskedFallback`, which scripts read.

-}
prettyPrint : Handle -> Task Never ()
prettyPrint handle =
    case handle of
        Disabled ->
            Task.succeed ()

        Enabled mvar ->
            Utils.readMVar stateDecoder mvar
                |> Task.andThen (IO.writeLn IO.stderr << formatState)


{-| Returns the whole report for `state` as text.
-}
formatState : State -> String
formatState state =
    let
        totalMs =
            max 0 (state.endMs - state.startMs)

        phaseLines =
            List.concatMap (\phase -> formatPhaseRow state phase :: formatDetailRows state phase) allPhases

        phasesMs =
            Dict.foldl (\_ ps acc -> acc + max 0 (ps.endMs - ps.startMs)) 0 state.phases

        moduleLines =
            List.concatMap (formatStageBlock state) allStages

        expandedLines =
            List.concatMap (expandedStageBlock state) allStages
    in
    String.join "\n"
        ([ ""
         , "Front-end timing"
         , "================="
         ]
            ++ phaseLines
            ++ moduleLines
            ++ [ "  " ++ padRight 22 "not in a phase" ++ formatMs (max 0 (totalMs - phasesMs))
               , "  ---------------------------"
               , "  " ++ padRight 22 "Total (wall clock)" ++ formatMs totalMs
               ]
            ++ expandedLines
            ++ [ "", "ASKED fallback=" ++ String.fromInt state.askedFallbacks, "" ]
        )


{-| Returns the report line for `phase`: its label and duration, or `(not run)`.
-}
formatPhaseRow : State -> PhaseName -> String
formatPhaseRow state phase =
    let
        label =
            "  " ++ padRight 22 (phaseLabel phase)

        body =
            case Dict.get (phaseOrd phase) state.phases of
                Nothing ->
                    "(not run)"

                Just ps ->
                    formatMs (max 0 (ps.endMs - ps.startMs))
    in
    label ++ body


{-| Returns the detail lines of `phase` (`recordDetails`), indented under its
row, or nothing.
-}
formatDetailRows : State -> PhaseName -> List String
formatDetailRows state phase =
    case Dict.get (phaseOrd phase) state.details of
        Nothing ->
            []

        Just lines ->
            List.map (\( label, ms ) -> "      " ++ padRight 32 label ++ formatMs ms) lines


{-| Returns the one-line summary of `stage`'s histogram, with the buckets as a
sparkline, or nothing if it has no samples.
-}
formatStageBlock : State -> ModuleStage -> List String
formatStageBlock state stage =
    case Dict.get (stageOrd stage) state.modules of
        Nothing ->
            []

        Just hist ->
            [ "      "
                ++ padRight 8 (stageLabel stage)
                ++ "n="
                ++ padRight 6 (String.fromInt hist.count)
                ++ "  sum="
                ++ padRight 10 (formatMs hist.sumMs)
                ++ "  min="
                ++ padRight 8 (formatMs hist.minMs)
                ++ "  max="
                ++ padRight 10 (formatMs hist.maxMs)
                ++ "  ["
                ++ renderBuckets hist.buckets
                ++ "]"
            ]


{-| Returns the full histogram of `stage`, one line per bucket, followed by its
slowest modules, or nothing if it has no samples.
-}
expandedStageBlock : State -> ModuleStage -> List String
expandedStageBlock state stage =
    case Dict.get (stageOrd stage) state.modules of
        Nothing ->
            []

        Just hist ->
            let
                title : String
                title =
                    capitalize (stageLabel stage) ++ " per-module histogram"

                maxBucketCount : Int
                maxBucketCount =
                    Array.foldl max 0 hist.buckets

                bucketLines : List String
                bucketLines =
                    List.indexedMap (renderBucketLine maxBucketCount)
                        (Array.toList hist.buckets)

                slowestHeader : String
                slowestHeader =
                    "  Slowest " ++ stageLabel stage ++ " modules:"

                slowestLines : List String
                slowestLines =
                    List.map renderSlowLine hist.topSlow
            in
            [ "", title, String.repeat (String.length title) "-" ]
                ++ bucketLines
                ++ ("" :: slowestHeader :: slowestLines)


{-| Returns the line for bucket `idx` of a full histogram: its range, `count`,
and a bar of up to 40 characters scaled against `maxCount`, at least one
character long when `count` is not 0.
-}
renderBucketLine : Int -> Int -> Int -> String
renderBucketLine maxCount idx count =
    let
        barWidthMax : Int
        barWidthMax =
            40

        bar : String
        bar =
            if count == 0 || maxCount == 0 then
                ""

            else
                String.repeat (max 1 ((count * barWidthMax) // maxCount)) "█"
    in
    "  "
        ++ padLeft 20 (formatBucketRange idx)
        ++ "  "
        ++ padLeft 5 (String.fromInt count)
        ++ "  "
        ++ bar


{-| Returns the range of bucket `idx` as text, from the previous bucket's upper
edge (0 for bucket 0) to its own, formatted by `formatMs`. The last bucket
reads `> 20.5 s`, because `formatMs` rounds 20480 ms to tenths of a second.
-}
formatBucketRange : Int -> String
formatBucketRange idx =
    if idx == numBuckets - 1 then
        "> " ++ formatMs (bucketUpperEdge (idx - 1))

    else
        let
            lo : Int
            lo =
                if idx == 0 then
                    0

                else
                    bucketUpperEdge (idx - 1)

            hi : Int
            hi =
                bucketUpperEdge idx
        in
        padLeft 7 (formatMs lo) ++ " – " ++ padLeft 7 (formatMs hi)


{-| Returns the report line for one of the slowest modules.
-}
renderSlowLine : ( String, Int ) -> String
renderSlowLine ( name, ms ) =
    "    " ++ padLeft 8 (formatMs ms) ++ "   " ++ name


{-| Returns `s` with its first character in upper case.
-}
capitalize : String -> String
capitalize s =
    String.toUpper (String.left 1 s) ++ String.dropLeft 1 s


{-| Returns a sparkline of `buckets`, one character per bucket: `.` for an empty
bucket, otherwise a block whose height is the count relative to the largest.
-}
renderBuckets : Array Int -> String
renderBuckets buckets =
    let
        maxCount =
            Array.foldl max 0 buckets

        glyphFor count =
            if count == 0 then
                '.'

            else if maxCount == 0 then
                '.'

            else
                bucketGlyph (toFloat count / toFloat maxCount)
    in
    Array.foldr (\c acc -> String.cons (glyphFor c) acc) "" buckets


{-| Returns the block character for a count that is `ratio` of the largest count,
from the lowest block up to the full block at `ratio` 1.
-}
bucketGlyph : Float -> Char
bucketGlyph ratio =
    let
        glyphs =
            [ '▁', '▂', '▃', '▄', '▅', '▆', '▇', '█' ]

        idx =
            min 7 (max 0 (floor (ratio * 8) - 1))
                |> max 0
    in
    Maybe.withDefault '▁'
        (List.head (List.drop idx glyphs))


{-| Returns `ms` milliseconds as text: below 1000 as whole milliseconds
(`640 ms`), from 1000 as seconds rounded to the nearest tenth (`1.6 s`).
-}
formatMs : Int -> String
formatMs ms =
    if ms < 1000 then
        String.fromInt ms ++ " ms"

    else
        let
            tenths : Int
            tenths =
                (ms + 50) // 100

            whole : Int
            whole =
                tenths // 10

            frac : Int
            frac =
                modBy 10 tenths
        in
        String.fromInt whole ++ "." ++ String.fromInt frac ++ " s"


{-| Returns `s` padded with spaces on the right to `n` characters, or unchanged if
already that long.
-}
padRight : Int -> String -> String
padRight n s =
    if String.length s >= n then
        s

    else
        s ++ String.repeat (n - String.length s) " "


{-| Returns `s` padded with spaces on the left to `n` characters, or unchanged if
already that long.
-}
padLeft : Int -> String -> String
padLeft n s =
    if String.length s >= n then
        s

    else
        String.repeat (n - String.length s) " " ++ s



-- ====== LABELS / ORDINALS ======


{-| Returns the name `phase` is reported under.
-}
phaseLabel : PhaseName -> String
phaseLabel phase =
    case phase of
        PhaseDeps ->
            "dependency check"

        PhaseLocal ->
            "parse / check / build"

        PhaseLoad ->
            "typed graph load"

        PhaseIds ->
            "id assignment"

        PhasePreMono ->
            "pre-mono passes"

        PhaseCensus ->
            "post-opt census"

        PhaseMono ->
            "monomorphization"

        PhaseRepresentation ->
            "representation"

        PhaseInlineSimplify ->
            "inline + simplify"

        PhaseGlobalOpt ->
            "global optimization"

        PhaseMlir ->
            "MLIR codegen"

        PhaseEndEarly ->
            "end early, check 1"

        PhaseFacts ->
            "facts for the next build"

        PhaseKeep ->
            "keep the output"


{-| Returns the name `stage` is reported under.
-}
stageLabel : ModuleStage -> String
stageLabel stage =
    case stage of
        Crawl ->
            "crawl"

        Check ->
            "check"

        Build ->
            "build"


{-| Returns the key `phase` is stored under. Its place in the report is its
place in `allPhases`.
-}
phaseOrd : PhaseName -> Int
phaseOrd phase =
    case phase of
        PhaseDeps ->
            0

        PhaseLocal ->
            1

        PhaseMono ->
            2

        PhaseRepresentation ->
            3

        PhaseInlineSimplify ->
            4

        PhaseGlobalOpt ->
            5

        PhaseMlir ->
            6

        PhaseLoad ->
            7

        PhaseIds ->
            8

        PhasePreMono ->
            9

        PhaseCensus ->
            10

        PhaseEndEarly ->
            11

        PhaseKeep ->
            12

        PhaseFacts ->
            13


{-| Returns the key `stage` is stored under.
-}
stageOrd : ModuleStage -> Int
stageOrd stage =
    case stage of
        Crawl ->
            0

        Check ->
            1

        Build ->
            2


{-| Every phase, in report order.
-}
allPhases : List PhaseName
allPhases =
    [ PhaseDeps, PhaseLocal, PhaseEndEarly, PhaseLoad, PhaseIds, PhasePreMono, PhaseMono, PhaseRepresentation, PhaseInlineSimplify, PhaseGlobalOpt, PhaseCensus, PhaseMlir, PhaseFacts, PhaseKeep ]


{-| Every module stage, in report order.
-}
allStages : List ModuleStage
allStages =
    [ Crawl, Check, Build ]



-- ====== MVAR HELPERS ======


{-| Replaces the state in `mvar` with `f` applied to it, holding the MVar empty in
between so that no other update can interleave.
-}
modifyState : MVar State -> (State -> State) -> Task Never ()
modifyState mvar f =
    Utils.takeMVar stateDecoder mvar
        |> Task.andThen (\s -> Utils.putMVar stateEncoder mvar (f s))



-- ====== ENCODERS / DECODERS ======


{-| Produces the encoder for `s` that the MVar functions of `Utils.Main` take.
-}
stateEncoder : State -> Bytes.Encode.Encoder
stateEncoder s =
    Bytes.Encode.sequence
        [ BE.int s.startMs
        , BE.int s.endMs
        , BE.stdDict BE.int phaseStatsEncoder s.phases
        , BE.stdDict BE.int histogramEncoder s.modules
        , BE.stdDict BE.int (BE.list (BE.jsonPair BE.string BE.int)) s.details
        , BE.int s.askedFallbacks
        ]


{-| A decoder for the state, as `stateEncoder` writes it.
-}
stateDecoder : Bytes.Decode.Decoder State
stateDecoder =
    Bytes.Decode.map State BD.int
        |> bdApply BD.int
        |> bdApply (BD.stdDict BD.int phaseStatsDecoder)
        |> bdApply (BD.stdDict BD.int histogramDecoder)
        |> bdApply (BD.stdDict BD.int (BD.list (BD.jsonPair BD.string BD.int)))
        |> bdApply BD.int


{-| Produces a decoder that applies the function `df` decodes to the value `da`
decodes next.
-}
bdApply : Bytes.Decode.Decoder a -> Bytes.Decode.Decoder (a -> b) -> Bytes.Decode.Decoder b
bdApply da df =
    Bytes.Decode.andThen (\f -> Bytes.Decode.map f da) df


{-| Produces the encoder for one phase's record.
-}
phaseStatsEncoder : PhaseStats -> Bytes.Encode.Encoder
phaseStatsEncoder ps =
    Bytes.Encode.sequence [ BE.int ps.startMs, BE.int ps.endMs ]


{-| A decoder for one phase's record, as `phaseStatsEncoder` writes it.
-}
phaseStatsDecoder : Bytes.Decode.Decoder PhaseStats
phaseStatsDecoder =
    Bytes.Decode.map PhaseStats BD.int
        |> bdApply BD.int


{-| Produces the encoder for one histogram.
-}
histogramEncoder : Histogram -> Bytes.Encode.Encoder
histogramEncoder h =
    Bytes.Encode.sequence
        [ BE.list BE.int (Array.toList h.buckets)
        , BE.int h.count
        , BE.int h.sumMs
        , BE.int h.minMs
        , BE.int h.maxMs
        , BE.list (BE.jsonPair BE.string BE.int) h.topSlow
        ]


{-| A decoder for one histogram, as `histogramEncoder` writes it.
-}
histogramDecoder : Bytes.Decode.Decoder Histogram
histogramDecoder =
    BD.map6 Histogram
        (Bytes.Decode.map Array.fromList (BD.list BD.int))
        BD.int
        BD.int
        BD.int
        BD.int
        (BD.list (BD.jsonPair BD.string BD.int))
