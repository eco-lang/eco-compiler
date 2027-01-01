module Compiler.PreMono.TypedKernelValues exposing
    ( Metrics, emptyMetrics
    , run, runWith
    , Tables, tablesOf, runWithTables
    )

{-| A kernel function that works on any type usually takes and returns the values
of its type variables boxed. A call that supplies all its arguments adapts to
that: the caller boxes and unboxes as needed. A function value made from the
kernel alone would not. It would take and return boxed values even where its Elm
type says `Int`, `Float` or `Char`. This pass runs before monomorphization and
turns such function values into lambdas around a full call, which have the
representation of their Elm type.

A reference is a candidate in one of three forms:

  - a `TOpt.VarGlobal` that `AliasForward.aliasMap` resolves to a kernel, such as
    `Hash.value`, defined as `Eco.Kernel.FNV.value`;
  - a direct reference to a kernel, a `TOpt.VarKernel`;
  - `Debug.todo`, as a `TOpt.VarDebug`.

For the first two, the kernel's home must not be `Debug`, whose `toString` and
`log` are the business of `Compiler.PreMono.TypedDebugValues`. The kernel's ABI
must not be fixed: its type has a type variable, and it is not in
`KernelAbi.suffixSelectingKernels`. And a parameter, or the result, must be a
bare type variable. `Json.Decode.map : (a -> value) -> Decoder a -> Decoder value`
has none, so it is left alone.

The type looked at is the one in the kernel alias's definition, since the type at
the use may have no variable left. That type and the type at the use must have as
many arrows along the spine as the kernel has arguments, not counting arrows
inside a type alias. An alias more than eight references away from the definition
that names the kernel is not a candidate. A direct reference has only the type at
its use, and the arrows along that type's spine are taken as the kernel's
arguments. `Debug.todo` takes one argument, and is a candidate where its type at
the use has an arrow outside any type alias.

The rules are applied bottom-up:

  - A candidate that is not the function of a call becomes
    `\_kvN … -> K _kvN …`, with one parameter for each argument of the kernel.
  - A candidate called with too few arguments, such as
    `Platform.sendToApp router`, becomes `\_kvN … -> K a1 … _kvN …`. A supplied
    argument that is a call, for example, is bound first, as in
    `let _kvM = a1 in …`, so that it is evaluated once, outside the lambda. A
    string literal or a local variable is used in the lambda as it stands.

A call with all its arguments, counted as above, keeps its form. So does a direct
call of a coercion kernel with one argument (`KernelAbi.coercionKernels`), since
that call stands for the argument itself. A `Define` or `TrackedDefine` whose
whole body is a `TOpt.VarKernel` or a `TOpt.VarGlobal` is not rewritten.

An option, `etaKernels`, adds kernels of the homes `Basics`, `Bitwise`, `Char`,
`String` and `Utils`, whatever their ABI and type variables. With it, their calls
with too few arguments can become lambdas, and so can the direct references used
as function values to those that no alias in the graph names.

A lambda is typed from the reference's type at the use. `Fresh.freshenArrows`
gives that type new arrow ids and leaves its type variables those of the
enclosing definition, and `Fresh.mintNewNode` gives the lambda its own ids.

@docs Metrics, emptyMetrics
@docs run, runWith
@docs Tables, tablesOf, runWithTables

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


{-| What one run did.

`values` counts the references turned into lambdas, and `partials` the calls with
too few arguments turned into lambdas.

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


{-| The state threaded through the walk, and the facts about the graph it reads.

`fresh` is the number for the next `_kv` name. `declared` holds the types that
`declaredKernelTypes` finds.

-}
type alias Ctx =
    { state : AssignMVarIds.GlobalMVarState
    , fresh : Int
    , metrics : Metrics
    , aliases : Kv TOpt.Global AliasForward.Target
    , declared : Kv TOpt.Global (Can.Type TypeIds.MVarId)
    , etaKernels : Bool
    , aliasTargets : EverySet.EverySet ( Name, Name ) ( Name, Name ) -- the kernels an alias names, by home and name
    }



-- ====== THE PASS ======


{-| Does what `runWith False` does: the numbers in the `_kv` names count up
through the whole graph. The first argument is `etaKernels`, as for `runWith`.
-}
run :
    Bool
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
run =
    runWith False


{-| Rewrites the kernel references of `graph` as the module docstring describes,
and returns the graph, the advanced id state and the counts.

With `perDefinition`, the number in the `_kv` names starts at 0 again in each
node, so that a node's names do not depend on the nodes before it.
`etaKernels` switches on the option of that name.

-}
runWith :
    Bool
    -> Bool
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
runWith perDefinition etaKernels state graph =
    runWithTables (tablesOf graph) perDefinition etaKernels state graph


{-| What the pass looks up of the whole program: what each alias names, the kernels that an alias names, by home and name, and what
`declaredKernelTypes` returns.
-}
type Tables
    = Tables
        { aliases : Kv TOpt.Global AliasForward.Target
        , aliasTargets : EverySet.EverySet ( Name, Name ) ( Name, Name )
        , declared : Kv TOpt.Global (Can.Type TypeIds.MVarId)
        }


{-| Returns the tables of a program as the pass is given it. A graph that has every alias of the program is enough.
-}
tablesOf : TOpt.GlobalGraph TypeIds.MVarId -> Tables
tablesOf ((TOpt.GlobalGraph nodes _ _ _) as graph) =
    let
        ( aliases, _, _ ) =
            AliasForward.aliasMap graph

        aliasTargets : EverySet.EverySet ( Name, Name ) ( Name, Name )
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
    in
    Tables { aliases = aliases, aliasTargets = aliasTargets, declared = declaredKernelTypes nodes }


{-| Does what `runWith` does, for a graph that is the whole program or some nodes of it, with the tables of the program.
-}
runWithTables :
    Tables
    -> Bool
    -> Bool
    -> AssignMVarIds.GlobalMVarState
    -> TOpt.GlobalGraph TypeIds.MVarId
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState, Metrics )
runWithTables (Tables tables) perDefinition etaKernels state graph =
    let
        (TOpt.GlobalGraph nodes fields annotations schemeRoots) =
            graph

        ( newNodes, ctx1 ) =
            Dict.mapAccumL
                (\_ g node c ->
                    rewriteNode
                        { c
                            | state = AssignMVarIds.enter g c.state
                            , fresh =
                                if perDefinition then
                                    0

                                else
                                    c.fresh
                        }
                        node
                )
                { state = state
                , fresh = 0
                , metrics = emptyMetrics
                , aliases = tables.aliases
                , declared = tables.declared
                , etaKernels = etaKernels
                , aliasTargets = tables.aliasTargets
                }
                nodes
    in
    ( TOpt.GlobalGraph newNodes fields annotations schemeRoots, ctx1.state, ctx1.metrics )


{-| Returns, for each alias of a kernel, the kernel's type as the definition that
names the kernel records it.

An alias of an alias is followed through at most eight references to a global. One
further away has no entry.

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


{-| Rewrites the expressions of a `Define`, a `TrackedDefine` or a `Cycle`. A
`Define` or `TrackedDefine` whose whole body is a reference to a kernel or a
global is returned as it is, and so is a node of any other kind.
-}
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


{-| Rewrites the body of a definition.
-}
rewriteDef : Ctx -> TOpt.Def TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDef ctx def =
    case def of
        TOpt.Def region name bound tipe ->
            Tuple.mapFirst (\b -> TOpt.Def region name b tipe) (rewriteExpr ctx bound)

        TOpt.TailDef region name args body tipe tvar ->
            Tuple.mapFirst (\b -> TOpt.TailDef region name args b tipe tvar) (rewriteExpr ctx body)


{-| Rewrites `expr`, its children first. A reference that is not the function of a
call is given to `valueOrSelf`, and a call is built by `rewriteCall`.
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

                -- A matching reference is left to `rewriteCall`: it is being called, so it must not
                -- become a lambda by itself.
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


{-| Builds the call of `func` to `args`, which have been rewritten already. A call
of a coercion kernel with one argument stays a call, and any other is built by
`rewriteKernelCall`.
-}
rewriteCall : Ctx -> A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> TOpt.Meta TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteCall ctx region func args meta =
    if isCoercionCall func args then
        ( TOpt.Call region func args meta, ctx )

    else
        rewriteKernelCall ctx region func args meta


{-| Returns whether `func` applied to `args` is a direct call of a coercion kernel
with one argument, which `KernelAbi.coercionKernels` says to leave as it is.
-}
isCoercionCall : TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Bool
isCoercionCall func args =
    case ( func, args ) of
        ( TOpt.VarKernel _ _ home name _, [ _ ] ) ->
            KernelAbi.isCoercionKernel home name

        _ ->
            False


{-| Builds the call of `func` to `args`. When `kernelRef` or `kernelRefEta`
matches `func` and there are fewer arguments than the kernel takes, the result is
the lambda that `partialLambda` makes.
-}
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


{-| Returns `expr` as a `KernelRef` when the `etaKernels` option is on and `expr`
refers to a kernel of one of the `etaHomes`, directly or through an alias. The
kernel's ABI and type variables do not matter here.

The kernel must take an argument, and an alias's type at the use must have as
many arguments along its spine as the kernel takes. A direct reference must have
the prefix `Elm`.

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


{-| The homes of the kernels that `kernelRefEta` matches. They hold the functions
behind partial applications such as `modBy n` and `(/=) x`.
-}
etaHomes : List Name
etaHomes =
    [ "Basics", "Bitwise", "Char", "String", "Utils" ]


{-| Returns `expr` as `kernelRefEta` does when it is a direct reference to a
kernel that no alias in the graph names, and `Nothing` otherwise.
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


{-| A reference that this pass may turn into a lambda.

`arity` is the number of arguments the kernel is taken to have. For a
`TOpt.VarKernel` that is the number of arrows along the spine of its type at the
use. `rebuild` makes the same reference with another meta.

-}
type alias KernelRef =
    { arity : Int
    , meta : TOpt.Meta TypeIds.MVarId
    , rebuild : TOpt.Meta TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId
    }


{-| Returns `expr` as a `KernelRef` when it is a candidate by the rules in the
module docstring, the `etaKernels` option aside, and `Nothing` otherwise.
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
            -- The result of `Debug.todo : String -> a` may be a function at the use, as in
            -- `h : String -> Int -> Int; h = Debug.todo`. The kernel still takes one argument, and the
            -- rest of the type is the lambda's result.
            if List.length (Tuple.first (spine meta.tipe)) >= 1 then
                Just { arity = 1, meta = meta, rebuild = TOpt.VarDebug region "todo" home unused }

            else
                Nothing

        _ ->
            Nothing


{-| Returns a `KernelRef` with `arity`, `meta` and `rebuild` when `arity` is above
0, both `declared` and the type in `meta` have that many arguments along their
spines, and a parameter or the result of `declared` is a bare type variable.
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


{-| Returns whether a type is a type variable by itself.
-}
isBareVar : Can.Type TypeIds.MVarId -> Bool
isBareVar tipe =
    case tipe of
        Can.TVar _ ->
            True

        _ ->
            False


{-| Returns the `abiFixed` flag that `AliasForward.Target` would have for the
kernel `home.name` if the alias's definition gave it the type `tipe`.
-}
abiFixedKernel : Name -> Name -> Can.Type TypeIds.MVarId -> Bool
abiFixedKernel home name tipe =
    not (EverySet.member List.singleton home KernelAbi.alwaysPolymorphicModules)
        && (not (KernelAbi.hasAnyFreeVar tipe)
                || EverySet.member KernelAbi.comparePair ( home, name ) KernelAbi.suffixSelectingKernels
           )


{-| Returns the lambda that `valueLambda` makes when `kernelRef` or
`kernelValueEta` matches `expr`, and `expr` itself otherwise.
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


{-| Builds `\_kvN … -> K _kvN …` for the reference `ref`, with one parameter for
each argument the kernel takes. Returns `original` when the reference's type has
fewer arguments than that along its spine.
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


{-| Builds `\_kvN … -> K a1 … _kvN …` for the call of `ref` to `args`, which are
too few, with each argument that is not `trivial` bound by a `let` outside the
lambda. The call is rebuilt as it was when the reference's type has fewer
arguments along its spine than the kernel takes.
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
                            , (\e -> TOpt.Let TOpt.Alone (TOpt.Def region argName arg argType) e (TOpt.metaOf e)) :: ws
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


{-| Returns whether `partialLambda` copies the argument `expr` into the lambda
instead of binding it: a string, character, integer or float literal, a local
variable, or a `TOpt.VarGlobal`.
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


{-| Does what `spine` does, but stops after `n` arguments and takes the type that
is left as the result. `Debug.todo` needs this, because its type at a use can have
more arguments than the one it takes.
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


{-| Makes one parameter with a new `_kv` name for each of `types`, in order. The
types have their arrow slots cleared (`clearArrows`).
-}
freshBinders : Ctx -> List (Can.Type TypeIds.MVarId) -> ( List ( Name, Can.Type TypeIds.MVarId ), Ctx )
freshBinders ctx types =
    List.foldl
        (\t ( acc, c ) -> ( ( "_kv" ++ String.fromInt c.fresh, clearArrows t ) :: acc, { c | fresh = c.fresh + 1 } ))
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
