module Compiler.MonoOpt.KernelVisibleTest exposing (suite)

{-| A kernel, a function implemented outside Elm, can build or read a custom value and rely on its
layout. `Compiler.MonoOpt.KernelVisible` finds those types, so that the passes that change
representations leave them alone. A type missed here would be laid out one way by the compiler and
read another way by the kernel; a type marked needlessly only loses an optimization.

The type environment comes from monomorphizing a small program that declares `type W = W Int` and
`type V = V Int`. The graph's nodes are then replaced by hand-built expressions, mostly one kernel
call, over those types and `rec`, the record type `{ n : Int }`. What a kernel does with its values
is listed in `Compiler.IR.Kernel.Visibility`.

The tests establish:

  - `W` is visible when it is passed to a kernel that is not listed, `Debugger.unsafeCoerce`, and
    when that kernel is used as a value of type `W -> W`.
  - `V` is not visible when it is only passed to `List.cons`, listed as `Transparent`.
  - After a call of `String.toInt`, `Maybe Int` is a visible instance and `Maybe rec`, which no
    kernel touches, is not, although the type constructor `Maybe` is visible. The set keeps both
    answers so that `Compiler.MonoOpt.NullableMaybe`, which asks about the instance, is not stopped
    by one kernel's `Maybe`.
  - `Crash.crash` at the result type `W` does not make `W` visible.
  - `Bytes.decode` makes the `Maybe W` it returns a visible instance, but not `W`.
  - `W` is not visible as the accumulator of `String.foldl`, the error type of the task of
    `Process.sleep`, or the witnessed type of `Dynamic.witnessFor`.
  - The `Maybe` option of `HttpServer.createServerWith` is a visible instance.
  - A kernel alias, a global defined as nothing but a kernel, counts as that kernel at the type of
    each use, even where the alias's own node has type variables. One test uses an alias of
    `Tls.info`, which is listed with `Maybe`, and one an alias of `Debugger.unsafeCoerce`.

Among what is not tested: the types of ports, flags and effect managers. The end-to-end program
`ProcessSpawnExternalTest` in test/eco-system uses an effect manager whose native code builds a
`Maybe`.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , UnionDef
        , callExpr
        , ctorExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , recordExpr
        , tType
        )
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.Core.Annotation as A
import Dict
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The source type `Int`.
-}
tInt : Src.Type
tInt =
    tType "Int" []


{-| A module `TestMod` that declares `W` and `V` and uses each constructor once, so that the type
environment has both.
-}
program : Src.Module
program =
    let
        unions : List UnionDef
        unions =
            [ { name = "W", args = [], ctors = [ { name = "W", args = [ tInt ] } ] }
            , { name = "V", args = [], ctors = [ { name = "V", args = [ tInt ] } ] }
            ]

        def name ctor =
            { name = name, args = [], tipe = tType ctor [], body = callExpr (ctorExpr ctor) [ intExpr 1 ] }

        testValue : TypedDef
        testValue =
            { name = "testValue", args = [], tipe = tInt, body = intExpr 0 }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ def "w" "W", def "v" "V", testValue ] unions []


{-| The record type `{ n : Int }`.
-}
rec : Mono.MonoType
rec =
    Mono.mRecord (Dict.fromList [ ( "n", Mono.MInt ) ])


{-| Returns the type `Maybe t`.
-}
maybeOf : Mono.MonoType -> Mono.MonoType
maybeOf t =
    Mono.mCustom ModuleName.maybe "Maybe" [ t ]


{-| Returns the type `Task x a`.
-}
taskOf : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
taskOf x a =
    Mono.mCustom ModuleName.platform "Task" [ x, a ]


{-| Returns a function type that takes the given parameters in one stage, with an unknown lambda
set.
-}
fn : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
fn =
    Mono.mFunction Mono.topSynth


{-| A type variable, boxed at run time.
-}
var : Mono.MonoType
var =
    Mono.MVar TypeIds.firstMVarId Mono.CEcoValue


{-| The source region given to the hand-built expressions.
-}
region : A.Region
region =
    A.zero


{-| Builds a call of the kernel `Elm.Kernel.<home>.<name>`, whose function type is made from the
types of `args` and `result`.
-}
kernelCall : String -> String -> List Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
kernelCall home name args result =
    Mono.MonoCall region
        (Mono.MonoVarKernel region "Elm" home name (fn (List.map Mono.typeOf args) result))
        args
        result
        Mono.defaultCallInfo


{-| Builds a use of a local variable. Nothing binds it.
-}
local : String -> Mono.MonoType -> Mono.MonoExpr
local =
    Mono.MonoVarLocal


{-| Computes the visible types of the program's graph with its nodes replaced by the expressions
`exprs` gives, and passes them to `check`. Both functions are also given the types `W` and `V`, in
that order. The first expression is at SpecId 0, which the alias tests refer to.
-}
withKv : (KernelVisible.KvSet -> Mono.MonoType -> Mono.MonoType -> Expect.Expectation) -> (Mono.MonoType -> Mono.MonoType -> List Mono.MonoExpr) -> () -> Expect.Expectation
withKv check exprs _ =
    case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) program of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { globalTypeEnv, monoGraph } ->
            let
                (Mono.MonoGraph g) =
                    monoGraph

                home =
                    ModuleName.Canonical ( "eco", "example" ) "TestMod"

                w =
                    Mono.mCustom home "W" []

                v =
                    Mono.mCustom home "V" []

                nodes =
                    exprs w v
                        |> List.map (\e -> Just (Mono.MonoDefine e (Mono.typeOf e)))
                        |> Array.fromList
            in
            check (KernelVisible.compute globalTypeEnv (Mono.MonoGraph { g | nodes = nodes, flagsDecoder = Nothing })) w v


{-| Tells whether the type constructor of a custom type is visible, whatever its type arguments.
-}
visible : KernelVisible.KvSet -> Mono.MonoType -> Bool
visible =
    KernelVisible.isVisible


{-| The tests of the module docstring.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.KernelVisible"
        [ test "a wrapper passed to an unlisted kernel is visible" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal True)
                (\w _ -> [ kernelCall "Debugger" "unsafeCoerce" [ local "x" w ] w ])
        , test "a wrapper passed only to a transparent kernel is not visible" <|
            withKv (\kv _ v -> visible kv v |> Expect.equal False)
                (\_ v -> [ kernelCall "List" "cons" [ local "x" v, local "xs" (Mono.mList v) ] (Mono.mList v) ])
        , test "a kernel used as a value closes over its own type" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal True)
                (\w _ -> [ Mono.MonoVarKernel region "Elm" "Debugger" "unsafeCoerce" (fn [ w ] w) ])
        , test "a kernel's Maybe Int is a visible instantiation; a Maybe Rec no kernel touches is not" <|
            withKv
                (\kv _ _ ->
                    Expect.all
                        [ \_ -> KernelVisible.isVisibleInstance kv (maybeOf Mono.MInt) |> Expect.equal True
                        , \_ -> KernelVisible.isVisibleInstance kv (maybeOf rec) |> Expect.equal False
                        , \_ -> visible kv (maybeOf rec) |> Expect.equal True
                        ]
                        ()
                )
                (\_ _ ->
                    [ kernelCall "String" "toInt" [ local "s" Mono.MString ] (maybeOf Mono.MInt)
                    , local "m" (maybeOf rec)
                    ]
                )
        , test "a kernel that never returns marks nothing" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal False)
                (\w _ -> [ kernelCall "Crash" "crash" [ local "s" Mono.MString ] w ])
        , test "Bytes.decode builds the Maybe but never looks into its payload" <|
            withKv
                (\kv w _ ->
                    Expect.all
                        [ \_ -> visible kv w |> Expect.equal False
                        , \_ -> KernelVisible.isVisibleInstance kv (maybeOf w) |> Expect.equal True
                        ]
                        ()
                )
                (\w _ ->
                    let
                        bytesType =
                            Mono.mCustom ModuleName.bytes "Bytes" []
                    in
                    [ kernelCall "Bytes"
                        "decode"
                        [ local "d" (fn [ bytesType, Mono.MInt ] (Mono.mTuple (Mono.T2 Mono.MInt w)))
                        , local "bs" bytesType
                        ]
                        (maybeOf w)
                    ]
                )
        , test "a declared kernel reached through an alias inspects the use site's type" <|
            withKv (\kv _ _ -> KernelVisible.isVisibleInstance kv (maybeOf rec) |> Expect.equal True)
                (\_ _ ->
                    [ Mono.MonoVarKernel region "Eco" "Tls" "info" (fn [ Mono.MInt ] (taskOf var var))
                    , Mono.MonoCall region
                        (Mono.MonoVarGlobal region 0 (fn [ Mono.MInt ] (taskOf Mono.MString (maybeOf rec))))
                        [ local "i" Mono.MInt ]
                        (taskOf Mono.MString (maybeOf rec))
                        Mono.defaultCallInfo
                    ]
                )
        , test "a wrapper passed to an unlisted kernel's alias is visible" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal True)
                (\w _ ->
                    [ Mono.MonoVarKernel region "Elm" "Debugger" "unsafeCoerce" (fn [ var ] var)
                    , Mono.MonoCall region (Mono.MonoVarGlobal region 0 (fn [ w ] w)) [ local "x" w ] w Mono.defaultCallInfo
                    ]
                )
        , test "String.foldl moves its accumulator without looking at it" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal False)
                (\w _ -> [ kernelCall "String" "foldl" [ local "f" (fn [ Mono.MChar, w ] w), local "z" w, local "s" Mono.MString ] w ])
        , test "Process.sleep is listed under its own home: the task's error type stays erasable" <|
            withKv (\kv w _ -> visible kv w |> Expect.equal False)
                (\w _ -> [ kernelCall "Process" "sleep" [ local "ms" Mono.MFloat ] (taskOf w Mono.MUnit) ])
        , test "Dynamic.witnessFor builds a Witness, never the witnessed type: a witnessed wrapper stays erasable" <|
            -- The code that builds a value from a `Dynamic` is meant to build optimized forms.
            withKv (\kv w _ -> visible kv w |> Expect.equal False)
                (\w _ -> [ kernelCall "Dynamic" "witnessFor" [ local "u" Mono.MUnit ] (Mono.mCustom (ModuleName.Canonical ( "eco", "experimental" ) "Dynamic.Internal") "Witness" [ w ]) ])
        , test "HttpServer.createServerWith reads its Maybe option: that instantiation stays boxed" <|
            withKv (\kv _ _ -> KernelVisible.isVisibleInstance kv (maybeOf rec) |> Expect.equal True)
                (\_ _ -> [ kernelCall "HttpServer" "createServerWith" [ local "host" Mono.MString, local "tls" (maybeOf rec) ] Mono.MInt ])
        ]
