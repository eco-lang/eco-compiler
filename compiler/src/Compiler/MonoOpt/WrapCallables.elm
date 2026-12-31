module Compiler.MonoOpt.WrapCallables exposing (isSplit, homeOf, cafGlobal, wrapNode, redirect)

{-| Gives every define and port whose type is a function a closure for its expression, which code generation and the
passes after this one rely on.

A define whose expression computes its function value, such as
`parser = term |> andThen f` once `Parser` is erased, would be computed again
at every call of the closure. Such a define is _split_. Its expression is moved into a new define, a CAF (a top-level
value without parameters), and the closure calls that. The references to the define in
the expressions of defines, tail functions and ports are made to the CAF instead,
so that a value such as `term` passed to `andThen` is the CAF's function itself
rather than a closure that calls it.

So whether a define is split is a question that its callers ask. They read it from a table that has the SpecId of the
CAF for each split specialization (`Compiler.IR.Mono.Reads`), and each node is rewritten alone.
`Compiler.MonoOpt.GlobalOptimize` numbers the CAFs, makes the table, and puts the CAFs into the graph.

@docs isSplit, homeOf, cafGlobal, wrapNode, redirect

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse


{-| Returns whether a node is split: a define of function type whose expression is not a closure or a reference to a
global or kernel.
-}
isSplit : Mono.MonoNode -> Bool
isSplit node =
    case node of
        Mono.MonoDefine expr tipe ->
            Mono.isFunctionType tipe
                && (case expr of
                        Mono.MonoClosure _ _ _ ->
                            False

                        Mono.MonoVarGlobal _ _ _ ->
                            False

                        Mono.MonoVarKernel _ _ _ _ _ ->
                            False

                        _ ->
                            True
                   )

        _ ->
            False


{-| Returns the module a specialization belongs to, used as the home of the
lambda ids minted for it: its global's module, or a fixed `eco` module for an accessor.
-}
homeOf : Mono.Global -> ModuleName.Canonical
homeOf global =
    case global of
        Mono.Global home _ ->
            home

        Mono.Accessor _ ->
            ModuleName.Canonical ( "eco", "accessor" ) "Accessor"


{-| Returns the global of the CAF of a split specialization of `global`. Its name is that of the global, or of the
accessor's field, with `_caf` added.
-}
cafGlobal : Mono.Global -> Mono.Global
cafGlobal global =
    case global of
        Mono.Global home name ->
            Mono.Global home (name ++ "_caf")

        Mono.Accessor field ->
            Mono.Global (homeOf global) (field ++ "_caf")


{-| Returns the node `specId` with its expression made a closure, as `ensureCallable` does, and the first lambda index
that is still free. A node that is neither a define nor a port is returned unchanged.

For a split define the closure is the one for a reference to its CAF, which `cafs` names. The references to split
defines are left as they are (`redirect`).

-}
wrapNode : Reads.SpecTable Mono.SpecId -> ModuleName.Canonical -> Mono.SpecId -> Mono.MonoNode -> Int -> Reads.Noted ( Mono.MonoNode, Int )
wrapNode cafs home specId node nextLambda =
    let
        callable : Mono.MonoExpr -> Mono.MonoType -> (Mono.MonoExpr -> Mono.MonoNode) -> Reads.Noted ( Mono.MonoNode, Int )
        callable expr tipe rebuild =
            Reads.noted Reads.noNotes (Tuple.mapFirst rebuild (ensureCallable home expr tipe nextLambda))

        unchanged : Reads.Notes -> Reads.Noted ( Mono.MonoNode, Int )
        unchanged notes =
            Reads.noted notes ( node, nextLambda )
    in
    case node of
        Mono.MonoDefine expr tipe ->
            case Reads.ofSpec specId cafs of
                Reads.Known cafId ->
                    callable (Mono.MonoVarGlobal (Closure.extractRegion expr) cafId tipe) tipe (\e -> Mono.MonoDefine e tipe)

                Reads.Absent ->
                    callable expr tipe (\e -> Mono.MonoDefine e tipe)

                Reads.NotLoaded miss ->
                    unchanged (Reads.note miss Reads.noNotes)

        Mono.MonoPortIncoming expr tipe ->
            callable expr tipe (\e -> Mono.MonoPortIncoming e tipe)

        Mono.MonoPortOutgoing expr tipe ->
            callable expr tipe (\e -> Mono.MonoPortOutgoing e tipe)

        _ ->
            unchanged Reads.noNotes


{-| Returns a node with each reference to a split define in the expression of a define, tail function or port made to
its CAF, which `cafs` names. Any other node is returned unchanged.
-}
redirect : Reads.SpecTable Mono.SpecId -> Mono.MonoNode -> Reads.Noted Mono.MonoNode
redirect cafs node =
    let
        toCaf : Reads.Notes -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Reads.Notes )
        toCaf notes expr =
            case expr of
                Mono.MonoVarGlobal region specId tipe ->
                    case Reads.ofSpec specId cafs of
                        Reads.Known cafId ->
                            ( Just (Mono.MonoVarGlobal region cafId tipe), notes )

                        Reads.Absent ->
                            ( Nothing, notes )

                        Reads.NotLoaded miss ->
                            ( Nothing, Reads.note miss notes )

                _ ->
                    ( Nothing, notes )

        inside : Mono.MonoExpr -> (Mono.MonoExpr -> Mono.MonoNode) -> Reads.Noted Mono.MonoNode
        inside expr rebuild =
            let
                ( expr1, notes ) =
                    Traverse.traverseExpr toCaf Reads.noNotes expr
            in
            Reads.noted notes (rebuild expr1)
    in
    case node of
        Mono.MonoDefine expr tipe ->
            inside expr (\e -> Mono.MonoDefine e tipe)

        Mono.MonoTailFunc params body tipe ->
            inside body (\e -> Mono.MonoTailFunc params e tipe)

        Mono.MonoPortIncoming expr tipe ->
            inside expr (\e -> Mono.MonoPortIncoming e tipe)

        Mono.MonoPortOutgoing expr tipe ->
            inside expr (\e -> Mono.MonoPortOutgoing e tipe)

        _ ->
            Reads.noted Reads.noNotes node


{-| Returns a closure of type `funcType` that takes parameters of `argTypes` and
calls `calleeExpr` with them, with the lambda id `nextLambda` in `home`. The call's result
has type `retType`.

The closure records no source lambda and no lambda-set member of its own.

-}
aliasClosure :
    ModuleName.Canonical
    -> Mono.MonoExpr
    -> List Mono.MonoType
    -> Mono.MonoType
    -> Mono.MonoType
    -> Int
    -> ( Mono.MonoExpr, Int )
aliasClosure home calleeExpr argTypes retType funcType nextLambda =
    let
        params =
            Closure.freshParams argTypes

        paramExprs =
            List.map (\( name, ty ) -> Mono.MonoVarLocal name ty) params

        region =
            Closure.extractRegion calleeExpr

        callExpr =
            Mono.MonoCall region calleeExpr paramExprs retType Mono.defaultCallInfo

        captures =
            Closure.computeClosureCaptures params callExpr

        closureInfo =
            { lambdaId = Mono.AnonymousLambda home nextLambda
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = captures
            , params = params
            , closureKind = Nothing
            , captureAbi = Nothing
            }
    in
    ( Mono.MonoClosure closureInfo callExpr funcType, nextLambda + 1 )


{-| Returns `expr` as a closure when `monoType` is a function type, and
unchanged otherwise or when it already is a closure.

A global becomes a closure over the first stage of `monoType` that calls it. A
kernel becomes a closure taking all of the kernel's arguments at once, with the
kernel's own flattened type and a ⊤ lambda-set annotation on its arrow. Any
other expression becomes a closure over the first stage of `monoType` that
calls the expression.

-}
ensureCallable :
    ModuleName.Canonical
    -> Mono.MonoExpr
    -> Mono.MonoType
    -> Int
    -> ( Mono.MonoExpr, Int )
ensureCallable home expr monoType nextLambda =
    case monoType of
        Mono.MFunction _ _ _ ->
            let
                stageArgTypes =
                    Mono.stageParamTypes monoType

                stageRetType =
                    Mono.stageReturnType monoType
            in
            case expr of
                Mono.MonoClosure _ _ _ ->
                    ( expr, nextLambda )

                Mono.MonoVarGlobal region specId _ ->
                    aliasClosure home
                        (Mono.MonoVarGlobal region specId monoType)
                        stageArgTypes
                        stageRetType
                        monoType
                        nextLambda

                Mono.MonoVarKernel region kernelPrefix kernelHome name kernelAbiType ->
                    let
                        ( kernelFlatArgTypes, kernelFlatRetType ) =
                            Closure.flattenFunctionType kernelAbiType

                        flattenedFuncType =
                            Mono.mFunction Mono.topSynth kernelFlatArgTypes kernelFlatRetType
                    in
                    aliasClosure home
                        (Mono.MonoVarKernel region kernelPrefix kernelHome name kernelAbiType)
                        kernelFlatArgTypes
                        kernelFlatRetType
                        flattenedFuncType
                        nextLambda

                _ ->
                    aliasClosure home expr stageArgTypes stageRetType monoType nextLambda

        _ ->
            ( expr, nextLambda )
