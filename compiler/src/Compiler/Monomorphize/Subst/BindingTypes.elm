module Compiler.Monomorphize.Subst.BindingTypes exposing (usesAtBindingType)

{-| In a typed graph each use of a local has the type of that use. For a `let` name with a polymorphic
type it is an instance, with type variables of its own: in

    let
        r =
            { fn = \x -> x }
    in
    r.fn 42

`r` is bound at `{ fn : a -> a }` and used at `{ fn : Int -> Int }`.

The substitution engine works the other way. It finds the type of a copy of a `let` definition by
giving types to the variables of the definition, and it learns them from the uses, which must therefore
have those same variables. This module rewrites the graph for it. The solver engine reads the graph as
it is.

@docs usesAtBindingType

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds exposing (MVarId)
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Data.Map
import Data.NonEmptyList as NE
import Dict exposing (Dict)


{-| The types that the local variables in scope are bound at.
-}
type alias Env =
    Dict Name (Can.Type MVarId)


{-| Returns the node with each use of a local variable given the type that the variable is bound at.
-}
usesAtBindingType : TOpt.Node MVarId -> TOpt.Node MVarId
usesAtBindingType node =
    case node of
        TOpt.Define expr deps meta ->
            TOpt.Define (inExpr Dict.empty expr) deps meta

        TOpt.TrackedDefine region expr deps meta ->
            TOpt.TrackedDefine region (inExpr Dict.empty expr) deps meta

        TOpt.Cycle names values functions deps ->
            TOpt.Cycle names (List.map (Tuple.mapSecond (inExpr Dict.empty)) values) (List.map (inDef Dict.empty) functions) deps

        _ ->
            node


inExpr : Env -> TOpt.Expr MVarId -> TOpt.Expr MVarId
inExpr env expr =
    case expr of
        TOpt.VarLocal name meta ->
            TOpt.VarLocal name (atBinding env name meta)

        TOpt.TrackedVarLocal region name meta ->
            TOpt.TrackedVarLocal region name (atBinding env name meta)

        TOpt.List region items meta ->
            TOpt.List region (List.map (inExpr env) items) meta

        TOpt.Function srcLambda params body meta ->
            TOpt.Function srcLambda params (inExpr (bindAll params env) body) meta

        TOpt.TrackedFunction srcLambda params body meta ->
            TOpt.TrackedFunction srcLambda params (inExpr (bindAll (List.map (Tuple.mapFirst A.toValue) params) env) body) meta

        TOpt.Call region func args meta ->
            TOpt.Call region (inExpr env func) (List.map (inExpr env) args) meta

        TOpt.TailCall name args meta ->
            TOpt.TailCall name (List.map (Tuple.mapSecond (inExpr env)) args) meta

        TOpt.If branches final meta ->
            TOpt.If (List.map (Tuple.mapBoth (inExpr env) (inExpr env)) branches) (inExpr env final) meta

        TOpt.Let grouping def body meta ->
            let
                newDef : TOpt.Def MVarId
                newDef =
                    inDef (bindGroup expr env) def
            in
            TOpt.Let grouping newDef (inExpr (bindDef newDef env) body) meta

        TOpt.Destruct ((TOpt.Destructor name _ destructorMeta) as destructor) body meta ->
            TOpt.Destruct destructor (inExpr (Dict.insert name destructorMeta.tipe env) body) meta

        TOpt.Case label root decider jumps meta ->
            TOpt.Case label root (inDecider env decider) (List.map (Tuple.mapSecond (inExpr env)) jumps) meta

        TOpt.Access record region field meta ->
            TOpt.Access (inExpr env record) region field meta

        TOpt.Update region record fields meta ->
            TOpt.Update region (inExpr env record) (Data.Map.map (\_ -> inExpr env) fields) meta

        TOpt.Record fields meta ->
            TOpt.Record (Dict.map (\_ -> inExpr env) fields) meta

        TOpt.TrackedRecord region fields meta ->
            TOpt.TrackedRecord region (Data.Map.map (\_ -> inExpr env) fields) meta

        TOpt.Tuple region a b c meta ->
            TOpt.Tuple region (inExpr env a) (inExpr env b) (Maybe.map (inExpr env) c) meta

        _ ->
            expr


{-| Rewrites a definition. One that only gives a local variable another name is then bound at the
type of that variable.
-}
inDef : Env -> TOpt.Def MVarId -> TOpt.Def MVarId
inDef env def =
    case def of
        TOpt.Def region name expr tipe ->
            let
                newExpr : TOpt.Expr MVarId
                newExpr =
                    inExpr env expr
            in
            case expr of
                TOpt.VarLocal _ _ ->
                    TOpt.Def region name newExpr (TOpt.typeOf newExpr)

                TOpt.TrackedVarLocal _ _ _ ->
                    TOpt.Def region name newExpr (TOpt.typeOf newExpr)

                _ ->
                    TOpt.Def region name newExpr tipe

        TOpt.TailDef region name params body tipe tvar ->
            TOpt.TailDef region name params (inExpr (bindAll (List.map (Tuple.mapFirst A.toValue) params) env) body) tipe tvar


inDecider : Env -> TOpt.Decider (TOpt.Choice MVarId) -> TOpt.Decider (TOpt.Choice MVarId)
inDecider env decider =
    case decider of
        TOpt.Leaf (TOpt.Inline expr) ->
            TOpt.Leaf (TOpt.Inline (inExpr env expr))

        TOpt.Leaf (TOpt.Jump _) ->
            decider

        TOpt.Chain tests yes no ->
            TOpt.Chain tests (inDecider env yes) (inDecider env no)

        TOpt.FanOut path tests fallback ->
            TOpt.FanOut path (NE.map (Tuple.mapSecond (inDecider env)) tests) (inDecider env fallback)


{-| Returns the meta of a use of `name`, with the type `name` is bound at. A name that `env` does not
have keeps the type it has.
-}
atBinding : Env -> Name -> TOpt.Meta MVarId -> TOpt.Meta MVarId
atBinding env name meta =
    case Dict.get name env of
        Just tipe ->
            { meta | tipe = tipe }

        Nothing ->
            meta


bindAll : List ( Name, Can.Type MVarId ) -> Env -> Env
bindAll params env =
    List.foldl (\( name, tipe ) acc -> Dict.insert name tipe acc) env params


bindDef : TOpt.Def MVarId -> Env -> Env
bindDef def env =
    case def of
        TOpt.Def _ name _ tipe ->
            Dict.insert name tipe env

        TOpt.TailDef _ name _ _ tipe _ ->
            Dict.insert name tipe env


{-| Adds the name that a `Let` defines. If the definition belongs with the next one, its right-hand side
can use that name too, and so on.
-}
bindGroup : TOpt.Expr MVarId -> Env -> Env
bindGroup expr env =
    case expr of
        TOpt.Let TOpt.WithNext def body _ ->
            bindGroup body (bindDef def env)

        TOpt.Let TOpt.Alone def _ _ ->
            bindDef def env

        _ ->
            env
