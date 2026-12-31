module Compiler.MonoOpt.EraseWrappersTest exposing (suite)

{-| Tests for `Compiler.MonoOpt.EraseWrappers`, which represents a value of a type
such as `type W = W String` as the value it wraps. An erasure that missed a use of
the type, or that gave one value two representations, would build a value one way
and read it another.

A _wrapper_ is a custom type with one constructor of one field.

The tests on types use a hand-made erasure, `erasable`, which erases `Box String`,
`Box (Box String)` and `Q`, a wrapper of a `Float`. They establish:

  - `eraseType` replaces a wrapper by its field at the root, twice for a wrapper of
    a wrapper, and inside a list, a record, and a function's parameters and result,
    where the function type keeps its stages.
  - `eraseType` returns `List Int`, which mentions no wrapper, as it is.

Two tests erase a program monomorphized with the representation passes off:

  - `exposingProgram` has `W`, a wrapper of a `( Char, String )`, and a `Maybe W`. Erasing `W`
    makes that the `Maybe ( Char, String )` that `String.uncons` returns in the ordinary form. The
    program never calls `String.uncons`, and still the type is not made nullable.
  - `checkProgram` builds and unwraps a `W String`. One type constructor is erased and
    `check` finds nothing. With a node added whose type is the erased one, `check`
    reports one violation.

Among what is not tested: tuples in `eraseType`, `erase` with `allowUnboxed` on, a
cyclic wrapper, and the printing of an erased type by `Debug.toString`.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , callExpr
        , caseExpr
        , chrExpr
        , ctorExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pAnything
        , pCtor
        , pVar
        , strExpr
        , tLambda
        , tTuple
        , tType
        , tupleExpr
        , varExpr
        )
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.EraseWrappersRun as EraseWrappersRun
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.IR.Source as Src
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Dict
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The module that `Box` and `Q` are declared in.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "Main"


{-| Returns the type `Box t`.
-}
box : Mono.MonoType -> Mono.MonoType
box t =
    Mono.mCustom home "Box" [ t ]


{-| The type `Q`, whose erasure in `erasable` is a raw `Float`.
-}
q : Mono.MonoType
q =
    Mono.mCustom home "Q" []


{-| The erasure of `Box String`, `Box (Box String)` and `Q` to their fields.
-}
erasable : EraseWrappers.Erasable
erasable =
    EraseWrappers.erasableFromList
        [ ( box Mono.MString, Mono.MString )
        , ( box (box Mono.MString), box Mono.MString )
        , ( q, Mono.MFloat )
        ]


{-| Builds a function type of one stage from the parameter types and the result.
-}
fn : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
fn =
    Mono.mFunction Mono.topSynth


{-| The tests, on types first and on two whole programs last.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.EraseWrappers"
        [ test "eraseType rewrites nested wrappers" <|
            \_ ->
                [ EraseWrappers.eraseType erasable (box Mono.MString)
                , EraseWrappers.eraseType erasable (box (box Mono.MString))
                , EraseWrappers.eraseType erasable (Mono.mList q)
                , EraseWrappers.eraseType erasable (Mono.mRecord (Dict.fromList [ ( "a", q ) ]))
                , EraseWrappers.eraseType erasable (fn [ q ] (fn [ box Mono.MString ] q))
                ]
                    |> Expect.equal
                        [ Mono.MString
                        , Mono.MString
                        , Mono.mList Mono.MFloat
                        , Mono.mRecord (Dict.fromList [ ( "a", Mono.MFloat ) ])
                        , fn [ Mono.MFloat ] (fn [ Mono.MString ] Mono.MFloat)
                        ]
        , test "a type with no wrapper is unchanged" <|
            \_ ->
                EraseWrappers.eraseType erasable (Mono.mList Mono.MInt)
                    |> Expect.equal (Mono.mList Mono.MInt)
        , test "a Maybe that the erasure turns into the one of String.uncons is not made nullable" <|
            \_ ->
                case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) exposingProgram of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok { globalTypeEnv, monoGraph } ->
                        let
                            (Mono.MonoGraph g) =
                                monoGraph

                            choices =
                                RepresentationChoice.choose Pipeline.productionConfig globalTypeEnv g.ctorShapes (Reads.fromAll (Reads.everything 0) "constructor" Array.empty)

                            nullable =
                                Maybe.map (\n -> Mono.layoutMapFoldl (\t _ acc -> t :: acc) [] n.nullable) choices.nullable
                        in
                        Expect.all
                            [ \_ -> Expect.equal (EraseWrappers.erasableSize choices.plan.erasable) 1
                            , \_ -> Expect.equal nullable (Just [])
                            ]
                            ()
    , test "erase leaves no erased type behind, and check reports one put back (MONO_031)" <|
        \_ ->
            case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) checkProgram of
                Err msg ->
                    Expect.fail ("Compilation failed: " ++ msg)

                Ok { globalTypeEnv, monoGraph } ->
                    let
                        ( erased, stats ) =
                            EraseWrappersRun.erase { allowUnboxed = False }
                                (visibleTypes globalTypeEnv monoGraph)
                                monoGraph

                        (Mono.MonoGraph g) =
                            erased

                        erasedType =
                            Mono.layoutMapFoldl (\key _ _ -> Just key) Nothing g.repr.erasedKeys

                        withViolation =
                            case erasedType of
                                Just t ->
                                    Mono.MonoGraph { g | nodes = Array.push (Just (Mono.MonoDefine (Mono.MonoVarLocal "x" t) t)) g.nodes }

                                Nothing ->
                                    erased
                    in
                    Expect.all
                        [ \_ -> Expect.equal stats.erasedCtors 1
                        , \_ -> Expect.equal (EraseWrappersRun.check erased) []
                        , \_ -> Expect.notEqual erasedType Nothing
                        , \_ -> Expect.equal (List.length (EraseWrappersRun.check withViolation)) 1
                        ]
                        ()
    ]


{-| `type W = W String`, `unW (W s) = s`, `testValue = unW (W "ab")`: the
wrapper is built and unwrapped.
-}
checkProgram : Src.Module
checkProgram =
    let
        unW : TypedDef
        unW =
            { name = "unW", args = [ pCtor "W" [ pVar "s" ] ], tipe = tLambda (tType "W" []) (tType "String" []), body = varExpr "s" }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ unW
        , { name = "testValue", args = [], tipe = tType "String" [], body = callExpr (varExpr "unW") [ callExpr (ctorExpr "W") [ strExpr "ab" ] ] }
        ]
        [ { name = "W", args = [], ctors = [ { name = "W", args = [ tType "String" [] ] } ] } ]
        []


{-| `type W = W ( Char, String )`, `get : Maybe W -> Int` (a case on `Just w`),
`testValue = get (Just (W ( 'a', "b" )))`.
-}
exposingProgram : Src.Module
exposingProgram =
    let
        get : TypedDef
        get =
            { name = "get"
            , args = [ pVar "m" ]
            , tipe = tLambda (tType "Maybe" [ tType "W" [] ]) (tType "Int" [])
            , body = caseExpr (varExpr "m") [ ( pCtor "Just" [ pVar "w" ], intExpr 1 ), ( pAnything, intExpr 0 ) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ get
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body = callExpr (varExpr "get") [ callExpr (ctorExpr "Just") [ callExpr (ctorExpr "W") [ tupleExpr (chrExpr "a") (strExpr "b") ] ] ]
          }
        ]
        [ { name = "W", args = [], ctors = [ { name = "W", args = [ tTuple (tType "Char" []) (tType "String" []) ] } ] } ]
        []


{-| Returns the kernel-visible types of a graph.
-}
visibleTypes : TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> KernelVisible.KvSet
visibleTypes typeEnv (Mono.MonoGraph g) =
    KernelVisible.ofShapes typeEnv g.ctorShapes
