module Compiler.IR.Typed.Placeless exposing (sameButPlaces, withoutPlaces)

{-| A comment or a blank line moves the definitions below it, and the typed artifact
of a module has the source positions of its expressions in it. So the artifact changes
although the program does not. This module compares two artifacts without the
positions.

What is made from an artifact does not depend on its positions: they go into messages
about the program, and one place compares them for being equal, which two positions of
one source are after an edit exactly if they were before it
(`Compiler.Monomorphize.Solver.Translate`, the key of a `let`). Whoever makes
the output depend on where something is in the source has to stop using this
module.

@docs sameButPlaces, withoutPlaces

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.Optimized as TOpt
import Data.Map
import Data.NonEmptyList as NE
import Dict
import Eco.Hash


{-| Tells whether two typed artifacts, as `.ecot` files have them, are equal but for the
source positions. Bytes that cannot be decoded are equal to nothing.

Both are decoded, and written again with every position as zero. What is compared are the
hashes of those bytes, since `==` on `Bytes` does not compare them on every host.

-}
sameButPlaces : Bytes -> Bytes -> Bool
sameButPlaces a b =
    case ( placelessHash a, placelessHash b ) of
        ( Just hashA, Just hashB ) ->
            hashA == hashB

        _ ->
            False


placelessHash : Bytes -> Maybe String
placelessHash bytes =
    Bytes.Decode.decode TMod.typedModuleArtifactDecoder bytes
        |> Maybe.map
            (\artifact ->
                TMod.typedModuleArtifactEncoder { artifact | typedGraph = withoutPlaces artifact.typedGraph }
                    |> Bytes.Encode.encode
                    |> Eco.Hash.bytes128
            )


{-| Returns the graph with every source position in it set to `A.zero`.
-}
withoutPlaces : TOpt.LocalGraph id -> TOpt.LocalGraph id
withoutPlaces (TOpt.LocalGraph graph) =
    TOpt.LocalGraph { graph | nodes = Data.Map.map (\_ -> ofNode) graph.nodes }


ofNode : TOpt.Node id -> TOpt.Node id
ofNode node =
    case node of
        TOpt.Define body deps meta ->
            TOpt.Define (ofExpr body) deps meta

        TOpt.TrackedDefine _ body deps meta ->
            TOpt.TrackedDefine A.zero (ofExpr body) deps meta

        TOpt.Cycle names values functions deps ->
            TOpt.Cycle names (List.map (Tuple.mapSecond ofExpr) values) (List.map ofDef functions) deps

        TOpt.Ctor _ _ _ ->
            node

        TOpt.Enum _ _ ->
            node

        TOpt.Box _ ->
            node

        TOpt.Link _ ->
            node

        TOpt.Manager ->
            node

        TOpt.PortIncoming _ ->
            node

        TOpt.PortOutgoing _ ->
            node


ofDef : TOpt.Def id -> TOpt.Def id
ofDef def =
    case def of
        TOpt.Def _ name bound tipe ->
            TOpt.Def A.zero name (ofExpr bound) tipe

        TOpt.TailDef _ name args body tipe tvar ->
            TOpt.TailDef A.zero name (List.map (Tuple.mapFirst ofLocated) args) (ofExpr body) tipe tvar


ofLocated : A.Located a -> A.Located a
ofLocated located =
    A.At A.zero (A.toValue located)


ofExpr : TOpt.Expr id -> TOpt.Expr id
ofExpr expr =
    case expr of
        TOpt.Bool _ value meta ->
            TOpt.Bool A.zero value meta

        TOpt.Chr _ value meta ->
            TOpt.Chr A.zero value meta

        TOpt.Str _ value meta ->
            TOpt.Str A.zero value meta

        TOpt.Int _ value wide meta ->
            TOpt.Int A.zero value wide meta

        TOpt.Float _ value meta ->
            TOpt.Float A.zero value meta

        TOpt.VarLocal _ _ ->
            expr

        TOpt.TrackedVarLocal _ name meta ->
            TOpt.TrackedVarLocal A.zero name meta

        TOpt.VarGlobal _ global meta ->
            TOpt.VarGlobal A.zero global meta

        TOpt.VarEnum _ global index meta ->
            TOpt.VarEnum A.zero global index meta

        TOpt.VarBox _ global meta ->
            TOpt.VarBox A.zero global meta

        TOpt.VarCycle _ home name meta ->
            TOpt.VarCycle A.zero home name meta

        TOpt.VarDebug _ name home unhandled meta ->
            TOpt.VarDebug A.zero name home unhandled meta

        TOpt.VarKernel _ prefix home name meta ->
            TOpt.VarKernel A.zero prefix home name meta

        TOpt.List _ items meta ->
            TOpt.List A.zero (List.map ofExpr items) meta

        TOpt.Function lambda params body meta ->
            TOpt.Function lambda params (ofExpr body) meta

        TOpt.TrackedFunction lambda params body meta ->
            TOpt.TrackedFunction lambda (List.map (Tuple.mapFirst ofLocated) params) (ofExpr body) meta

        TOpt.Call _ func args meta ->
            TOpt.Call A.zero (ofExpr func) (List.map ofExpr args) meta

        TOpt.TailCall name args meta ->
            TOpt.TailCall name (List.map (Tuple.mapSecond ofExpr) args) meta

        TOpt.If branches final meta ->
            TOpt.If (List.map (Tuple.mapBoth ofExpr ofExpr) branches) (ofExpr final) meta

        TOpt.Let grouping def body meta ->
            TOpt.Let grouping (ofDef def) (ofExpr body) meta

        TOpt.Destruct destructor body meta ->
            TOpt.Destruct destructor (ofExpr body) meta

        TOpt.Case label root decider jumps meta ->
            TOpt.Case label root (ofDecider decider) (List.map (Tuple.mapSecond ofExpr) jumps) meta

        TOpt.Accessor _ field meta ->
            TOpt.Accessor A.zero field meta

        TOpt.Access record _ field meta ->
            TOpt.Access (ofExpr record) A.zero field meta

        TOpt.Update _ record fields meta ->
            TOpt.Update A.zero (ofExpr record) (ofFields fields) meta

        TOpt.Record fields meta ->
            TOpt.Record (Dict.map (\_ -> ofExpr) fields) meta

        TOpt.TrackedRecord _ fields meta ->
            TOpt.TrackedRecord A.zero (ofFields fields) meta

        TOpt.Unit _ ->
            expr

        TOpt.Tuple _ a b rest meta ->
            TOpt.Tuple A.zero (ofExpr a) (ofExpr b) (Maybe.map ofExpr rest) meta

        TOpt.Shader _ _ _ _ ->
            expr


{-| The names of the fields have positions too, although they are the keys.
-}
ofFields : Data.Map.Dict String (A.Located Name) (TOpt.Expr id) -> Data.Map.Dict String (A.Located Name) (TOpt.Expr id)
ofFields fields =
    Data.Map.foldl (\field value acc -> ( ofLocated field, ofExpr value ) :: acc) [] fields
        |> Data.Map.fromList A.toValue


ofDecider : TOpt.Decider (TOpt.Choice id) -> TOpt.Decider (TOpt.Choice id)
ofDecider decider =
    case decider of
        TOpt.Leaf (TOpt.Inline body) ->
            TOpt.Leaf (TOpt.Inline (ofExpr body))

        TOpt.Leaf (TOpt.Jump _) ->
            decider

        TOpt.Chain tests success failure ->
            TOpt.Chain tests (ofDecider success) (ofDecider failure)

        TOpt.FanOut path tests fallback ->
            TOpt.FanOut path (NE.map (Tuple.mapSecond ofDecider) tests) (ofDecider fallback)
