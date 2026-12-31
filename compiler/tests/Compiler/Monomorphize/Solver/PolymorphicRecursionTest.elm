module Compiler.Monomorphize.Solver.PolymorphicRecursionTest exposing (suite)

{-| Tests for the rule by which the solver engine refuses polymorphic recursion
(`Compiler.Monomorphize.Solver.PolymorphicRecursion`), apart from the engine.

The specializations of a program are without end if and only if the graph of its type variables
has a cycle with a growing edge. The tests of `growingCycle` give it the uses of small graphs made by
hand. In these, `f0` is the first type variable of `f`, `f0 -> g0` is a plain edge and
`f0 => g0` a growing one. The tests of `uses` give two types, and look at the edges.

They establish:

  - A growing edge on a cycle is found: on a cycle of one, two and three definitions, on a cycle that comes back
    to the definition but to another variable first, and where a plain cycle shares its variables.
  - A growing edge that is on no cycle is not: in a chain of any length, on the way into a cycle or out
    of one, and where a definition comes back to itself but no variable does.
  - The cycle returned is the same for each order of the edges.
  - The edges of a use are plain for a variable alone, growing for one inside a type, and there is none
    for a type without variables. More fields for a record make no edge, and the record inside
    a field makes one that grows, unless what would come back is hidden by a field of the same name.

That the engine makes these edges for real programs is tested by the programs of `SourceIR.MonoFailsCases` and
`SourceIR.RejectionControlCases`, and by `test/elm/src/PolymorphicRecursion*` and `test/eco-divergence/src/PolymorphicRecursion*`.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.PolymorphicRecursion as PolymorphicRecursion exposing (Opened, Use, Var)
import Dict
import Expect
import Hash
import Test exposing (Test)


{-| All tests of the module.
-}
suite : Test
suite =
    Test.describe "Polymorphic recursion"
        [ Test.describe "a growing cycle is found" (List.map (\( name, edges, definitions ) -> Test.test name (\_ -> expectCycle definitions edges)) endless)
        , Test.describe "no growing cycle" (List.map (\( name, edges ) -> Test.test name (\_ -> Expect.equal Nothing (PolymorphicRecursion.growingCycle edges))) finite)
        , Test.test "the order of the edges does not matter" <|
            \_ ->
                List.map (\order -> PolymorphicRecursion.growingCycle (order twoCycles)) orders
                    |> List.filter (\found -> found /= PolymorphicRecursion.growingCycle twoCycles)
                    |> Expect.equal []
        , Test.test "the cycle with the least definition is named" <|
            \_ -> expectCycle [ "a", "m" ] twoCycles
        , Test.describe "edges of a use" (List.map (\( name, demanded, edges ) -> Test.test name (\_ -> expectEdges edges demanded)) useCases)
        , Test.describe "edges of a use of a record" (List.map (\( name, demanded, edges ) -> Test.test name (\_ -> expectRecordEdges edges demanded)) recordCases)
        ]



-- ====== GRAPHS ======


{-| A use that gives a variable the type of another one, so an edge that does not grow.
-}
plain : Var -> Var -> Use
plain from to =
    { to = to, tipe = PolymorphicRecursion.standIn from, rest = Nothing }


{-| A use that gives a variable a list of another one, so an edge that grows.
-}
grows : Var -> Var -> Use
grows from to =
    { to = to, tipe = Mono.mList (PolymorphicRecursion.standIn from), rest = Nothing }


endless : List ( String, List Use, List String )
endless =
    [ ( "f0 => f0", [ grows ( "f", 0 ) ( "f", 0 ) ], [ "f" ] )
    , ( "f0 => g0 -> f0", [ grows ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "f", 0 ) ], [ "f", "g" ] )
    , ( "f0 -> g0 => f0", [ plain ( "f", 0 ) ( "g", 0 ), grows ( "g", 0 ) ( "f", 0 ) ], [ "f", "g" ] )
    , ( "f0 -> g0 -> h0 => f0", [ plain ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "h", 0 ), grows ( "h", 0 ) ( "f", 0 ) ], [ "f", "g", "h" ] )
    , ( "a swap in which one of the two grows: f0 -> f1 => f0", [ plain ( "f", 0 ) ( "f", 1 ), grows ( "f", 1 ) ( "f", 0 ) ], [ "f" ] )
    , ( "a plain cycle and a growing one through f0"
      , [ plain ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "f", 0 ), grows ( "f", 0 ) ( "h", 0 ), plain ( "h", 0 ) ( "f", 0 ) ]
      , [ "f", "h" ]
      )
    , ( "a plain and a growing edge between the same variables"
      , [ plain ( "f", 0 ) ( "g", 0 ), grows ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "f", 0 ) ]
      , [ "f", "g" ]
      )
    , ( "a chain that leads to a cycle", [ grows ( "a", 0 ) ( "f", 0 ), plain ( "f", 0 ) ( "g", 0 ), grows ( "g", 0 ) ( "f", 0 ) ], [ "f", "g" ] )
    ]


finite : List ( String, List Use )
finite =
    [ ( "no edge", [] )
    , ( "f0 -> f0", [ plain ( "f", 0 ) ( "f", 0 ) ] )
    , ( "a swap: f0 -> f1 -> f0", [ plain ( "f", 0 ) ( "f", 1 ), plain ( "f", 1 ) ( "f", 0 ) ] )
    , ( "a chain of variables that all grow, in one definition", List.map (\i -> grows ( "f", i ) ( "f", i + 1 )) (List.range 0 20) )
    , ( "a chain through two definitions"
      , List.concatMap (\i -> [ grows ( "f", i ) ( "g", i + 1 ), plain ( "g", i ) ( "f", i ) ]) (List.range 0 5)
      )
    , ( "growth into a cycle", [ grows ( "a", 0 ) ( "f", 0 ), plain ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "f", 0 ) ] )
    , ( "growth out of a cycle", [ plain ( "f", 0 ) ( "g", 0 ), plain ( "g", 0 ) ( "f", 0 ), grows ( "g", 0 ) ( "size", 0 ) ] )
    , ( "growth from a variable that stays to one that does not come back"
      , [ plain ( "f", 0 ) ( "f", 0 ), grows ( "f", 0 ) ( "f", 1 ) ]
      )
    ]


{-| Two cycles, `m => a -> m` and `p => q -> p`, with an edge between them.
-}
twoCycles : List Use
twoCycles =
    [ grows ( "p", 0 ) ( "q", 0 ), plain ( "q", 0 ) ( "p", 0 ), plain ( "q", 0 ) ( "m", 0 ), grows ( "m", 0 ) ( "a", 1 ), plain ( "a", 1 ) ( "m", 0 ) ]


{-| Ways to put a list in another order.
-}
orders : List (List a -> List a)
orders =
    List.reverse :: List.map (\n list -> List.drop n list ++ List.take n list) [ 1, 2, 3, 4 ]


expectCycle : List String -> List Use -> Expect.Expectation
expectCycle definitions edges =
    Expect.equal (Just definitions) (Maybe.map .definitions (PolymorphicRecursion.growingCycle edges))



-- ====== EDGES ======


{-| Returns a type variable.
-}
variable : Int -> TypeIds.MVarId
variable i =
    Id.fromComparable i


{-| The definition `f`, of type `a -> List a`.
-}
f : Opened
f =
    PolymorphicRecursion.open (\_ -> False) Dict.empty "f" (Can.TLambda TypeIds.NoArrow (Can.TVar (variable 0)) (Can.TType ModuleName.list "List" [ Can.TVar (variable 0) ]))


{-| The definition `r`, of type `{ others | x : Int } -> Int`.
-}
r : Opened
r =
    PolymorphicRecursion.open (\_ -> False)
        Dict.empty
        "r"
        (Can.TLambda TypeIds.NoArrow (Can.TRecord (Dict.singleton "x" (Can.FieldType 0 int)) (Just (variable 0))) int)


int : Can.Type TypeIds.MVarId
int =
    Can.TType ModuleName.basics "Int" []


{-| Returns the type that stands for the variable of `f`.
-}
a : Mono.MonoType
a =
    parameterOf f


{-| Returns the type of the parameter of a definition.
-}
parameterOf : Opened -> Mono.MonoType
parameterOf opened =
    case opened.tipe of
        Mono.MFunction _ (t :: _) _ ->
            Hash.value t

        _ ->
            Mono.MUnit


{-| Types that `f` uses `f` at, by its parameter, and whether there is an edge and it grows.
-}
useCases : List ( String, Mono.MonoType, List Bool )
useCases =
    [ ( "at its own type", a, [ False ] )
    , ( "at Int", Mono.MInt, [] )
    , ( "at a list", Mono.mList a, [ True ] )
    , ( "at a tuple", Mono.mTuple (Mono.tupleOf a a Nothing), [ True ] )
    , ( "at a function", Mono.mFunction Mono.topSynth [ Mono.MInt ] a, [ True ] )
    , ( "at a record", Mono.mRecord (Dict.singleton "v" a), [ True ] )
    ]


expectEdges : List Bool -> Mono.MonoType -> Expect.Expectation
expectEdges expected demanded =
    PolymorphicRecursion.uses f (Mono.mFunction Mono.topSynth [ demanded ] (Mono.mList demanded))
        |> growingOf
        |> Expect.equal expected


{-| Returns whether the edges of the uses grow, each answer once.
-}
growingOf : List Use -> List Bool
growingOf list =
    unique (List.map .growing (PolymorphicRecursion.edgesOf list))


{-| Types that `r` uses `r` at, by the change to its record, and whether there is an edge and it grows. The variable of
`r` has an edge for each field that a use puts into it.
-}
recordCases : List ( String, Dict.Dict String Mono.MonoType -> Dict.Dict String Mono.MonoType, List Bool )
recordCases =
    [ ( "at its own type", identity, [] )
    , ( "with another field", Dict.insert "y" Mono.MInt, [] )
    , ( "with a field that has the record in it", \fields -> Dict.insert "y" (Mono.mList (Mono.mRecord fields)) fields, [ True ] )
    , ( "with a field that has the record in it, whose own field of that name is hidden"
      , \fields -> Dict.insert "y" (Mono.mList (Mono.mRecord (Dict.insert "y" Mono.MInt fields))) fields
      , []
      )
    ]


expectRecordEdges : List Bool -> (Dict.Dict String Mono.MonoType -> Dict.Dict String Mono.MonoType) -> Expect.Expectation
expectRecordEdges expected change =
    PolymorphicRecursion.uses r (Mono.mFunction Mono.topSynth [ Mono.mRecord (change (fieldsOf (parameterOf r))) ] Mono.MInt)
        |> growingOf
        |> Expect.equal expected


fieldsOf : Mono.MonoType -> Dict.Dict String Mono.MonoType
fieldsOf t =
    case t of
        Mono.MRecord fields ->
            Dict.map (\_ -> Hash.value) fields

        _ ->
            Dict.empty


unique : List Bool -> List Bool
unique =
    List.foldl
        (\b acc ->
            if List.member b acc then
                acc

            else
                b :: acc
        )
        []
