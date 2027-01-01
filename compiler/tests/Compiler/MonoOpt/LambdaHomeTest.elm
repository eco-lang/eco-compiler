module Compiler.MonoOpt.LambdaHomeTest exposing (suite)

{-| Tests which specialization `Compiler.MonoOpt.LambdaHomeRun` gives a lambda as its
_home_, and that `Compiler.MonoOpt.AbiCloning` names the home's copy of the lambda in a
stamp. If a home, or the stamp, followed what else is in the program, a new caller in one
module could change the code of another.

The fixtures have three specializations. `home`, 0, and `other`, 1, are functions of a
parameter `g` and of a parameter `xs`, and hold closures of the member `m`, which take an
`Int`. `caller`, 2, is `main` and calls a local `f` whose type carries the singleton set of
`m`. No body refers to another specialization. What the monomorphizer would say of the
lambda and of the types is written by hand in `lambdaFacts`; the types in the registry are
not looked at.

The tests of `settle` establish that the home is

  - the holder, when a user can choose no lambda set in its type; when the key has the
    captured `g`, which is the only part with a function in it; and when the type variables
    of the other parts are all in the declared type of `g`;
  - a new specialization `home_std`, when the key does not have `g`, when `xs` has a type
    variable or a declared arrow that `g` does not have, and when the type is `Unfixed`. It
    has a symbol made from the member's hash, takes the captured values, and has a lambda
    number that nothing else has. Without captured values it is the closure itself. It
    belongs to the module that the facts have for the lambda, if they have one;
  - none, when the member is the root of a definition; when a captured function is not in
    the key; when the key has only the family of a captured lambda that captures functions
    too; when one specialization has two closures of the member, whatever the facts say, also
    if another has one; when a parameter or the result of the lambda is a function, also one without a
    lambda set, in any of its holders; and when a lambda that seems proven is in two
    specializations. A function that only the representation passes show does no harm.

`check` reports a proven lambda in two specializations, and one that gets a new
specialization though its bodies differ.

The tests of the stamp and the prune establish:

  - The call is stamped with the home's closure, also when the copy has another body.
    Without a home it is not stamped.
  - The call is not stamped when the copy captures in another order or values of
    another type, but it is when the inliner has renamed a capture.
  - `calledHomes` gives the home for `caller`, so that `pruneAfterInline` keeps it, and
    drops the copy.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.Prune as Prune
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Set
import Test exposing (Test)


suite : Test
suite =
    Test.describe "The home of a lambda"
        [ Test.describe "is the specialization that holds it"
            [ homeIs holder "when its type has no set to choose" plain source
            , homeIs holder "when it is given a function that the key has" (facts [ "g" ] [ function [ 1 ], result ]) source
            , homeIs holder "when the captured function gives the types of the rest" (facts [ "g" ] [ function [ 1, 2 ], listOf 1, listOf 2 ]) source
            ]
        , Test.describe "is a new specialization"
            [ homeIs standard "when it is given a function that the key does not have" (facts [] [ function [ 1 ], result ]) source
            , homeIs standard "when another parameter has a type variable of its own" (facts [ "g" ] [ function [ 1 ], listOf 2, result ]) source
            , homeIs standard "when another parameter is declared with a function" (facts [ "g" ] [ function [ 1 ], function [ 1 ], result ]) source
            , homeIs standard "when the type is not fixed" (unfixed []) source
            , Test.test "with a name from the key, for the captured values" <|
                \() ->
                    added (unfixed []) source
                        |> Expect.equal (Just { symbol = "M_home_std_$_4111222333444", params = [ "a", "b" ], lambdas = [ 101, 100 ] })
            , Test.test "that is the closure itself when nothing is captured" <|
                \() ->
                    added (unfixed []) { source | captures = [] }
                        |> Expect.equal (Just { symbol = "M_home_std_$_4111222333444", params = [ "x" ], lambdas = [ 100 ] })
            , Test.test "also when the representation passes show a function in the lambda's type" <|
                \() ->
                    Tuple.second (LambdaHomeRun.settle Nothing (marksOf (graph (unfixed []) [ source ]) (graph (unfixed []) [ { source | param = fnOf Mono.topWiden } ])))
                        |> Expect.equal (Dict.singleton m 3)
            , Test.test "that belongs to the module that the key says" <|
                \() ->
                    let
                        withUnit =
                            unfixed []

                        unitsOf lambdaFacts =
                            case settle (graph lambdaFacts [ source ]) of
                                ( Mono.MonoGraph g, _ ) ->
                                    g.registry.unitModules

                        caller =
                            ModuleName.Canonical ( "author", "project" ) "Caller"
                    in
                    ( unitsOf { withUnit | unitModules = Dict.singleton m caller }, unitsOf withUnit )
                        |> Expect.equal ( Dict.singleton 3 caller, Dict.empty )
            , Test.test "that is the same for every holder" <|
                \() ->
                    Tuple.second (settle (graph (unfixed []) [ source, source ]))
                        |> Expect.equal (Dict.singleton m 3)
            ]
        , Test.describe "is missing"
            [ homeIs none "when it is the root of a definition" { signatures = Dict.empty, homeTypes = Dict.singleton 0 Mono.Unfixed, complete = Set.empty, unitModules = Dict.empty } source
            , homeIs none "when a captured function is not in the key" (unfixed []) capturing
            , homeIs standard "but not when it is" (unfixed [ "h" ]) capturing
            , homeIs none
                "when the key has only the family of a captured lambda that captures a function"
                { signatures = Dict.fromList [ ( m, [ "h" ] ), ( 5, [ "k" ] ) ], homeTypes = Dict.singleton 0 Mono.Unfixed, complete = Set.empty, unitModules = Dict.empty }
                capturing
            , homeIs none "when a parameter of the lambda is a function" (unfixed []) { source | param = fnOf (Mono.LSet [ 5 ]) }
            , homeIs none "when a parameter of the lambda is a function without a set" (unfixed []) { source | param = fnOf Mono.topWiden }
            , homeIs none "when the result of the lambda is a function" (unfixed []) { source | returnType = fnOf (Mono.LSet [ 5 ]) }
            , Test.test "when only one of two holders has a lambda with no function in its type" <|
                \() ->
                    Tuple.second (settle (graph (unfixed []) [ source, { source | param = fnOf Mono.topWiden } ]))
                        |> Expect.equal Dict.empty
            , Test.test "when two specializations hold what seems proven" <|
                \() ->
                    Tuple.second (settle (graph plain [ source, source ]))
                        |> Expect.equal Dict.empty
            , Test.test "when one specialization has two closures of it" <|
                \() ->
                    List.map (\lambdaFacts -> Tuple.second (settle (bothInHome lambdaFacts source source))) [ plain, unfixed [] ]
                        |> Expect.equal [ Dict.empty, Dict.empty ]
            , Test.test "when one specialization has two closures of it and another has one" <|
                \() ->
                    let
                        (Mono.MonoGraph g) =
                            bothInHome (unfixed []) source source

                        (Mono.MonoGraph two) =
                            graph (unfixed []) [ source, source ]

                        withOther =
                            Mono.MonoGraph { g | nodes = Array.set 1 (Array.get 1 two.nodes |> Maybe.andThen identity) g.nodes }
                    in
                    Tuple.second (settle withOther)
                        |> Expect.equal Dict.empty
            ]
        , Test.describe "is checked"
            [ Test.test "to be the only one when it is proven" <|
                \() ->
                    ( List.length (LambdaHomeRun.check (graph plain [ source, source ])), LambdaHomeRun.check (graph plain [ source ]) )
                        |> Expect.equal ( 1, [] )
            , Test.test "to have one code when it is a new specialization" <|
                \() ->
                    ( List.length (LambdaHomeRun.check (graph (unfixed []) [ source, { source | returns = "a" } ]))
                    , LambdaHomeRun.check (graph (unfixed []) [ source, source ])
                    )
                        |> Expect.equal ( 1, [] )
            , Test.test "but not when it has no home, as with two closures in one specialization" <|
                \() ->
                    LambdaHomeRun.check (bothInHome (unfixed []) source { source | returns = "a" })
                        |> Expect.equal []
            ]
        , Test.describe "in a stamp"
            [ Test.test "is what the stamp names" <|
                \() -> stampWith atHolder source |> Expect.equal (Just 10)
            , Test.test "is what the stamp names when a copy has another body" <|
                \() -> stampWith atHolder { source | returns = "a" } |> Expect.equal (Just 10)
            , Test.test "without it no call is stamped" <|
                \() -> stampWith Dict.empty source |> Expect.equal Nothing
            , Test.test "is not named when a copy captures in another order" <|
                \() ->
                    stampWith atHolder { source | captures = [ ( "b", Mono.MInt ), ( "a", Mono.MInt ) ] }
                        |> Expect.equal Nothing
            , Test.test "is not named when a copy captures another type" <|
                \() ->
                    stampWith atHolder { source | captures = [ ( "a", Mono.MInt ), ( "b", Mono.MString ) ] }
                        |> Expect.equal Nothing
            , Test.test "is named when a capture of a copy has a name of the inliner" <|
                \() ->
                    stampWith atHolder { source | captures = [ ( "mono_inline$7", Mono.MInt ), ( "b", Mono.MInt ) ] }
                        |> Expect.equal (Just 10)
            , Test.test "is kept by the prune when only a call through a value needs it" <|
                \() ->
                    let
                        before =
                            graph plain [ source, source ] |> withHomes atHolder
                    in
                    ( AbiCloningRun.calledHomes before 2, kept (Prune.pruneAfterInline (AbiCloningRun.calledHomes before) before) )
                        |> Expect.equal ( [ 0 ], [ 0, 2 ] )
            ]
        ]


{-| Finds the homes in a graph that the representation passes leave as it is.
-}
settle : Mono.MonoGraph -> ( Mono.MonoGraph, Dict Int Mono.SpecId )
settle =
    LambdaFacts.markComplete >> LambdaHomeRun.settle Nothing


{-| Tests which home `settle` gives the lambda when only `home` holds it.
-}
homeIs : Maybe Mono.SpecId -> String -> Mono.LambdaFacts -> Shape -> Test
homeIs expected name lambdaFacts shape =
    Test.test name <|
        \() ->
            Tuple.second (settle (graph lambdaFacts [ shape ]))
                |> Dict.get m
                |> Expect.equal expected



-- ====== HOMES ======


holder : Maybe Mono.SpecId
holder =
    Just 0


{-| The first SpecId after those of the fixture.
-}
standard : Maybe Mono.SpecId
standard =
    Just 3


none : Maybe Mono.SpecId
none =
    Nothing


atHolder : Dict Int Mono.SpecId
atHolder =
    Dict.singleton m 0



-- ====== FACTS ======


{-| No specialization has a type in which a set can be chosen.
-}
plain : Mono.LambdaFacts
plain =
    { signatures = Dict.singleton m [], homeTypes = Dict.empty, complete = Set.empty, unitModules = Dict.empty }


{-| The key of the lambda has the sets of the captured values `names`, and the type of `home` has the
given parts.
-}
facts : List Name -> List Mono.TypePart -> Mono.LambdaFacts
facts names parts =
    { signatures = Dict.singleton m names, homeTypes = Dict.singleton 0 (Mono.Parts parts), complete = Set.empty, unitModules = Dict.empty }


unfixed : List Name -> Mono.LambdaFacts
unfixed names =
    { signatures = Dict.singleton m names, homeTypes = Dict.fromList [ ( 0, Mono.Unfixed ), ( 1, Mono.Unfixed ) ], complete = Set.empty, unitModules = Dict.empty }


{-| A part that is declared as a function with the given type variables.
-}
function : List Int -> Mono.TypePart
function vars =
    { arrow = True, declaredArrow = True, vars = Set.fromList vars }


{-| A part that is declared as a list of a type variable, which stands for a function.
-}
listOf : Int -> Mono.TypePart
listOf var =
    { arrow = True, declaredArrow = False, vars = Set.singleton var }


{-| A part without a function.
-}
result : Mono.TypePart
result =
    { arrow = False, declaredArrow = False, vars = Set.empty }



-- ====== FIXTURE ======


m : Int
m =
    77001


moduleName : ModuleName.Canonical
moduleName =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| The type `Int -> Int` with the given set.
-}
fnOf : Mono.LambdaSetAnno -> Mono.MonoType
fnOf anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


ints : Mono.MonoType
ints =
    Mono.mList Mono.MInt


{-| How the closure is written: its captures, the type of its parameter `x`, and the variable it
returns, with its type.
-}
type alias Shape =
    { captures : List ( Name, Mono.MonoType )
    , param : Mono.MonoType
    , returns : Name
    , returnType : Mono.MonoType
    }


source : Shape
source =
    { captures = [ ( "a", Mono.MInt ), ( "b", Mono.MInt ) ], param = Mono.MInt, returns = "x", returnType = Mono.MInt }


{-| A closure that captures a function, of which the member 5 is known.
-}
capturing : Shape
capturing =
    { source | captures = [ ( "h", fnOf (Mono.LSet [ 5 ]) ) ] }


{-| A graph where the specializations 0 and 1 hold a closure of each of the shapes, as
far as there are any.
-}
graph : Mono.LambdaFacts -> List Shape -> Mono.MonoGraph
graph lambdaFacts shapes =
    let
        closure uid shape =
            Mono.MonoClosure
                { lambdaId = Mono.AnonymousLambda moduleName uid
                , srcLambda = Nothing
                , lssMember = Just m
                , captures = List.map (\( name, tipe ) -> ( name, Mono.MonoVarLocal name tipe, False )) shape.captures
                , params = [ ( "x", shape.param ) ]
                , closureKind = Nothing
                , captureAbi = Nothing
                }
                (Mono.MonoVarLocal shape.returns shape.returnType)
                (Mono.mFunction (Mono.LSet [ m ]) [ shape.param ] shape.returnType)

        holderOf index =
            Mono.MonoTailFunc [ ( "g", fnOf Mono.topWiden ), ( "xs", ints ) ]
                (Mono.MonoList A.zero (List.map (closure (10 + index)) (List.take 1 (List.drop index shapes))) ints)
                ints

        caller =
            Mono.MonoDefine
                (Mono.MonoCall A.zero
                    (Mono.MonoVarLocal "f" (fnOf (Mono.LSet [ m ])))
                    [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
                    Mono.MInt
                    Mono.defaultCallInfo
                )
                Mono.MInt
    in
    Mono.MonoGraph
        { nodes = Array.fromList [ Just (holderOf 0), Just (holderOf 1), Just caller ]
        , main = Mono.StaticMain 2
        , registry =
            { nextId = 3
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping =
                Array.fromList
                    [ Just ( Mono.Global moduleName "home", ints )
                    , Just ( Mono.Global moduleName "other", ints )
                    , Just ( Mono.Global moduleName "caller", Mono.MInt )
                    ]
            , countByGlobal = Kv.empty
            , lambdaPlaces = Dict.empty
            , unfiled = Array.empty
            , unitModules = Dict.empty
            , symbols = Array.fromList [ "M_home_$_1", "M_other_$_2", "M_caller_$_3" ]
            }
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 100
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.singleton m 4111222333444
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , loaded = Loaded.everything
        , lambdaFacts = lambdaFacts
        , repr = Mono.emptyReprInfo
        }


{-| The graph where `home` holds a closure of each of the two shapes, and `other` none.
-}
bothInHome : Mono.LambdaFacts -> Shape -> Shape -> Mono.MonoGraph
bothInHome lambdaFacts first second =
    let
        (Mono.MonoGraph g) =
            graph lambdaFacts [ first, second ]

        closures =
            List.concatMap
                (\node ->
                    case node of
                        Just (Mono.MonoTailFunc _ (Mono.MonoList _ items _) _) ->
                            items

                        _ ->
                            []
                )
                (Array.toList g.nodes)

        home =
            Mono.MonoTailFunc [ ( "g", fnOf Mono.topWiden ), ( "xs", ints ) ] (Mono.MonoList A.zero closures ints) ints
    in
    Mono.MonoGraph { g | nodes = Array.set 1 Nothing (Array.set 0 (Just home) g.nodes) }


withHomes : Dict Int Mono.SpecId -> Mono.MonoGraph -> Mono.MonoGraph
withHomes homes (Mono.MonoGraph g) =
    Mono.MonoGraph { g | memberHomes = homes }


{-| Returns the second graph with what `markComplete` says of the first.
-}
marksOf : Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
marksOf before (Mono.MonoGraph after) =
    case LambdaFacts.markComplete before of
        Mono.MonoGraph marked ->
            Mono.MonoGraph { after | lambdaFacts = marked.lambdaFacts }


kept : Mono.MonoGraph -> List Mono.SpecId
kept (Mono.MonoGraph g) =
    Array.toIndexedList g.nodes |> List.filterMap (\( i, node ) -> Maybe.map (always i) node)


{-| Returns the specialization that `settle` adds: its symbol, the parameters of its function, and the
numbers of its lambdas, the outer one first.
-}
added : Mono.LambdaFacts -> Shape -> Maybe { symbol : String, params : List Name, lambdas : List Int }
added lambdaFacts shape =
    case settle (graph lambdaFacts [ shape ]) of
        ( Mono.MonoGraph g, _ ) ->
            case ( Array.get 3 g.nodes, Array.get 3 g.registry.symbols ) of
                ( Just (Just (Mono.MonoDefine ((Mono.MonoClosure info _ _) as expr) _)), Just symbol ) ->
                    Just
                        { symbol = symbol
                        , params = List.map Tuple.first info.params
                        , lambdas = Traverse.foldExprAccFirst addLambda [] expr
                        }

                _ ->
                    Nothing


addLambda : List Int -> Mono.MonoExpr -> List Int
addLambda acc expr =
    case expr of
        Mono.MonoClosure info _ _ ->
            case info.lambdaId of
                Mono.AnonymousLambda _ uid ->
                    uid :: acc

        _ ->
            acc


{-| Returns the number of the lambda that the call is stamped with: 10 is the home's
closure and 11 the copy, which has the given shape.
-}
stampWith : Dict Int Mono.SpecId -> Shape -> Maybe Int
stampWith homes copy =
    case AbiCloningRun.abiCloningPass Nothing { reverseWalk = False, census = False, report = False, stableKinds = False } (withHomes homes (graph plain [ source, copy ])) of
        ( Mono.MonoGraph g, _ ) ->
            case Array.get 2 g.nodes of
                Just (Just (Mono.MonoDefine (Mono.MonoCall _ _ _ _ info) _)) ->
                    case info.fastEvaluator of
                        Just (Mono.AnonymousLambda _ uid) ->
                            Just uid

                        Nothing ->
                            Nothing

                _ ->
                    Nothing
