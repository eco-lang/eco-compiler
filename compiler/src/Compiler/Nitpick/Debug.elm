module Compiler.Nitpick.Debug exposing (hasDebugUses, typedDebugModules)

{-| Finds whether a module uses `Debug`, so that a build which forbids `Debug`
can reject it.

A use of a `Debug` function survives optimization as a `VarDebug` expression
(see `Compiler.IR.Optimized` and `Compiler.IR.Typed.Optimized`). `hasDebugUses`
searches one module's erased local graph for such an expression, for the
JavaScript path; `typedDebugModules` searches the typed graph the native path
builds, whose erased graphs are stubs. Both look looking inside every definition, port, recursive
group, nested expression and pattern-match decision tree. Nothing else counts:
kernel references, shaders and the nodes that carry no expression are never
reported.


# Detection

@docs hasDebugUses, typedDebugModules

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Optimized as Opt
import Compiler.IR.Typed.Optimized as TOpt
import Data.Map as EveryDict
import Data.Map.Utils as Map
import Data.NonEmptyList as NE
import Dict
import Maybe.Extra as Maybe



-- ====== HAS DEBUG USES ======


{-| Returns whether any node of the module's local graph contains a `VarDebug`
expression, that is, a use of any `Debug` function.
-}
hasDebugUses : Opt.LocalGraph -> Bool
hasDebugUses (Opt.LocalGraph _ graph _) =
    Map.any nodeHasDebug graph


{-| Returns whether a graph node contains a `VarDebug` expression. Constructor,
enum, box, link, effect manager and kernel nodes hold no expression and are
always `False`.
-}
nodeHasDebug : Opt.Node -> Bool
nodeHasDebug node =
    case node of
        Opt.Define expr _ ->
            hasDebug expr

        Opt.TrackedDefine _ expr _ ->
            hasDebug expr

        Opt.Ctor _ _ ->
            False

        Opt.Enum _ ->
            False

        Opt.Box ->
            False

        Opt.Link _ ->
            False

        Opt.Cycle _ vs fs _ ->
            List.any (Tuple.second >> hasDebug) vs || List.any defHasDebug fs

        Opt.Manager _ ->
            False

        Opt.Kernel _ _ ->
            False

        Opt.PortIncoming expr _ ->
            hasDebug expr

        Opt.PortOutgoing expr _ ->
            hasDebug expr


{-| Returns whether an expression contains a `VarDebug` anywhere inside it.
A shader is never searched.
-}
hasDebug : Opt.Expr -> Bool
hasDebug expression =
    case expression of
        Opt.Bool _ _ ->
            False

        Opt.Chr _ _ ->
            False

        Opt.Str _ _ ->
            False

        Opt.Int _ _ ->
            False

        Opt.Float _ _ ->
            False

        Opt.VarLocal _ ->
            False

        Opt.TrackedVarLocal _ _ ->
            False

        Opt.VarGlobal _ _ ->
            False

        Opt.VarEnum _ _ _ ->
            False

        Opt.VarBox _ _ ->
            False

        Opt.VarCycle _ _ _ ->
            False

        Opt.VarDebug _ _ _ _ ->
            True

        Opt.VarKernel _ _ _ _ ->
            False

        Opt.List _ exprs ->
            List.any hasDebug exprs

        Opt.Function _ expr ->
            hasDebug expr

        Opt.TrackedFunction _ expr ->
            hasDebug expr

        Opt.Call _ e es ->
            hasDebug e || List.any hasDebug es

        Opt.TailCall _ args ->
            List.any (Tuple.second >> hasDebug) args

        Opt.If conds finally ->
            List.any (\( c, e ) -> hasDebug c || hasDebug e) conds || hasDebug finally

        Opt.Let def body ->
            defHasDebug def || hasDebug body

        Opt.Destruct _ expr ->
            hasDebug expr

        Opt.Case _ _ d jumps ->
            deciderHasDebug d || List.any (Tuple.second >> hasDebug) jumps

        Opt.Accessor _ _ ->
            False

        Opt.Access r _ _ ->
            hasDebug r

        Opt.Update _ r fs ->
            hasDebug r || List.any hasDebug (EveryDict.values fs)

        Opt.Record fs ->
            List.any hasDebug (Dict.values fs)

        Opt.TrackedRecord _ fs ->
            List.any hasDebug (EveryDict.values fs)

        Opt.Unit ->
            False

        Opt.Tuple _ a b cs ->
            hasDebug a || hasDebug b || Maybe.unwrap False hasDebug cs

        Opt.Shader _ _ _ ->
            False


{-| Returns whether the body of a definition contains a `VarDebug`.
-}
defHasDebug : Opt.Def -> Bool
defHasDebug def =
    case def of
        Opt.Def _ _ expr ->
            hasDebug expr

        Opt.TailDef _ _ _ expr ->
            hasDebug expr


{-| Returns whether a decision tree contains a `VarDebug` in a branch body
written inline at a leaf. Jump leaves are `False` here; the bodies they jump to
are searched by `hasDebug` at the enclosing `Case`.
-}
deciderHasDebug : Opt.Decider Opt.Choice -> Bool
deciderHasDebug decider =
    case decider of
        Opt.Leaf (Opt.Inline expr) ->
            hasDebug expr

        Opt.Leaf (Opt.Jump _) ->
            False

        Opt.Chain _ success failure ->
            deciderHasDebug success || deciderHasDebug failure

        Opt.FanOut _ tests fallback ->
            List.any (Tuple.second >> deciderHasDebug) (NE.toList tests) || deciderHasDebug fallback



-- ====== TYPED GRAPHS ======


{-| Returns, sorted and without repeats, the modules of package `pkg` (the
project being built) whose nodes in the typed global graph contain a `VarDebug`
expression. Nodes of other packages, the dependencies, are not searched, as
`hasDebugUses`' callers do not search them either.
-}
typedDebugModules : Pkg.Name -> TOpt.GlobalGraph id -> List ModuleName.Raw
typedDebugModules pkg (TOpt.GlobalGraph nodes _ _ _) =
    EveryDict.foldl
        (\(TOpt.Global (ModuleName.Canonical home name) _) node acc ->
            if home == pkg && not (Dict.member name acc) && typedNodeHasDebug node then
                Dict.insert name () acc

            else
                acc
        )
        Dict.empty
        nodes
        |> Dict.keys


{-| Returns whether a typed graph node contains a `VarDebug` expression. Nodes
that carry no expression are always `False`.
-}
typedNodeHasDebug : TOpt.Node id -> Bool
typedNodeHasDebug node =
    case node of
        TOpt.Define expr _ _ ->
            typedHasDebug expr

        TOpt.TrackedDefine _ expr _ _ ->
            typedHasDebug expr

        TOpt.Ctor _ _ _ ->
            False

        TOpt.Enum _ _ ->
            False

        TOpt.Box _ ->
            False

        TOpt.Link _ ->
            False

        TOpt.Cycle _ vs fs _ ->
            List.any (Tuple.second >> typedHasDebug) vs || List.any typedDefHasDebug fs

        TOpt.Manager ->
            False

        TOpt.PortIncoming _ ->
            False

        TOpt.PortOutgoing _ ->
            False


{-| Returns whether a typed expression contains a `VarDebug` anywhere inside
it. A shader is never searched.
-}
typedHasDebug : TOpt.Expr id -> Bool
typedHasDebug expression =
    case expression of
        TOpt.Bool _ _ _ ->
            False

        TOpt.Chr _ _ _ ->
            False

        TOpt.Str _ _ _ ->
            False

        TOpt.Int _ _ _ _ ->
            False

        TOpt.Float _ _ _ ->
            False

        TOpt.VarLocal _ _ ->
            False

        TOpt.TrackedVarLocal _ _ _ ->
            False

        TOpt.VarGlobal _ _ _ ->
            False

        TOpt.VarEnum _ _ _ _ ->
            False

        TOpt.VarBox _ _ _ ->
            False

        TOpt.VarCycle _ _ _ _ ->
            False

        TOpt.VarDebug _ _ _ _ _ ->
            True

        TOpt.VarKernel _ _ _ _ _ ->
            False

        TOpt.List _ exprs _ ->
            List.any typedHasDebug exprs

        TOpt.Function _ _ expr _ ->
            typedHasDebug expr

        TOpt.TrackedFunction _ _ expr _ ->
            typedHasDebug expr

        TOpt.Call _ e es _ ->
            typedHasDebug e || List.any typedHasDebug es

        TOpt.TailCall _ args _ ->
            List.any (Tuple.second >> typedHasDebug) args

        TOpt.If conds finally _ ->
            List.any (\( c, e ) -> typedHasDebug c || typedHasDebug e) conds || typedHasDebug finally

        TOpt.Let def body _ ->
            typedDefHasDebug def || typedHasDebug body

        TOpt.Destruct _ expr _ ->
            typedHasDebug expr

        TOpt.Case _ _ d jumps _ ->
            typedDeciderHasDebug d || List.any (Tuple.second >> typedHasDebug) jumps

        TOpt.Accessor _ _ _ ->
            False

        TOpt.Access r _ _ _ ->
            typedHasDebug r

        TOpt.Update _ r fs _ ->
            typedHasDebug r || List.any typedHasDebug (EveryDict.values fs)

        TOpt.Record fs _ ->
            List.any typedHasDebug (Dict.values fs)

        TOpt.TrackedRecord _ fs _ ->
            List.any typedHasDebug (EveryDict.values fs)

        TOpt.Unit _ ->
            False

        TOpt.Tuple _ a b cs _ ->
            typedHasDebug a || typedHasDebug b || Maybe.unwrap False typedHasDebug cs

        TOpt.Shader _ _ _ _ ->
            False


{-| Returns whether the body of a typed definition contains a `VarDebug`.
-}
typedDefHasDebug : TOpt.Def id -> Bool
typedDefHasDebug def =
    case def of
        TOpt.Def _ _ expr _ ->
            typedHasDebug expr

        TOpt.TailDef _ _ _ expr _ _ ->
            typedHasDebug expr


{-| Returns whether a typed decision tree contains a `VarDebug` in a branch
body written inline at a leaf; jump bodies are searched at the enclosing
`Case`, as `deciderHasDebug` does.
-}
typedDeciderHasDebug : TOpt.Decider (TOpt.Choice id) -> Bool
typedDeciderHasDebug decider =
    case decider of
        TOpt.Leaf (TOpt.Inline expr) ->
            typedHasDebug expr

        TOpt.Leaf (TOpt.Jump _) ->
            False

        TOpt.Chain _ success failure ->
            typedDeciderHasDebug success || typedDeciderHasDebug failure

        TOpt.FanOut _ tests fallback ->
            List.any (Tuple.second >> typedDeciderHasDebug) (NE.toList tests) || typedDeciderHasDebug fallback
