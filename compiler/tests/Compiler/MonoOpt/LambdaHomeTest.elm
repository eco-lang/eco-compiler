module Compiler.MonoOpt.LambdaHomeTest exposing (suite)

{-| Tests which of a lambda's copies `Compiler.MonoOpt.AbiCloning` names in a stamp when
the lambda has a _home_ (`Compiler.MonoOpt.LambdaHome`), the specialization whose own
source holds it. If the choice followed the other copies, which the inliner makes, a new
caller in one module could change the code of another.

The fixture has three specializations. `home`, 0, holds a closure of the member `m`.
`copy`, 1, holds a copy of it, and its symbol comes before the home's. `caller`, 2, is
`main` and calls a local `f` whose type carries the singleton set of `m`. No body refers
to another specialization.

The tests establish:

  - `recordFrom` notes the specializations that hold the closure in the first graph,
    not those of the second, and `soleHomes` gives the home only if there is one and
    its type passes no functions.
  - The call is stamped with the home's closure, also when the copy has another body.
    Without a known home it is stamped with the copy's, whose symbol is the least, and
    when the bodies differ, with none.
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
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.Monomorphize.Prune as Prune
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test)


suite : Test
suite =
    Test.describe "The home of a lambda"
        [ Test.test "is where the closure was before inlining" <|
            \() ->
                LambdaHome.recordFrom (graph plain [ source ]) (graph plain [ source, source ])
                    |> homesOf
                    |> Expect.equal ( Dict.singleton m [ 0 ], Dict.singleton m 0 )
        , Test.test "is not known where two specializations hold it" <|
            \() ->
                LambdaHome.recordFrom (graph plain [ source, source ]) (graph plain [ source, source ])
                    |> homesOf
                    |> Expect.equal ( Dict.singleton m [ 1, 0 ], Dict.empty )
        , Test.test "is not known where the specialization is given a function" <|
            \() ->
                LambdaHome.recordFrom (graph takesFunction [ source ]) (graph takesFunction [ source ])
                    |> homesOf
                    |> Expect.equal ( Dict.singleton m [ 0 ], Dict.empty )
        , Test.test "is what a stamp names" <|
            \() -> stampWith (Dict.singleton m [ 0 ]) source |> Expect.equal (Just 10)
        , Test.test "is what a stamp names when a copy has another body" <|
            \() -> stampWith (Dict.singleton m [ 0 ]) { source | returns = "a" } |> Expect.equal (Just 10)
        , Test.test "without it the least symbol decides" <|
            \() -> stampWith Dict.empty source |> Expect.equal (Just 11)
        , Test.test "without it a copy with another body prevents the stamp" <|
            \() -> stampWith Dict.empty { source | returns = "a" } |> Expect.equal Nothing
        , Test.test "is not named when a copy captures in another order" <|
            \() ->
                stampWith (Dict.singleton m [ 0 ]) { source | captures = [ ( "b", Mono.MInt ), ( "a", Mono.MInt ) ] }
                    |> Expect.equal Nothing
        , Test.test "is not named when a copy captures another type" <|
            \() ->
                stampWith (Dict.singleton m [ 0 ]) { source | captures = [ ( "a", Mono.MInt ), ( "b", Mono.MString ) ] }
                    |> Expect.equal Nothing
        , Test.test "is named when a capture of a copy has a name of the inliner" <|
            \() ->
                stampWith (Dict.singleton m [ 0 ]) { source | captures = [ ( "mono_inline_7", Mono.MInt ), ( "b", Mono.MInt ) ] }
                    |> Expect.equal (Just 10)
        , Test.test "is kept by the prune when only a call through a value needs it" <|
            \() ->
                let
                    before =
                        graph plain [ source, source ] |> withHomes (Dict.singleton m [ 0 ])
                in
                ( AbiCloning.calledHomes before 2, kept (Prune.pruneAfterInline (AbiCloning.calledHomes before) before) )
                    |> Expect.equal ( [ 0 ], [ 0, 2 ] )
        ]



-- ====== FIXTURE ======


m : Int
m =
    77001


moduleName : ModuleName.Canonical
moduleName =
    ModuleName.Canonical ( "author", "proj" ) "M"


intFn : Mono.MonoType
intFn =
    Mono.mFunction (Mono.LSet [ m ]) [ Mono.MInt ] Mono.MInt


{-| The type of a home that passes no functions.
-}
plain : Mono.MonoType
plain =
    Mono.mList Mono.MInt


takesFunction : Mono.MonoType
takesFunction =
    Mono.mFunction (Mono.LSet [ 5 ]) [ intFn ] Mono.MInt


{-| How the closure is written: its captures, and the variable it returns.
-}
type alias Shape =
    { captures : List ( Name, Mono.MonoType ), returns : Name }


source : Shape
source =
    { captures = [ ( "a", Mono.MInt ), ( "b", Mono.MInt ) ], returns = "x" }


{-| A graph where the specializations 0 and 1 hold a closure of each of the shapes, as
far as there are any. Specialization 0 has type `homeType` in the registry.
-}
graph : Mono.MonoType -> List Shape -> Mono.MonoGraph
graph homeType shapes =
    let
        closure uid shape =
            Mono.MonoClosure
                { lambdaId = Mono.AnonymousLambda moduleName uid
                , srcLambda = Nothing
                , lssMember = Just m
                , captures = List.map (\( name, tipe ) -> ( name, Mono.MonoVarLocal name tipe, False )) shape.captures
                , params = [ ( "x", Mono.MInt ) ]
                , closureKind = Nothing
                , captureAbi = Nothing
                }
                (Mono.MonoVarLocal shape.returns Mono.MInt)
                intFn

        holder index =
            Mono.MonoDefine
                (Mono.MonoList A.zero (List.map (closure (10 + index)) (List.take 1 (List.drop index shapes))) plain)
                plain

        caller =
            Mono.MonoDefine
                (Mono.MonoCall A.zero
                    (Mono.MonoVarLocal "f" intFn)
                    [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
                    Mono.MInt
                    Mono.defaultCallInfo
                )
                Mono.MInt
    in
    Mono.MonoGraph
        { nodes = Array.fromList [ Just (holder 0), Just (holder 1), Just caller ]
        , main = Mono.StaticMain 2
        , registry =
            { nextId = 3
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping =
                Array.fromList
                    [ Just ( Mono.Global moduleName "home", homeType )
                    , Just ( Mono.Global moduleName "copy", plain )
                    , Just ( Mono.Global moduleName "caller", Mono.MInt )
                    ]
            , countByGlobal = Kv.empty
            , symbols = Array.fromList [ "M_home_$_1", "M_copy_$_2", "M_caller_$_3" ]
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
        , repr = Mono.emptyReprInfo
        }


withHomes : Dict Int (List Mono.SpecId) -> Mono.MonoGraph -> Mono.MonoGraph
withHomes homes (Mono.MonoGraph g) =
    Mono.MonoGraph { g | memberHomes = homes }


homesOf : Mono.MonoGraph -> ( Dict Int (List Mono.SpecId), Dict Int Mono.SpecId )
homesOf ((Mono.MonoGraph g) as whole) =
    ( g.memberHomes, LambdaHome.soleHomes whole )


kept : Mono.MonoGraph -> List Mono.SpecId
kept (Mono.MonoGraph g) =
    Array.toIndexedList g.nodes |> List.filterMap (\( i, node ) -> Maybe.map (always i) node)


{-| Returns the number of the lambda that the call is stamped with: 10 is the home's
closure and 11 the copy, which has the given shape.
-}
stampWith : Dict Int (List Mono.SpecId) -> Shape -> Maybe Int
stampWith homes copy =
    case AbiCloning.abiCloningPass False False False (withHomes homes (graph plain [ source, copy ])) of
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
