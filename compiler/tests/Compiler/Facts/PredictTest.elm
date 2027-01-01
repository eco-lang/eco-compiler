module Compiler.Facts.PredictTest exposing (suite)

{-| Tests of the prediction of what an edit changes (`Compiler.Facts.Predict`) and of the program as the index describes it (`Compiler.Facts.Program`), on
a small index made by hand. Whether the prediction is right for real programs is tested by `test/scripts/check-small-edits.py --facts predict`.

The program has a part for each of the modules `Main`, `B`, `C` and `D`, with one function each. `main` refers to `b`, `b` to `c` and `d` to itself.
The prediction gives up when it looks at half of the program, so there are further parts that nothing refers to.

The tests "a closure of a member ..." are about one member of a lambda set that the part `X1#0` asks for. A function can have closures that carry the
member, each with a number of parameters (`carries`). When `c` gets such a closure, the table of the whole program has the same set of numbers as
before if a function of a part that did not join carries the member with the same number, and only then is `X1#0` left out. That is known from the
file of that part, which the prediction asks for (`Predict.wants`); without the file, and with a file that says another number, `X1#0` joins.

-}

import Compiler.Config as Config
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.IndexFile as IndexFile
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part)
import Compiler.Facts.Predict as Predict exposing (Outcome(..))
import Compiler.Facts.Program as Program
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
        , test "a part with an ask that the index cannot name joins in every build" <|
            \_ ->
                predictedWith (withLost "D") [] functions
                    |> Expect.equal ( "done", [ "D#0" ] )
        , test "a closure of a member that another function carries with as many parameters changes nothing for those that ask" <|
            \_ ->
                predictedOf { witnesses = Asked, asks = [ "X1" ] } identity [ "C" ] (carrying [ ( "X2", [ 2 ] ) ] functions) (carrying [ ( "X2", [ 2 ] ), ( "C", [ 2 ] ) ] functions)
                    |> Expect.equal ( "done", [ "C#0" ] )
        , test "a closure of a member: the file that could show it is asked for" <|
            \_ ->
                wantedAfter [ "X1" ] [ "C" ] (carrying [ ( "X2", [ 2 ] ) ] functions) (carrying [ ( "X2", [ 2 ] ), ( "C", [ 2 ] ) ] functions)
                    |> Expect.equal [ "X2#0" ]
        , test "a closure of a member, without the file of the other function" <|
            \_ ->
                predictedOf { witnesses = NoFile, asks = [ "X1" ] } identity [ "C" ] (carrying [ ( "X2", [ 2 ] ) ] functions) (carrying [ ( "X2", [ 2 ] ), ( "C", [ 2 ] ) ] functions)
                    |> Expect.equal ( "done", [ "C#0", "X1#0" ] )
        , test "a closure of a member with another number of parameters than the other function's" <|
            \_ ->
                predictedOf { witnesses = Asked, asks = [ "X1" ] } identity [ "C" ] (carrying [ ( "X2", [ 3 ] ) ] functions) (carrying [ ( "X2", [ 3 ] ), ( "C", [ 2 ] ) ] functions)
                    |> Expect.equal ( "done", [ "C#0", "X1#0" ] )
        , test "a closure of a member that goes, while another function still carries it" <|
            \_ ->
                predictedOf { witnesses = Asked, asks = [ "X1" ] } identity [ "C" ] (carrying [ ( "X2", [ 2 ] ), ( "C", [ 2 ] ) ] functions) (carrying [ ( "X2", [ 2 ] ) ] functions)
                    |> Expect.equal ( "done", [ "C#0" ] )
        , test "a closure of a member that goes, and no other function carries it" <|
            \_ ->
                predictedOf { witnesses = Asked, asks = [ "X1" ] } identity [ "C" ] (carrying [ ( "C", [ 2 ] ) ] functions) functions
                    |> Expect.equal ( "done", [ "C#0", "X1#0" ] )
        , test "a closure of a member: a function of a part that joined shows nothing" <|
            \_ ->
                -- `b` and `c` both get the closure, and both parts have joined: neither was in the program before with it.
                predictedOf { witnesses = Asked, asks = [ "X1" ] } identity [ "B", "C" ] functions (carrying [ ( "B", [ 2 ] ), ( "C", [ 2 ] ) ] functions)
                    |> Expect.equal ( "done", [ "B#0", "C#0", "X1#0" ] )
        , test "a closure of a member: the old file of a part that joined shows nothing" <|
            \_ ->
                -- `b` and `c` both lose the closure. Their old files have it, but neither function is in the program with it any more.
                predictedOf { witnesses = Every, asks = [ "X1" ] } identity [ "B", "C" ] (carrying [ ( "B", [ 2 ] ), ( "C", [ 2 ] ) ] functions) functions
                    |> Expect.equal ( "done", [ "B#0", "C#0", "X1#0" ] )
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


{-| Says of the part of a module that it asked for something that the index cannot name.
-}
withLost : String -> Index -> Index
withLost home index =
    { index
        | rows =
            List.map
                (\f ->
                    IndexFile.encodeUnit
                        (unitOf
                            (if f.home == home then
                                1

                             else
                                0
                            )
                            functions
                            f
                        )
                )
                functions
    }


{-| As `predictedAfter`, with the index of the last build changed by a function.
-}
predictedWith : (Index -> Index) -> List String -> List Function -> ( String, List String )
predictedWith inIndex homes after =
    predictedOf { witnesses = NoFile, asks = [] } inIndex homes functions after


{-| The member of a lambda set that the tests of closures are about: its number in the build that wrote the rows, and its hash.
-}
member : { number : Int, hash : Int }
member =
    { number = 7, hash = 123456789012 }


{-| These functions with closures that carry the member, each with these numbers of parameters.
-}
carrying : List ( String, List Int ) -> List Function -> List Function
carrying which =
    List.map
        (\f ->
            { f
                | carries =
                    List.concatMap
                        (\( home, counts ) ->
                            if home == f.home then
                                counts

                            else
                                []
                        )
                        which
            }
        )


{-| The labels of the parts whose files the prediction asks for in its first step, when the parts of the modules `asks` ask for the member.
-}
wantedAfter : List String -> List String -> List Function -> List Function -> List String
wantedAfter asks homes before after =
    let
        state : Predict.State
        state =
            startOf asks identity homes before
    in
    Predict.wants (Predict.compare wholeOf (addedOf asks state.waiting before after) state)


wholeOf : Assemble.Whole
wholeOf =
    { types = [], layouts = [], erased = [], origins = Dict.empty, blocked = [], lambdaModules = Dict.empty, homeTypes = [], roots = [ Parts.nameOf "main" ] }


partsOf : List String -> List Function -> List Part
partsOf labels from =
    List.filter (\f -> List.member (f.home ++ "#0") labels) from |> List.map partOf


addedOf : List String -> List String -> List Function -> List Function -> Predict.Added
addedOf asks waiting before after =
    { piece = { index = indexWith asks after, segments = Dict.fromList (List.map (\f -> ( f.home ++ "#0", segmentOf f )) after), parts = partsOf waiting after }
    , old = partsOf waiting before
    }


startOf : List String -> (Index -> Index) -> List String -> List Function -> Predict.State
startOf asks inIndex homes before =
    let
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
                        before
                    )
            , globals = []
            }
    in
    Predict.start wholeOf [] { index = inIndex (indexWith asks before), program = programIn (inIndex (indexWith asks before)), changes = changes }


{-| Which files of the last build a step of the prediction gets beside those of the parts that it waits for: those that it asks for (`Predict.wants`),
none, or the file of every part.
-}
type Witnesses
    = Asked
    | NoFile
    | Every


{-| The parts that are predicted to change when the modules `homes` have changed between the program `before` and the program `after`. The parts of the
modules `asks` ask for the member.
-}
predictedOf : { witnesses : Witnesses, asks : List String } -> (Index -> Index) -> List String -> List Function -> List Function -> ( String, List String )
predictedOf { witnesses, asks } inIndex homes before after =
    let

        go : Predict.State -> ( String, List String )
        go state =
            if List.isEmpty state.waiting then
                ended "done" state

            else
                let
                    added : Predict.Added
                    added =
                        addedOf asks state.waiting before after

                    compared : Predict.Compared
                    compared =
                        Predict.compare wholeOf added state

                    files : List Part
                    files =
                        case witnesses of
                            Asked ->
                                partsOf (Predict.wants compared) before

                            NoFile ->
                                []

                            Every ->
                                List.map partOf before
                in
                case Predict.stepWith Config.default wholeOf added compared files state of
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
    go (startOf asks inIndex homes before)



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
    , carries : List Int
    }


functions : List Function
functions =
    let
        function : String -> String -> List String -> Bool -> Function
        function home name refs live =
            { home = home, name = name, refs = refs, live = live, loops = List.member name refs, inline = "", emit = "", carries = [] }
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


{-| The row of closures of a function whose closures carry the member, each with one of these numbers of parameters, and the tables that the row is
written with: the member is a row of them, by its hash.
-}
carriesRow : List Int -> ( Parts.Stored, Codec.Tables )
carriesRow counts =
    let
        row : Rows.ClosuresRow
        row =
            { instances = { homed = [], copies = [], adopted = [] }, closures = List.map (Tuple.pair member.number) counts, stamp = Nothing }

        ( item, tables ) =
            Codec.encodeWith (Rows.closuresE (Rows.context (Dict.singleton member.number member.hash) Registry.emptyRegistry) row) (Codec.emptyTables Engine.disabledMonoKeys)
    in
    ( { rows = item.rows, strings = item.strings, specs = item.specs, lambdas = [], vars = item.vars, blob = item.blob }, tables )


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
          , holds =
                if List.isEmpty f.carries then
                    []

                else
                    [ member.hash ]
          }
        ]
    }


programOf : List Function -> Program.Program
programOf all =
    programIn (indexOf all)


{-| The program of an index. One that cannot be opened gives a program without parts, with which no test here passes.
-}
programIn : Index -> Program.Program
programIn index =
    Program.fromIndex index |> Maybe.withDefault (Program.fromOpened [])


indexOf : List Function -> Index
indexOf =
    indexWith []


{-| The index of a program in which the parts of these modules ask for the member.
-}
indexWith : List String -> List Function -> Index
indexWith asks all =
    { state = ""
    , definitions = ""
    , buckets = List.filter .live all |> List.map (\f -> ( f.home, 1 ))
    , blocked = []
    , homeTypes = []
    , roots = List.map (.name >> Parts.nameOf) (List.take 1 all)
    , forms = { strings = [], rows = [], erased = [], nullable = [], tagged = [] }
    , types = []
    , layouts = []
    , origins = []
    , members = []
    , erased = []
    , parts = List.map (\f -> { label = f.home ++ "#0", file = "", unit = "", sections = [], specs = 1, asks = [], graph = "" }) all
    , rows =
        List.map
            (\f ->
                let
                    unit : IndexFile.Unit
                    unit =
                        unitOf 0 all f

                    unitAsks : IndexFile.Asks
                    unitAsks =
                        unit.asks
                in
                IndexFile.encodeUnit
                    (if List.member f.home asks then
                        { unit | asks = { unitAsks | members = [ member.hash ] } }

                     else
                        unit
                    )
            )
            all
    }


{-| What the index has of the part of a function: its rows, and what it asks for, which is every other function that it refers to, with `lost` asks that
the index cannot name.
-}
unitOf : Int -> List Function -> Function -> IndexFile.Unit
unitOf lost all f =
    let
        known : List String
        known =
            List.map .name all

        refs : List Name
        refs =
            List.filter (\ref -> ref /= f.name && List.member ref known) f.refs |> List.map Parts.nameOf
    in
    { label = f.home ++ "#0"
    , sections = []
    , reads = []
    , asks = { types = [], layouts = [], members = [], fits = [], early = refs, late = refs, lost = lost }
    , segment = segmentOf f
    }


partOf : Function -> Part
partOf f =
    let
        nothing : Name
        nothing =
            ( 0, 0 )

        ( closures, strings, rows ) =
            if List.isEmpty f.carries then
                ( Nothing, [], [] )

            else
                case carriesRow f.carries of
                    ( item, tables ) ->
                        ( Just item, List.reverse tables.strings, List.reverse tables.rows )
    in
    { label = f.home ++ "#0"
    , unit = ""
    , hoisted = 0
    , strings = strings
    , rows = rows
    , names = [ Parts.nameOf f.name ]
    , specs =
        [ { symbol = f.name
          , source = Nothing
          , inline = Nothing
          , optimize = Nothing
          , closures = closures
          , emit = Nothing
          , adds = Nothing
          , graph = Nothing
          , chain = Nothing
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
