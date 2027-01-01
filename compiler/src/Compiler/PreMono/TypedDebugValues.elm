module Compiler.PreMono.TypedDebugValues exposing
    ( Metrics, emptyMetrics
    , run
    , Tables, tablesOf, runWithTables
    )

{-| `Debug.toString` and `Debug.log` need the type of the value they show to
print its constructor and field names. A call that supplies all their arguments
is compiled with that type. A function value made from the kernel alone, as in
`List.map Debug.toString xs`, is not. This pass runs before monomorphization
and turns such function values into lambdas around a full call.

`Debug.toString` takes one argument and `Debug.log` two. The rules are applied
bottom-up:

  - `Debug.toString` that is not the function of a call becomes
    `\_dbgN -> Debug.toString _dbgN`.
  - `Debug.log` that is not the function of a call becomes
    `\_dbgN _dbgM -> Debug.log _dbgN _dbgM`.
  - `Debug.log label`, with one argument, becomes `\_dbgN -> Debug.log label _dbgN`.
    A label that is a call, for example, is bound first, as in
    `let _dbgM = label in …`, so that it is evaluated once, outside the lambda.
    A string literal or a local variable is used in the lambda as it stands.
  - `(Debug.log label) x more…` becomes the one call `Debug.log label x more…`.

A call that already has all its arguments keeps its form. `Debug.todo` is not
rewritten here.

A reference to one of the two functions is recognised in three forms:
`TOpt.VarDebug`, a direct reference to the kernel (`TOpt.VarKernel` with the
home `Debug`), and a `TOpt.VarGlobal` that `AliasForward.aliasMap` resolves to
that kernel. The new lambda calls the reference in the form it had. A `Define`
or `TrackedDefine` whose whole body is a `TOpt.VarKernel` is not rewritten.

The first three rules need the type at the use to have exactly as many arrows
along its spine as the function has arguments, not counting arrows inside a type
alias. Where the count differs, as for `Debug.log` used to log a function, the
expression keeps its form.

A lambda is typed from the reference's type at the use. `Fresh.freshenArrows`
gives that type new arrow ids and leaves its type variables those of the
enclosing definition, and `Fresh.mintNewNode` gives the lambda its own ids.
The number in a `_dbgN` name counts up from 0 in each top-level definition.

@docs Metrics, emptyMetrics
@docs run
@docs Tables, tablesOf, runWithTables

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.Fresh as Fresh
import Data.Map as Dict
import Data.NonEmptyList as NE
import Dict as CoreDict
import Kv exposing (Kv)



-- ====== METRICS ======


{-| What one run did.

`rewritten` counts the function values and the one-argument calls of `Debug.log`
turned into lambdas. `flattened` counts the calls `(Debug.log label) x` merged
into one.

-}
type alias Metrics =
    { rewritten : Int
    , flattened : Int
    }


{-| Metrics with every count at zero.
-}
emptyMetrics : Metrics
emptyMetrics =
    { rewritten = 0, flattened = 0 }


{-| The state threaded through the walk: the id state, the number for the next
`_dbg` name, the counts so far, and the alias definitions of the graph with
their targets.
-}
type alias Ctx =
    { state : AssignMVarIds.GlobalMVarState
    , fresh : Int
    , metrics : Metrics
    , aliases : Kv TOpt.Global AliasForward.Target
    }



-- ====== THE PASS ======


{-| Rewrites the function values of `graph` as the module docstring describes, and
returns the graph, the advanced id state and the counts.
-}
run :
    AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
run state graph =
    runWithTables (tablesOf graph) state graph


{-| What the pass looks up of the whole program: what each alias names.
-}
type Tables
    = Tables (Kv TOpt.Global AliasForward.Target)


{-| Returns the tables of a program as the pass is given it. A graph that has every alias of the program is enough.
-}
tablesOf : TOpt.GlobalGraph TypeIds.MVarId -> Tables
tablesOf graph =
    case AliasForward.aliasMap graph of
        ( aliases, _, _ ) ->
            Tables aliases


{-| Does what `run` does, for a graph that is the whole program or some nodes of it, with the tables of the program.
-}
runWithTables :
    Tables
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
runWithTables (Tables aliases) state graph =
    let
        (TOpt.GlobalGraph nodes fields annotations schemeRoots) =
            graph

        ( newNodes, ctx1 ) =
            Dict.mapAccumL (\_ g node c -> rewriteNode { c | state = AssignMVarIds.enter g c.state, fresh = 0 } node)
                { state = state, fresh = 0, metrics = emptyMetrics, aliases = aliases }
                nodes
    in
    ( TOpt.GlobalGraph newNodes fields annotations schemeRoots, ctx1.state, ctx1.metrics )


{-| Rewrites the expressions of a `Define`, a `TrackedDefine` or a `Cycle`. A
`Define` or `TrackedDefine` whose whole body is a reference to a kernel other than
`Debug` is returned as it is, and so is a node of any other kind.
-}
rewriteNode : Ctx -> TOpt.Node TypeIds.MVarId -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteNode ctx node =
    case node of
        TOpt.Define (TOpt.VarKernel _ _ home _ _) _ _ ->
            if home == "Debug" then
                rewriteDefine ctx node

            else
                ( node, ctx )

        TOpt.TrackedDefine _ (TOpt.VarKernel _ _ home _ _) _ _ ->
            if home == "Debug" then
                rewriteDefine ctx node

            else
                ( node, ctx )

        _ ->
            rewriteDefine ctx node


{-| Rewrites the uses of the `Debug` kernels in one node, also when the node is nothing but such a kernel.
-}
rewriteDefine : Ctx -> TOpt.Node TypeIds.MVarId -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteDefine ctx node =
    case node of
        TOpt.Define expr deps meta ->
            Tuple.mapFirst (\e -> TOpt.Define e deps meta) (rewriteExpr ctx expr)

        TOpt.TrackedDefine region expr deps meta ->
            Tuple.mapFirst (\e -> TOpt.TrackedDefine region e deps meta) (rewriteExpr ctx expr)

        TOpt.Cycle names values funcDefs deps ->
            let
                ( newValues, ctxV ) =
                    mapList ctx values (\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr { c | fresh = 0 } e))

                ( newFuncs, ctxF ) =
                    mapList ctxV funcDefs (\c def -> rewriteDef { c | fresh = 0 } def)
            in
            ( TOpt.Cycle names newValues newFuncs deps, ctxF )

        _ ->
            ( node, ctx )


{-| Rewrites the body of a definition.
-}
rewriteDef : Ctx -> TOpt.Def TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDef ctx def =
    case def of
        TOpt.Def region name bound tipe ->
            Tuple.mapFirst (\b -> TOpt.Def region name b tipe) (rewriteExpr ctx bound)

        TOpt.TailDef region name args body tipe tvar ->
            Tuple.mapFirst (\b -> TOpt.TailDef region name args b tipe tvar) (rewriteExpr ctx body)


{-| Rewrites `expr`, its children first. A `Debug.toString` or `Debug.log` that is
not the function of a call becomes a lambda (`valueLambda`), and a call is built
by `rewriteCall`.
-}
rewriteExpr : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteExpr ctx expr =
    case expr of
        TOpt.VarDebug _ _ _ _ _ ->
            valueOrSelf ctx expr

        TOpt.VarKernel _ _ _ _ _ ->
            valueOrSelf ctx expr

        TOpt.VarGlobal _ _ _ ->
            valueOrSelf ctx expr

        TOpt.Call region func args meta ->
            let
                ( args1, ctx1 ) =
                    mapList ctx args rewriteExpr

                ( func1, ctx2 ) =
                    rewriteCallee ctx1 func
            in
            rewriteCall ctx2 region func1 args1 meta

        TOpt.List region items meta ->
            Tuple.mapFirst (\xs -> TOpt.List region xs meta) (mapList ctx items rewriteExpr)

        TOpt.Function lamId params body meta ->
            Tuple.mapFirst (\b -> TOpt.Function lamId params b meta) (rewriteExpr ctx body)

        TOpt.TrackedFunction lamId params body meta ->
            Tuple.mapFirst (\b -> TOpt.TrackedFunction lamId params b meta) (rewriteExpr ctx body)

        TOpt.TailCall name args meta ->
            Tuple.mapFirst (\xs -> TOpt.TailCall name xs meta)
                (mapList ctx args (\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr c e)))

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
            Tuple.mapFirst (\b -> TOpt.Destruct destructor b meta) (rewriteExpr ctx body)

        TOpt.Case label root decider jumps meta ->
            let
                ( newDecider, ctx1 ) =
                    rewriteDecider ctx decider

                ( newJumps, ctx2 ) =
                    mapList ctx1 jumps (\c ( i, e ) -> Tuple.mapFirst (Tuple.pair i) (rewriteExpr c e))
            in
            ( TOpt.Case label root newDecider newJumps meta, ctx2 )

        TOpt.Access inner region field meta ->
            Tuple.mapFirst (\i -> TOpt.Access i region field meta) (rewriteExpr ctx inner)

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


{-| Rewrites the function of a call. A `Debug.toString` or `Debug.log` reference
stays as it is. In a `Debug.log label` only the label is rewritten, so that
`rewriteCall` can merge the two calls.
-}
rewriteCallee : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteCallee ctx func =
    case ( debugRef ctx func, func ) of
        ( Just _, _ ) ->
            ( func, ctx )

        ( Nothing, TOpt.Call region dbg [ label ] meta ) ->
            if Maybe.map .name (debugRef ctx dbg) == Just "log" then
                Tuple.mapFirst (\l -> TOpt.Call region dbg [ l ] meta) (rewriteExpr ctx label)

            else
                rewriteExpr ctx func

        _ ->
            rewriteExpr ctx func


{-| Builds the call of `func` to `args`, which have been rewritten already. A call
of `Debug.log label` is merged by `flatten`, and a `Debug.log` with one argument
becomes a lambda by `partialLog`.
-}
rewriteCall : Ctx -> A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteCall ctx region func args meta =
    case ( func, args ) of
        ( TOpt.Call _ dbg [ label ] _, x :: more ) ->
            if Maybe.map .name (debugRef ctx dbg) == Just "log" then
                flatten ctx region dbg label x more meta

            else
                ( TOpt.Call region func args meta, ctx )

        _ ->
            case ( debugRef ctx func, args ) of
                ( Just ref, [ label ] ) ->
                    if ref.name == "log" then
                        partialLog ctx region ref label meta

                    else
                        ( TOpt.Call region func args meta, ctx )

                _ ->
                    ( TOpt.Call region func args meta, ctx )


{-| Builds the call `Debug.log label x more…` from `(Debug.log label) x more…`,
where `dbg` is the reference to `Debug.log`. Any arguments past `x` stay in the
one call, although `Debug.log` takes two.
-}
flatten : Ctx -> A.Region -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
flatten ctx region dbg label x more meta =
    ( TOpt.Call region dbg (label :: x :: more) meta
    , bump (\m -> { m | flattened = m.flattened + 1 }) ctx
    )


{-| A reference to `Debug.toString` or `Debug.log`, in any of its three forms.

`name` is the kernel's name, `toString` or `log`, also when the reference is to
an alias. `rebuild` makes the same reference with another meta.

-}
type alias DebugRef =
    { name : Name
    , meta : TOpt.Meta TypeIds.MVarId
    , rebuild : TOpt.Meta TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId
    }


{-| Returns `expr` as a `DebugRef` when it is a reference to `Debug.toString` or
`Debug.log`, directly or through an alias, and `Nothing` otherwise.
-}
debugRef : Ctx -> TOpt.Expr TypeIds.MVarId -> Maybe DebugRef
debugRef ctx expr =
    case expr of
        TOpt.VarGlobal region g meta ->
            case Kv.get g ctx.aliases of
                Just (AliasForward.ToKernel _ "Debug" name _ _) ->
                    if name == "toString" || name == "log" then
                        Just { name = name, meta = meta, rebuild = TOpt.VarGlobal region g }

                    else
                        Nothing

                _ ->
                    Nothing

        TOpt.VarDebug region name home unused meta ->
            if name == "toString" || name == "log" then
                Just { name = name, meta = meta, rebuild = TOpt.VarDebug region name home unused }

            else
                Nothing

        TOpt.VarKernel region prefix "Debug" name meta ->
            if name == "toString" || name == "log" then
                Just { name = name, meta = meta, rebuild = TOpt.VarKernel region prefix "Debug" name }

            else
                Nothing

        _ ->
            Nothing


{-| Returns the lambda that `valueLambda` makes when `expr` is a `Debug.toString`
or `Debug.log` reference, and `expr` itself otherwise.
-}
valueOrSelf : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
valueOrSelf ctx expr =
    case debugRef ctx expr of
        Just ref ->
            valueLambda ctx ref expr

        Nothing ->
            ( expr, ctx )


{-| Builds `\_dbgN -> Debug.toString _dbgN` or
`\_dbgN _dbgM -> Debug.log _dbgN _dbgM` for the reference `ref`. Returns
`original` when the reference's type does not have exactly that many arguments
along its spine.
-}
valueLambda : Ctx -> DebugRef -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
valueLambda ctx ref original =
    let
        ( useType, state1 ) =
            Fresh.freshenArrows ctx.state ref.meta.tipe

        ( paramTypes, resultType ) =
            spine useType

        arity =
            if ref.name == "log" then
                2

            else
                1
    in
    if List.length paramTypes /= arity then
        ( original, ctx )

    else
        let
            ( binders, ctx1 ) =
                freshBinders { ctx | state = state1 } paramTypes

            body =
                TOpt.Call A.zero
                    (ref.rebuild { tipe = useType, tvar = ref.meta.tvar })
                    (List.map binderRef binders)
                    (plainMeta (clearArrows resultType))

            lambda =
                TOpt.Function Nothing binders body (plainMeta (clearArrows useType))
        in
        mint (bump (\m -> { m | rewritten = m.rewritten + 1 }) ctx1) lambda


{-| Builds `\_dbgN -> Debug.log label _dbgN` for the call `Debug.log label`, with
a label that is not `trivial` bound by a `let` outside the lambda. The call is
rebuilt as it was when the reference's type does not have exactly two arguments
along its spine.
-}
partialLog : Ctx -> A.Region -> DebugRef -> TOpt.Expr TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
partialLog ctx region ref label callMeta =
    let
        ( useType, state1 ) =
            Fresh.freshenArrows ctx.state ref.meta.tipe
    in
    case spine useType of
        ( [ _, valueType ], resultType ) ->
            let
                ( binders, ctx1 ) =
                    freshBinders { ctx | state = state1 } [ valueType ]

                ( labelRef, wrap, ctx2 ) =
                    if trivial label then
                        ( label, identity, ctx1 )

                    else
                        let
                            labelName =
                                "_dbg" ++ String.fromInt ctx1.fresh

                            labelType =
                                TOpt.typeOf label
                        in
                        ( TOpt.VarLocal labelName (plainMeta labelType)
                        , \e -> TOpt.Let TOpt.Alone (TOpt.Def region labelName label labelType) e (TOpt.metaOf e)
                        , { ctx1 | fresh = ctx1.fresh + 1 }
                        )

                body =
                    TOpt.Call region
                        (ref.rebuild { tipe = useType, tvar = ref.meta.tvar })
                        (labelRef :: List.map binderRef binders)
                        (plainMeta (clearArrows resultType))

                lambdaType =
                    clearArrows (Can.TLambda Can.noArrow valueType resultType)

                lambda =
                    TOpt.Function Nothing binders body (plainMeta lambdaType)
            in
            mint (bump (\m -> { m | rewritten = m.rewritten + 1 }) ctx2) (wrap lambda)

        _ ->
            ( TOpt.Call region (ref.rebuild ref.meta) [ label ] callMeta, ctx )


{-| Returns whether `partialLog` copies the label `expr` into the lambda instead
of binding it: a string, character, integer or float literal, a local variable,
or a `TOpt.VarGlobal`.
-}
trivial : TOpt.Expr TypeIds.MVarId -> Bool
trivial expr =
    case expr of
        TOpt.Str _ _ _ ->
            True

        TOpt.Chr _ _ _ ->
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

        _ ->
            False



-- ====== HELPERS ======


{-| Gives the new nodes of `expr` their lambda and arrow ids
(`Fresh.mintNewNode`), advancing the id state in the context.
-}
mint : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
mint ctx expr =
    let
        ( minted, state1 ) =
            Fresh.mintNewNode ctx.state expr
    in
    ( minted, { ctx | state = state1 } )


{-| Returns the context with `f` applied to its metrics.
-}
bump : (Metrics -> Metrics) -> Ctx -> Ctx
bump f ctx =
    { ctx | metrics = f ctx.metrics }


{-| Returns a meta with the type `tipe` and no solver variable.
-}
plainMeta : Can.Type TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId
plainMeta tipe =
    { tipe = tipe, tvar = Nothing }


{-| Returns the parameter types and the final result of a function type. A type
alias is not looked into, so it ends the spine.
-}
spine : Can.Type TypeIds.MVarId -> ( List (Can.Type TypeIds.MVarId), Can.Type TypeIds.MVarId )
spine tipe =
    case tipe of
        Can.TLambda _ a b ->
            let
                ( rest, result ) =
                    spine b
            in
            ( a :: rest, result )

        _ ->
            ( [], tipe )


{-| Makes one parameter with a new `_dbg` name for each of `types`, in order. The
types have their arrow slots cleared (`clearArrows`).
-}
freshBinders : Ctx -> List (Can.Type TypeIds.MVarId) -> ( List ( Name, Can.Type TypeIds.MVarId ), Ctx )
freshBinders ctx types =
    List.foldl
        (\t ( acc, c ) -> ( ( "_dbg" ++ String.fromInt c.fresh, clearArrows t ) :: acc, { c | fresh = c.fresh + 1 } ))
        ( [], ctx )
        types
        |> Tuple.mapFirst List.reverse


{-| Returns a reference to a parameter that `freshBinders` made.
-}
binderRef : ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId
binderRef ( name, tipe ) =
    TOpt.VarLocal name (plainMeta tipe)


{-| Applies `f` to each item from first to last, passing the context along, and
returns the results in the same order.
-}
mapList : Ctx -> List a -> (Ctx -> a -> ( b, Ctx )) -> ( List b, Ctx )
mapList ctx items f =
    List.foldl
        (\item ( acc, c ) ->
            let
                ( item1, c1 ) =
                    f c item
            in
            ( item1 :: acc, c1 )
        )
        ( [], ctx )
        items
        |> Tuple.mapFirst List.reverse


{-| Does what `mapList` does, for a list that is not empty.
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


{-| Rewrites the branch bodies held in a decision tree. The bodies its jumps lead
to are in the `Case` node's jump list and are not reached from here.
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


{-| Returns `tipe` with each arrow slot in it cleared, so that `Fresh.mintNewNode`
gives the arrows new ids at the type's new position. Type variables are kept.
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
