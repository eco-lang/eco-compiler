module Compiler.MonoOpt.CafDedupe exposing (Row, rowOf, redirect)

{-| What the merging of equal top-level constants needs of one node: `rowOf` says what a constant is compared by, and
`redirect` points the references in a node at the constants that others were merged into.

`Compiler.MonoOpt.CafDedupeRun` compares the rows of the whole program and has the rest of the explanation.

@docs Row, rowOf, redirect

-}

import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.CafHoist as CafHoist


{-| What a `MonoDefine` is compared by. Two of them are equal when their `shape` and their `tipe` are equal under `==`.
`shape` is the body with every source region set to zero (`CafHoist.zeroRegions`). `tag` (`CafHoist.kindTagOf`) is
equal for equal shapes, and only divides the rows into small groups.

The shape and the tag name other specializations by SpecId and closures by `lambdaId`, so they mean nothing in another build.

-}
type alias Row =
    { tag : String
    , shape : Mono.MonoExpr
    , tipe : Mono.MonoType
    }


{-| Returns what a node is compared by, and `Nothing` for a node that is never merged, which is any but a `MonoDefine`.
-}
rowOf : Mono.MonoNode -> Maybe Row
rowOf node =
    case node of
        Mono.MonoDefine expr tipe ->
            Just { tag = CafHoist.kindTagOf expr, shape = CafHoist.zeroRegions expr, tipe = tipe }

        _ ->
            Nothing


{-| Returns `node` with every `MonoVarGlobal` that names a specialization in `merged` pointed at the one that the table
has for it, and the number of such references. Closure captures and the leaves of decision trees are included. Region,
type and `CallInfo` are kept as they are.
-}
redirect : Reads.SpecTable Mono.SpecId -> Mono.MonoNode -> Reads.Noted ( Mono.MonoNode, Int )
redirect merged node =
    let
        toCanonical : ( Reads.Notes, Int ) -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, ( Reads.Notes, Int ) )
        toCanonical ( notes, count ) expr =
            case expr of
                Mono.MonoVarGlobal region specId tipe ->
                    case Reads.ofSpec specId merged of
                        Reads.Known canonical ->
                            ( Just (Mono.MonoVarGlobal region canonical tipe), ( notes, count + 1 ) )

                        Reads.Absent ->
                            ( Nothing, ( notes, count ) )

                        Reads.NotLoaded miss ->
                            ( Nothing, ( Reads.note miss notes, count ) )

                _ ->
                    ( Nothing, ( notes, count ) )

        inside : Mono.MonoExpr -> (Mono.MonoExpr -> Mono.MonoNode) -> Reads.Noted ( Mono.MonoNode, Int )
        inside expr rebuild =
            let
                ( expr1, ( notes, count ) ) =
                    Traverse.traverseExpr toCanonical ( Reads.noNotes, 0 ) expr
            in
            Reads.noted notes ( rebuild expr1, count )
    in
    case node of
        Mono.MonoDefine expr tipe ->
            inside expr (\e -> Mono.MonoDefine e tipe)

        Mono.MonoTailFunc params expr tipe ->
            inside expr (\e -> Mono.MonoTailFunc params e tipe)

        Mono.MonoPortIncoming expr tipe ->
            inside expr (\e -> Mono.MonoPortIncoming e tipe)

        Mono.MonoPortOutgoing expr tipe ->
            inside expr (\e -> Mono.MonoPortOutgoing e tipe)

        _ ->
            Reads.noted Reads.noNotes ( node, 0 )
