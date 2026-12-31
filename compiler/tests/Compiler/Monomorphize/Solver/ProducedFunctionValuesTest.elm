module Compiler.Monomorphize.Solver.ProducedFunctionValuesTest exposing (suite)

{-| Tests that a lambda set read inside a definition names the functions that are there, for
function values that a definition makes in less common ways: by a partial application of a lambda
or of a local function, and by a use of a local function inside a copy of another one.

A lambda set (`Mono.LSet`) says which functions a value can be, each by a number, its member. A set
that leaves out a function is a fault, since a call of a value with one member is made straight to
that function.

The programs are monomorphized by the solver engine with lambda sets on, and the graph is checked
before global optimization:

  - The key of a lambda in an instance (`Engine.qualifiedRawKey`) is another one for every pair of
    a lambda and an instance tag. The pair of which the keys were once equal is among those tried.
  - A local function that is passed on inside the second copy of another local function has, in the
    type of what it is passed to, the member of one of the closures in the graph. A
    function of a group of functions that call one another, where the group is in a copy itself, has
    the member of the closure that its own name is bound to there.
  - The type of a function whose result has the lambda set of its parameter does not leave out a
    partial application that its body returns.
  - The type of a partial application of a local function does not leave out that function, when it
    shares its lambda set with a partial application of another one.

The last three tests are about type variables, not lambda sets. A local function is used at a
`number` that nothing decides. No value in the graph has a type variable as its type that is not known
to be a number:

  - in a definition inside that function, which is translated on its own, and
  - where a pair of the function's parameters is taken apart and a part is given to another local
    function, which does not say what type it is, in that function itself and in a definition inside
    it.

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Parse.Module as Parse
import Dict
import Expect
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests, described in the module docstring.
-}
suite : Test
suite =
    Test.describe "function values that a definition makes"
        [ Test.test "two pairs of a lambda and an instance tag have two keys" <|
            \() ->
                let
                    ordinals : List Int
                    ordinals =
                        List.range 0 4

                    -- The tags of instances up to two deep, 0 for none.
                    tags : List Int
                    tags =
                        List.concatMap (\outer -> 0 :: Engine.mixTag 0 outer :: List.map (Engine.mixTag (Engine.mixTag 0 outer)) ordinals) ordinals
                            |> List.map (\tag -> ( tag, () ))
                            |> Dict.fromList
                            |> Dict.keys

                    keys : List Int
                    keys =
                        List.concatMap (\raw -> List.map (Engine.qualifiedRawKey raw) tags) (List.range 0 40)
                in
                Expect.equal (List.length keys) (Dict.size (Dict.fromList (List.map (\key -> ( key, () )) keys)))
        , Test.test "a local function passed on inside a copy of another one has the member of its closure" <|
            \() -> check localFunctionInCopy membersWithoutClosure
        , Test.test "a function of a group passed on inside a copy of another one has the member of its closure" <|
            \() -> check groupInCopy (List.concatMap passedAsAnother)
        , Test.test "a function's type names the partial application of a lambda that it returns" <|
            \() -> check partialApplicationOfLambda (List.filterMap resultLeftOut)
        , Test.test "a partial application of a local function is named by its own type" <|
            \() -> check twoPartialApplications (List.filterMap callLeftOut)
        , Test.test "the type of a value is known in a definition inside a function used at an undecided number" <|
            \() -> check undecidedNumber valuesOfUnknownType
        , Test.test "a part of a pair of parameters has its type known where it is an argument" <|
            \() -> check pairOfParameters valuesOfUnknownType
        , Test.test "a part of a pair of parameters has its type known in a definition inside the function" <|
            \() -> check pairOfParametersInside valuesOfUnknownType
        ]


{-| Monomorphizes the module of the given source text and expects `faults` to find nothing in the
expressions of its graph.
-}
check : String -> (List Mono.MonoExpr -> List String) -> Expect.Expectation
check text faults =
    let
        lss : Config.LssConfig
        lss =
            Config.defaultLss
    in
    case parse text |> Result.andThen (Pipeline.runSolverMonoWithLimits Config.defaultLimits { lss | enabled = True }) of
        Err problem ->
            Expect.fail problem

        Ok graph ->
            case expressions graph of
                [] ->
                    Expect.fail "the graph has no expression"

                exprs ->
                    Expect.equal [] (faults exprs)


{-| Parses a module's source text, dropping the imports that the mock interfaces lack.
-}
parse : String -> Result String Src.Module
parse text =
    case Parse.fromByteString Parse.Application text of
        Ok (Src.Module data) ->
            Ok (Src.Module { data | imports = List.filter isMockImport data.imports })

        Err _ ->
            Err "the program does not parse"


{-| Tells whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces


{-| Returns every expression of the graph.
-}
expressions : Mono.MonoGraph -> List Mono.MonoExpr
expressions (Mono.MonoGraph graph) =
    Array.toList graph.nodes
        |> List.concatMap
            (\node ->
                case node of
                    Just (Mono.MonoDefine expr _) ->
                        Traverse.foldExpr (::) [] expr

                    Just (Mono.MonoTailFunc _ expr _) ->
                        Traverse.foldExpr (::) [] expr

                    _ ->
                        []
            )


{-| Describes the members of passed functions that no closure in the graph has.
-}
membersWithoutClosure : List Mono.MonoExpr -> List String
membersWithoutClosure exprs =
    List.concatMap passedMembers exprs
        |> List.filter (\member -> not (List.member member (List.filterMap closureMember exprs)))
        |> List.map (\member -> "no closure has the member " ++ String.fromInt member)


{-| Describes the calls in the scope of a local function that pass it to a global function under
members that leave out its closure's.
-}
passedAsAnother : Mono.MonoExpr -> List String
passedAsAnother expr =
    case expr of
        Mono.MonoLet (Mono.MonoDef name (Mono.MonoClosure info _ _)) body _ ->
            let
                leftOut : Mono.MonoExpr -> List String
                leftOut inner =
                    case inner of
                        Mono.MonoCall _ (Mono.MonoVarGlobal _ _ (Mono.MFunction _ params _)) args _ _ ->
                            List.map2 Tuple.pair args params
                                |> List.filterMap
                                    (\( arg, param ) ->
                                        case ( arg, headSet (Hash.value param), info.lssMember ) of
                                            ( Mono.MonoVarLocal passed _, Just members, Just member ) ->
                                                if passed == name && not (List.member member members) then
                                                    Just (name ++ " is passed under the member of another function")

                                                else
                                                    Nothing

                                            _ ->
                                                Nothing
                                    )

                        _ ->
                            []
            in
            Traverse.foldExpr (\inner acc -> leftOut inner ++ acc) [] body

        _ ->
            []


{-| Describes the expressions whose type is not known.
-}
valuesOfUnknownType : List Mono.MonoExpr -> List String
valuesOfUnknownType exprs =
    List.filterMap
        (\expr ->
            if ofUnknownType (Mono.typeOf expr) then
                Just "a value has an unknown type"

            else
                Nothing
        )
        exprs


{-| Tells whether a type, or a part of a tuple, is a type variable that is not known to be a number.
-}
ofUnknownType : Mono.MonoType -> Bool
ofUnknownType monoType =
    case monoType of
        Mono.MVar _ Mono.CEcoValue ->
            True

        Mono.MTuple shape ->
            List.any (Hash.value >> ofUnknownType) (Mono.tupleToList shape)

        _ ->
            False


{-| Returns a closure's member.
-}
closureMember : Mono.MonoExpr -> Maybe Int
closureMember expr =
    case expr of
        Mono.MonoClosure info _ _ ->
            info.lssMember

        _ ->
            Nothing


{-| Returns the members of the functions that a call of a global function is given.
-}
passedMembers : Mono.MonoExpr -> List Int
passedMembers expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ _ (Mono.MFunction _ params _)) _ _ _ ->
            List.concatMap (Hash.value >> headSet >> Maybe.withDefault []) params

        _ ->
            []


{-| Returns the lambda set of a function type, if it is a complete one.
-}
headSet : Mono.MonoType -> Maybe (List Int)
headSet monoType =
    case monoType of
        Mono.MFunction (Mono.LSet members) _ _ ->
            Just members

        _ ->
            Nothing


{-| Returns what is left of a function type after `count` arguments.
-}
after : Int -> Mono.MonoType -> Mono.MonoType
after count monoType =
    case monoType of
        Mono.MFunction anno params result ->
            if count <= 0 then
                monoType

            else if count >= List.length params then
                after (count - List.length params) (Hash.value result)

            else
                Mono.mFunction anno (List.map Hash.value (List.drop count params)) (Hash.value result)

        _ ->
            monoType


{-| Tells whether the type `claimed` names every function that the type `actual` does. A type with
no complete set makes no claim.
-}
names : Mono.MonoType -> Mono.MonoType -> Bool
names claimed actual =
    case headSet claimed of
        Nothing ->
            True

        Just members ->
            case headSet actual of
                Just others ->
                    List.all (\member -> List.member member members) others

                Nothing ->
                    False


{-| Describes a function whose type does not name every function that its body returns.
-}
resultLeftOut : Mono.MonoExpr -> Maybe String
resultLeftOut expr =
    case expr of
        Mono.MonoClosure info body monoType ->
            if names (after (List.length info.params) monoType) (Mono.typeOf body) then
                Nothing

            else
                Just "a function returns one that its type does not name"

        _ ->
            Nothing


{-| Describes a call of a local function whose type leaves out what the function's own type says it
returns.
-}
callLeftOut : Mono.MonoExpr -> Maybe String
callLeftOut expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarLocal name funcType) args callType _ ->
            if names callType (after (List.length args) funcType) then
                Nothing

            else
                Just ("the type of a call of " ++ name ++ " does not name what it returns")

        _ ->
            Nothing



-- ====== PROGRAMS ======


{-| `g` is passed to `apply` in `h`, which is used at two types.
-}
localFunctionInCopy : String
localFunctionInCopy =
    """module Test exposing (..)


apply : (a -> b) -> a -> b
apply f x =
    f x


testValue : Int
testValue =
    let
        g x =
            x

        h y =
            let
                unused =
                    apply g 1
            in
            y
    in
    apply (\\_ -> h 2) (h (g "s"))
"""


{-| `ev` and `od` call one another, in `outer`, which is used at two types. `ev` is passed to `apply` in `h`, which is
used at two types too.
-}
groupInCopy : String
groupInCopy =
    """module Test exposing (..)


apply : (a -> b) -> a -> b
apply f x =
    f x


testValue : ( Int, Int )
testValue =
    let
        outer z =
            let
                ev n x =
                    if n <= 0 then
                        x

                    else
                        od (n - 1) x

                od n x =
                    if n <= 0 then
                        x

                    else
                        ev (n - 1) x

                h y =
                    let
                        unused =
                            apply (apply ev 1) 1
                    in
                    y
            in
            ( apply (\\_ -> h 2) (h (ev 1 "s")), z )
    in
    case ( outer 1, outer "s" ) of
        ( ( a, b ), ( c, _ ) ) ->
            ( a + b, c )
"""


{-| The parameter and the result of `h` have one lambda set, because `testValue` gives the result to `h`
again.
-}
partialApplicationOfLambda : String
partialApplicationOfLambda =
    """module Test exposing (..)


difference : (Int -> Int) -> Int -> Int
difference fn x =
    fn 1 - fn x


h : (Int -> Int) -> Int -> Int
h g =
    (\\p q -> p) 2


testValue : Int
testValue =
    difference (h (h (\\k -> k))) 2
"""


{-| The partial applications of `three` and of `g` have one lambda set, that of the parameter of
`ap2`.
-}
twoPartialApplications : String
twoPartialApplications =
    """module Test exposing (..)


three : Int -> Int -> Int -> Int
three a b c =
    a * b - c


ap2 : (Int -> Int -> Int) -> Int -> Int
ap2 k y =
    k y 3 - k 2 y


apply : (a -> b) -> a -> b
apply f x =
    f x


testValue : Int
testValue =
    let
        g =
            \\_ _ _ -> 1
    in
    ap2 (three 2) (apply (\\_ -> ap2 (g 3) 2) 1)
"""


{-| `n` is a `number` that nothing decides, and `h` is translated on its own.
-}
undecidedNumber : String
undecidedNumber =
    """module Test exposing (..)


testValue : Int
testValue =
    let
        f n g =
            let
                h u =
                    case ( n, 2.5 ) of
                        ( p, q ) ->
                            u
            in
            h g
    in
    f 2 3
"""


{-| `q` is `o`, and only the call of `f` says that it is a number.
-}
pairOfParameters : String
pairOfParameters =
    """module Test exposing (..)


testValue : Int
testValue =
    let
        f x o =
            let
                ( p, q ) =
                    ( x, o )

                g w =
                    2
            in
            g q + x
    in
    f 3 1
"""


{-| As `pairOfParameters`, with the pair in a function that is translated on its own.
-}
pairOfParametersInside : String
pairOfParametersInside =
    """module Test exposing (..)


testValue : Int
testValue =
    let
        f x o =
            let
                h u =
                    let
                        ( p, q ) =
                            ( x, o )

                        g w =
                            2
                    in
                    g q + x
            in
            h "s"
    in
    f 3 1
"""
