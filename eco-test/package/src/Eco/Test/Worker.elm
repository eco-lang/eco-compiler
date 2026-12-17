module Eco.Test.Worker exposing
    ( Program, Model, Msg
    , worker
    )

{-| The test worker of eco-test.

eco-test generates a `Runner.elm` whose `main` is this worker, built over
every exposed `Test` and `IndexedSuite` of the project's test modules. The
tool starts several copies of the program and tells each one, over its
standard input, which tests to run; each copy writes the results to a file
of its own. Nothing here is meant to be called from a user's code.

@docs Program, Model, Msg

@docs worker


## How it runs

The run's state lives in the arguments of one chain of tasks, not in the
model, so the runners of a plain suite already run become garbage as the run
moves past them, and an indexed test exists only while it runs.

  - A plain `Test` is run as elm-test-rs runs it: `Test.Runner.fromTest` once,
    over `Test.concat` of every plain test, then a cursor walks the list of
    runners in ascending id order.
  - Test `i` of an `IndexedSuite` is built when it is about to run:
    `Test.Runner.fromTest` of `Test.concat [ testAt i suite ]` with the run's
    seed. elm-explorations/test seeds every top-level labelled test from the
    run's seed and its label, so this gives the seed the whole tree would.

The protocol, the result frames and the shared slot are described in
`eco-test/src/ResultFrames.hpp` and `eco-test/src/Slot.hpp`.

-}

import Eco.Kernel.TestRunner
import Eco.Test.Internal.Failure as Failure
import Eco.Test.Internal.Reporter.ConsoleColor as ConsoleColor
import Eco.Test.Internal.Reporter.ConsoleDebug as ConsoleDebug
import Eco.Test.Internal.Reporter.Exercism as Exercism
import Eco.Test.Internal.Reporter.Json as JsonReporter
import Eco.Test.Internal.Reporter.Junit as Junit
import Eco.Test.Internal.Result as TestResult exposing (TestResult)
import Eco.Test.Internal.Vendor.ConsoleText as Text
import Eco.Test.Internal.Vendor.XmlEncode as XmlEncode
import Expect
import Json.Decode as Decode
import Json.Encode as Encode
import Random
import Task exposing (Task)
import Test exposing (Test)
import Test.Indexed as Indexed exposing (IndexedSuite)
import Test.Runner exposing (Runner)
import Test.Runner.Failure



-- PROGRAM


{-| The worker's model. It holds nothing: see "How it runs".
-}
type alias Model =
    ()


{-| The worker's message: the run has ended. (It never arrives: the kernel
ends the process when it is told to stop.)
-}
type Msg
    = Ended ()


{-| The type of `main` in the generated `Runner.elm`.
-}
type alias Program =
    Platform.Program () Model Msg


{-| The worker over the plain tests and indexed suites of a project.
-}
worker : { plain : List Test, indexed : List IndexedSuite } -> Program
worker tests =
    Platform.worker
        { init = \_ -> ( (), Task.perform Ended (startRun tests) )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }



-- CONFIGURATION


type alias Config =
    { seed : Int
    , fuzz : Int
    , filter : Maybe String
    , report : String
    , verbosity : Int
    , recordAll : Bool
    }


configDecoder : Decode.Decoder Config
configDecoder =
    Decode.map6 Config
        (Decode.field "seed" Decode.int)
        (Decode.field "fuzz" Decode.int)
        (Decode.oneOf [ Decode.field "filter" (Decode.nullable Decode.string), Decode.succeed Nothing ])
        (Decode.oneOf [ Decode.field "report" Decode.string, Decode.succeed "consoleDebug" ])
        (Decode.oneOf [ Decode.field "verbosity" Decode.int, Decode.succeed 0 ])
        (Decode.oneOf [ Decode.field "recordAll" Decode.bool, Decode.succeed False ])


{-| The configuration from the config line. A line that does not decode is a
tool error: the kernel has already checked the protocol version and the
files, so this is reported as a run of kind `Invalid`.
-}
decodeConfig : String -> Result String Config
decodeConfig line =
    Decode.decodeString configDecoder line
        |> Result.mapError (\e -> "eco-test worker: bad config line: " ++ Decode.errorToString e)



-- SETUP


type Kind
    = Plain
    | Only
    | Skipping


kindName : Kind -> String
kindName kind =
    case kind of
        Plain ->
            "Plain"

        Only ->
            "Only"

        Skipping ->
            "Skipping"


{-| An indexed suite and its ids `[first, first + ids)`. A suite of size 0 has
one id, whose test is `toTest suite` (the failure of an empty `Test.concat`).
-}
type alias SuiteEntry =
    { suite : IndexedSuite
    , first : Int
    , ids : Int
    , queued : Bool
    }


type alias Setup =
    { config : Config
    , render : TestResult -> Maybe String
    , plainTests : List Test
    , plainCount : Int
    , rootFailure : Maybe Runner
    , suites : List SuiteEntry
    }


type alias State =
    { setup : Setup
    , remaining : List Runner
    , position : Int
    }


startRun : { plain : List Test, indexed : List IndexedSuite } -> Task Never ()
startRun tests =
    kStart ()
        |> Task.andThen
            (\line ->
                case decodeConfig line of
                    Err message ->
                        announceInvalid message

                    Ok config ->
                        if config.fuzz < 1 then
                            announceInvalid ("Test runner run count must be at least 1, not " ++ String.fromInt config.fuzz)

                        else
                            begin config tests
            )


announceInvalid : String -> Task Never ()
announceInvalid message =
    kAnnounce 0
        (Encode.encode 0
            (Encode.object
                [ ( "kind", Encode.string "Invalid" )
                , ( "error", Encode.string message )
                , ( "plain", Encode.int 0 )
                , ( "suites", Encode.list identity [] )
                ]
            )
        )
        |> Task.andThen (\_ -> loopInvalid)


{-| An invalid run has no tests; every command finds nothing to run.
-}
loopInvalid : Task Never ()
loopInvalid =
    kNext () |> Task.andThen (\_ -> loopInvalid)


begin : Config -> { plain : List Test, indexed : List IndexedSuite } -> Task Never ()
begin config tests =
    let
        ( kind, plainRunners ) =
            plainPart config tests.plain

        suiteEntries =
            layoutSuites (List.length plainRunners) (kind /= Only) tests.indexed

        rootDuplicates =
            case tests.indexed of
                [] ->
                    []

                _ ->
                    duplicatedRootNames config tests.plain plainRunners suiteEntries
    in
    case rootDuplicates of
        [] ->
            let
                setup =
                    { config = config
                    , render = renderer config
                    , plainTests = tests.plain
                    , plainCount = List.length plainRunners
                    , rootFailure = Nothing
                    , suites = suiteEntries
                    }
            in
            kAnnounce (totalIds setup) (announceJson kind setup)
                |> Task.andThen (\_ -> loop { setup = setup, remaining = plainRunners, position = 0 })

        dups ->
            -- The whole root is one failing test, as `Test.concat` makes it under elm-test-rs.
            let
                failure =
                    duplicateFailureRunner config dups

                setup =
                    { config = config
                    , render = renderer config
                    , plainTests = tests.plain
                    , plainCount = 1
                    , rootFailure = Just failure
                    , suites = []
                    }
            in
            kAnnounce 1 (announceJson Plain setup)
                |> Task.andThen (\_ -> loop { setup = setup, remaining = [ failure ], position = 0 })


totalIds : Setup -> Int
totalIds setup =
    List.foldl (\e acc -> acc + e.ids) setup.plainCount setup.suites


announceJson : Kind -> Setup -> String
announceJson kind setup =
    Encode.encode 0
        (Encode.object
            [ ( "kind", Encode.string (kindName kind) )
            , ( "plain", Encode.int setup.plainCount )
            , ( "suites"
              , Encode.list
                    (\e ->
                        Encode.object
                            [ ( "name", Encode.string (Indexed.name e.suite) )
                            , ( "first", Encode.int e.first )
                            , ( "size", Encode.int e.ids )
                            , ( "queued", Encode.bool e.queued )
                            ]
                    )
                    setup.suites
              )
            ]
        )


{-| The kind and the (filtered) runners of the plain tests, as elm-test-runner's
`SeededRunners.fromTest` gives them: `Only` runners are never filtered.
-}
plainPart : Config -> List Test -> ( Kind, List Runner )
plainPart config plain =
    case plain of
        [] ->
            ( Plain, [] )

        _ ->
            seededRunners config (Test.concat plain)


seededRunners : Config -> Test -> ( Kind, List Runner )
seededRunners config test =
    case Test.Runner.fromTest config.fuzz (Random.initialSeed config.seed) test of
        Test.Runner.Plain runners ->
            ( Plain, filterRunners config.filter runners )

        Test.Runner.Only runners ->
            ( Only, runners )

        Test.Runner.Skipping runners ->
            ( Skipping, filterRunners config.filter runners )

        Test.Runner.Invalid _ ->
            -- Only for a run count below 1, which `startRun` has already refused.
            ( Plain, [] )


filterRunners : Maybe String -> List Runner -> List Runner
filterRunners filter runners =
    case filter of
        Nothing ->
            runners

        Just pattern ->
            List.filter (\r -> List.any (String.contains pattern) r.labels) runners


layoutSuites : Int -> Bool -> List IndexedSuite -> List SuiteEntry
layoutSuites plainCount queued suites =
    List.foldl
        (\suite ( next, acc ) ->
            let
                ids =
                    max 1 (Indexed.size suite)
            in
            ( next + ids, { suite = suite, first = next, ids = ids, queued = queued } :: acc )
        )
        ( plainCount, [] )
        suites
        |> Tuple.second
        |> List.reverse



-- DUPLICATE NAMES ACROSS THE ROOT


{-| The names that occur more than once among the top-level labels of
elm-test-rs's root, `Test.concat (plain ++ List.map toTest indexed)`, at most
`maxListedDuplicates` of them in `Set` order, and how many there are in all.
Empty when there is none.

Three cases are visible: two plain tests (then `Test.concat plain` has already
failed), a plain label equal to some `label i suite`, and two suites with the
same name. Names inside skipped tests, and outside the `only` tests, are not
in the runner list and are not seen.

-}
duplicatedRootNames : Config -> List Test -> List Runner -> List SuiteEntry -> List String
duplicatedRootNames config plain plainRunners suites =
    let
        plainNameGroups : List (List String)
        plainNameGroups =
            if plainConcatFailedOnDuplicates plainRunners then
                List.map (\t -> distinctSorted (outermostLabels (Tuple.second (seededRunners { config | filter = Nothing } (Test.concat [ t ]))))) plain

            else
                [ distinctSorted (outermostLabels plainRunners) ]

        plainNames : List String
        plainNames =
            List.concat plainNameGroups

        plainDups : List String
        plainDups =
            repeated (List.sort plainNames)

        crossDups : List String
        crossDups =
            List.filter (labelOfSome suites) (distinctSorted plainNames)

        suiteDups : List String
        suiteDups =
            suiteNameDuplicates suites
    in
    List.sort (plainDups ++ crossDups ++ suiteDups)
        |> distinctSorted
        |> List.take maxListedDuplicates


maxListedDuplicates : Int
maxListedDuplicates =
    100


plainConcatFailedOnDuplicates : List Runner -> Bool
plainConcatFailedOnDuplicates runners =
    case runners of
        [ only ] ->
            List.isEmpty only.labels
                && List.any
                    (\e ->
                        case Test.Runner.getFailureReason e of
                            Just { reason } ->
                                reason == Test.Runner.Failure.Invalid Test.Runner.Failure.DuplicatedName

                            Nothing ->
                                False
                    )
                    (only.run ())

        _ ->
            False


outermostLabels : List Runner -> List String
outermostLabels runners =
    List.filterMap (\r -> last r.labels) runners


last : List a -> Maybe a
last list =
    case list of
        [] ->
            Nothing

        [ x ] ->
            Just x

        _ :: rest ->
            last rest


distinctSorted : List String -> List String
distinctSorted names =
    dedupSorted (List.sort names)


dedupSorted : List String -> List String
dedupSorted sorted =
    List.foldr
        (\x acc ->
            case acc of
                y :: _ ->
                    if x == y then
                        acc

                    else
                        x :: acc

                [] ->
                    [ x ]
        )
        []
        sorted


{-| The elements of a sorted list that occur more than once, each once.
-}
repeated : List String -> List String
repeated sorted =
    case sorted of
        x :: ((y :: _) as rest) ->
            if x == y then
                x :: repeated (List.filter (\z -> z /= x) rest)

            else
                repeated rest

        _ ->
            []


{-| Whether `name` is `label i suite` for some suite and some `i` in range.
-}
labelOfSome : List SuiteEntry -> String -> Bool
labelOfSome suites name =
    let
        digits =
            trailingDigits name

        prefix =
            String.dropRight (String.length digits) name
    in
    case String.toInt digits of
        Just i ->
            String.fromInt i
                == digits
                && List.any (\e -> i < Indexed.size e.suite && labelPrefix e.suite == prefix) suites

        Nothing ->
            False


trailingDigits : String -> String
trailingDigits name =
    String.foldr
        (\c ( acc, done ) ->
            if done then
                ( acc, True )

            else if Char.isDigit c then
                ( String.cons c acc, False )

            else
                ( acc, True )
        )
        ( "", False )
        name
        |> Tuple.first


{-| `label i suite` without the digits of `i`.
-}
labelPrefix : IndexedSuite -> String
labelPrefix suite =
    String.dropRight 1 (Indexed.label 0 suite)


{-| The labels shared by suites of the same name: index `i` collides when two
suites of that name have more than `i` tests. At most `maxListedDuplicates`
per name, in `Set` order (the labels' text order).
-}
suiteNameDuplicates : List SuiteEntry -> List String
suiteNameDuplicates suites =
    let
        byPrefix =
            List.sortBy Tuple.first (List.map (\e -> ( labelPrefix e.suite, Indexed.size e.suite )) suites)

        groups =
            List.foldr
                (\( p, n ) acc ->
                    case acc of
                        ( q, ns ) :: rest ->
                            if p == q then
                                ( q, n :: ns ) :: rest

                            else
                                ( p, [ n ] ) :: acc

                        [] ->
                            [ ( p, [ n ] ) ]
                )
                []
                byPrefix
    in
    List.concatMap
        (\( p, sizes ) ->
            case List.reverse (List.sort sizes) of
                _ :: second :: _ ->
                    List.map (\digits -> p ++ digits) (firstNumbersInTextOrder maxListedDuplicates second)

                _ ->
                    []
        )
        groups


{-| The first `k` of the decimal strings of `0 … n - 1`, in text order
("0", "1", "10", "100", …, "11", …), without making all `n` of them.
-}
firstNumbersInTextOrder : Int -> Int -> List String
firstNumbersInTextOrder k n =
    let
        visit : Int -> ( Int, List String ) -> ( Int, List String )
        visit v ( left, acc ) =
            if left <= 0 || v >= n then
                ( left, acc )

            else
                List.foldl (\d st -> visit (v * 10 + d) st) ( left - 1, String.fromInt v :: acc ) (List.range 0 9)

        start =
            if n > 0 then
                ( k - 1, [ "0" ] )

            else
                ( k, [] )
    in
    List.foldl visit start (List.range 1 9)
        |> Tuple.second
        |> List.reverse


{-| The single failing runner `Test.concat` makes for a list with these
duplicated names, with elm-test's own description and reason.
-}
duplicateFailureRunner : Config -> List String -> Runner
duplicateFailureRunner config names =
    let
        pair n =
            [ Test.test n (\_ -> Expect.pass), Test.test n (\_ -> Expect.pass) ]
    in
    case Tuple.second (seededRunners { config | filter = Nothing } (Test.concat (List.concatMap pair names))) of
        r :: _ ->
            r

        [] ->
            { run = \() -> [ Expect.fail "duplicated test names" ], labels = [] }



-- THE LOOP


{-| Reads commands until the kernel ends the process (on `stop` or at the end
of standard input). A right-nested chain: each step's task is made when the
previous one completes, so neither stack nor scheduler grows with the run.
-}
loop : State -> Task Never ()
loop state =
    kNext ()
        |> Task.andThen (\( kind, a, b ) -> runCommand state kind a b |> Task.andThen loop)


runCommand : State -> Int -> Int -> Int -> Task Never State
runCommand state kind a b =
    case kind of
        0 ->
            runIds state a b

        1 ->
            runFrom state a b

        2 ->
            labelsOf state a |> Task.map (\_ -> state)

        _ ->
            Task.succeed state


runIds : State -> Int -> Int -> Task Never State
runIds state a b =
    if a >= b then
        Task.succeed state

    else
        runFrom state a 0 |> Task.andThen (\s -> runIds s (a + 1) b)


{-| Runs id `i` from its runner `sub0` on. `enter` comes first and its result
is the id the rest uses, so nothing of the test can be built before the slot
says `building` for it.
-}
runFrom : State -> Int -> Int -> Task Never State
runFrom state i sub0 =
    kEnter i
        |> Task.andThen
            (\id ->
                case findRunners state id True of
                    ( Nothing, next ) ->
                        kSkipFiltered id |> Task.map (\_ -> next)

                    ( Just ( kind, runners ), next ) ->
                        runSubs next.setup id kind sub0 (List.drop sub0 runners)
                            |> Task.map (\_ -> next)
            )


runSubs : Setup -> Int -> Kind -> Int -> List Runner -> Task Never ()
runSubs setup id kind sub runners =
    case runners of
        [] ->
            Task.succeed ()

        runner :: rest ->
            runOne setup id kind sub runner
                |> Task.andThen (\_ -> runSubs setup id kind (sub + 1) rest)


{-| The runners of id `i`: `Nothing` for an indexed id the filter removed
(the kind is that index's own). For a plain id, `advance` moves the cursor
past it; a labels request does not.
-}
findRunners : State -> Int -> Bool -> ( Maybe ( Kind, List Runner ), State )
findRunners state i advance =
    if i < state.setup.plainCount then
        let
            ( fromList, base ) =
                if i >= state.position then
                    ( state.remaining, state.position )

                else
                    -- Below the cursor: only when the supervisor breaks its ascending order. Correct, slow.
                    ( Tuple.second (plainPart state.setup.config state.setup.plainTests)
                        |> withRootFailure state.setup
                    , 0
                    )
        in
        case List.drop (i - base) fromList of
            runner :: rest ->
                ( Just ( Plain, [ runner ] )
                , if advance then
                    { state | remaining = rest, position = i + 1 }

                  else
                    state
                )

            [] ->
                ( Nothing, state )

    else
        case suiteOf i state.setup.suites of
            Just entry ->
                let
                    test =
                        if Indexed.size entry.suite == 0 then
                            Just (Indexed.toTest entry.suite)

                        else
                            Indexed.testAt (i - entry.first) entry.suite
                in
                case test of
                    Just t ->
                        case seededRunners state.setup.config (Test.concat [ t ]) of
                            ( _, [] ) ->
                                ( Nothing, state )

                            ( kind, runners ) ->
                                ( Just ( kind, runners ), state )

                    Nothing ->
                        ( Nothing, state )

            Nothing ->
                ( Nothing, state )


withRootFailure : Setup -> List Runner -> List Runner
withRootFailure setup runners =
    case setup.rootFailure of
        Just failure ->
            [ failure ]

        Nothing ->
            runners


suiteOf : Int -> List SuiteEntry -> Maybe SuiteEntry
suiteOf i suites =
    case suites of
        [] ->
            Nothing

        e :: rest ->
            if i >= e.first && i < e.first + e.ids then
                Just e

            else
                suiteOf i rest


{-| Runs one runner. `begin`'s token is used in the expression that runs the
test, so the test cannot be evaluated before `begin` has started the clock
and the log capture. The text is rendered after `finish`, whose duration and
logs it contains; the slot stays `reporting` until `pass` or `record`.
-}
runOne : Setup -> Int -> Kind -> Int -> Runner -> Task Never ()
runOne setup id kind sub runner =
    kBegin id sub
        |> Task.andThen
            (\token ->
                let
                    expectations =
                        if token < 0 then
                            []

                        else
                            runner.run ()
                in
                kFinish ()
                    |> Task.andThen (\( durationMs, captured ) -> report setup id kind sub runner.labels expectations durationMs captured)
            )


report : Setup -> Int -> Kind -> Int -> List String -> List Expect.Expectation -> Float -> String -> Task Never ()
report setup id kind sub labels expectations durationMs captured =
    let
        result =
            TestResult.fromExpectations labels expectations
                |> TestResult.setLogs (splitLogs captured)
                |> TestResult.setDuration durationMs

        text =
            setup.render result

        isPass =
            case result of
                TestResult.Passed _ ->
                    True

                TestResult.Failed _ ->
                    False

        textEmpty =
            case text of
                Nothing ->
                    True

                Just s ->
                    String.isEmpty s
    in
    if isPass && textEmpty && kind == Plain && not setup.config.recordAll then
        kPass id sub

    else
        kRecord id sub (Encode.encode 0 (encodeRecord kind result text))


{-| One entry per line, each ending in a newline, as elm-test-rs keeps one
entry per `Debug.log` call (it differs only for a tag holding a newline).
-}
splitLogs : String -> List String
splitLogs captured =
    if String.isEmpty captured then
        []

    else
        let
            parts =
                String.split "\n" captured
        in
        case List.reverse parts of
            "" :: restReversed ->
                List.map (\p -> p ++ "\n") (List.reverse restReversed)

            lastPart :: restReversed ->
                List.map (\p -> p ++ "\n") (List.reverse restReversed) ++ [ lastPart ]

            [] ->
                []


encodeRecord : Kind -> TestResult -> Maybe String -> Encode.Value
encodeRecord kind result text =
    let
        common status failed todo labels durationMs failures todos reports logs =
            [ ( "status", Encode.string status )
            , ( "failed", Encode.bool failed )
            , ( "todo", Encode.bool todo )
            , ( "labels", Encode.list Encode.string labels )
            , ( "durationMs", Encode.float durationMs )
            , ( "failures", Encode.list Failure.encode failures )
            , ( "todos", Encode.list Encode.string todos )
            , ( "distributionReports", Encode.list TestResult.encodeDistributionReport reports )
            , ( "logs", Encode.list Encode.string logs )
            , ( "text", Maybe.withDefault Encode.null (Maybe.map Encode.string text) )
            ]

        kindField =
            case kind of
                Plain ->
                    []

                _ ->
                    [ ( "kind", Encode.string (kindName kind) ) ]
    in
    case result of
        TestResult.Passed r ->
            Encode.object (common "pass" False False r.labels r.duration [] [] r.distributionReports r.logs ++ kindField)

        TestResult.Failed r ->
            let
                hasTodos =
                    not (List.isEmpty r.todos)

                status =
                    if hasTodos then
                        "todo"

                    else
                        "fail"
            in
            Encode.object
                (common status (not (List.isEmpty r.failures)) hasTodos r.labels r.duration r.failures r.todos r.distributionReports r.logs
                    ++ kindField
                )


{-| A labels request: the label lists of id `i`'s runners, found as for a run
but without running them or moving the cursor.
-}
labelsOf : State -> Int -> Task Never ()
labelsOf state i =
    let
        lists =
            case findRunners state i False of
                ( Just ( _, runners ), _ ) ->
                    List.map .labels runners

                ( Nothing, _ ) ->
                    []
    in
    kLabels i (Encode.encode 0 (Encode.list (Encode.list Encode.string) lists))



-- REPORTERS


{-| The active reporter's text for one result, as elm-test-runner's reporters
give it: `onResult` for the console and JSON reporters, the `<testcase>`
element for JUnit, the test's object for Exercism.
-}
renderer : Config -> TestResult -> Maybe String
renderer config =
    case config.report of
        "json" ->
            (JsonReporter.implementation { seed = config.seed, fuzzRuns = config.fuzz, globs = [], paths = [] }).onResult

        "junit" ->
            \result -> Just (XmlEncode.encode 0 (Junit.encodeTestResult result))

        "exercism" ->
            \result -> Just (Encode.encode 2 (Exercism.encodeExercismResult (Exercism.toExercismResult result)))

        "consoleColor" ->
            (ConsoleColor.implementation Text.UseColor { seed = config.seed, fuzzRuns = config.fuzz, verbosity = config.verbosity }).onResult

        "consoleNoColor" ->
            (ConsoleColor.implementation Text.Monochrome { seed = config.seed, fuzzRuns = config.fuzz, verbosity = config.verbosity }).onResult

        _ ->
            (ConsoleDebug.implementation { seed = config.seed, fuzzRuns = config.fuzz }).onResult



-- KERNEL


kStart : () -> Task Never String
kStart =
    Eco.Kernel.TestRunner.start


kAnnounce : Int -> String -> Task Never ()
kAnnounce =
    Eco.Kernel.TestRunner.announce


kNext : () -> Task Never ( Int, Int, Int )
kNext =
    Eco.Kernel.TestRunner.next


kEnter : Int -> Task Never Int
kEnter =
    Eco.Kernel.TestRunner.enter


kBegin : Int -> Int -> Task Never Int
kBegin =
    Eco.Kernel.TestRunner.begin


kFinish : () -> Task Never ( Float, String )
kFinish =
    Eco.Kernel.TestRunner.finish


kPass : Int -> Int -> Task Never ()
kPass =
    Eco.Kernel.TestRunner.pass


kRecord : Int -> Int -> String -> Task Never ()
kRecord =
    Eco.Kernel.TestRunner.record


kSkipFiltered : Int -> Task Never ()
kSkipFiltered =
    Eco.Kernel.TestRunner.skipFiltered


kLabels : Int -> String -> Task Never ()
kLabels =
    Eco.Kernel.TestRunner.labels
