module Compiler.PreMono.TypedKernelValues exposing
    ( Metrics, emptyMetrics
    , run, runWith
    )

{-| Rewrites a polymorphic kernel used as a function value into a lambda around
a saturated call, before monomorphization, so that the closure it makes has the
kinds of its Elm type (plans/eco-span-02-canonical-kinds.md, G2; REP_CLOSURE_003).

A kernel whose type has a type variable, and that does not select a
type-specific variant by name (`KernelAbi.suffixSelectingKernels`), has one
implementation that takes and returns each type variable boxed (REP_ABI_001).
A saturated call adapts to it: the caller boxes the arguments and unboxes the
result. A reference to such a kernel used as a value does not: the closure it
makes has the kernel's boxed parameter and result kinds even where its Elm type
says `Int`, `Float` or `Char`. `List.map Json.Decode.succeed ints` passed a
closure taking a boxed `a`; `Hash.value` as a value returned its `Int` boxed.
The runtime used to convert at each call; it now aborts on such a closure.
This pass gives every such value the shape `\x -> succeed x` already has: a
lambda typed with the reference's type at the use, and whose body
is the saturated call that does the boxing.

A reference is rewritten when it is not the function of a saturated call, and
it is one of:

  - a `VarGlobal` to a kernel alias (`AliasForward.aliasMap` gives `ToKernel`)
    whose ABI is not fixed (`abiFixed` false) and whose home is not `Debug`,
    such as `Json.Decode.succeed = Elm.Kernel.Json.succeed`; the lambda's body
    calls the alias, so the call is handled exactly as a direct saturated call
    of the alias is;
  - a direct `VarKernel` with such a kernel, outside an alias node;
  - `Debug.todo` (`VarDebug`), which `TypedDebugValues` leaves alone.

and its type, along its outer arrow spine, has a bare type variable as a
parameter or as the result. A kernel with no such position (`List.length`,
`Json.Decode.map`) makes a canonical closure already and is left alone, and so
are `Debug.toString` and `Debug.log`, which `TypedDebugValues` rewrites.

The rules, applied bottom-up in every expression of every node:

  - a matching reference not in call position becomes
    `\_kvN … -> K _kvN …`, one parameter per spine argument;
  - a matching reference applied to fewer arguments than its spine has
    (`Platform.sendToApp router`) becomes `\_kvN … -> K a1 … _kvN …`, each
    supplied argument that is not a literal or a variable first bound outside
    the lambda (`let _kvM = a1 in …`), so it is evaluated once, when it is today.

Saturated calls are left alone, and so is an alias node itself (a node whose
whole body is a kernel reference): later passes treat such a node as the kernel.
So is a coercion kernel applied to its closure alone
(`KernelAbi.coercionKernels`, `Elm.Kernel.HtmlAsJson.taggerFunction tagger`,
MONO\_037's exception): that call is the closure itself, which code generation
lowers to the argument, and a lambda around the saturated call would give the
closure the parameter kind of the call's static type, which the kernel makes
up, instead of the tagger's own (plans/eco-0.3.0-elm-exp-issue-fixes.md F5).

The lambda's parameters and result take the reference's type at the use with
new arrow slots but the same variables (`Fresh.freshenArrows`), as in
`TypedDebugValues`: a copy with fresh variables would lose its tie to the
enclosing definition's variables. For `Debug.todo` the check above
reads `Debug.todo`'s declared shape (`String -> a`), since the reference's type
is the use's; its result is a bare variable, so it always matches. Every node
this pass builds goes through `Fresh.mintNewNode`, and a type it places at a new
position has its arrow slots cleared first.

@docs Metrics, emptyMetrics
@docs run, runWith

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Compiler.IR.Kernel.Abi as KernelAbi
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.Fresh as Fresh
import Data.Map as Dict
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict as CoreDict
import Kv exposing (Kv)



-- ====== METRICS ======


{-| What one run did: `values` counts the kernel values turned into lambdas,
`partials` the under-applied kernel calls turned into lambdas.
-}
type alias Metrics =
    { values : Int
    , partials : Int
    }


{-| Metrics with every count at zero.
-}
emptyMetrics : Metrics
emptyMetrics =
    { values = 0, partials = 0 }


type alias Ctx =
    { state : AssignMVarIds.GlobalMVarState
    , fresh : Int
    , metrics : Metrics
    , aliases : Kv TOpt.Global AliasForward.Target
    , declared : Kv TOpt.Global (Can.Type TypeIds.MVarId)
    , etaKernels : Bool -- inline.etaKernels (plans/eco-span-06 D7)
    , aliasTargets : EverySet.EverySet ( Name, Name ) ( Name, Name ) -- the kernels an alias names, by home and name
    }



-- ====== THE PASS ======


{-| Rewrites every node of `graph`, and returns the graph, the advanced id
state, and the metrics.
-}
run :
    Bool
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
run =
    runWith False


{-| `run`, with the `_kv<n>` counter restarted at 0 for every node when
`perDefinition` is set (`names.stable`, NAME\_001; plans/incremental-front-end-03-order-free-output.md
B2), so that a definition's
fresh binders do not depend on the definitions before it.
-}
runWith :
    Bool
    -> Bool
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
runWith perDefinition etaKernels state graph =
    let
        (TOpt.GlobalGraph nodes fields annotations schemeRoots) =
            graph

        ( aliases, _, _ ) =
            AliasForward.aliasMap graph

        aliasTargets =
            Kv.foldUnordered
                (\_ target acc ->
                    case target of
                        AliasForward.ToKernel _ home name _ _ ->
                            EverySet.insert identity ( home, name ) acc

                        _ ->
                            acc
                )
                EverySet.empty
                aliases

        ( newNodes, ctx1 ) =
            Dict.mapAccumL
                (\_ _ node c ->
                    rewriteNode
                        (if perDefinition then
                            { c | fresh = 0 }

                         else
                            c
                        )
                        node
                )
                { state = state
                , fresh = 0
                , metrics = emptyMetrics
                , aliases = aliases
                , declared = declaredKernelTypes nodes
                , etaKernels = etaKernels
                , aliasTargets = aliasTargets
                }
                nodes
    in
    ( TOpt.GlobalGraph newNodes fields annotations schemeRoots, ctx1.state, ctx1.metrics )


{-| The kernel's own type, as the body of each alias definition records it,
keyed by alias global, alias chains (`f = g`, `g = Elm.Kernel.M.k`) followed.
A reference's type is its use's instantiation, which may have no type variable
left (`Int -> Decoder Int`); whether the kernel takes or returns a type
variable is read from this type instead.
-}
declaredKernelTypes : Dict.Dict c TOpt.Global (TOpt.Node TypeIds.MVarId) -> Kv TOpt.Global (Can.Type TypeIds.MVarId)
declaredKernelTypes nodes =
    let
        bodyOf node =
            case node of
                TOpt.Define body _ _ ->
                    Just body

                TOpt.TrackedDefine _ body _ _ ->
                    Just body

                _ ->
                    Nothing

        ( kernels, links ) =
            Dict.foldl
                (\g node ( ks, ls ) ->
                    case bodyOf node of
                        Just (TOpt.VarKernel _ _ _ _ meta) ->
                            ( Kv.insert g meta.tipe ks, ls )

                        Just (TOpt.VarGlobal _ target _) ->
                            ( ks, Kv.insert g target ls )

                        _ ->
                            ( ks, ls )
                )
                ( Kv.empty, Kv.empty )
                nodes

        resolve fuel g =
            case Kv.get g kernels of
                Just t ->
                    Just t

                Nothing ->
                    if fuel <= 0 then
                        Nothing

                    else
                        Kv.get g links |> Maybe.andThen (resolve (fuel - 1))
    in
    Kv.foldUnordered
        (\g _ acc ->
            case resolve 8 g of
                Just t ->
                    Kv.insert g t acc

                Nothing ->
                    acc
        )
        kernels
        links


rewriteNode : Ctx -> TOpt.Node TypeIds.MVarId -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteNode ctx node =
    case node of
        TOpt.Define (TOpt.VarKernel _ _ _ _ _) _ _ ->
            ( node, ctx )

        TOpt.TrackedDefine _ (TOpt.VarKernel _ _ _ _ _) _ _ ->
            ( node, ctx )

        TOpt.Define (TOpt.VarGlobal _ _ _) _ _ ->
            ( node, ctx )

        TOpt.TrackedDefine _ (TOpt.VarGlobal _ _ _) _ _ ->
            ( node, ctx )

        TOpt.Define expr deps meta ->
            Tuple.mapFirst (\e -> TOpt.Define e deps meta) (rewriteExpr ctx expr)

        TOpt.TrackedDefine region expr deps meta ->
            Tuple.mapFirst (\e -> TOpt.TrackedDefine region e deps meta) (rewriteExpr ctx expr)

        TOpt.Cycle names values funcDefs deps ->
            let
                ( newValues, ctxV ) =
                    mapList ctx values (\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr c e))

                ( newFuncs, ctxF ) =
                    mapList ctxV funcDefs rewriteDef
            in
            ( TOpt.Cycle names newValues newFuncs deps, ctxF )

        _ ->
            ( node, ctx )


rewriteDef : Ctx -> TOpt.Def TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDef ctx def =
    case def of
        TOpt.Def region name bound tipe ->
            Tuple.mapFirst (\b -> TOpt.Def region name b tipe) (rewriteExpr ctx bound)

        TOpt.TailDef region name args body tipe tvar ->
            Tuple.mapFirst (\b -> TOpt.TailDef region name args b tipe tvar) (rewriteExpr ctx body)


{-| Rewrites `expr`, its children first. A matching kernel reference that is
not the function of a call becomes a lambda (`valueLambda`); calls are handled
by `rewriteCall`.
-}
rewriteExpr : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteExpr ctx expr =
    case expr of
        TOpt.VarGlobal _ _ _ ->
            valueOrSelf ctx expr

        TOpt.VarDebug _ _ _ _ _ ->
            valueOrSelf ctx expr

        TOpt.VarKernel _ _ _ _ _ ->
            valueOrSelf ctx expr

        TOpt.Call region func args meta ->
            let
                ( args1, ctx1 ) =
                    mapList ctx args rewriteExpr

                -- A kernel reference at the head is `rewriteCall`'s, never rewritten as a value: a
                -- saturated kernel call stays a call.
                ( func1, ctx2 ) =
                    case ( kernelRef ctx func, kernelRefEta ctx func ) of
                        ( Nothing, Nothing ) ->
                            rewriteExpr ctx1 func

                        _ ->
                            ( func, ctx1 )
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

        TOpt.Let def body meta ->
            let
                ( newDef, ctx1 ) =
                    rewriteDef ctx def

                ( newBody, ctx2 ) =
                    rewriteExpr ctx1 body
            in
            ( TOpt.Let newDef newBody meta, ctx2 )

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


{-| Builds the call of `func` to `args`: an under-applied matching kernel
reference becomes a lambda over the missing arguments (`partialLambda`).
-}
rewriteCall : Ctx -> A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteCall ctx region func args meta =
    if isCoercionCall func args then
        ( TOpt.Call region func args meta, ctx )

    else
        rewriteKernelCall ctx region func args meta


{-| Whether `func` applied to `args` is a coercion kernel applied to its closure
alone (`KernelAbi.coercionKernels`, MONO\_037's exception): the call is the
closure, and code generation lowers it to its argument, so it is not made a
lambda around a saturated call.
-}
isCoercionCall : TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Bool
isCoercionCall func args =
    case ( func, args ) of
        ( TOpt.VarKernel _ _ home name _, [ _ ] ) ->
            KernelAbi.isCoercionKernel home name

        _ ->
            False


rewriteKernelCall : Ctx -> A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteKernelCall ctx region func args meta =
    case kernelRef ctx func of
        Just ref ->
            if List.length args < ref.arity then
                partialLambda ctx region ref args meta

            else
                ( TOpt.Call region func args meta, ctx )

        Nothing ->
            case kernelRefEta ctx func of
                Just ref ->
                    if List.length args < ref.arity then
                        partialLambda ctx region ref args meta

                    else
                        ( TOpt.Call region func args meta, ctx )

                Nothing ->
                    ( TOpt.Call region func args meta, ctx )


{-| With `inline.etaKernels` (plans/eco-span-06 D7), a reference to a kernel of a
pure value module (`etaHomes`), directly or through an alias, whatever its ABI or
type variables: `rewriteCall` makes its partial application a lambda around the
saturated call, so the partial application becomes an ordinary lambda-set member
a template or a call site can call directly. Whole values go through
`kernelValueEta` instead. Kernels of other modules (Bytes, Json, the scheduler,
eco/system's) are left alone: other passes recognise their partial applications
by shape (`Decoder (Elm.Kernel.Bytes.read_u16 le)` in Bytes fusion), and effect
code hands them to kernels as they are.
-}
kernelRefEta : Ctx -> TOpt.Expr TypeIds.MVarId -> Maybe KernelRef
kernelRefEta ctx expr =
    if not ctx.etaKernels then
        Nothing

    else
        case expr of
            TOpt.VarGlobal region g meta ->
                case Kv.get g ctx.aliases of
                    Just (AliasForward.ToKernel _ home _ arity _) ->
                        if List.member home etaHomes && arity > 0 && List.length (Tuple.first (spine meta.tipe)) == arity then
                            Just { arity = arity, meta = meta, rebuild = TOpt.VarGlobal region g }

                        else
                            Nothing

                    _ ->
                        Nothing

            TOpt.VarKernel region prefix home name meta ->
                let
                    arity =
                        List.length (Tuple.first (spine meta.tipe))
                in
                if prefix == "Elm" && List.member home etaHomes && arity > 0 then
                    Just { arity = arity, meta = meta, rebuild = TOpt.VarKernel region prefix home name }

                else
                    Nothing

            _ ->
                Nothing


{-| The kernel modules whose kernels `kernelRefEta` rewrites: elm/core's pure value
functions, where the partial applications given to templates are
(`String.startsWith p`, `modBy n`, `(/=) x`).
-}
etaHomes : List Name
etaHomes =
    [ "Basics", "Bitwise", "Char", "String", "Utils" ]


{-| With `inline.etaKernels`, a direct kernel reference used as a value whose
kernel no alias names (only kernel-package Elm code writes one): no forwarding
specialization can exist for it (AbiCloning's `kernelForwarders`), so it becomes
`\_kv… -> K _kv…`. A kernel an alias names is left to the forwarder.
-}
kernelValueEta : Ctx -> TOpt.Expr TypeIds.MVarId -> Maybe KernelRef
kernelValueEta ctx expr =
    case expr of
        TOpt.VarKernel _ _ home name _ ->
            if EverySet.member identity ( home, name ) ctx.aliasTargets then
                Nothing

            else
                kernelRefEta ctx expr

        _ ->
            Nothing


{-| A reference this pass rewrites, with the number of arguments on its kernel's
outer arrow spine, its meta, and a way to rebuild it with another meta.
-}
type alias KernelRef =
    { arity : Int
    , meta : TOpt.Meta TypeIds.MVarId
    , rebuild : TOpt.Meta TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId
    }


{-| The reference `expr` as a `KernelRef` when this pass rewrites it (see the
module comment), else `Nothing`.
-}
kernelRef : Ctx -> TOpt.Expr TypeIds.MVarId -> Maybe KernelRef
kernelRef ctx expr =
    case expr of
        TOpt.VarGlobal region g meta ->
            case Kv.get g ctx.aliases of
                Just (AliasForward.ToKernel _ home _ arity abiFixed) ->
                    case ( abiFixed || home == "Debug", Kv.get g ctx.declared ) of
                        ( False, Just declared ) ->
                            candidate arity declared meta (TOpt.VarGlobal region g)

                        _ ->
                            Nothing

                _ ->
                    Nothing

        TOpt.VarKernel region prefix home name meta ->
            if home == "Debug" || abiFixedKernel home name meta.tipe then
                Nothing

            else
                candidate (List.length (Tuple.first (spine meta.tipe))) meta.tipe meta (TOpt.VarKernel region prefix home name)

        TOpt.VarDebug region "todo" home unused meta ->
            -- `Debug.todo : String -> a`: its result is a bare variable, which may be a function at the
            -- use (`h : String -> Int -> Int; h = Debug.todo`); the kernel still takes one argument
            -- (MONO_037), and the rest of the type is the lambda's result.
            if List.length (Tuple.first (spine meta.tipe)) >= 1 then
                Just { arity = 1, meta = meta, rebuild = TOpt.VarDebug region "todo" home unused }

            else
                Nothing

        _ ->
            Nothing


{-| A `KernelRef` of arity `arity` when the kernel's declared type `declared`
has that many arguments along its spine and a bare type variable as one of them
or as the result, and the reference's own type has as many arguments.
-}
candidate : Int -> Can.Type TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId -> (TOpt.Meta TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId) -> Maybe KernelRef
candidate arity declared meta rebuild =
    let
        ( params, result ) =
            spine declared
    in
    if
        arity > 0
            && List.length params == arity
            && List.length (Tuple.first (spine meta.tipe)) == arity
            && List.any isBareVar (result :: params)
    then
        Just { arity = arity, meta = meta, rebuild = rebuild }

    else
        Nothing


isBareVar : Can.Type TypeIds.MVarId -> Bool
isBareVar tipe =
    case tipe of
        Can.TVar _ ->
            True

        _ ->
            False


{-| Whether a call of kernel `home.name` with type `tipe` already has a fixed
ABI, as `AliasForward` decides for an alias: no free type variable, or a kernel
in `KernelAbi.suffixSelectingKernels`.
-}
abiFixedKernel : Name -> Name -> Can.Type TypeIds.MVarId -> Bool
abiFixedKernel home name tipe =
    not (EverySet.member List.singleton home KernelAbi.alwaysPolymorphicModules)
        && (not (KernelAbi.hasAnyFreeVar tipe)
                || EverySet.member KernelAbi.comparePair ( home, name ) KernelAbi.suffixSelectingKernels
           )


{-| `expr` rewritten by `valueLambda` when it is a matching kernel reference,
else `expr` itself.
-}
valueOrSelf : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
valueOrSelf ctx expr =
    case kernelRef ctx expr of
        Just ref ->
            valueLambda ctx ref expr

        Nothing ->
            case kernelValueEta ctx expr of
                Just ref ->
                    valueLambda ctx ref expr

                Nothing ->
                    ( expr, ctx )


{-| `\_kvN … -> K _kvN …`, one parameter per spine argument. A reference whose
type is not the expected arrow spine is left as it is (`original`).
-}
valueLambda : Ctx -> KernelRef -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
valueLambda ctx ref original =
    let
        ( useType, state1 ) =
            Fresh.freshenArrows ctx.state ref.meta.tipe

        ( paramTypes, resultType ) =
            spineTo ref.arity useType
    in
    if List.length paramTypes /= ref.arity then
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
        mint (bump (\m -> { m | values = m.values + 1 }) ctx1) lambda


{-| `\_kvN … -> K a1 … _kvN …` for the under-applied call `K a1 …`, with each
non-trivial supplied argument let-bound outside the lambda.
-}
partialLambda : Ctx -> A.Region -> KernelRef -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
partialLambda ctx region ref args callMeta =
    let
        ( useType, state1 ) =
            Fresh.freshenArrows ctx.state ref.meta.tipe

        ( paramTypes, resultType ) =
            spineTo ref.arity useType

        supplied =
            List.length args
    in
    if List.length paramTypes /= ref.arity then
        ( TOpt.Call region (ref.rebuild ref.meta) args callMeta, ctx )

    else
        let
            missing =
                List.drop supplied paramTypes

            ( binders, ctx1 ) =
                freshBinders { ctx | state = state1 } missing

            ( argRefs, wraps, ctx2 ) =
                List.foldl
                    (\arg ( refs, ws, c ) ->
                        if trivial arg then
                            ( arg :: refs, ws, c )

                        else
                            let
                                argName =
                                    "_kv" ++ String.fromInt c.fresh

                                argType =
                                    clearArrows (TOpt.typeOf arg)
                            in
                            ( TOpt.VarLocal argName (plainMeta argType) :: refs
                            , (\e -> TOpt.Let (TOpt.Def region argName arg argType) e (TOpt.metaOf e)) :: ws
                            , { c | fresh = c.fresh + 1 }
                            )
                    )
                    ( [], [], ctx1 )
                    args

            body =
                TOpt.Call region
                    (ref.rebuild { tipe = useType, tvar = ref.meta.tvar })
                    (List.reverse argRefs ++ List.map binderRef binders)
                    (plainMeta (clearArrows resultType))

            lambdaType =
                clearArrows (List.foldr (Can.TLambda Can.noArrow) resultType missing)

            lambda =
                TOpt.Function Nothing binders body (plainMeta lambdaType)

            -- The first argument's binding is outermost.
            wrapped =
                List.foldl (\w e -> w e) lambda wraps
        in
        mint (bump (\m -> { m | partials = m.partials + 1 }) ctx2) wrapped


{-| Whether evaluating `expr` again inside a lambda costs nothing and has no
effect: a literal, or a reference to a variable or a global.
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


mint : Ctx -> TOpt.Expr TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
mint ctx expr =
    let
        ( minted, state1 ) =
            Fresh.mintNewNode ctx.state expr
    in
    ( minted, { ctx | state = state1 } )


bump : (Metrics -> Metrics) -> Ctx -> Ctx
bump f ctx =
    { ctx | metrics = f ctx.metrics }


plainMeta : Can.Type TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId
plainMeta tipe =
    { tipe = tipe, tvar = Nothing }


{-| The parameter types and the final result of an arrow spine.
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


{-| Does what `spine` does, but stops after `n` arguments: the type left is the
result. A kernel's arity is the one it declares (MONO_037), which is less than
the reference's spine when the use makes its result variable a function.
-}
spineTo : Int -> Can.Type TypeIds.MVarId -> ( List (Can.Type TypeIds.MVarId), Can.Type TypeIds.MVarId )
spineTo n tipe =
    if n <= 0 then
        ( [], tipe )

    else
        case tipe of
            Can.TLambda _ a b ->
                let
                    ( rest, result ) =
                        spineTo (n - 1) b
                in
                ( a :: rest, result )

            _ ->
                ( [], tipe )


freshBinders : Ctx -> List (Can.Type TypeIds.MVarId) -> ( List ( Name, Can.Type TypeIds.MVarId ), Ctx )
freshBinders ctx types =
    List.foldl
        (\t ( acc, c ) -> ( ( "_kv" ++ String.fromInt c.fresh, clearArrows t ) :: acc, { c | fresh = c.fresh + 1 } ))
        ( [], ctx )
        types
        |> Tuple.mapFirst List.reverse


binderRef : ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId
binderRef ( name, tipe ) =
    TOpt.VarLocal name (plainMeta tipe)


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


mapNonempty : Ctx -> NE.Nonempty a -> (Ctx -> a -> ( b, Ctx )) -> ( NE.Nonempty b, Ctx )
mapNonempty ctx (NE.Nonempty x xs) f =
    let
        ( y, ctx1 ) =
            f ctx x

        ( ys, ctx2 ) =
            mapList ctx1 xs f
    in
    ( NE.Nonempty y ys, ctx2 )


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


{-| `tipe` with every arrow slot cleared, so that `Fresh.mintNewNode` gives each
a fresh id at its new position. Type-variable ids are kept.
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
