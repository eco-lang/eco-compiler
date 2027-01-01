module Compiler.PreMono.EtaExpand exposing
    ( Metrics, emptyMetrics
    , run, runWith, runWithFacts
    , Beside, nothingBeside, besideOf, functionsOf, unsaid
    , Tables, tablesOf, runWithTables
    )

{-| A definition can be written with fewer parameters than its type has arrows,
and so can a lambda passed to a function. The body then returns a function, often
as a _partial application_ (PAP), a call with fewer arguments than the function
called takes parameters, and that makes it harder for later passes to see which
function is applied to what. This pass, which works before monomorphization, adds
the missing parameters where the work this could repeat is cheap.

The motivating case is a state monad. With `IO a` an alias for
`State -> ( State, a )`, `andThen` is defined with all three parameters, the
callback, the action and the state, but a caller writes
`prog = tick |> IO.andThen (\x -> ...)` at the alias's arity. Its body is a call
of `andThen` with two of three arguments. With the state added to `prog` and to
the callback, the same program is a saturated call of `andThen`, with a lambda in
the callback position and a global in the action position.

Three terms are used throughout. The _declared arity_ of a type is the number
of arrows along its result side, its _spine_, once aliases are expanded. The
_syntactic arity_ of a body is the number of parameters it actually writes. The
_deficit_ is declared minus syntactic.

There are two rules.

  - The definition rule: a `Define`, a `TrackedDefine` or a `Def` of a `Cycle`
    whose type has a deficit gains that many fresh `_eta<n>` parameters,
    appended to its lambda, or in a new wrapper lambda around a body that is not
    a lambda. Its body is applied to them.
  - The continuation rule: a lambda literal that is an argument in a call of a
    `VarGlobal`, a `VarCycle` or a kernel gains the deficit between its own
    parameters and the type that the callee's reference expects at that
    position. It is applied inside the bodies of definitions, `let` definitions
    included.

The new application is then normalised by `apply`: merged into an
under-applied call of a global whose arity is known, pushed through `Let`,
`Destruct`, `If` and `Case`, and beta-reduced into a lambda by let-binding.

Both rules are guarded by a cheapness gate, `cheap`. Expansion moves the work
done before the new parameters from the making of the function value to each call
of it. That is harmless when the work only builds the PAP or closure that would
be applied anyway, and costly for `d = let big = expensive in \s -> ...`. The
gate does not look inside a lambda, so making a closure passes. A PAP of a global
whose arity is known passes when its arguments do. A call of a global with all its
arguments passes only when the callee's body is no larger than `etaThreshold`.

Some definitions are left alone by the definition rule whatever their deficit. A
body that is a bare `VarKernel` is a kernel alias, and later passes recognise a
kernel alias by that shape. A body that is a bare constructor reference is a
constructor alias, and expanding it would let later inlining put the constructor
in place of the global, whose name later passes may look for. `TailDef`s and the
values of a `Cycle` are only counted, and `let` definitions are not considered.
The flags init (`EntryPrep.flagsDecoderName`) and, when the `etaOnly` list is not
empty, the globals it does not cover are not walked at all. Neither rule makes a
function of more than `HeapLimits.maxStageArity` parameters.

How far new arguments may be merged into a call is the subtle part. A callee's
type cannot say how many parameters the callee itself takes, because its arrows
also include those of the function it may return. So the bound is the parameter
count the callee is predicted to have after this pass (`Gate`), worked out once
before rewriting and capped by the declared arity of the reference's own type.

The code this pass builds is given its ids by `Fresh.mintNewNode`. The types of
the new parameters and of the new application have their arrow slots cleared
first, so that they get arrow ids of their own. A new wrapper lambda gets a fresh
lambda id, and a lambda that gains parameters keeps its id.

With `etaExpand` off, `run` returns the graph it was given, but still does the
rewrite for its metrics.

@docs Metrics, emptyMetrics
@docs run, runWith, runWithFacts
@docs Beside, nothingBeside, besideOf, functionsOf, unsaid
@docs Tables, tablesOf, runWithTables

-}

import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Runtime.HeapLimits as HeapLimits
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.Stub as Stub
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.PreMono.Fresh as Fresh
import Data.Map as Dict
import Data.NonEmptyList as NE
import Dict as CoreDict
import Kv exposing (Kv)
import Maybe.Extra as Maybe



-- ============================================================================
-- ====== METRICS ======
-- ============================================================================


{-| Counters describing what one run of the pass found and did, reported whether
or not the rewrite is kept.

`bodiesSeen` counts the bodies walked, so a zero there means the pass reached
nothing, as distinct from refusing everything. `defs` and `cycleDefs` count
definition-rule expansions at top level and in cycles, and `conts` continuation
expansions. `merged` counts the calls that took new arguments, and `pushed` the
`let`s, destructurings, `if`s, `case`s and lambdas that the arguments were moved
into. `tailDef` and `cycleValue` count tail-recursive functions and values of a
cycle that have a deficit, which is never filled.

`notCheap` counts the definitions and lambda arguments that the cheapness gate
refused. `noDeficit`, `noSpine` (a type that is not a function), `kernelAlias` and
`ctorAlias` count definitions only, by the reason they were declined. `byName`
(expansions) and `notCheapByName` are keyed by the definition being expanded (its
comparable global, or its bare name for a function of a cycle) or, for a
continuation, by the callee whose argument it is. Both are filled only with
`report` on.

-}
type alias Metrics =
    { defs : Int
    , cycleDefs : Int
    , conts : Int
    , merged : Int
    , pushed : Int
    , notCheap : Int
    , noDeficit : Int
    , noSpine : Int
    , tailDef : Int
    , cycleValue : Int
    , kernelAlias : Int
    , ctorAlias : Int
    , bodiesSeen : Int

    -- Deficit histogram (1, 2, 3 or more) over the sites that passed the
    -- arity tests, whether or not they were then expanded.
    , deficit1 : Int
    , deficit2 : Int
    , deficit3 : Int

    -- Sites the cheapness gate admitted, out of those it judged.
    , cheapYes : Int
    , cheapSeen : Int
    , byName : CoreDict.Dict String Int
    , notCheapByName : CoreDict.Dict String Int

    -- Definitions whose body type has fewer arrows than the node type's
    -- deficit; declined rather than mis-typed.
    , noPeel : Int

    -- Sites whose expanded parameter count would exceed
    -- `HeapLimits.maxStageArity`.
    , declinedArityCap : Int
    }


{-| Metrics with every counter zero and both name tallies empty.
-}
emptyMetrics : Metrics
emptyMetrics =
    { defs = 0
    , cycleDefs = 0
    , conts = 0
    , merged = 0
    , pushed = 0
    , notCheap = 0
    , noDeficit = 0
    , noSpine = 0
    , tailDef = 0
    , cycleValue = 0
    , kernelAlias = 0
    , ctorAlias = 0
    , bodiesSeen = 0
    , deficit1 = 0
    , deficit2 = 0
    , deficit3 = 0
    , cheapYes = 0
    , cheapSeen = 0
    , byName = CoreDict.empty
    , notCheapByName = CoreDict.empty
    , noPeel = 0
    , declinedArityCap = 0
    }


{-| The state threaded through the rewrite: the id-minting state, the metrics,
the next `_eta<n>` number, the read-only `Gate`, the name definition-rule
expansions are attributed to, and the `etaOnly` allow-list. `reportOn`, the
config's `report`, decides whether the name tallies are filled; with it off
`who` stays empty for top-level definitions.
-}
type alias Ctx =
    { state : AssignMVarIds.GlobalMVarState
    , metrics : Metrics
    , fresh : Int
    , perDefinition : Bool -- `_eta<n>` counted per node rather than per run

    -- A call of a global with no arity here is neither judged cheap nor merged into.
    , gate : Gate
    , who : String
    , only : List String
    , reportOn : Bool
    }



-- ============================================================================
-- ====== ENTRY POINT ======
-- ============================================================================


{-| Eta-expands the definitions and lambda arguments of `graph` that the two
rules admit, returning the rewritten graph, the advanced id-minting state and the
metrics. The `_eta<n>` parameters are numbered through the whole graph.

When `etaExpand` is off the rewrite is still computed for its metrics, but the
original `graph` and `state` are returned.

-}
run :
    Config.InlineConfig
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
run =
    runWith False


{-| Does what `run` does, but restarts the `_eta<n>` numbers at 0 in each node
when `perDefinition` is set, so that the names in a node do not depend on the
nodes before it. The names made for one node are still distinct, but the same
names can occur in different nodes.
-}
runWith :
    Bool
    -> Config.InlineConfig
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
runWith perDefinition cfg state graph =
    let
        done : { graph : TOpt.GlobalGraph TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState, metrics : Metrics, facts : TOpt.Global -> List Int }
        done =
            runWithFacts perDefinition cfg state graph
    in
    ( done.graph, done.state, done.metrics )


{-| `runWith`, and `facts`: everything the rewrite of a body reads of another
global it names, as numbers. Two programs in which a definition and the facts of
the globals it names are the same get the same rewrite of it. They are its
parameter count before and after the pass, whether its body is within the cost
threshold, the same for a kernel alias, and whether it is a constructor.
-}
runWithFacts :
    Bool
    -> Config.InlineConfig
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> { graph : TOpt.GlobalGraph TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState, metrics : Metrics, facts : TOpt.Global -> List Int }
runWithFacts perDefinition cfg state graph =
    runWithTables (tablesOf nothingBeside cfg graph) perDefinition cfg state graph


{-| What the pass has to know of the definitions whose bodies are not loaded
(`AssignMVarIds.Outside`): the `Callee` of each as its body is written, and its number of
parameters after this pass. A constructor, and a definition whose body is one leaf, has a
node in the graph and is not in here.
-}
type alias Beside =
    { callees : List ( TOpt.Global, Callee )
    , after : List ( TOpt.Global, Int )
    }


nothingBeside : Beside
nothingBeside =
    { callees = [], after = [] }


{-| Returns what the pass has to know of these definitions, given the number of parameters
after the pass of those that the stub does not say it of: a definition that declares more
parameters than its body writes is expanded or not by what the body does. `Err` has the
first one of which that is not given.
-}
besideOf : (TOpt.Global -> Maybe Int) -> AssignMVarIds.Outside TypeIds.MVarId -> Result TOpt.Global Beside
besideOf afterOf outside =
    let
        add : ( TOpt.Global, Can.Type TypeIds.MVarId, Callee ) -> Result TOpt.Global Beside -> Result TOpt.Global Beside
        add (( g, _, callee ) as definition) =
            Result.andThen
                (\acc ->
                    let
                        known : Maybe Int
                        known =
                            if isSaid definition then
                                Just callee.arity

                            else
                                afterOf g
                    in
                    case known of
                        Just after ->
                            Ok { callees = ( g, callee ) :: acc.callees, after = ( g, after ) :: acc.after }

                        Nothing ->
                            Err g
                )
    in
    Dict.foldl (\g shape acc -> List.foldl add acc (functionsOf g shape)) (Ok nothingBeside) outside


{-| Returns the definitions of a node of which its stub does not say how many parameters they
have after the pass.
-}
unsaid : TOpt.Global -> Stub.Shape TypeIds.MVarId -> List TOpt.Global
unsaid g shape =
    functionsOf g shape
        |> List.filterMap
            (\(( named, _, _ ) as definition) ->
                if isSaid definition then
                    Nothing

                else
                    Just named
            )


{-| Tells whether the pass cannot change the number of parameters of a definition: it writes
as many as its type has.
-}
isSaid : ( TOpt.Global, Can.Type TypeIds.MVarId, Callee ) -> Bool
isSaid ( _, tipe, callee ) =
    declaredArity tipe <= callee.arity


{-| Returns the definitions with a body in a node that `buildIndex` has an entry for, each
with its type and its `Callee`. The values of a cycle have none.
-}
functionsOf : TOpt.Global -> Stub.Shape TypeIds.MVarId -> List ( TOpt.Global, Can.Type TypeIds.MVarId, Callee )
functionsOf ((TOpt.Global home _) as g) shape =
    case shape of
        Stub.Body definition ->
            [ ( g, definition.tipe, definition.callee ) ]

        Stub.Group cycle ->
            List.map (\member -> ( TOpt.Global home member.name, member.tipe, member.callee )) cycle.functions

        Stub.Whole _ ->
            []


{-| What the pass looks up of the whole program: of each global its number of parameters before the pass, in `written`, and after it,
in `after`, and in both the cost of its body, that of an alias and whether it is a constructor.
-}
type Tables
    = Tables { written : Gate, after : Gate }


{-| Returns the tables of a program, from a graph without the definitions that `beside` is about.
-}
tablesOf : Beside -> Config.InlineConfig -> TOpt.GlobalGraph TypeIds.MVarId -> Tables
tablesOf beside cfg graph =
    let
        index : Kv TOpt.Global Callee
        index =
            List.foldl (\( g, callee ) acc -> Kv.insert g callee acc) (buildIndex graph) beside.callees

        -- Syntactic arities, straight off the graph.
        gate0 : Gate
        gate0 =
            { threshold = cfg.etaThreshold
            , arity = Kv.map (\_ c -> c.arity) index
            , cost = Kv.map (\_ c -> c.cost) index
            , aliasCost = buildAliasCost graph
            , ctors = buildCtorSet graph
            }

        -- The arity each definition is predicted to have after this pass.
        gate1 : Gate
        gate1 =
            { gate0 | arity = List.foldl (\( g, after ) acc -> Kv.insert g after acc) (buildPostArity gate0 graph) beside.after }
    in
    Tables { written = gate0, after = gate1 }


{-| Does what `runWithFacts` does, for a graph that is the whole program or some nodes of it, with the tables of the program.
The nodes come out as in the whole program.
-}
runWithTables :
    Tables
    -> Bool
    -> Config.InlineConfig
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> { graph : TOpt.GlobalGraph TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState, metrics : Metrics, facts : TOpt.Global -> List Int }
runWithTables (Tables tables) perDefinition cfg state graph =
    let
        gate0 : Gate
        gate0 =
            tables.written

        gate1 : Gate
        gate1 =
            tables.after

        ctx0 : Ctx
        ctx0 =
            { state = state
            , metrics = emptyMetrics
            , fresh = 0
            , perDefinition = perDefinition
            , gate = gate1
            , who = ""
            , only = cfg.etaOnly
            , reportOn = cfg.report
            }

        ( graph1, ctx1 ) =
            rewriteGraph ctx0 graph

        within : Maybe Int -> Int
        within found =
            case found of
                Nothing ->
                    0

                Just c ->
                    if c <= cfg.etaThreshold then
                        1

                    else
                        2

        facts : TOpt.Global -> List Int
        facts g =
            [ Maybe.withDefault -1 (Kv.get g gate0.arity)
            , Maybe.withDefault -1 (Kv.get g gate1.arity)
            , within (Kv.get g gate0.cost)
            , within (Kv.get g gate0.aliasCost)
            , if Kv.member g gate0.ctors then
                1

              else
                0
            ]
    in
    if cfg.etaExpand then
        { graph = graph1, state = ctx1.state, metrics = ctx1.metrics, facts = facts }

    else
        { graph = graph, state = state, metrics = ctx1.metrics, facts = \_ -> [] }


{-| Tells whether a global may be rewritten under the `etaOnly` allow-list
`only`: true when the list is empty or the global's `Module.name` starts with
one of its prefixes.
-}
moduleAllowed : List String -> TOpt.Global -> Bool
moduleAllowed only (TOpt.Global (ModuleName.Canonical _ moduleName) name) =
    let
        -- A prefix can name a module or a single definition.
        qualified =
            moduleName ++ "." ++ name
    in
    List.isEmpty only || List.any (\prefix -> String.startsWith prefix qualified) only


{-| Rewrites every node of the graph whose global the allow-list admits, leaving
the other nodes and the rest of the graph as they are.
-}
rewriteGraph : Ctx -> TOpt.GlobalGraph TypeIds.MVarId -> ( TOpt.GlobalGraph TypeIds.MVarId, Ctx )
rewriteGraph ctx (TOpt.GlobalGraph nodes fields annotations schemeRoots) =
    let
        -- `nodes` is filed under `TOpt.toComparableGlobal`, so `key` is the
        -- comparable global of `g`.
        ( newNodes, ctx1 ) =
            Dict.mapAccumL
                (\key g node c ->
                    if moduleAllowed c.only g then
                        rewriteNode
                            { c
                                | state = AssignMVarIds.enter g c.state
                                , who =
                                    if c.reportOn then
                                        key

                                    else
                                        ""
                                , fresh =
                                    if c.perDefinition then
                                        0

                                    else
                                        c.fresh
                            }
                            g
                            node

                    else
                        ( node, c )
                )
                ctx
                nodes
    in
    ( TOpt.GlobalGraph newNodes fields annotations schemeRoots, ctx1 )


{-| Rewrites one node. `Define` and `TrackedDefine` bodies and Cycle `Def`s get
both rules. Cycle values and `TailDef`s get only the continuation rule inside
them, and a deficit there is counted (`cycleValue`, `tailDef`) but not
expanded. The flags init and the other kinds of node, which hold no expression,
are returned as they are.
-}
rewriteNode : Ctx -> TOpt.Global -> TOpt.Node TypeIds.MVarId -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteNode ctx (TOpt.Global _ nodeName) node =
    if nodeName == EntryPrep.flagsDecoderName then
        ( node, ctx )

    else
        case node of
            TOpt.Define expr deps meta ->
                let
                    ( body1, ctx1 ) =
                        rewriteExpr (seeBody ctx) expr

                    ( body2, ctx2 ) =
                        expandDefinition ctx1 TopLevel Nothing meta.tipe body1
                in
                ( TOpt.Define body2 deps meta, ctx2 )

            TOpt.TrackedDefine region expr deps meta ->
                let
                    ( body1, ctx1 ) =
                        rewriteExpr (seeBody ctx) expr

                    ( body2, ctx2 ) =
                        expandDefinition ctx1 TopLevel (Just region) meta.tipe body1
                in
                ( TOpt.TrackedDefine region body2 deps meta, ctx2 )

            TOpt.Cycle names values funcDefs deps ->
                let
                    ( newValues, ctxV ) =
                        List.foldl
                            (\( n, e ) ( acc, c ) ->
                                let
                                    ( e1, c1 ) =
                                        rewriteExpr (seeBody c) e

                                    c2 =
                                        if hasDeficit (TOpt.typeOf e) e then
                                            bump (\m -> { m | cycleValue = m.cycleValue + 1 }) c1

                                        else
                                            c1
                                in
                                ( ( n, e1 ) :: acc, c2 )
                            )
                            ( [], ctx )
                            values

                    ( newFuncs, ctxF ) =
                        List.foldl
                            (\def ( acc, c ) ->
                                let
                                    ( d1, c1 ) =
                                        rewriteCycleDef c def
                                in
                                ( d1 :: acc, c1 )
                            )
                            ( [], ctxV )
                            funcDefs
                in
                ( TOpt.Cycle names (List.reverse newValues) (List.reverse newFuncs) deps, ctxF )

            _ ->
                ( node, ctx )


{-| Rewrites one function definition of a cycle. A `Def` gets both rules, its own
expansion being tallied under its bare name. A `TailDef` gets only the
continuation rule, and a deficit is counted as `tailDef`: its `TailCall`s carry
exactly the written parameters, so adding one would mean changing every jump.
-}
rewriteCycleDef : Ctx -> TOpt.Def TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteCycleDef ctx def =
    case def of
        TOpt.Def region name body tipe ->
            let
                ( body1, ctx1 ) =
                    rewriteExpr (seeBody { ctx | who = name }) body

                ( body2, ctx2 ) =
                    expandDefinition ctx1 CycleMember (Just region) tipe body1
            in
            ( TOpt.Def region name body2 tipe, ctx2 )

        TOpt.TailDef region name args body tipe tvar ->
            let
                ( body1, ctx1 ) =
                    rewriteExpr (seeBody { ctx | who = name }) body

                ctx2 =
                    if declaredArity tipe > List.length args then
                        bump (\m -> { m | tailDef = m.tailDef + 1 }) ctx1

                    else
                        ctx1
            in
            ( TOpt.TailDef region name args body1 tipe tvar, ctx2 )



-- ============================================================================
-- ====== RULE 1: DEFINITIONS ======
-- ============================================================================


{-| Returns a definition body expanded by the definition rule to the declared
arity of `declType`, the definition node's own type, or the body unchanged with
the reason counted.

The new parameters take the spine types after the ones already written. When
the body is a lambda they are appended to it and its inner body is applied to
them; otherwise the body is wrapped in a new lambda, tracked when
`maybeRegion` is given. The checks run in order: kernel alias, constructor
alias, no spine, no deficit, the stage-arity cap, a body type that does not
peel, and the cheapness gate.

-}
expandDefinition : Ctx -> Site -> Maybe A.Region -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
expandDefinition ctx site maybeRegion declType body =
    let
        ( paramTypes, _ ) =
            spine declType

        declared =
            List.length paramTypes

        ( syntactic, inner ) =
            case body of
                TOpt.Function _ ps b _ ->
                    ( List.length ps, b )

                TOpt.TrackedFunction _ ps b _ ->
                    ( List.length ps, b )

                _ ->
                    ( 0, body )

        deficit =
            declared - syntactic
    in
    if isKernelAlias body then
        -- Later passes treat a node whose body is exactly a `VarKernel` as the
        -- kernel itself; expanding it would hide that.
        ( body, bump (\m -> { m | kernelAlias = m.kernelAlias + 1 }) ctx )

    else if isCtorAlias ctx.gate body then
        -- Expanding a constructor alias (`unsignedInt8 = U8`) would let
        -- later inlining replace the global by the bare constructor,
        -- hiding the global's name from passes that match on it.
        ( body, bump (\m -> { m | ctorAlias = m.ctorAlias + 1 }) ctx )

    else if declared == 0 then
        ( body, bump (\m -> { m | noSpine = m.noSpine + 1 }) ctx )

    else if deficit <= 0 then
        ( body, bump (\m -> { m | noDeficit = m.noDeficit + 1 }) ctx )

    else if declared > HeapLimits.maxStageArity then
        ( body, bump (\m -> { m | declinedArityCap = m.declinedArityCap + 1 }) ctx )

    else
        let
            ctxD =
                bump (countDeficit deficit) ctx
        in
        case peelType deficit (TOpt.typeOf inner) of
            Nothing ->
                ( body, bump (\m -> { m | noPeel = m.noPeel + 1 }) ctxD )

            Just resultType ->
                if not (cheap ctxD.gate inner) then
                    ( body
                    , bump
                        (\m ->
                            { m
                                | notCheap = m.notCheap + 1
                                , cheapSeen = m.cheapSeen + 1
                                , notCheapByName = tallyIf ctxD.reportOn ctxD.who m.notCheapByName
                            }
                        )
                        ctxD
                    )

                else
                    let
                        newTypes =
                            List.drop syntactic paramTypes

                        ( binders, ctx1 ) =
                            freshBinders ctxD newTypes

                        ( newInner, ctx2 ) =
                            apply ctx1 inner (List.map binderRef binders) resultType

                        region =
                            Maybe.withDefault A.zero maybeRegion

                        rebuilt =
                            case body of
                                TOpt.Function lamId ps _ meta ->
                                    TOpt.Function lamId (ps ++ binders) newInner meta

                                TOpt.TrackedFunction lamId ps _ meta ->
                                    TOpt.TrackedFunction lamId
                                        (ps ++ List.map (\( n, t ) -> ( A.At region n, t )) binders)
                                        newInner
                                        meta

                                _ ->
                                    -- The wrapped body can stay in the tree
                                    -- with its own type, so the wrapper's copy
                                    -- of that type gets fresh arrow ids. The
                                    -- node's own meta is untouched.
                                    let
                                        wrapperMeta =
                                            { tipe = clearArrows (TOpt.typeOf body)
                                            , tvar = (TOpt.metaOf body).tvar
                                            }
                                    in
                                    case maybeRegion of
                                        Just r ->
                                            TOpt.TrackedFunction Nothing
                                                (List.map (\( n, t ) -> ( A.At r n, t )) binders)
                                                newInner
                                                wrapperMeta

                                        Nothing ->
                                            TOpt.Function Nothing binders newInner wrapperMeta

                        ( minted, state1 ) =
                            Fresh.mintNewNode ctx2.state rebuilt
                    in
                    ( minted
                    , bump
                        (\m0 ->
                            let
                                m =
                                    countSite site m0
                            in
                            { m
                                | cheapYes = m.cheapYes + 1
                                , cheapSeen = m.cheapSeen + 1
                                , byName = tallyIf ctx2.reportOn ctx2.who m.byName
                            }
                        )
                        { ctx2 | state = state1 }
                    )


{-| Tells whether a definition body is a bare kernel reference, which makes
the definition a kernel alias.
-}
isKernelAlias : TOpt.Expr TypeIds.MVarId -> Bool
isKernelAlias body =
    case body of
        TOpt.VarKernel _ _ _ _ _ ->
            True

        _ ->
            False


{-| Tells whether a definition body is a bare constructor reference: a
`VarBox`, a `VarEnum`, or a `VarGlobal` naming a global in `gate.ctors`.
-}
isCtorAlias : Gate -> TOpt.Expr TypeIds.MVarId -> Bool
isCtorAlias gate body =
    case body of
        TOpt.VarBox _ _ _ ->
            True

        TOpt.VarEnum _ _ _ _ ->
            True

        TOpt.VarGlobal _ g _ ->
            Kv.member g gate.ctors

        _ ->
            False


{-| Returns the set of `Ctor` globals in the graph, keyed by global as
`buildIndex` is.
-}
buildCtorSet : TOpt.GlobalGraph TypeIds.MVarId -> Kv TOpt.Global ()
buildCtorSet (TOpt.GlobalGraph nodes _ _ _) =
    Dict.foldl
        (\g node acc ->
            case node of
                TOpt.Ctor _ _ _ ->
                    Kv.insert g () acc

                _ ->
                    acc
        )
        Kv.empty
        nodes


{-| Tells whether a body writes fewer parameters than `declType` declares.
-}
hasDeficit : Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Bool
hasDeficit declType body =
    let
        syntactic =
            case body of
                TOpt.Function _ ps _ _ ->
                    List.length ps

                TOpt.TrackedFunction _ ps _ _ ->
                    List.length ps

                _ ->
                    0
    in
    declaredArity declType > syntactic



-- ============================================================================
-- ====== RULE 2: CONTINUATION LAMBDAS ======
-- ============================================================================


{-| Returns an expression with the continuation rule applied throughout it.

The walk is bottom up: the function and the arguments of a call are rewritten
before the lambdas among the arguments are expanded.

-}
rewriteExpr : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteExpr ctx expr =
    case expr of
        TOpt.List region items meta ->
            mapExprs ctx items (\xs -> TOpt.List region xs meta)

        TOpt.Function lamId params body meta ->
            let
                ( b, ctx1 ) =
                    rewriteExpr ctx body
            in
            ( TOpt.Function lamId params b meta, ctx1 )

        TOpt.TrackedFunction lamId params body meta ->
            let
                ( b, ctx1 ) =
                    rewriteExpr ctx body
            in
            ( TOpt.TrackedFunction lamId params b meta, ctx1 )

        TOpt.Call region func args meta ->
            let
                ( f1, ctx1 ) =
                    rewriteExpr ctx func

                ( args1, ctx2 ) =
                    mapList ctx1 args rewriteExpr

                ( args2, ctx3 ) =
                    expandArgLambdas ctx2 f1 args1
            in
            ( TOpt.Call region f1 args2 meta, ctx3 )

        TOpt.TailCall name args meta ->
            let
                ( newArgs, ctx1 ) =
                    mapList ctx args (\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr c e))
            in
            ( TOpt.TailCall name newArgs meta, ctx1 )

        TOpt.If branches final meta ->
            let
                ( newBranches, ctx1 ) =
                    mapList ctx
                        branches
                        (\c ( cond, then_ ) ->
                            let
                                ( c1, cx1 ) =
                                    rewriteExpr c cond

                                ( t1, cx2 ) =
                                    rewriteExpr cx1 then_
                            in
                            ( ( c1, t1 ), cx2 )
                        )

                ( newFinal, ctx2 ) =
                    rewriteExpr ctx1 final
            in
            ( TOpt.If newBranches newFinal meta, ctx2 )

        TOpt.Let grouping def body meta ->
            let
                ( newDef, ctx1 ) =
                    rewriteDef ctx def

                ( newBody, ctx2 ) =
                    rewriteExpr ctx1 body
            in
            ( TOpt.Let grouping newDef newBody meta, ctx2 )

        TOpt.Destruct destructor body meta ->
            let
                ( newBody, ctx1 ) =
                    rewriteExpr ctx body
            in
            ( TOpt.Destruct destructor newBody meta, ctx1 )

        TOpt.Case label root decider jumps meta ->
            let
                ( newDecider, ctx1 ) =
                    rewriteDecider ctx decider

                ( newJumps, ctx2 ) =
                    mapList ctx1 jumps (\c ( i, e ) -> Tuple.mapFirst (Tuple.pair i) (rewriteExpr c e))
            in
            ( TOpt.Case label root newDecider newJumps meta, ctx2 )

        TOpt.Access inner region field meta ->
            let
                ( newInner, ctx1 ) =
                    rewriteExpr ctx inner
            in
            ( TOpt.Access newInner region field meta, ctx1 )

        TOpt.Update region record fields meta ->
            let
                ( newRecord, ctx1 ) =
                    rewriteExpr ctx record

                ( newFields, ctx2 ) =
                    Dict.foldl
                        (\k e ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    rewriteExpr c e
                            in
                            ( Dict.insert A.toValue k e1 acc, c1 )
                        )
                        ( Dict.empty, ctx1 )
                        fields
            in
            ( TOpt.Update region newRecord newFields meta, ctx2 )

        TOpt.Record fields meta ->
            let
                ( newFields, ctx1 ) =
                    CoreDict.foldl
                        (\k e ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    rewriteExpr c e
                            in
                            ( CoreDict.insert k e1 acc, c1 )
                        )
                        ( CoreDict.empty, ctx )
                        fields
            in
            ( TOpt.Record newFields meta, ctx1 )

        TOpt.TrackedRecord region fields meta ->
            let
                ( newFields, ctx1 ) =
                    Dict.foldl
                        (\k e ( acc, c ) ->
                            let
                                ( e1, c1 ) =
                                    rewriteExpr c e
                            in
                            ( Dict.insert A.toValue k e1 acc, c1 )
                        )
                        ( Dict.empty, ctx )
                        fields
            in
            ( TOpt.TrackedRecord region newFields meta, ctx1 )

        TOpt.Tuple region a b rest meta ->
            let
                ( a1, ctx1 ) =
                    rewriteExpr ctx a

                ( b1, ctx2 ) =
                    rewriteExpr ctx1 b

                ( rest1, ctx3 ) =
                    case rest of
                        Just c ->
                            Tuple.mapFirst Just (rewriteExpr ctx2 c)

                        Nothing ->
                            ( Nothing, ctx2 )
            in
            ( TOpt.Tuple region a1 b1 rest1 meta, ctx3 )

        _ ->
            ( expr, ctx )


{-| Applies the continuation rule inside a `let` definition. The definition itself
gains no parameters.
-}
rewriteDef : Ctx -> TOpt.Def TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDef ctx def =
    case def of
        TOpt.Def region name bound tipe ->
            let
                ( b, ctx1 ) =
                    rewriteExpr ctx bound
            in
            ( TOpt.Def region name b tipe, ctx1 )

        TOpt.TailDef region name args body tipe tvar ->
            let
                ( b, ctx1 ) =
                    rewriteExpr ctx body
            in
            ( TOpt.TailDef region name args b tipe tvar, ctx1 )


{-| Applies the continuation rule inside every `Inline` leaf of a decision tree.
-}
rewriteDecider : Ctx -> TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> ( TOpt.Decider (TOpt.Choice TypeIds.MVarId), Ctx )
rewriteDecider ctx decider =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            Tuple.mapFirst (TOpt.Leaf << TOpt.Inline) (rewriteExpr ctx e)

        TOpt.Leaf (TOpt.Jump n) ->
            ( TOpt.Leaf (TOpt.Jump n), ctx )

        TOpt.Chain tests ok ko ->
            let
                ( ok1, ctx1 ) =
                    rewriteDecider ctx ok

                ( ko1, ctx2 ) =
                    rewriteDecider ctx1 ko
            in
            ( TOpt.Chain tests ok1 ko1, ctx2 )

        TOpt.FanOut path branches fallback ->
            let
                ( newBranches, ctx1 ) =
                    mapNonempty ctx branches (\c ( t, d ) -> Tuple.mapFirst (Tuple.pair t) (rewriteDecider c d))

                ( newFallback, ctx2 ) =
                    rewriteDecider ctx1 fallback
            in
            ( TOpt.FanOut path newBranches newFallback, ctx2 )


{-| Returns the arguments of a call with the continuation rule applied to each
lambda literal among them.

The expected type at each position is read off the spine of the callee
reference's own type, with aliases expanded: `andThen`'s first parameter
`a -> IO b` expands to `a -> State -> ( State, b )`, so a one-parameter callback
has a deficit of 1. Here the full arrow spine is the right measure, unlike in
`calleeArity`, which bounds how many arguments one call may carry. Arguments past
the spine, arguments that are not lambda literals (a PAP such as `add 5`
included), and calls whose head `isNamedCallee` refuses are left alone.

-}
expandArgLambdas : Ctx -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> ( List (TOpt.Expr TypeIds.MVarId), Ctx )
expandArgLambdas ctx func args =
    if not (isNamedCallee func) then
        ( args, ctx )

    else
        let
            -- Read only by the name tallies.
            callee =
                if ctx.reportOn then
                    calleeName func

                else
                    ""

            ( expectedTypes, _ ) =
                spine (TOpt.typeOf func)
        in
        List.foldl
            (\( index, arg ) ( acc, c ) ->
                let
                    ( arg1, c1 ) =
                        case indexOf index expectedTypes of
                            Just expected ->
                                expandOneLambda c callee expected arg

                            Nothing ->
                                ( arg, c )
                in
                ( arg1 :: acc, c1 )
            )
            ( [], ctx )
            (List.indexedMap Tuple.pair args)
            |> Tuple.mapFirst List.reverse


{-| Returns `arg` expanded to the arity of `expected` when it is a lambda literal
with a deficit that passes the stage-arity cap and the cheapness gate, or
unchanged otherwise. The lambda keeps its `SrcLambdaId`; new tracked
parameters take the region of its first parameter.
-}
expandOneLambda : Ctx -> String -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
expandOneLambda ctx callee expected arg =
    let
        maybeLambda =
            case arg of
                TOpt.Function lamId ps b meta ->
                    Just ( List.length ps, b, \newPs newBody -> TOpt.Function lamId (ps ++ newPs) newBody meta )

                TOpt.TrackedFunction lamId ps b meta ->
                    Just
                        ( List.length ps
                        , b
                        , \newPs newBody ->
                            TOpt.TrackedFunction lamId
                                (ps ++ List.map (\( n, t ) -> ( A.At (locatedRegion ps) n, t )) newPs)
                                newBody
                                meta
                        )

                _ ->
                    Nothing
    in
    case maybeLambda of
        Nothing ->
            ( arg, ctx )

        Just ( written, body, rebuild ) ->
            let
                ( expectedParams, expectedResult ) =
                    spine expected

                deficit =
                    List.length expectedParams - written
            in
            if deficit <= 0 then
                ( arg, ctx )

            else if List.length expectedParams > HeapLimits.maxStageArity then
                ( arg, bump (\m -> { m | declinedArityCap = m.declinedArityCap + 1 }) ctx )

            else
                let
                    ctxD =
                        bump (countDeficit deficit) ctx
                in
                if not (cheap ctxD.gate body) then
                    ( arg
                    , bump
                        (\m ->
                            { m
                                | notCheap = m.notCheap + 1
                                , cheapSeen = m.cheapSeen + 1
                                , notCheapByName = tallyIf ctxD.reportOn callee m.notCheapByName
                            }
                        )
                        ctxD
                    )

                else
                    let
                        ( binders, ctx1 ) =
                            freshBinders ctxD (List.drop written expectedParams)

                        ( newBody, ctx2 ) =
                            apply ctx1 body (List.map binderRef binders) (clearArrows expectedResult)

                        ( minted, state1 ) =
                            Fresh.mintNewNode ctx2.state (rebuild binders newBody)
                    in
                    ( minted
                    , bump
                        (\m ->
                            { m
                                | conts = m.conts + 1
                                , cheapYes = m.cheapYes + 1
                                , cheapSeen = m.cheapSeen + 1
                                , byName = tallyIf ctx2.reportOn callee m.byName
                            }
                        )
                        { ctx2 | state = state1 }
                    )



-- ============================================================================
-- ====== NORMALISING THE NEW APPLICATION ======
-- ============================================================================


{-| Returns `e` applied to `args`, normalised so the arguments reach the call
that was under-applied instead of being stacked on top of the PAP it builds.

`args` are references to the fresh `_eta<n>` parameters. Being variables, they
can be copied into several branches without repeating work.

  - A `Call` whose callee has a `calleeArity` takes the arguments into its own
    argument list while there is room. Past that bound the callee is given as
    many as it takes and the remaining arguments are applied to the result by an
    outer `Call`. With no known arity, or no room, an outer `Call` is built.
  - `Let`, `Destruct`, every `If` branch, and both the `Inline` leaves and the
    `jumps` of a `Case` have the application pushed inside them.
  - A lambda with no more parameters than there are arguments is
    beta-reduced by `betaLambda`; any other lambda gets an outer `Call`.
  - Anything else gets an outer `Call`.

`resultType` is the type after all of `args` have been applied. The nodes built
around the result are given it, except that a beta-reduced lambda keeps the type
of its body when no arguments are left over. An inner saturated call built for an
over-application gets the callee's type peeled by its arity.

-}
apply : Ctx -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
apply ctx e args resultType =
    if List.isEmpty args then
        ( e, ctx )

    else
        let
            newMeta =
                { tipe = resultType, tvar = Nothing }
        in
        case e of
            TOpt.Call region func callArgs _ ->
                case calleeArity ctx func of
                    Just arity ->
                        let
                            have =
                                List.length callArgs

                            want =
                                have + List.length args
                        in
                        if want <= arity then
                            ( TOpt.Call region func (callArgs ++ args) newMeta
                            , bump (\m -> { m | merged = m.merged + 1 }) ctx
                            )

                        else
                            case ( arity > have, peelType arity (TOpt.typeOf func) ) of
                                ( True, Just innerType ) ->
                                    -- The inner call's type is the callee's
                                    -- type peeled by its arity, not
                                    -- `resultType`.
                                    let
                                        take =
                                            arity - have

                                        inner =
                                            TOpt.Call region
                                                func
                                                (callArgs ++ List.take take args)
                                                { tipe = innerType, tvar = Nothing }
                                    in
                                    ( TOpt.Call region inner (List.drop take args) newMeta
                                    , bump (\m -> { m | merged = m.merged + 1 }) ctx
                                    )

                                _ ->
                                    -- Already saturated, or the type has too
                                    -- few arrows to peel.
                                    ( TOpt.Call region e args newMeta, ctx )

                    Nothing ->
                        ( TOpt.Call region e args newMeta, ctx )

            TOpt.Function _ params body _ ->
                if List.length params <= List.length args then
                    betaLambda ctx params body args resultType

                else
                    ( TOpt.Call (regionOf e) e args newMeta, ctx )

            TOpt.TrackedFunction _ params body _ ->
                if List.length params <= List.length args then
                    betaLambda ctx (List.map (\( n, t ) -> ( A.toValue n, t )) params) body args resultType

                else
                    ( TOpt.Call (regionOf e) e args newMeta, ctx )

            TOpt.Let grouping def body _ ->
                let
                    ( newBody, ctx1 ) =
                        apply ctx body args resultType
                in
                ( TOpt.Let grouping def newBody newMeta, bump (\m -> { m | pushed = m.pushed + 1 }) ctx1 )

            TOpt.Destruct destructor body _ ->
                let
                    ( newBody, ctx1 ) =
                        apply ctx body args resultType
                in
                ( TOpt.Destruct destructor newBody newMeta, bump (\m -> { m | pushed = m.pushed + 1 }) ctx1 )

            TOpt.If branches final _ ->
                let
                    ( newBranches, ctx1 ) =
                        mapList ctx
                            branches
                            (\c ( cond, then_ ) ->
                                Tuple.mapFirst (Tuple.pair cond) (apply c then_ args resultType)
                            )

                    ( newFinal, ctx2 ) =
                        apply ctx1 final args resultType
                in
                ( TOpt.If newBranches newFinal newMeta, bump (\m -> { m | pushed = m.pushed + 1 }) ctx2 )

            TOpt.Case label root decider jumps _ ->
                let
                    ( newDecider, ctx1 ) =
                        applyDecider ctx decider args resultType

                    ( newJumps, ctx2 ) =
                        mapList ctx1 jumps (\c ( i, j ) -> Tuple.mapFirst (Tuple.pair i) (apply c j args resultType))
                in
                ( TOpt.Case label root newDecider newJumps newMeta
                , bump (\m -> { m | pushed = m.pushed + 1 }) ctx2
                )

            _ ->
                ( TOpt.Call (regionOf e) e args newMeta, ctx )


{-| Returns a decision tree with `apply` pushed into every `Inline` leaf;
`Jump` leaves are left for the caller to handle through the `Case`'s `jumps`.
-}
applyDecider : Ctx -> TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> ( TOpt.Decider (TOpt.Choice TypeIds.MVarId), Ctx )
applyDecider ctx decider args resultType =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            Tuple.mapFirst (TOpt.Leaf << TOpt.Inline) (apply ctx e args resultType)

        TOpt.Leaf (TOpt.Jump n) ->
            ( TOpt.Leaf (TOpt.Jump n), ctx )

        TOpt.Chain tests ok ko ->
            let
                ( ok1, ctx1 ) =
                    applyDecider ctx ok args resultType

                ( ko1, ctx2 ) =
                    applyDecider ctx1 ko args resultType
            in
            ( TOpt.Chain tests ok1 ko1, ctx2 )

        TOpt.FanOut path branches fallback ->
            let
                ( newBranches, ctx1 ) =
                    mapNonempty ctx branches (\c ( t, d ) -> Tuple.mapFirst (Tuple.pair t) (applyDecider c d args resultType))

                ( newFallback, ctx2 ) =
                    applyDecider ctx1 fallback args resultType
            in
            ( TOpt.FanOut path newBranches newFallback, ctx2 )


{-| Returns a lambda with parameters `params` and body `body` applied to `args`,
by let-binding each parameter to its argument and applying the body to any
arguments left over.

There must be at least as many arguments as parameters; a parameter without one
would be left unbound.

-}
betaLambda : Ctx -> List ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
betaLambda ctx params body args resultType =
    let
        arity =
            List.length params

        ( newBody, ctx1 ) =
            apply ctx body (List.drop arity args) resultType

        wrapped =
            List.foldr
                (\( ( pname, ptype ), arg ) acc ->
                    -- The `Let`'s copy of its body's type is a second
                    -- occurrence, so its arrow slots are cleared.
                    TOpt.Let TOpt.Alone (TOpt.Def A.zero pname arg ptype)
                        acc
                        { tipe = clearArrows (TOpt.typeOf acc)
                        , tvar = (TOpt.metaOf acc).tvar
                        }
                )
                newBody
                (List.map2 Tuple.pair params (List.take arity args))
    in
    ( wrapped, bump (\m -> { m | pushed = m.pushed + 1 }) ctx1 )



-- ============================================================================
-- ====== THE CHEAPNESS GATE ======
-- ============================================================================


{-| Tells whether the work an expression does before the new binders would be
cheap to repeat on every call.

Literals, variables, accessors and lambdas (whose bodies are not examined) are
cheap. Lists, tuples, records, updates, accesses, `let`, `Destruct`, `if` and
`case` are cheap when all their parts are. A call is cheap when its arguments
are and `cheapCallee` admits it. `TailCall`, `Shader` and `VarDebug` are not.

A saturated call of a global is judged by the size of the callee's body, not by
what it does. A `Debug.log` or a crash in the callee can therefore move from the
making of the function value to each call of it.

-}
cheap : Gate -> TOpt.Expr TypeIds.MVarId -> Bool
cheap ctx expr =
    case expr of
        TOpt.Bool _ _ _ ->
            True

        TOpt.Chr _ _ _ ->
            True

        TOpt.Str _ _ _ ->
            True

        TOpt.Int _ _ _ _ ->
            True

        TOpt.Float _ _ _ ->
            True

        TOpt.VarLocal _ _ ->
            True

        TOpt.TrackedVarLocal _ _ _ ->
            True

        TOpt.VarGlobal _ _ _ ->
            True

        TOpt.VarEnum _ _ _ _ ->
            True

        TOpt.VarBox _ _ _ ->
            True

        TOpt.VarCycle _ _ _ _ ->
            True

        TOpt.VarKernel _ _ _ _ _ ->
            True

        TOpt.Unit _ ->
            True

        TOpt.Accessor _ _ _ ->
            True

        TOpt.Function _ _ _ _ ->
            True

        TOpt.TrackedFunction _ _ _ _ ->
            True

        TOpt.List _ items _ ->
            List.all (cheap ctx) items

        TOpt.Tuple _ a b rest _ ->
            cheap ctx a && cheap ctx b && Maybe.unwrap True (cheap ctx) rest

        TOpt.Record fields _ ->
            List.all (cheap ctx) (CoreDict.values fields)

        TOpt.TrackedRecord _ fields _ ->
            List.all (cheap ctx) (Dict.values fields)

        TOpt.Update _ record fields _ ->
            cheap ctx record && List.all (cheap ctx) (Dict.values fields)

        TOpt.Access inner _ _ _ ->
            cheap ctx inner

        TOpt.Let _ def body _ ->
            cheapDef ctx def && cheap ctx body

        TOpt.Destruct _ body _ ->
            cheap ctx body

        TOpt.If branches final _ ->
            List.all (\( c, t ) -> cheap ctx c && cheap ctx t) branches && cheap ctx final

        TOpt.Case _ _ decider jumps _ ->
            cheapDecider ctx decider && List.all (\( _, e ) -> cheap ctx e) jumps

        TOpt.Call _ func args _ ->
            List.all (cheap ctx) args && cheapCallee ctx func (List.length args)

        _ ->
            False


{-| Tells whether a call of `func` with `argCount` arguments is cheap, leaving its
arguments aside. A kernel is admitted only when `KernelFacts` gives it cost class
`CGcLeaf`, a `VarGlobal` or `VarCycle` is judged by `cheapGlobalCall`, and any
other head is refused. A `VarCycle` names a value of a cycle, for which `Gate` has
no arity, so it is refused too.
-}
cheapCallee : Gate -> TOpt.Expr TypeIds.MVarId -> Int -> Bool
cheapCallee ctx func argCount =
    case func of
        TOpt.VarKernel _ prefix home name _ ->
            case KernelFacts.lookup ( prefix, home, name ) of
                Just facts ->
                    KernelFacts.costClass facts == KernelFacts.CGcLeaf

                Nothing ->
                    False

        TOpt.VarGlobal _ g _ ->
            cheapGlobalCall ctx g argCount

        TOpt.VarCycle _ home name _ ->
            cheapGlobalCall ctx (TOpt.Global home name) argCount

        _ ->
            False


{-| Tells whether a call of the global `global` with `argCount` arguments is
cheap: an under-applied call (a PAP) is, a saturated one is when the callee's
body cost is at most the threshold, and an over-applied one or a call of an
unknown global is not. A global of arity 0 is cheap only when it is a kernel
alias whose `aliasCost` is within the threshold.
-}
cheapGlobalCall : Gate -> TOpt.Global -> Int -> Bool
cheapGlobalCall ctx global argCount =
    case Kv.get global ctx.arity of
        Nothing ->
            False

        Just arity ->
            if arity <= 0 then
                -- A kernel alias, such as `List.cons`, that alias forwarding has
                -- not replaced by the kernel.
                case Kv.get global ctx.aliasCost of
                    Just c ->
                        c <= ctx.threshold

                    Nothing ->
                        False

            else if argCount < arity then
                True

            else if argCount == arity then
                Maybe.withDefault (ctx.threshold + 1) (Kv.get global ctx.cost) <= ctx.threshold

            else
                False


{-| Tells whether a `let` definition's bound expression or body is cheap.
-}
cheapDef : Gate -> TOpt.Def TypeIds.MVarId -> Bool
cheapDef ctx def =
    case def of
        TOpt.Def _ _ bound _ ->
            cheap ctx bound

        TOpt.TailDef _ _ _ body _ _ ->
            cheap ctx body


{-| Tells whether every `Inline` leaf of a decision tree is cheap. `Jump` leaves
are not looked into.
-}
cheapDecider : Gate -> TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> Bool
cheapDecider ctx decider =
    case decider of
        TOpt.Leaf (TOpt.Inline e) ->
            cheap ctx e

        TOpt.Leaf (TOpt.Jump _) ->
            True

        TOpt.Chain _ ok ko ->
            cheapDecider ctx ok && cheapDecider ctx ko

        TOpt.FanOut _ branches fallback ->
            List.all (\( _, d ) -> cheapDecider ctx d) (NE.toList branches) && cheapDecider ctx fallback



-- ============================================================================
-- ====== BODY COST INDEX ======
-- ============================================================================


{-| What the cheapness gate needs to know about a global before rewriting. The stub of a module has it too, so it is worked out in one place.
-}
type alias Callee =
    Stub.Callee


{-| The per-global facts the cheapness gate and the merge read, built before
rewriting so that the prediction of which definitions will expand can use them
too. `threshold` is the `etaThreshold` body-cost budget.

`arity` answers two questions: whether a call builds a PAP or does work (the
gate), and how many arguments one call may carry (the merge). Both want the
callee's arity after this pass, which the pass itself decides. `runWith` settles
this in one step. It first fills `arity` with syntactic counts, then replaces
them with `buildPostArity`'s prediction under those counts: the declared arity
for a definition predicted to expand, the syntactic count otherwise. The rewrite
uses the second table.

`cheap` only gains verdicts as arities grow (a saturated call becomes a PAP, an
over-applied one becomes saturated), so a definition predicted to expand under
the first table also passes the gate under the second. A prediction that is too
low can leave a call unmerged. One that is too high is worse, because the merge
could then give a call more arguments than the callee has parameters.
`willExpand` leaves out the constructor-alias, flags-init and `etaOnly` refusals,
so for those definitions the arity can be too high.

`aliasCost` holds the body cost of kernel-alias globals only. Their arity is 0
in both tables, since they are never expanded; a bare-value definition's arity
can grow between the tables, and judging it by cost at arity 0 could break the
growth property above. `ctors` is the set of `Ctor` globals, used to recognise
constructor aliases.

-}
type alias Gate =
    { threshold : Int
    , arity : Kv TOpt.Global Int
    , cost : Kv TOpt.Global Int
    , aliasCost : Kv TOpt.Global Int
    , ctors : Kv TOpt.Global ()
    }


{-| Returns the `Callee` of every `Define`, `TrackedDefine`, `Ctor` and cycle
function definition, keyed by global. A function of a cycle is keyed by its own
name in the cycle's home module, so it is found by the same lookup as a plain
definition. Cycle values are not indexed.
-}
buildIndex : TOpt.GlobalGraph TypeIds.MVarId -> Kv TOpt.Global Callee
buildIndex (TOpt.GlobalGraph nodes _ _ _) =
    Dict.foldl
        (\g node acc ->
            case node of
                TOpt.Define e _ _ ->
                    Kv.insert g (Stub.calleeOf e) acc

                TOpt.TrackedDefine _ e _ _ ->
                    Kv.insert g (Stub.calleeOf e) acc

                TOpt.Ctor _ arity _ ->
                    Kv.insert g { arity = arity, cost = 1 } acc

                TOpt.Cycle _ _ funcDefs _ ->
                    let
                        home =
                            case g of
                                TOpt.Global h _ ->
                                    h
                    in
                    List.foldl
                        (\def inner ->
                            case def of
                                TOpt.Def _ name body _ ->
                                    Kv.insert (TOpt.Global home name) (Stub.calleeOf body) inner

                                TOpt.TailDef _ name args body _ _ ->
                                    Kv.insert (TOpt.Global home name) { arity = List.length args, cost = Stub.cost body } inner
                        )
                        acc
                        funcDefs

                _ ->
                    acc
        )
        Kv.empty
        nodes


{-| Returns the predicted arity of each global after this pass, judged under
`gate`: the declared arity of a definition `willExpand` admits, the syntactic
count otherwise, the stated arity of a `Ctor`, and the written parameter count
of a `TailDef`.

The declared arity is that of the definition's own node type, never of a call
site's instantiation: `s bf uf x : (a -> b -> c) -> (a -> b) -> a -> c` has
three, although at a site where `c` is instantiated to a function the reference
type has more arrows.

-}
buildPostArity : Gate -> TOpt.GlobalGraph TypeIds.MVarId -> Kv TOpt.Global Int
buildPostArity gate (TOpt.GlobalGraph nodes _ _ _) =
    let
        arityAfter ctx declType body =
            let
                base =
                    syntacticArityOf body
            in
            if willExpand ctx declType body then
                declaredArity declType

            else
                base
    in
    Dict.foldl
        (\g node acc ->
            let
                ctx =
                    gate
            in
            case node of
                TOpt.Define e _ meta ->
                    Kv.insert g (arityAfter ctx meta.tipe e) acc

                TOpt.TrackedDefine _ e _ meta ->
                    Kv.insert g (arityAfter ctx meta.tipe e) acc

                TOpt.Ctor _ arity _ ->
                    Kv.insert g arity acc

                TOpt.Cycle _ _ funcDefs _ ->
                    let
                        home =
                            case g of
                                TOpt.Global h _ ->
                                    h
                    in
                    List.foldl
                        (\def inner ->
                            case def of
                                TOpt.Def _ name body tipe ->
                                    Kv.insert (TOpt.Global home name) (arityAfter ctx tipe body) inner

                                TOpt.TailDef _ name args _ _ _ ->
                                    Kv.insert (TOpt.Global home name) (List.length args) inner
                        )
                        acc
                        funcDefs

                _ ->
                    acc
        )
        Kv.empty
        nodes


{-| Tells whether the definition rule would expand a body of type `declType`
under `ctx`, without building anything. It checks the kernel-alias refusal, the
spine, the deficit, the stage-arity cap, the peel and the cheapness gate; it
does not check the constructor-alias refusal, the flags init or the
`etaOnly` allow-list, which `expandDefinition` and its callers also apply.
-}
willExpand : Gate -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Bool
willExpand ctx declType body =
    let
        declared =
            declaredArity declType

        syntactic =
            syntacticArityOf body

        inner =
            innerBodyOf body
    in
    not (isKernelAlias body)
        && (declared > 0)
        && (declared - syntactic > 0)
        && (declared <= HeapLimits.maxStageArity)
        && (peelType (declared - syntactic) (TOpt.typeOf inner) /= Nothing)
        && cheap ctx inner


{-| Returns the number of parameters a body writes: its lambda's parameter count, or 0.
-}
syntacticArityOf : TOpt.Expr TypeIds.MVarId -> Int
syntacticArityOf body =
    case body of
        TOpt.Function _ ps _ _ ->
            List.length ps

        TOpt.TrackedFunction _ ps _ _ ->
            List.length ps

        _ ->
            0


{-| Returns the body of a lambda, or the expression itself when it is not one.
-}
innerBodyOf : TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId
innerBodyOf body =
    case body of
        TOpt.Function _ _ b _ ->
            b

        TOpt.TrackedFunction _ _ b _ ->
            b

        _ ->
            body


{-| Returns the body cost of every kernel-alias `Define` and `TrackedDefine`,
keyed by global.
-}
buildAliasCost : TOpt.GlobalGraph TypeIds.MVarId -> Kv TOpt.Global Int
buildAliasCost (TOpt.GlobalGraph nodes _ _ _) =
    Dict.foldl
        (\g node acc ->
            case node of
                TOpt.Define e _ _ ->
                    if isKernelAlias e then
                        Kv.insert g (Stub.cost e) acc

                    else
                        acc

                TOpt.TrackedDefine _ e _ _ ->
                    if isKernelAlias e then
                        Kv.insert g (Stub.cost e) acc

                    else
                        acc

                _ ->
                    acc
        )
        Kv.empty
        nodes


-- ============================================================================
-- ====== TYPES: DECLARED ARITY FROM ALIAS STRUCTURE ======
-- ============================================================================


{-| Returns the parameter types along a type's result side, with an alias met
there expanded, and the type left after them.

Expanding aliases is the point: `IO Int` is `State -> ( State, Int )` and has
one parameter, which the alias name hides. The count follows structure, so
`a -> b` with `b` a variable has one parameter and a bare variable has none.

-}
spine : Can.Type TypeIds.MVarId -> ( List (Can.Type TypeIds.MVarId), Can.Type TypeIds.MVarId )
spine tipe =
    case unAlias tipe of
        Can.TLambda _ from to ->
            let
                ( rest, residual ) =
                    spine to
            in
            ( from :: rest, residual )

        other ->
            ( [], other )


{-| Returns the declared arity of a type: the length of its `spine`.
-}
declaredArity : Can.Type TypeIds.MVarId -> Int
declaredArity tipe =
    List.length (Tuple.first (spine tipe))


{-| Returns a type with alias layers removed from its head until it is not an
alias. A `Holey` body has the alias's arguments substituted for its parameters.
-}
unAlias : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
unAlias tipe =
    case tipe of
        Can.TAlias _ _ args (Can.Holey body) ->
            unAlias
                (substTypeVars
                    (CoreDict.fromList (List.map (\( pn, t ) -> ( Id.toComparable pn, t )) args))
                    body
                )

        Can.TAlias _ _ _ (Can.Filled body) ->
            unAlias body

        _ ->
            tipe


{-| Returns a type with each type variable that `env` maps (by comparable id)
replaced, except a record's extension variable, which is kept unchanged. An
alias's arguments are substituted into, but its body is not.
-}
substTypeVars : CoreDict.Dict Int (Can.Type TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
substTypeVars env tipe =
    case tipe of
        Can.TVar n ->
            Maybe.withDefault tipe (CoreDict.get (Id.toComparable n) env)

        Can.TLambda slot a b ->
            Can.TLambda slot (substTypeVars env a) (substTypeVars env b)

        Can.TType h n args ->
            Can.TType h n (List.map (substTypeVars env) args)

        Can.TRecord fields ext ->
            Can.TRecord (CoreDict.map (\_ (Can.FieldType i t) -> Can.FieldType i (substTypeVars env t)) fields) ext

        Can.TUnit ->
            Can.TUnit

        Can.TTuple a b rest ->
            Can.TTuple (substTypeVars env a) (substTypeVars env b) (Maybe.map (substTypeVars env) rest)

        Can.TAlias h n args real ->
            Can.TAlias h n (List.map (\( pn, t ) -> ( pn, substTypeVars env t )) args) real


{-| Returns the result type after applying `n` arguments, with its arrow slots
cleared, or `Nothing` when the type does not have that many arrows once aliases
are expanded.
-}
peelType : Int -> Can.Type TypeIds.MVarId -> Maybe (Can.Type TypeIds.MVarId)
peelType n tipe =
    if n <= 0 then
        Just (clearArrows tipe)

    else
        case unAlias tipe of
            Can.TLambda _ _ to ->
                peelType (n - 1) to

            _ ->
                Nothing


{-| Returns a type with every arrow slot, including those inside alias
arguments and bodies, set to `Can.noArrow`, so that `Fresh.mintNewNode` gives
each a fresh `ArrowId`. Where the old ids stayed in a copied type, its arrows would
share their lambda sets with those of the original.
-}
clearArrows : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
clearArrows tipe =
    case tipe of
        Can.TVar _ ->
            tipe

        Can.TLambda _ a b ->
            Can.TLambda Can.noArrow (clearArrows a) (clearArrows b)

        Can.TType h n args ->
            Can.TType h n (List.map clearArrows args)

        Can.TRecord fields ext ->
            Can.TRecord (CoreDict.map (\_ (Can.FieldType i t) -> Can.FieldType i (clearArrows t)) fields) ext

        Can.TUnit ->
            Can.TUnit

        Can.TTuple a b rest ->
            Can.TTuple (clearArrows a) (clearArrows b) (Maybe.map clearArrows rest)

        Can.TAlias h n args real ->
            Can.TAlias h
                n
                (List.map (\( pn, t ) -> ( pn, clearArrows t )) args)
                (case real of
                    Can.Holey t ->
                        Can.Holey (clearArrows t)

                    Can.Filled t ->
                        Can.Filled (clearArrows t)
                )



-- ============================================================================
-- ====== SMALL HELPERS ======
-- ============================================================================


{-| Returns how many arguments one call of `func` may carry, or `Nothing` when
it is not a global (a cycle's function included) with a positive arity in
`Gate.arity`.

The bound is the callee's predicted arity after this pass, capped by the
declared arity of the reference's own type. It is not the type's arrow count
alone: an arrow chain also counts the arrows of its result, so at
`b = s (k s) k` the reference to `s` has five arrows while `s bf uf x` takes
three, and merging five arguments into that call would be wrong. It is not the
pre-pass count either: a definition written at an alias's arity can take more
parameters once expanded, and merging only to the old count would leave a PAP
behind.

-}
calleeArity : Ctx -> TOpt.Expr TypeIds.MVarId -> Maybe Int
calleeArity ctx func =
    let
        capped global meta =
            case Kv.get global ctx.gate.arity of
                Just arity ->
                    if arity <= 0 then
                        Nothing

                    else
                        Just (min arity (declaredArity meta.tipe))

                Nothing ->
                    Nothing
    in
    case func of
        TOpt.VarGlobal _ g meta ->
            capped g meta

        _ ->
            -- `Gate.arity` has no entry for a kernel, nor for the value of a
            -- cycle, which is what a `VarCycle` names.
            Nothing


{-| Tells whether a call head is a `VarGlobal`, a `VarCycle` or a `VarKernel`, the
heads whose lambda arguments the continuation rule expands. A constructor that is
a `VarBox` is not among them.
-}
isNamedCallee : TOpt.Expr TypeIds.MVarId -> Bool
isNamedCallee func =
    case func of
        TOpt.VarGlobal _ _ _ ->
            True

        TOpt.VarCycle _ _ _ _ ->
            True

        TOpt.VarKernel _ _ _ _ _ ->
            True

        _ ->
            False


{-| Returns the attribution key of a call head: the comparable global of a
`VarGlobal` or `VarCycle`, `home.name` for a kernel, or the empty string for any
other head.
-}
calleeName : TOpt.Expr TypeIds.MVarId -> String
calleeName func =
    case func of
        TOpt.VarGlobal _ g _ ->
            TOpt.toComparableGlobal g

        TOpt.VarCycle _ home name _ ->
            TOpt.toComparableGlobal (TOpt.Global home name)

        TOpt.VarKernel _ _ home name _ ->
            home ++ "." ++ name

        _ ->
            ""


{-| Returns one fresh `_eta<n>` binder for each of the given types, with the
types' arrow slots cleared, and the counter advanced.

An Elm source name cannot begin with `_`, so these names differ from the names
written in the source. The counter makes them distinct within a node; whether it
goes on from one node to the next is `Ctx.perDefinition`.

-}
freshBinders : Ctx -> List (Can.Type TypeIds.MVarId) -> ( List ( Name, Can.Type TypeIds.MVarId ), Ctx )
freshBinders ctx types =
    let
        ( acc, next ) =
            List.foldl
                (\t ( out, n ) ->
                    ( ( "_eta" ++ String.fromInt n, clearArrows t ) :: out, n + 1 )
                )
                ( [], ctx.fresh )
                types
    in
    ( List.reverse acc, { ctx | fresh = next } )


{-| Returns a `VarLocal` reference to a binder.
-}
binderRef : ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId
binderRef ( name, tipe ) =
    TOpt.VarLocal name { tipe = tipe, tvar = Nothing }


{-| Returns the region of a `VarGlobal`, `VarCycle` or `TrackedVarLocal`, or
`A.zero` for any other expression.
-}
regionOf : TOpt.Expr TypeIds.MVarId -> A.Region
regionOf expr =
    case expr of
        TOpt.VarGlobal region _ _ ->
            region

        TOpt.VarCycle region _ _ _ ->
            region

        TOpt.TrackedVarLocal region _ _ ->
            region

        _ ->
            A.zero


{-| Returns the region of the first parameter, or `A.zero` for an empty list.
-}
locatedRegion : List ( A.Located Name, Can.Type TypeIds.MVarId ) -> A.Region
locatedRegion params =
    case params of
        ( located, _ ) :: _ ->
            A.toRegion located

        [] ->
            A.zero


{-| Returns the element at index `i`, counting from 0, if there is one.
-}
indexOf : Int -> List a -> Maybe a
indexOf i xs =
    List.head (List.drop i xs)


{-| Returns `f` mapped over a list in order, threading the context through.
-}
mapList : Ctx -> List a -> (Ctx -> a -> ( b, Ctx )) -> ( List b, Ctx )
mapList ctx xs f =
    let
        ( acc, ctx1 ) =
            List.foldl
                (\x ( out, c ) ->
                    let
                        ( y, c1 ) =
                            f c x
                    in
                    ( y :: out, c1 )
                )
                ( [], ctx )
                xs
    in
    ( List.reverse acc, ctx1 )


{-| Returns `f` mapped over a non-empty list in order, threading the context
through.
-}
mapNonempty : Ctx -> NE.Nonempty a -> (Ctx -> a -> ( b, Ctx )) -> ( NE.Nonempty b, Ctx )
mapNonempty ctx (NE.Nonempty x xs) f =
    let
        ( y, ctx1 ) =
            f ctx x

        ( ys, ctx2 ) =
            mapList ctx1 xs f
    in
    ( NE.Nonempty y ys, ctx2 )


{-| Returns `rebuild` applied to the expressions after `rewriteExpr`.
-}
mapExprs : Ctx -> List (TOpt.Expr TypeIds.MVarId) -> (List (TOpt.Expr TypeIds.MVarId) -> TOpt.Expr TypeIds.MVarId) -> ( TOpt.Expr TypeIds.MVarId, Ctx )
mapExprs ctx xs rebuild =
    Tuple.mapFirst rebuild (mapList ctx xs rewriteExpr)


{-| Returns the context with `f` applied to its metrics.
-}
bump : (Metrics -> Metrics) -> Ctx -> Ctx
bump f ctx =
    { ctx | metrics = f ctx.metrics }


{-| Returns the context with `bodiesSeen` increased by one.
-}
seeBody : Ctx -> Ctx
seeBody =
    bump (\m -> { m | bodiesSeen = m.bodiesSeen + 1 })


{-| Returns the metrics with the deficit histogram bucket for `n` increased: 1, 2, or 3 and above.
-}
countDeficit : Int -> Metrics -> Metrics
countDeficit n m =
    if n == 1 then
        { m | deficit1 = m.deficit1 + 1 }

    else if n == 2 then
        { m | deficit2 = m.deficit2 + 1 }

    else
        { m | deficit3 = m.deficit3 + 1 }


{-| Returns the counts with the one for `key` increased by one when `on` holds
(the config's `report`), and unchanged otherwise.
-}
tallyIf : Bool -> String -> CoreDict.Dict String Int -> CoreDict.Dict String Int
tallyIf on key d =
    if on then
        CoreDict.update key (\v -> Just (1 + Maybe.withDefault 0 v)) d

    else
        d


{-| Where a definition the definition rule expands sits: a top-level
`Define` or `TrackedDefine`, or a function definition of a cycle. Each is
counted separately, as `defs` and `cycleDefs`.
-}
type Site
    = TopLevel
    | CycleMember


{-| Returns the metrics with the expansion counter for `site` increased by one.
-}
countSite : Site -> Metrics -> Metrics
countSite site m =
    case site of
        TopLevel ->
            { m | defs = m.defs + 1 }

        CycleMember ->
            { m | cycleDefs = m.cycleDefs + 1 }
