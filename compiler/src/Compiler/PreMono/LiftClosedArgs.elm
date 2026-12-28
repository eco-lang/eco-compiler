module Compiler.PreMono.LiftClosedArgs exposing
    ( Metrics
    , census
    )

{-| Whether it is worth lifting closed lambda arguments to top-level globals
depends on how many a program has. This module counts them. It changes nothing
in the graph: `census` only reports.

**The transform being measured.** A lambda literal passed as an argument to a
global or a kernel would become a top-level `Define` under a fresh global name,
and the argument would become a reference to that global. The lambda-set
analysis could then know the function by the global's name. Lifting is only
straightforward for a _closed_ lambda, one with no free local names: a
capturing lambda would need its captures turned into parameters, which changes
what the callee is passed, so capturing lambdas are counted but never
considered liftable.

**What is counted.** A _candidate_ is a `Function` or `TrackedFunction` literal
appearing directly as an argument of a call whose callee is a `VarGlobal` or a
`VarKernel`. Candidates split into `capturing` and `closed`. A closed candidate
is declined first by where it sits: inside a `TailDef` body, even one within a
`Cycle` node, or otherwise in a `Cycle` node. A closed candidate in neither is
declined when its body names a `VarCycle`, and then when the callee is
_loopifiable_. Whatever is left is `liftable`. `Metrics` states the arithmetic.

**Loopifiable callees.** After monomorphization,
`Compiler.MonoOpt.InlineSimplify` turns some calls that pass a lambda literal to
a tail-recursive function into local loops. It looks for the literal itself, which
lifting would remove. Before monomorphization such callees can only be
approximated: a global counts as loopifiable when it is recursive and declares a
function-typed parameter. Recursion is judged by membership of a cyclic strongly
connected component of the dependency graph, membership of a `Cycle` node as a
function, a reference to itself in its body, or any `TailCall` in its body. The
last test also takes in a definition that is not itself recursive but contains a
local tail-recursive function.

**Free locals.** A lambda is closed when `Compiler.IR.Typed.FreeLocals.freeLocals`
finds no local name it uses without binding.

@docs Metrics
@docs census

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.FreeLocals exposing (children, freeLocals)
import Compiler.IR.Typed.Optimized as TOpt
import Data.Graph as Graph
import Data.Map as Dict
import Data.Set as EverySet
import Dict as CoreDict
import Maybe.Extra as Maybe



-- ============================================================================
-- ====== METRICS ======
-- ============================================================================


{-| The census's counts of lambda arguments, each candidate counted once.

`candidates = closed + capturing`, and
`closed = liftable + declinedCycle + declinedTailDef + declinedVarCycle +
declinedLoopifiable`.

`byCallee` and `byCalleeLoopifiable` break `liftable` and
`declinedLoopifiable` down by callee, keyed by the global's comparable name or,
for a kernel, `home.name`. `lambdasSeen` and `callsSeen` count every lambda and
every `Call` walked, whatever its position; a `TailCall` is not a `Call`.
`recursiveGlobals` and `loopifiableGlobals` are the sizes of the two indexes behind
the loopifiable test, so that a zero `declinedLoopifiable` can be told apart
from an empty index.

-}
type alias Metrics =
    { candidates : Int
    , closed : Int
    , capturing : Int

    -- How the closed candidates were classified
    , declinedCycle : Int
    , declinedTailDef : Int
    , declinedVarCycle : Int
    , declinedLoopifiable : Int
    , liftable : Int

    -- Per-callee breakdowns
    , byCallee : CoreDict.Dict String Int
    , byCalleeLoopifiable : CoreDict.Dict String Int

    -- Totals over the whole walk
    , lambdasSeen : Int
    , callsSeen : Int

    -- Index sizes
    , recursiveGlobals : Int
    , loopifiableGlobals : Int
    }


{-| The metrics before anything has been counted: every count zero and both
breakdowns empty.
-}
emptyMetrics : Metrics
emptyMetrics =
    { candidates = 0
    , closed = 0
    , capturing = 0
    , declinedCycle = 0
    , declinedTailDef = 0
    , declinedVarCycle = 0
    , declinedLoopifiable = 0
    , liftable = 0
    , byCallee = CoreDict.empty
    , byCalleeLoopifiable = CoreDict.empty
    , lambdasSeen = 0
    , callsSeen = 0
    , recursiveGlobals = 0
    , loopifiableGlobals = 0
    }


{-| The kind of code the walk is currently inside, which decides whether a closed
lambda found there could be lifted at all.

`InDefine` is the body of a `Define` or `TrackedDefine`, the only scope in which
a closed lambda can be liftable.

`InCycle` is a member of a `Cycle` node, a value or a function that is no `TailDef`.

`InTailDef` is the body of a `TailDef`, either a `Cycle` member or one bound by a
`let` in any of the three scopes.

-}
type Scope
    = InDefine
    | InCycle
    | InTailDef


{-| The state threaded through the walk: the counts so far, the current scope,
and the set of loopifiable callees, keyed as `byCallee` is.
-}
type alias Ctx =
    { metrics : Metrics
    , scope : Scope
    , loopifiable : CoreDict.Dict String ()
    }



-- ============================================================================
-- ====== ENTRY POINT ======
-- ============================================================================


{-| Returns the counts for the candidates in `graph`, classified as the module
docstring describes. The graph is only read.

`Define`, `TrackedDefine` and `Cycle` nodes are walked. The other kinds, ports
among them, hold no expression.

-}
census : TOpt.GlobalGraph TypeIds.MVarId -> Metrics
census ((TOpt.GlobalGraph nodes _ _ _) as graph) =
    let
        rec =
            recursiveNames graph

        loopifiable =
            buildLoopifiable rec graph

        ctx0 : Ctx
        ctx0 =
            { metrics =
                { emptyMetrics
                    | recursiveGlobals = CoreDict.size rec
                    , loopifiableGlobals = CoreDict.size loopifiable
                }
            , scope = InDefine
            , loopifiable = loopifiable
            }
    in
    (Dict.foldl (\_ node c -> walkNode c node) ctx0 nodes).metrics


{-| Returns `ctx` with every expression in `node` walked under the node's scope.
A `Cycle`'s values and functions are walked as `InCycle`, except that a
function which is a `TailDef` is walked as `InTailDef`.
-}
walkNode : Ctx -> TOpt.Node TypeIds.MVarId -> Ctx
walkNode ctx node =
    case node of
        TOpt.Define body _ _ ->
            walk { ctx | scope = InDefine } body

        TOpt.TrackedDefine _ body _ _ ->
            walk { ctx | scope = InDefine } body

        TOpt.Cycle _ valueDefs funcDefs _ ->
            let
                ctxV =
                    List.foldl (\( _, e ) c -> walk { c | scope = InCycle } e) ctx valueDefs
            in
            List.foldl (\d c -> walkDef { c | scope = InCycle } d) ctxV funcDefs

        _ ->
            ctx



-- ============================================================================
-- ====== THE WALK ======
-- ============================================================================


{-| Returns `ctx` with the `Call`s and lambdas in `expr` counted, and the lambda
arguments of those `Call`s classified whose callee has a `calleeName`.

The whole expression is walked, callee and arguments included, so a call
nested inside a lambda argument is classified too. A `let`-bound `TailDef`'s
body is walked as `InTailDef`, and the scope is restored for the `let` body.

-}
walk : Ctx -> TOpt.Expr TypeIds.MVarId -> Ctx
walk ctx expr =
    case expr of
        TOpt.Call _ callee args _ ->
            let
                ctx1 =
                    bumpCalls ctx

                ctx2 =
                    case calleeName callee of
                        Just name ->
                            List.foldl (\a c -> classifyArg name c a) ctx1 args

                        Nothing ->
                            ctx1
            in
            List.foldl (\e c -> walk c e) (walk ctx2 callee) args

        TOpt.Let _ (TOpt.TailDef _ _ _ tailBody _ _) body _ ->
            let
                ctxT =
                    walk { ctx | scope = InTailDef } tailBody
            in
            walk { ctxT | scope = ctx.scope } body

        TOpt.Function _ _ body _ ->
            walk (bumpLambdas ctx) body

        TOpt.TrackedFunction _ _ body _ ->
            walk (bumpLambdas ctx) body

        _ ->
            List.foldl (\e c -> walk c e) ctx (children expr)


{-| Returns `ctx` with `arg` classified if it is a lambda literal, and unchanged
otherwise. `calleeKey` names the callee for the per-callee breakdowns.
-}
classifyArg : String -> Ctx -> TOpt.Expr TypeIds.MVarId -> Ctx
classifyArg calleeKey ctx arg =
    case arg of
        TOpt.Function _ _ body _ ->
            classifyLambda calleeKey ctx arg body

        TOpt.TrackedFunction _ _ body _ ->
            classifyLambda calleeKey ctx arg body

        _ ->
            ctx


{-| Returns `ctx` with the lambda `lam`, whose body is `body`, counted as a
candidate and as exactly one of capturing, declined for one reason, or
liftable. For a closed lambda, where it sits decides first, then `VarCycle`, then
the callee, as the module docstring describes.
-}
classifyLambda : String -> Ctx -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Ctx
classifyLambda calleeKey ctx lam body =
    let
        m0 =
            ctx.metrics

        m1 =
            { m0 | candidates = m0.candidates + 1 }
    in
    if not (CoreDict.isEmpty (freeLocals lam)) then
        { ctx | metrics = { m1 | capturing = m1.capturing + 1 } }

    else
        let
            m2 =
                { m1 | closed = m1.closed + 1 }
        in
        case ctx.scope of
            InCycle ->
                { ctx | metrics = { m2 | declinedCycle = m2.declinedCycle + 1 } }

            InTailDef ->
                { ctx | metrics = { m2 | declinedTailDef = m2.declinedTailDef + 1 } }

            InDefine ->
                if namesCycle body then
                    { ctx | metrics = { m2 | declinedVarCycle = m2.declinedVarCycle + 1 } }

                else if CoreDict.member calleeKey ctx.loopifiable then
                    { ctx
                        | metrics =
                            { m2
                                | declinedLoopifiable = m2.declinedLoopifiable + 1
                                , byCalleeLoopifiable = bump calleeKey m2.byCalleeLoopifiable
                            }
                    }

                else
                    { ctx
                        | metrics =
                            { m2
                                | liftable = m2.liftable + 1
                                , byCallee = bump calleeKey m2.byCallee
                            }
                    }


{-| Returns `ctx` with the body of the definition `def` walked, as `InTailDef`
when it is a `TailDef` and in the current scope otherwise.
-}
walkDef : Ctx -> TOpt.Def TypeIds.MVarId -> Ctx
walkDef ctx def =
    case def of
        TOpt.Def _ _ body _ ->
            walk ctx body

        TOpt.TailDef _ _ _ body _ _ ->
            walk { ctx | scope = InTailDef } body


{-| Returns `ctx` with one more lambda seen.
-}
bumpLambdas : Ctx -> Ctx
bumpLambdas ctx =
    let
        m =
            ctx.metrics
    in
    { ctx | metrics = { m | lambdasSeen = m.lambdasSeen + 1 } }


{-| Returns `ctx` with one more call seen.
-}
bumpCalls : Ctx -> Ctx
bumpCalls ctx =
    let
        m =
            ctx.metrics
    in
    { ctx | metrics = { m | callsSeen = m.callsSeen + 1 } }


{-| Returns `d` with the count at `k` raised by one, starting from zero.
-}
bump : String -> CoreDict.Dict String Int -> CoreDict.Dict String Int
bump k d =
    CoreDict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d


{-| Returns whether `expr` contains a `VarCycle` anywhere.

A `VarCycle` refers to a value defined in a `Cycle` node. A `VarGlobal` that names
a recursive function does not count here.

-}
namesCycle : TOpt.Expr TypeIds.MVarId -> Bool
namesCycle expr =
    case expr of
        TOpt.VarCycle _ _ _ _ ->
            True

        _ ->
            List.any namesCycle (children expr)


{-| Returns the key a callee is counted under: the comparable name of a
`VarGlobal`, or `home.name` for a `VarKernel`. Any other callee gives
`Nothing`, and its arguments are not classified.
-}
calleeName : TOpt.Expr TypeIds.MVarId -> Maybe String
calleeName func =
    case func of
        TOpt.VarGlobal _ g _ ->
            Just (TOpt.toComparableGlobal g)

        TOpt.VarKernel _ _ home name _ ->
            Just (home ++ "." ++ name)

        _ ->
            Nothing



-- ============================================================================
-- ====== LOOPIFIABLE CALLEES ======
-- ============================================================================


{-| Returns the keys of the globals in the graph that are loopifiable: those in
`rec`, the recursive globals, that declare a function-typed parameter.

This approximates the callees that `Compiler.MonoOpt.InlineSimplify` can turn into
local loops. It chooses them among specializations, which do not exist before
monomorphization. A `Cycle` is entered under its function members, not under its
own key.

-}
buildLoopifiable : CoreDict.Dict String () -> TOpt.GlobalGraph TypeIds.MVarId -> CoreDict.Dict String ()
buildLoopifiable rec (TOpt.GlobalGraph nodes _ _ _) =
    Dict.foldl
        (\g node acc ->
            List.foldl
                (\( key, hasFn ) a ->
                    if hasFn && CoreDict.member key rec then
                        CoreDict.insert key () a

                    else
                        a
                )
                acc
                (nodeFunctionParams g node)
        )
        CoreDict.empty
        nodes


{-| Returns the keys of the definitions in `node`, stored under `g`, each paired with
whether it declares a function-typed parameter.

A `Cycle` gives one entry per function member, keyed by the member's own global,
because that is what call sites name. A `TailDef` member is tested on its
argument types. Nodes other than `Define`, `TrackedDefine` and `Cycle` give
nothing.

-}
nodeFunctionParams : TOpt.Global -> TOpt.Node TypeIds.MVarId -> List ( String, Bool )
nodeFunctionParams g node =
    case node of
        TOpt.Define body _ meta ->
            [ ( TOpt.toComparableGlobal g, bodyHasFunctionParam body meta.tipe ) ]

        TOpt.TrackedDefine _ body _ meta ->
            [ ( TOpt.toComparableGlobal g, bodyHasFunctionParam body meta.tipe ) ]

        TOpt.Cycle _ _ funcDefs _ ->
            List.map
                (\d ->
                    ( TOpt.toComparableGlobal (memberGlobal g d)
                    , case d of
                        TOpt.Def _ _ body tipe ->
                            bodyHasFunctionParam body tipe

                        TOpt.TailDef _ _ args _ _ _ ->
                            List.any (\( _, t ) -> isArrow t) args
                    )
                )
                funcDefs

        _ ->
            []


{-| Returns whether any of the parameters `body` declares has a function type in
`tipe`.

Only as many arrows of `tipe` are examined as `body` has parameters, so an arrow
in the result of a function returning a function does not count. A body that
is not a lambda has no parameters and gives `False`.

-}
bodyHasFunctionParam : TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Bool
bodyHasFunctionParam body tipe =
    let
        arity =
            case body of
                TOpt.Function _ params _ _ ->
                    List.length params

                TOpt.TrackedFunction _ params _ _ ->
                    List.length params

                _ ->
                    0
    in
    anyParamIsArrow arity tipe


{-| Returns whether any of the first `n` parameter types of `tipe` is a function
type. Only `Filled` aliases are looked through; any other type ends the search.
-}
anyParamIsArrow : Int -> Can.Type TypeIds.MVarId -> Bool
anyParamIsArrow n tipe =
    if n <= 0 then
        False

    else
        case tipe of
            Can.TLambda _ from to ->
                isArrow from || anyParamIsArrow (n - 1) to

            Can.TAlias _ _ _ (Can.Filled actual) ->
                anyParamIsArrow n actual

            _ ->
                False


{-| Returns whether `tipe` is a function type, looking through `Filled` aliases
but not `Holey` ones.
-}
isArrow : Can.Type TypeIds.MVarId -> Bool
isArrow tipe =
    case tipe of
        Can.TLambda _ _ _ ->
            True

        Can.TAlias _ _ _ (Can.Filled actual) ->
            isArrow actual

        _ ->
            False


{-| Returns the keys of the recursive globals in the graph.

A global is recursive when it is in a cyclic strongly connected component of
the dependency graph, when it is a `Cycle` node or one of its function
members, or when it is a `Define` or `TrackedDefine` whose body `loops`. The
dependency graph is not enough, because the dependency sets of a decoded graph are
empty.

-}
recursiveNames : TOpt.GlobalGraph TypeIds.MVarId -> CoreDict.Dict String ()
recursiveNames (TOpt.GlobalGraph nodes _ _ _) =
    let
        depsOf node =
            case node of
                TOpt.Define _ deps _ ->
                    deps

                TOpt.TrackedDefine _ _ deps _ ->
                    deps

                TOpt.Cycle _ _ _ deps ->
                    deps

                _ ->
                    EverySet.empty

        edges =
            Dict.foldl
                (\g node acc ->
                    ( TOpt.toComparableGlobal g
                    , TOpt.toComparableGlobal g
                    , List.map TOpt.toComparableGlobal
                        (EverySet.toList (depsOf node))
                    )
                        :: acc
                )
                []
                nodes

        inCycle =
            List.foldl
                (\scc acc ->
                    case scc of
                        Graph.CyclicSCC key keys ->
                            List.foldl (\k a -> CoreDict.insert k () a) acc (key :: keys)

                        Graph.AcyclicSCC _ ->
                            acc
                )
                CoreDict.empty
                (Graph.stronglyConnComp edges)

        structural =
            Dict.foldl
                (\g node acc ->
                    case node of
                        TOpt.Cycle _ _ funcDefs _ ->
                            -- Call sites name the members, not the cycle's own key.
                            List.foldl
                                (\d a -> CoreDict.insert (TOpt.toComparableGlobal (memberGlobal g d)) () a)
                                (CoreDict.insert (TOpt.toComparableGlobal g) () acc)
                                funcDefs

                        TOpt.Define body _ _ ->
                            if loops g body then
                                CoreDict.insert (TOpt.toComparableGlobal g) () acc

                            else
                                acc

                        TOpt.TrackedDefine _ body _ _ ->
                            if loops g body then
                                CoreDict.insert (TOpt.toComparableGlobal g) () acc

                            else
                                acc

                        _ ->
                            acc
                )
                CoreDict.empty
                nodes
    in
    CoreDict.union inCycle structural


{-| Returns whether `body` refers to the global `g` or contains a `TailCall`.

The `TailCall` can belong to a tail-recursive function bound by a `let` in `body`,
so the result can be `True` when `g` never calls itself.

-}
loops : TOpt.Global -> TOpt.Expr TypeIds.MVarId -> Bool
loops g body =
    namesGlobal g body || hasTailCall body


{-| Returns whether `expr` contains a `TailCall` anywhere.
-}
hasTailCall : TOpt.Expr TypeIds.MVarId -> Bool
hasTailCall expr =
    case expr of
        TOpt.TailCall _ _ _ ->
            True

        _ ->
            List.any hasTailCall (children expr)


{-| Returns the global of the `Cycle` member `def`: the cycle node's home
module with the definition's name.
-}
memberGlobal : TOpt.Global -> TOpt.Def TypeIds.MVarId -> TOpt.Global
memberGlobal (TOpt.Global home _) def =
    case def of
        TOpt.Def _ name _ _ ->
            TOpt.Global home name

        TOpt.TailDef _ name _ _ _ _ ->
            TOpt.Global home name


{-| Returns whether `expr` refers to the global `g`, as a `VarGlobal`,
`VarEnum`, `VarBox` or `VarCycle`.
-}
namesGlobal : TOpt.Global -> TOpt.Expr TypeIds.MVarId -> Bool
namesGlobal ((TOpt.Global home name) as g) expr =
    case expr of
        TOpt.VarGlobal _ g2 _ ->
            TOpt.compareGlobal g g2 == EQ

        TOpt.VarCycle _ home2 name2 _ ->
            home2 == home && name2 == name

        TOpt.VarEnum _ g2 _ _ ->
            TOpt.compareGlobal g g2 == EQ

        TOpt.VarBox _ g2 _ ->
            TOpt.compareGlobal g g2 == EQ

        _ ->
            List.any (namesGlobal g) (children expr)
