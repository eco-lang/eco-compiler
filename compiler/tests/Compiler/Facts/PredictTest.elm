module Compiler.Facts.PredictTest exposing (suite)

{-| Tests of the prediction of what an edit changes (`Compiler.Facts.Predict`) and of the program as the index describes it (`Compiler.Facts.Program`), on
a small index made by hand. Whether the prediction is right for real programs is tested by `test/scripts/check-small-edits.py --facts predict`.

The program has a part for each of the modules `Main`, `B`, `C` and `D`, with one function each. `main` refers to `b`, `b` to `c` and `d` to itself.
The prediction gives up when it looks at half of the program, so there are further parts that nothing refers to.

-}

import Compiler.Config as Config
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part)
import Compiler.Facts.Predict as Predict exposing (Outcome(..))
import Compiler.Facts.Program as Program
import Compiler.Facts.Readers exposing (Readers)
import Compiler.Facts.Rows as Rows
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Compiler.Monomorphize.Solver.StateChanges as StateChanges
import Data.BitSet as BitSet
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Predict"
        [ test "what the roots refer to is in the program" <|
            \_ ->
                (Program.live [ 0 ] (programOf functions)).reached
                    |> numbersIn
                    |> Expect.equal [ 0, 1, 2 ]
        , test "a name without facts is unknown" <|
            \_ ->
                let
                    changed : List Function
                    changed =
                        edited "Main" (\f -> { f | refs = [ "new" ] })

                    program : Program.Program
                    program =
                        programOf functions |> Program.replace [ "Main#0" ] (pieceOf [ "Main" ] changed)
                in
                (Program.live [ 0 ] program).unknown
                    |> List.map (Program.nameOf program)
                    |> Expect.equal [ Parts.nameOf "new" ]
        , test "a part that is replaced by none is gone" <|
            \_ ->
                let
                    program : Program.Program
                    program =
                        programOf functions |> Program.replace [ "C#0" ] (pieceOf [ "C" ] (List.filter (\f -> f.home /= "C") functions))
                in
                Program.specAt program 2 |> Expect.equal Nothing
        , test "cycles of calls, also through a function that was replaced" <|
            \_ ->
                let
                    program : Program.Program
                    program =
                        programOf functions

                    closed : Program.Program
                    closed =
                        Program.replace [ "C#0" ] (pieceOf [ "C" ] (edited "C" (\f -> { f | refs = [ "b" ] }))) program
                in
                List.map (Program.loops >> numbersIn) [ program, closed ]
                    |> Expect.equal [ [ 3 ], [ 1, 2, 3 ] ]
        , test "only what is in the program counts for the units of a module" <|
            \_ ->
                let
                    program : Program.Program
                    program =
                        programOf functions
                in
                Program.bucketCounts (BitSet.empty |> BitSet.insertGrowing 0 |> BitSet.insertGrowing 1) program
                    |> Dict.keys
                    |> Expect.equal [ "B", "Main" ]
        , test "no change, no part" <|
            \_ -> predictedAfter [] functions |> Expect.equal ( "done", [] )
        , test "a function that others do not see differently" <|
            \_ -> predictedAfter [ "C" ] functions |> Expect.equal ( "done", [ "C#0" ] )
        , test "a function whose body is offered to the inliner" <|
            \_ -> predictedAfter [ "C" ] (edited "C" (\f -> { f | inline = "other" })) |> Expect.equal ( "done", [ "B#0", "C#0" ] )
        , test "a function whose signature is offered to code generation" <|
            \_ -> predictedAfter [ "C" ] (edited "C" (\f -> { f | emit = "other" })) |> Expect.equal ( "done", [ "B#0", "C#0" ] )
        , test "a function that goes" <|
            \_ ->
                predictedAfter [ "B" ] (edited "B" (\f -> { f | refs = [] }) |> List.map notLive)
                    |> Expect.equal ( "done", [ "B#0", "C#0" ] )
        , test "a cycle that opens is asked for by those that call it" <|
            \_ ->
                predictedAfter [ "D" ] (edited "D" (\f -> { f | refs = [], loops = False }))
                    |> Expect.equal ( "done", [ "D#0" ] )
        , test "a part with an ask that the readers cannot name joins in every build" <|
            \_ ->
                predictedWith (withLost "D") [] functions
                    |> Expect.equal ( "done", [ "D#0" ] )
        , test "more than half of the program is given up" <|
            \_ ->
                predictedAfter [ "Main", "B", "C", "D", "X1", "X2", "X3", "X4", "X5", "X6", "X7" ] functions
                    |> Tuple.first
                    |> Expect.equal "too-many"
        ]


numbersIn : BitSet.BitSet -> List Int
numbersIn set =
    List.filter (\i -> BitSet.member i set) (List.range 0 50)


notLive : Function -> Function
notLive f =
    if f.home == "C" then
        { f | live = False }

    else
        f


{-| The parts that are predicted when the specializations of these modules changed in the state file, and how the prediction ended.
-}
predictedAfter : List String -> List Function -> ( String, List String )
predictedAfter =
    predictedWith identity


{-| Says of the part of a module that it asked for something that no list of the readers names.
-}
withLost : String -> Readers -> Readers
withLost home readers =
    { readers
        | parts =
            List.map2
                (\f asks ->
                    if f.home == home then
                        { asks | lost = 1 }

                    else
                        asks
                )
                functions
                readers.parts
    }


{-| As `predictedAfter`, with the file of the readers of the last build changed by a function.
-}
predictedWith : (Readers -> Readers) -> List String -> List Function -> ( String, List String )
predictedWith inReaders homes after =
    let
        old : Index
        old =
            indexOf functions

        whole : Assemble.Whole
        whole =
            { types = [], layouts = [], erased = [], origins = Dict.empty, blocked = [], lambdaModules = Dict.empty, homeTypes = [], roots = [ Parts.nameOf "main" ] }

        changes : StateChanges.Changes
        changes =
            { homes = Set.fromList homes
            , symbols =
                Dict.fromList
                    (List.filterMap
                        (\f ->
                            if List.member f.home homes then
                                Just ( f.name, Set.singleton f.home )

                            else
                                Nothing
                        )
                        functions
                    )
            , globals = []
            }

        partsOf : List String -> List Function -> List Part
        partsOf labels from =
            List.filter (\f -> List.member (f.home ++ "#0") labels) from |> List.map partOf

        go : Predict.State -> ( String, List String )
        go state =
            if List.isEmpty state.waiting then
                ended "done" state

            else
                case
                    Predict.step Config.default
                        whole
                        { piece = { index = indexOf after, segments = Dict.fromList (List.map (\f -> ( f.home ++ "#0", segmentOf f )) after), parts = partsOf state.waiting after }
                        , old = partsOf state.waiting functions
                        }
                        state
                of
                    More next ->
                        go next

                    Done last ->
                        ended "done" last

                    GiveUp reason last ->
                        ended (Predict.givenUpText reason) last

        ended : String -> Predict.State -> ( String, List String )
        ended how state =
            ( how, Set.toList (Predict.predicted state) )
    in
    go (Predict.start whole [] { index = old, segments = List.map segmentOf functions, program = programOf functions, readers = inReaders (readersOf functions), changes = changes })



-- ====== THE PROGRAM ======


{-| A function, which is all that its module has. `inline` and `emit` stand for what it offers to others.
-}
type alias Function =
    { home : String
    , name : String
    , refs : List String
    , live : Bool
    , loops : Bool
    , inline : String
    , emit : String
    }


functions : List Function
functions =
    let
        function : String -> String -> List String -> Bool -> Function
        function home name refs live =
            { home = home, name = name, refs = refs, live = live, loops = List.member name refs, inline = "", emit = "" }
    in
    [ function "Main" "main" [ "b" ] True
    , function "B" "b" [ "c" ] True
    , function "C" "c" [] True
    , function "D" "d" [ "d" ] False
    ]
        ++ List.map (\i -> function ("X" ++ String.fromInt i) ("x" ++ String.fromInt i) [] False) (List.range 1 9)


edited : String -> (Function -> Function) -> List Function
edited home change =
    List.map
        (\f ->
            if f.home == home then
                change f

            else
                f
        )
        functions


{-| The row of a function that calls these and has no lambdas.
-}
callsRow : List Int -> Parts.Stored
callsRow calls =
    let
        ( item, _ ) =
            Codec.encodeWith (Rows.graphE (Rows.context Dict.empty Registry.emptyRegistry) { lambdas = [], calls = Just calls }) (Codec.emptyTables Engine.disabledMonoKeys)
    in
    { rows = item.rows, strings = item.strings, specs = item.specs, lambdas = [], vars = item.vars, blob = item.blob }


positionsIn : List String -> List String -> List Int
positionsIn names wanted =
    List.indexedMap Tuple.pair names
        |> List.filterMap
            (\( i, name ) ->
                if List.member name wanted then
                    Just i

                else
                    Nothing
            )


{-| The rows that the index has of a function, which is a part by itself: its own name comes first, and then the others that it refers to.
-}
segmentOf : Function -> Parts.Segment
segmentOf f =
    let
        names : List String
        names =
            f.name :: Set.toList (Set.remove f.name (Set.fromList f.refs))

        refs : List Int
        refs =
            positionsIn names f.refs
    in
    { names = List.map Parts.nameOf names
    , strings = [ "" ]
    , rows = []
    , made = { strings = 0, rows = 0 }
    , specs =
        [ { home = ""
          , name = ""
          , live = f.live
          , made = False
          , loops = f.loops
          , counts = True
          , arity = 0
          , shows = 0
          , decided = Nothing
          , adds = Nothing
          , graph = Just (callsRow refs)
          , chain = Nothing
          , madeAs = Nothing
          , refs = refs
          , needs = []
          , edges = refs
          , holds = []
          }
        ]
    }


programOf : List Function -> Program.Program
programOf all =
    Program.fromIndex (indexOf all) (List.map segmentOf all)


indexOf : List Function -> Index
indexOf all =
    { state = ""
    , definitions = ""
    , readers = ""
    , buckets = List.filter .live all |> List.map (\f -> ( f.home, 1 ))
    , blocked = []
    , homeTypes = []
    , roots = List.map (.name >> Parts.nameOf) (List.take 1 all)
    , forms = { strings = [], rows = [], erased = [], nullable = [], tagged = [] }
    , parts = List.map (\f -> { label = f.home ++ "#0", file = "", unit = "", sections = [], specs = 1, asks = [] }) all
    , rows = List.map (segmentOf >> Parts.encodeSegment) all
    }


partOf : Function -> Part
partOf f =
    let
        nothing : Name
        nothing =
            ( 0, 0 )
    in
    { label = f.home ++ "#0"
    , unit = ""
    , hoisted = 0
    , strings = []
    , rows = []
    , names = [ Parts.nameOf f.name ]
    , specs =
        [ { symbol = f.name
          , source = Nothing
          , inline = Nothing
          , optimize = Nothing
          , closures = Nothing
          , emit = Nothing
          , offers = { source = nothing, inline = Parts.nameOf f.inline, optimize = nothing, emit = Parts.nameOf f.emit }
          , slice = ""
          , before = []
          , inlined = []
          , final = []
          , stamped = []
          , copies = []
          , called = []
          }
        ]
    , asks = []
    , through = []
    , layouts = []
    , layoutsHash = nothing
    , erasures = []
    , tested = []
    , members = []
    }


pieceOf : List String -> List Function -> Program.Piece
pieceOf homes all =
    { index = indexOf all
    , segments = Dict.fromList (List.map (\f -> ( f.home ++ "#0", segmentOf f )) all)
    , parts = List.filter (\f -> List.member f.home homes) all |> List.map partOf
    }


readersOf : List Function -> Readers
readersOf all =
    let
        names : List String
        names =
            List.map .name all
    in
    { types = []
    , layouts = []
    , origins = []
    , members = []
    , fits = []
    , erased = []
    , parts =
        List.map
            (\f ->
                let
                    refs =
                        positionsIn names (List.filter ((/=) f.name) f.refs)
                in
                { types = [], layouts = [], members = [], fits = [], early = refs, late = refs, lost = 0 }
            )
            all
    }
