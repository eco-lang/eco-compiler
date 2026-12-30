module Eco.Test.Worker exposing
    ( Program, Model, Msg
    , worker
    )

{-| eco-test can spread the tests of a project over several processes. This
module is the program each of those processes runs, the _worker_.

eco-test generates a `Runner.elm` whose `main` is `worker`, given the exposed
`Test` and `IndexedSuite` values it found in the test files. A `Test` passed in
this way is called _plain_ here. Nothing in this module is meant to be called
from other code.

The worker gives each test a number, its _id_, that the tool can ask for.
Normally each runner kept from the plain tests has one id, counting from 0, and
after them each index of a suite has one id, which can stand for several
runners. An empty suite has one id too. When names clash between plain tests and
suites, or between suites, the run can be a single failing test instead.

The worker reads its configuration from standard input, announces how the ids
are divided, and then carries out one command after another: run a range of ids,
go on with an id from one of its later runners, or give the labels of an id. The
results go to a file that the configuration names.


## How it runs

The state of a run is passed along a chain of tasks rather than kept in the
model. Plain runners that have run are dropped from it as the run goes on.

  - The runners of the plain tests are made at the start, by
    `Test.Runner.fromTest` over their `Test.concat`, and made again when a plain
    id that the run has already passed is asked for.
  - Test `i` of an `IndexedSuite` is built when its id is asked for, by
    `Test.Runner.fromTest` over `Test.concat [ testAt i suite ]` with the run's
    seed. elm-explorations/test seeds an outermost label from the run's seed and
    the label alone, so building an index by itself does not change its seed.


# The program

@docs Program, Model, Msg

@docs worker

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


{-| The worker's model, which holds nothing. The state of a run is in its tasks.
-}
type alias Model =
    ()


{-| The worker's one message, that the run has ended.

`Ended` never arrives. The run goes on taking commands until the process ends.

-}
type Msg
    = Ended ()


{-| The type of `main` in the generated `Runner.elm`.
-}
type alias Program =
    Platform.Program () Model Msg


{-| Creates the program that numbers and announces the plain tests and indexed
suites of a project, and then runs those that eco-test asks for.
-}
worker : { plain : List Test, indexed : List IndexedSuite } -> Program
worker tests =
    Platform.worker
        { init = \_ -> ( (), Task.perform Ended (startRun tests) )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }



-- CONFIGURATION


{-| The settings of a run, from the config line.

`fuzz` is the run count given to `Test.Runner.fromTest`. `filter` is text to look
for in the labels, or `Nothing` for no filter. `report` is a reporter's name as
`renderer` reads it. With `recordAll`, a passing test is written with its whole
record too.

-}
type alias Config =
    { seed : Int
    , fuzz : Int
    , filter : Maybe String
    , report : String
    , verbosity : Int
    , recordAll : Bool
    }


{-| A decoder for the config line's JSON object.

`seed` and `fuzz` are required. Any other setting that is missing or of the
wrong type takes a default: no filter, the reporter `consoleDebug`, verbosity 0,
and `recordAll` off.

-}
configDecoder : Decode.Decoder Config
configDecoder =
    Decode.map6 Config
        (Decode.field "seed" Decode.int)
        (Decode.field "fuzz" Decode.int)
        (Decode.oneOf [ Decode.field "filter" (Decode.nullable Decode.string), Decode.succeed Nothing ])
        (Decode.oneOf [ Decode.field "report" Decode.string, Decode.succeed "consoleDebug" ])
        (Decode.oneOf [ Decode.field "verbosity" Decode.int, Decode.succeed 0 ])
        (Decode.oneOf [ Decode.field "recordAll" Decode.bool, Decode.succeed False ])


{-| Returns the configuration in the config line, or a message saying why the
line does not decode. The kernel has already ended the process for a line that
is not JSON or has another protocol version.
-}
decodeConfig : String -> Result String Config
decodeConfig line =
    Decode.decodeString configDecoder line
        |> Result.mapError (\e -> "eco-test worker: bad config line: " ++ Decode.errorToString e)



-- SETUP


{-| What the `Test.only` and `Test.skip` marks in a test make of its runners.

`Plain` is the kind of a test without marks, and of any that is neither of the
other two.

`Only` means that the runners are those of the tests marked with `Test.only`.

`Skipping` means that at least one test is left out because of `Test.skip`, and
that the kind is not `Only`.

-}
type Kind
    = Plain
    | Only
    | Skipping


{-| Returns the name of a kind as it is written in the announcement and in the
result records.
-}
kindName : Kind -> String
kindName kind =
    case kind of
        Plain ->
            "Plain"

        Only ->
            "Only"

        Skipping ->
            "Skipping"


{-| An indexed suite and its place in the numbering: it has `ids` ids, counting
from `first`. A suite of size 0 has one id, whose test is `toTest suite`, the
failure of an empty `Test.concat`. `queued` is `False` when the tool is not to
run the suite.
-}
type alias SuiteEntry =
    { suite : IndexedSuite
    , first : Int
    , ids : Int
    , queued : Bool
    }


{-| What stays the same for the whole run.

`render` gives the active reporter's text for a result. `plainCount` is the
number of plain ids. `rootFailure` is the one failing runner that stands for the
whole run when names clash, as `begin` describes.

-}
type alias Setup =
    { config : Config
    , render : TestResult -> Maybe String
    , plainTests : List Test
    , plainCount : Int
    , rootFailure : Maybe Runner
    , suites : List SuiteEntry
    }


{-| Where a run has got to: `remaining` holds the plain runners from id `position`
on.
-}
type alias State =
    { setup : Setup
    , remaining : List Runner
    , position : Int
    }


{-| Reads the configuration, announces the tests and carries out commands until the
process ends. A configuration that does not decode, or whose `fuzz` is below 1,
is announced as an invalid run.
-}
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


{-| Announces a run of kind `Invalid` that has no ids, with `message` as its error,
and then goes on as `loopInvalid`.
-}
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


{-| The task that takes one command after another and does nothing for them, for
an invalid run.
-}
loopInvalid : Task Never ()
loopInvalid =
    kNext () |> Task.andThen (\_ -> loopInvalid)


{-| Numbers and announces the tests, then carries out commands. The plain runners
take the ids from 0, and the suites follow.

When there are indexed suites and `duplicatedRootNames` finds a clash, the run is
instead a single failing test that names the clashes. Without indexed suites no
check is made here, because `Test.concat` looks for clashes between the plain
tests itself.

-}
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
            -- The whole root is one failing test, as one `Test.concat` over all of it would be.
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


{-| Returns the number of ids in the run.
-}
totalIds : Setup -> Int
totalIds setup =
    List.foldl (\e acc -> acc + e.ids) setup.plainCount setup.suites


{-| Returns the JSON that announces a run: its kind, the number of plain ids, and
each suite's name, first id, number of ids and `queued`.
-}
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


{-| Returns the kind and the runners of the plain tests, as `seededRunners` gives
them for their `Test.concat`. No tests give no runners, where an empty
`Test.concat` would be a failing test.
-}
plainPart : Config -> List Test -> ( Kind, List Runner )
plainPart config plain =
    case plain of
        [] ->
            ( Plain, [] )

        _ ->
            seededRunners config (Test.concat plain)


{-| Returns the kind and the runners of `test`, with the run's seed and run count.
The filter is applied unless the kind is `Only`.
-}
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


{-| Returns the runners that have a label, at any level, containing the text of
`filter`, or all of them when it is `Nothing`. A runner without labels does not
pass a filter.
-}
filterRunners : Maybe String -> List Runner -> List Runner
filterRunners filter runners =
    case filter of
        Nothing ->
            runners

        Just pattern ->
            List.filter (\r -> List.any (String.contains pattern) r.labels) runners


{-| Returns the entries of `suites`, with ids given out in order from `plainCount`
on. Every entry gets the same `queued`.
-}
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


{-| Returns names that occur more than once among the outermost labels of the
whole run, which are those of the plain tests and of every index of every suite.
They come sorted and without repeats, at most `maxListedDuplicates` of them. The
list is empty when no clash is found.

Three kinds of clash are looked for: between two plain tests, in which case
`Test.concat plain` has already failed; between a plain label and some
`label i suite`; and between two suites with the same name. Plain names are read
from runners, so a test that is skipped, left out by a `Test.only` or filtered
out can clash unseen.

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


{-| The largest number of clashing names that are listed. Two large suites of one
name can clash at every index.
-}
maxListedDuplicates : Int
maxListedDuplicates =
    100


{-| Returns whether `runners` is the one failing runner that `Test.concat` makes for
tests with duplicated names. A lone runner without labels is run to find out.
-}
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


{-| Returns the outermost label of each runner that has labels.
-}
outermostLabels : List Runner -> List String
outermostLabels runners =
    List.filterMap (\r -> last r.labels) runners


{-| Returns the last element of a list, if it has one.
-}
last : List a -> Maybe a
last list =
    case list of
        [] ->
            Nothing

        [ x ] ->
            Just x

        _ :: rest ->
            last rest


{-| Returns the names sorted and without repeats.
-}
distinctSorted : List String -> List String
distinctSorted names =
    dedupSorted (List.sort names)


{-| Returns a sorted list without its repeats.
-}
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


{-| Returns the elements of a sorted list that occur more than once, each once.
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


{-| Returns whether `name` is `label i suite` for some suite and some `i` below
its size.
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


{-| Returns the ASCII digits that `name` ends with, which can be none.
-}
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


{-| Returns what the labels of a suite's tests have in common: `label i suite`
without the digits of `i`.
-}
labelPrefix : IndexedSuite -> String
labelPrefix suite =
    String.dropRight 1 (Indexed.label 0 suite)


{-| Returns labels shared by suites of the same name: index `i` clashes when two
suites of that name have more than `i` tests. There are at most
`maxListedDuplicates` for each name, the first ones in text order.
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


{-| Returns the first `k` of the decimal strings of `0 … n - 1`, in text order
("0", "1", "10", "100", …, "11", …), making no more than those. `k` must be at
least 1.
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


{-| Returns the single failing runner `Test.concat` makes for a list in which
these names are duplicated, so that its description and reason are the ones
elm-explorations/test gives.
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


{-| Carries out one command after another. It has no end of its own: the kernel
ends the process when the command is `stop` or standard input ends. The task for
a step is made only when the step before it has completed.
-}
loop : State -> Task Never ()
loop state =
    kNext ()
        |> Task.andThen (\( kind, a, b ) -> runCommand state kind a b |> Task.andThen loop)


{-| Carries out one command, in the form `kNext` gives it, and returns the state
after it. An unknown `kind` does nothing.
-}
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


{-| Runs the ids from `a` up to but not including `b`, in ascending order.
-}
runIds : State -> Int -> Int -> Task Never State
runIds state a b =
    if a >= b then
        Task.succeed state

    else
        runFrom state a 0 |> Task.andThen (\s -> runIds s (a + 1) b)


{-| Runs id `i` from its runner `sub0` on, counting from 0. An id for which
`findRunners` has nothing is counted as filtered out.

`kEnter` comes first and its result is the id the rest uses. So an indexed test
cannot be built before the _slot_, the file that tells the tool which test is in
flight, says that it is being built.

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


{-| Runs `runners` in order, the first of them as number `sub` of id `id`.
-}
runSubs : Setup -> Int -> Kind -> Int -> List Runner -> Task Never ()
runSubs setup id kind sub runners =
    case runners of
        [] ->
            Task.succeed ()

        runner :: rest ->
            runOne setup id kind sub runner
                |> Task.andThen (\_ -> runSubs setup id kind (sub + 1) rest)


{-| Returns the runners of id `i` with their kind, and the state after finding
them. The kind of an indexed id is that of its own test, and that of a plain id
is `Plain`.

The runners are `Nothing` when an indexed id has none left, because the filter
removed them or all its tests are skipped, and when `i` is past the last id.
With `advance`, the state moves past a plain id.

-}
findRunners : State -> Int -> Bool -> ( Maybe ( Kind, List Runner ), State )
findRunners state i advance =
    if i < state.setup.plainCount then
        let
            ( fromList, base ) =
                if i >= state.position then
                    ( state.remaining, state.position )

                else
                    -- The runners below the cursor are gone, so the whole list is made again.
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


{-| Returns `runners`, or the run's `rootFailure` alone when it has one.
-}
withRootFailure : Setup -> List Runner -> List Runner
withRootFailure setup runners =
    case setup.rootFailure of
        Just failure ->
            [ failure ]

        Nothing ->
            runners


{-| Returns the entry whose ids include `i`, if there is one.
-}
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


{-| Runs one runner and writes its result.

`kBegin`'s token is used in the expression that runs the test, so the test cannot
be run before `kBegin` has started the clock and the log capture. The result is
rendered after `kFinish`, which gives the duration and the logs.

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


{-| Writes the result of one runner, made from its `expectations`.

It is written as a bare pass, without a record, when it passed, the reporter has
no text for it, its kind is `Plain` and `recordAll` is off.

-}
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


{-| Returns the captured text as a list of lines, each with its line break. A last
line that has no line break is kept without one.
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


{-| Encodes the record of one result, with the reporter's `text` for it.

`status` is `"todo"` for a result with any todo, even beside failures; the fields
`failed` and `todo` tell the two apart. The field `kind` is there only when the
kind is not `Plain`.

-}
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


{-| Answers a request for the labels of id `i`: one list of labels, innermost
first, for each of its runners. The runners are found as for a run, but they are
not run and the state does not move. An id without runners gives an empty list.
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


{-| Returns the function that gives the active reporter's text for one result.

The console and JSON reporters give what their `onResult` gives. JUnit gives the
test's `<testcase>` element and Exercism the test's JSON object. A `report` that
is not one of the names here selects `ConsoleDebug`.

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


{-| Reads the config line, creates the results and log files it names, opens the
slot if it names one, and returns the line. The process ends when there is no
line or it cannot be used.
-}
kStart : () -> Task Never String
kStart =
    Eco.Kernel.TestRunner.start


{-| Tells the tool that the worker is ready, with the number of ids and the JSON
that describes them.
-}
kAnnounce : Int -> String -> Task Never ()
kAnnounce =
    Eco.Kernel.TestRunner.announce


{-| Completes the current command, if there is one, and waits for the next.

The result is `( 0, a, b )` to run the ids from `a` up to but not including `b`,
`( 1, i, s )` to run id `i` from its runner `s` on, and `( 2, i, 0 )` for the
labels of id `i`. The process ends when the command is `stop`, when it is not
understood, and when standard input has ended.

-}
kNext : () -> Task Never ( Int, Int, Int )
kNext =
    Eco.Kernel.TestRunner.next


{-| Marks an id in the slot as being built, and returns the id.
-}
kEnter : Int -> Task Never Int
kEnter =
    Eco.Kernel.TestRunner.enter


{-| Marks a runner, given by id and number within the id, as running, starts the
log capture and the clock, and returns the id.
-}
kBegin : Int -> Int -> Task Never Int
kBegin =
    Eco.Kernel.TestRunner.begin


{-| Stops the clock and the log capture, and returns the duration in milliseconds
and the captured text. The slot then says that the result is being reported.
-}
kFinish : () -> Task Never ( Float, String )
kFinish =
    Eco.Kernel.TestRunner.finish


{-| Writes a bare pass for a runner, given by id and number within the id, with the
duration of the last `kFinish`.
-}
kPass : Int -> Int -> Task Never ()
kPass =
    Eco.Kernel.TestRunner.pass


{-| Writes the result of a runner, given by id and number within the id, with its
record as JSON.
-}
kRecord : Int -> Int -> String -> Task Never ()
kRecord =
    Eco.Kernel.TestRunner.record


{-| Counts an id as filtered out.
-}
kSkipFiltered : Int -> Task Never ()
kSkipFiltered =
    Eco.Kernel.TestRunner.skipFiltered


{-| Writes the answer to a labels request: the id and its lists of labels as JSON.
-}
kLabels : Int -> String -> Task Never ()
kLabels =
    Eco.Kernel.TestRunner.labels
