module Compiler.MonoOpt.EraseWrappersTest exposing (suite)

{-| Tests for `Compiler.MonoOpt.EraseWrappers`, which represents a value of a type
such as `type W = W String` as the value it wraps. An erasure that missed a use of
the type, or that gave one value two representations, would build a value one way
and read it another.

A _wrapper_ is a custom type with one constructor of one field. An erasure is
_unboxed_ when the field is held raw, as a `Float` is. A _meet_ is a place where one
value is recorded with two types. It is at the _root_ when the types are of the
whole value, and _interior_ when they are of a part of it, such as a list element.

The tests on types use hand-made erasures. All but the last use `erasable`, which
erases `Box String`, `Box (Box String)` and `Q`, a wrapper of a `Float`. They
establish:

  - `eraseType` replaces a wrapper by its field at the root, twice for a wrapper of
    a wrapper, and inside a list, a record, and a function's parameters and result,
    where the function type keeps its stages.
  - `eraseType` returns `List Int`, which mentions no wrapper, as it is.
  - `consistentWith` keeps the three erasures when there are no meets.
  - `consistentWith` drops the unboxed erasure of `Q` when `Q` has an interior meet
    with a type variable, and keeps it when the meet is at the root, since a whole
    value can be boxed on its way from one type to the other.
  - An interior meet through a global that is only another name for the kernel's
    `JsArray.push` leaves `Q` erased once `RepresentationMeets.translate` has been
    applied, which removes it as only moving the value. Such meets through
    `Debugger.unsafeCoerce` and `Debug.toString`, given to `consistentWith` directly,
    drop the erasure.
  - `consistentWith` drops the erasure of `Box Int` for an interior meet with a type
    variable, and then that of `Box String` because it meets `Box Int`.

Two tests erase a program monomorphized with the representation passes off:

  - `carryProgram` has a wrapper of a record inside a `Maybe`. The kernel visibility
    and the meets of the graph before erasure, carried over by
    `EraseWrappers.translateKv` and `RepresentationMeets.translate`, lead
    `NullableMaybe` to the same nullable types, of which there is one, and the same
    counts as those computed again on the erased graph.
  - `checkProgram` builds and unwraps a `W String`. One type constructor is erased and
    `check` finds nothing. With a node added whose type is the erased one, `check`
    reports one violation.

Among what is not tested: tuples in `eraseType`, `erase` with `allowUnboxed` on, a
cyclic wrapper, whether `translate` keeps the meets through `Debugger.unsafeCoerce`
and `Debug.toString`, and the printing of an erased type by `Debug.toString`.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , callExpr
        , caseExpr
        , ctorExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pAnything
        , recordExpr
        , tRecord
        , accessExpr
        , pCtor
        , pVar
        , strExpr
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.IR.Source as Src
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


{-| A type variable, whose values are boxed.
-}
var : Mono.MonoType
var =
    Mono.MVar TypeIds.firstMVarId Mono.CEcoValue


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


{-| The tests, on types and meets first and on two whole programs last.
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
        , test "consistentWith keeps an uncontradicted erasure" <|
            \_ ->
                EraseWrappers.consistentWith [] erasable
                    |> EraseWrappers.erasableSize
                    |> Expect.equal 3
        , test "an unboxed erasure meeting a type variable inside a list is dropped" <|
            \_ ->
                EraseWrappers.consistentWith [ { a = q, b = var, root = False, spec = 0, site = "t", via = RepresentationMeets.ViaOther } ] erasable
                    |> (\e -> EraseWrappers.isErasable e q)
                    |> Expect.equal False
        , test "an unboxed erasure only moved through a listed kernel alias's type variable is kept (F4)" <|
            \_ ->
                -- `translate` is what drops the meet; `consistentWith` alone would act on it.
                EraseWrappers.consistentWith (RepresentationMeets.translate identity [ { a = q, b = var, root = False, spec = 0, site = "global->1", via = RepresentationMeets.ViaKernelAlias "JsArray" "push" } ]) erasable
                    |> (\e -> EraseWrappers.isErasable e q)
                    |> Expect.equal True
        , test "an unboxed erasure met through an unlisted kernel alias's type variable is dropped" <|
            \_ ->
                EraseWrappers.consistentWith [ { a = q, b = var, root = False, spec = 0, site = "global->1", via = RepresentationMeets.ViaKernelAlias "Debugger" "unsafeCoerce" } ] erasable
                    |> (\e -> EraseWrappers.isErasable e q)
                    |> Expect.equal False
        , test "an unboxed erasure met through a Debug alias's type variable is dropped" <|
            \_ ->
                EraseWrappers.consistentWith [ { a = q, b = var, root = False, spec = 0, site = "global->1", via = RepresentationMeets.ViaKernelAlias "Debug" "toString" } ] erasable
                    |> (\e -> EraseWrappers.isErasable e q)
                    |> Expect.equal False
        , test "an unboxed erasure meeting a type variable at the root is kept" <|
            \_ ->
                EraseWrappers.consistentWith [ { a = q, b = var, root = True, spec = 0, site = "t", via = RepresentationMeets.ViaOther } ] erasable
                    |> (\e -> EraseWrappers.isErasable e q)
                    |> Expect.equal True
        , test "an erased instantiation meeting a kept one of the same wrapper is dropped" <|
            \_ ->
                let
                    tentative =
                        EraseWrappers.erasableFromList
                            [ ( box Mono.MString, Mono.MString )
                            , ( box Mono.MInt, Mono.MInt )
                            ]

                    meets =
                        -- `Box Int` has an interior meet with a type variable, so it stays a
                        -- heap value; then `Box String`, which meets `Box Int`, must too.
                        [ { a = box Mono.MInt, b = var, root = False, spec = 0, site = "t", via = RepresentationMeets.ViaOther }
                        , { a = box Mono.MString, b = box Mono.MInt, root = True, spec = 0, site = "t", via = RepresentationMeets.ViaOther }
                        ]
                in
                EraseWrappers.consistentWith meets tentative
                    |> EraseWrappers.erasableSize
                    |> Expect.equal 0
            , test "kernel visibility and meets carried over the erasure lead to the nullable decision a recollection does" <|
        \_ ->
            case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) carryProgram of
                Err msg ->
                    Expect.fail ("Compilation failed: " ++ msg)

                Ok { globalTypeEnv, monoGraph } ->
                    let
                        kv =
                            KernelVisible.compute globalTypeEnv monoGraph

                        meets =
                            RepresentationMeets.collect monoGraph

                        ( erased, stats, e ) =
                            EraseWrappers.eraseKeeping { allowUnboxed = False, meetsOk = identity, meets = meets } kv monoGraph

                        decide k m =
                            NullableMaybe.run { userTypes = False } k m erased
                                |> (\( Mono.MonoGraph g, nstats ) ->
                                        ( Mono.layoutMapFoldl (\t _ acc -> Mono.toComparableLayoutType t :: acc) [] g.repr.nullable |> List.sort
                                        , nstats
                                        )
                                   )

                        carried =
                            decide (EraseWrappers.translateKv e kv)
                                (RepresentationMeets.translate (EraseWrappers.eraseType e) meets)

                        recollected =
                            decide (KernelVisible.compute globalTypeEnv erased) (RepresentationMeets.collect erased)
                    in
                    Expect.all
                        [ \_ -> Expect.equal stats.erasedCtors 1
                        , \_ -> Expect.equal (List.length (Tuple.first carried)) 1
                        , \_ -> Expect.equal carried recollected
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
                            EraseWrappers.erase { allowUnboxed = False, meetsOk = identity, meets = [] }
                                (KernelVisible.compute globalTypeEnv monoGraph)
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
                        , \_ -> Expect.equal (EraseWrappers.check erased) []
                        , \_ -> Expect.notEqual erasedType Nothing
                        , \_ -> Expect.equal (List.length (EraseWrappers.check withViolation)) 1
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


{-| `type W = W { n : Int }`, `get : Maybe W -> Int` (a case on `Just (W r)`),
`testValue = get (Just (W { n = 1 }))`: once `W` is erased, the `Maybe` holds the
record and is made nullable.
-}
carryProgram : Src.Module
carryProgram =
    let
        tW =
            tType "W" []

        get : TypedDef
        get =
            { name = "get"
            , args = [ pVar "m" ]
            , tipe = tLambda (tType "Maybe" [ tW ]) (tType "Int" [])
            , body =
                caseExpr (varExpr "m")
                    [ ( pCtor "Just" [ pCtor "W" [ pVar "r" ] ], accessExpr (varExpr "r") "n" )
                    , ( pAnything, intExpr 0 )
                    ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ get
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body =
                callExpr (varExpr "get")
                    [ callExpr (ctorExpr "Just") [ callExpr (ctorExpr "W") [ recordExpr [ ( "n", intExpr 1 ) ] ] ] ]
          }
        ]
        [ { name = "W", args = [], ctors = [ { name = "W", args = [ tRecord [ ( "n", tType "Int" [] ) ] ] } ] } ]
        []
