module Compiler.PreMono.EntryPrepTest exposing (suite)

{-| Tests of how `Compiler.PreMono.EntryPrep.assignIn` classifies the flags of an
entry point.

`assignIn` reads the type of `main` before ids are assigned, when a type that
occurs in many places is marked as shared (`Compiler.IR.Typed.SharedType`). A
reader that took the mark for the type would see no `Program`, and the program
would be built without its flags. So every type in these programs that can be
shared is: the model is a record and the message a custom type, neither with a
type variable.

Each test builds a graph with one node, `Main.main`, sends it through the typed
codec as a build does, and looks at the `Flags` that
`assignIn` gives. For flags of type `System.Environment` it also looks at the
flags-init node, whose type must be `() -> Environment`.

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Runtime.EcoEnvironment as EcoEnvironment
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.AssignMVarIdsHelpers as AssignMVarIdsHelpers
import Compiler.PreMono.EntryPrep as EntryPrep
import Data.Map as DMap
import Data.Set as EverySet
import Dict
import Expect
import Test exposing (Test)


{-| The module that defines `main`.
-}
mainHome : ModuleName.Canonical
mainHome =
    ModuleName.Canonical ( "author", "project" ) "Main"


{-| The type `Int`.
-}
int : Can.Type Name
int =
    Can.TType ModuleName.basics Name.int []


{-| The type `Platform.Program flags Model Msg`, where `Model` is an alias of a record
and `Msg` a custom type.
-}
programOf : Can.Type Name -> Can.Type Name
programOf flags =
    Can.TType ModuleName.platform
        Name.program
        [ flags
        , Can.TAlias mainHome "Model" [] (Can.Filled (Can.TRecord (Dict.singleton "count" (Can.FieldType 0 int)) Nothing))
        , Can.TType mainHome "Msg" []
        ]


{-| The record that `System.Environment` stands for, cut down to one field.
-}
environmentRecord : Can.Type id
environmentRecord =
    Can.TRecord (Dict.singleton "stdout" (Can.FieldType 0 (Can.TType EcoEnvironment.systemHome "Stream" []))) Nothing


{-| The type `System.Environment`.
-}
environment : Can.Type Name
environment =
    Can.TAlias EcoEnvironment.systemHome "Environment" [] (Can.Filled environmentRecord)


{-| Returns what `assignIn` gives for a program whose `main` has type `tipe`.
-}
assign : Can.Type Name -> EntryPrep.Assigned
assign tipe =
    EntryPrep.assignIn ( True, False ) mainHome "main" (programWith tipe)


{-| Returns what `assignInBeside` gives for the same program when the body of `main` is not loaded.
-}
assignWithout : Can.Type Name -> EntryPrep.Assigned
assignWithout tipe =
    let
        ( outside, loaded ) =
            AssignMVarIds.leavingOut (\_ -> True) (programWith tipe)
    in
    (EntryPrep.assignInBeside ( True, False ) mainHome "main" outside loaded).assigned


{-| A program that has nothing but a `main` of type `tipe`.
-}
programWith : Can.Type Name -> TOpt.GlobalGraph SharedType.Var
programWith tipe =
    let
        global =
            TOpt.Global mainHome "main"
    in
    AssignMVarIdsHelpers.decodedGraph <|
        TOpt.GlobalGraph
            (DMap.singleton TOpt.toComparableGlobal global (TOpt.Define (TOpt.Unit { tipe = tipe, tvar = Nothing }) EverySet.empty { tipe = tipe, tvar = Nothing }))
            Dict.empty
            (DMap.singleton TOpt.toComparableGlobal global (Can.Forall Dict.empty tipe))
            DMap.empty


{-| The tests, one for each kind of `main`.
-}
suite : Test
suite =
    Test.describe "EntryPrep.assignIn: the flags of main"
        [ Test.test "a Program with other flags takes them from the host" <|
            \_ ->
                Expect.equal EntryPrep.FlagsFromHost (assign (programOf int)).flags
        , Test.test "a Program behind an alias without arguments takes them from the host" <|
            \_ ->
                Expect.equal EntryPrep.FlagsFromHost
                    (assign (Can.TAlias mainHome "Prog" [] (Can.Filled (programOf int)))).flags
        , Test.test "a Program with System.Environment flags has them built by the flags init" <|
            \_ ->
                let
                    assigned =
                        assign (programOf environment)

                    (TOpt.GlobalGraph nodes _ _ _) =
                        assigned.graph

                    initGlobal =
                        TOpt.Global mainHome EntryPrep.flagsDecoderName
                in
                case ( assigned.flags, DMap.get TOpt.toComparableGlobal initGlobal nodes ) of
                    ( EntryPrep.FlagsEnvironment init, Just (TOpt.Define (TOpt.VarGlobal region callee calleeMeta) deps meta) ) ->
                        Expect.all
                            [ \_ -> Expect.equal initGlobal init.global
                            , \_ -> Expect.equal init.tipe meta.tipe
                            , \_ ->
                                Expect.equal (Can.TLambda TypeIds.NoArrow Can.TUnit environmentRecord)
                                    (withoutArrows meta.tipe)
                            , \_ ->
                                Expect.equal (Can.TLambda TypeIds.NoArrow Can.TUnit environmentRecord)
                                    (withoutArrows calleeMeta.tipe)
                            , \_ -> Expect.equal A.zero region
                            , \_ -> Expect.equal (TOpt.Global EcoEnvironment.systemHome EcoEnvironment.environmentInitName) callee
                            , \_ -> Expect.equal [ callee ] (EverySet.toList deps)
                            ]
                            ()

                    _ ->
                        Expect.fail "no flags init"
        , Test.test "a main that is not a Program has no flags" <|
            \_ ->
                Expect.equal EntryPrep.NoFlags (assign int).flags
        , Test.test "the flags and the flags init are the same when the body of main is not loaded" <|
            \_ ->
                let
                    initOf : EntryPrep.Assigned -> ( EntryPrep.Flags, Maybe (TOpt.Node TypeIds.MVarId) )
                    initOf assigned =
                        case assigned.graph of
                            TOpt.GlobalGraph nodes _ _ _ ->
                                ( assigned.flags, DMap.get TOpt.toComparableGlobal (TOpt.Global mainHome EntryPrep.flagsDecoderName) nodes )

                    types : List (Can.Type Name)
                    types =
                        [ programOf environment, programOf int, int ]
                in
                List.map (assignWithout >> initOf) types
                    |> Expect.equal (List.map (assign >> initOf) types)
        ]


{-| Returns the type with the identity of its outermost arrow taken off.
-}
withoutArrows : Can.Type id -> Can.Type id
withoutArrows tipe =
    case tipe of
        Can.TLambda _ a b ->
            Can.TLambda TypeIds.NoArrow a b

        _ ->
            tipe
