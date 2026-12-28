module Compiler.PreMono.AssignMVarIds exposing
    ( GlobalMVarState, assignIds
    , freshMVarId, mintLamId, mintArrowId
    )

{-| Monomorphization works on the whole program at once, but in a typed graph a
type variable is a name, and one name can stand for different variables in
different definitions. This module gives the type variables, lambdas and arrows
of a merged typed graph ids that mean the same throughout the program, turning
a `TOpt.GlobalGraph SharedType.Var` into a `TOpt.GlobalGraph MVarId`.

Three supplies of ids are drawn from as the graph is walked. An _MVarId_ names a
type variable. A source-lambda id is stamped onto every `Function` and
`TrackedFunction`, replacing whatever id it had. An _ArrowId_ is put into the
slot of every `Can.TLambda`, so every arrow of the output carries an `Arrow`
slot. The three id types are described in `Compiler.Core.TypeIds`.

A type variable's super-type, such as `number` or `comparable`, is not kept in
the type. It is recorded in a side table, the _super table_ (`superVars`),
keyed by the MVarId, and a variable with no super-type has no entry. In
`assignIds` the super-type of a variable with a solver root is read from the
root, and that of any other variable from its name, by Elm's rule that a type
variable named `number`, `comparable`, `appendable` or `compappend`, or with one
of these as a prefix, carries that constraint (`Compiler.Core.Name`).

Names are resolved within a _scope_, in which one name means one MVarId. Each
global's annotation and each global's node starts a new scope, and so does each
definition of a `Cycle`; a scope's names are dropped when it ends, while the
supplies carry on. A `let` does not start one: the type checker names all variables
of a top-level definition apart, and a type variable of the definition must keep its
id in its `let`s, because the id is how the solver engine finds the variable's type.
A name that the global's scheme roots
(`SolverRoots.SchemeRootsForDef`) map to a solver root is resolved through that
root instead. Names mapped to one root of one module get one MVarId, whatever
scope they are met in, and its super-type is the one the scheme roots give with
the root. A root index is numbered from zero in each module's solve, so roots
are keyed by the pair of home module and index; the index alone would join
unrelated variables of different modules.

Arrows are resolved the same way when `assignIds` is asked to use solver roots:
every arrow stamped with one `SolverRoot` of one module gets one `ArrowId`.
Otherwise, and for any arrow without a `SolverRoot` stamp, each occurrence gets
a fresh `ArrowId`.

In the graph a type is not always written out: a variable `SharedType.Shared n t`
stands for the type `t`, row `n` of the type table that the graph's module was read
with (`Compiler.IR.Typed.SharedType`). With solver roots in use the walk rewrites
such a row once in a module and returns the same type each time it is met again.
This changes no id. The types that are shared have no variable, and every arrow in
them has a solver root, so a second walk would draw nothing from the supplies and
return an equal type. The modules of a package share one table, but a root index
means another arrow in each of them, so what was rewritten in one module is not used
in another. Without solver roots every occurrence is rewritten, because each of its
arrows needs an id of its own.

The walk visits the annotations and then the nodes, each in key order, so the
ids are the same every time a given graph is processed with the same flags. The
returned state holds the supplies where the walk left them; `freshMVarId`,
`mintLamId` and `mintArrowId` draw further ids from it that collide with none
assigned here.

@docs GlobalMVarState, assignIds
@docs freshMVarId, mintLamId, mintArrowId

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.SolverRoots as SolverRoots
import Data.Map as DMap
import Data.NonEmptyList as NE
import Dict exposing (Dict)


{-| The id supplies and side tables of one assignment, together with the
counts of an optional census.

`superVars` is the super table, keyed by `Id.toComparable` of an MVarId.
`nextLam` is the source-lambda id supply; ids are drawn from it in order from
`TypeIds.firstSrcLambdaId`, so the number minted is the distance between the
two. `rootEnv` and `arrowRootEnv` map a pair of home module and solver root
index to the MVarId or `ArrowId` given to that root. `sharedTypes` maps the rows
of shared types that the walk has met in the module `sharedModule` (a home module's
key) to those types with ids assigned; it starts again when the walk meets a shared
type in another module. All of these are empty in the state `assignIds` returns.

The census, kept only when `stampCensusOn` is set, classifies each type the walk
starts on (not each subtree) by the number of new `ArrowId`s it drew from the
supply: all of them stamped (`typesAll`), none (`typesNone`, with
`arrowsInNone`), or some (`typesPartial`, with `arrowsUnstampedInPartial`). A
type that draws no new `ArrowId` (no arrows, or every arrow reusing a root's id)
is not counted. Nothing increments `arrowsStamped`, so every counted type is
counted in `typesNone`.

-}
type alias GlobalMVarState =
    { nextId : TypeIds.MVarId
    , superVars : Dict Int Vars.SuperType
    , rootEnv : Dict ( String, Int ) TypeIds.MVarId
    , nextLam : TypeIds.SrcLambdaId
    , nextArrow : TypeIds.ArrowId
    , arrowRootEnv : Dict ( String, Int ) TypeIds.ArrowId
    , sharedModule : String
    , sharedTypes : Dict Int (Can.Type TypeIds.MVarId)

    -- The census
    , stampCensusOn : Bool
    , arrowsStamped : Int -- arrows with a SolverRoot stamp; nothing increments it
    , typesAll : Int
    , typesNone : Int
    , typesPartial : Int
    , arrowsInNone : Int
    , arrowsUnstampedInPartial : Int
    }


{-| The MVarIds given to the type variable names of one scope, as the module
docstring defines a scope. A name is added when it is first met. A name
resolved through a solver root is not here but in `GlobalMVarState.rootEnv`,
under its root.

This is a name for a `Dict`, not a new type.

-}
type alias SchemeEnv =
    Dict Name TypeIds.MVarId


{-| The current scope, the state being threaded, and what the walk knows about
the global it is inside: its scheme roots and its home module's key.
-}
type alias Ctx =
    { env : SchemeEnv
    , state : GlobalMVarState
    , schemeRootsForDef : SolverRoots.SchemeRootsForDef
    , moduleKey : String
    , useSolverRoots : Bool -- one ArrowId per SolverRoot, rather than one per arrow
    }


{-| Returns the next source-lambda id and the context with the supply advanced.
-}
freshLamId : Ctx -> ( TypeIds.SrcLambdaId, Ctx )
freshLamId ctx =
    let
        st =
            ctx.state

        lamId =
            st.nextLam
    in
    ( lamId
    , { ctx | state = { st | nextLam = Id.succ lamId } }
    )


{-| Returns the next source-lambda id and the state with the supply advanced,
for code that holds a `GlobalMVarState` after assignment. An id drawn from this
supply differs from those already drawn from it.
-}
mintLamId : GlobalMVarState -> ( TypeIds.SrcLambdaId, GlobalMVarState )
mintLamId st =
    let
        lamId =
            st.nextLam
    in
    ( lamId
    , { st | nextLam = Id.succ lamId }
    )


{-| Returns the next `ArrowId` and the state with the supply advanced, for
code that holds a `GlobalMVarState` after assignment.
-}
mintArrowId : GlobalMVarState -> ( TypeIds.ArrowId, GlobalMVarState )
mintArrowId st =
    ( st.nextArrow, { st | nextArrow = Id.succ st.nextArrow } )


{-| Returns the next `ArrowId` and the context with the supply advanced.
-}
freshArrowId : Ctx -> ( TypeIds.ArrowId, Ctx )
freshArrowId ctx =
    let
        st =
            ctx.state

        arrowId =
            st.nextArrow
    in
    ( arrowId, { ctx | state = { st | nextArrow = Id.succ arrowId } } )


{-| Returns the `ArrowId` of the solver root `rootIdx` of the current module,
giving the root a fresh one the first time it is met.

Arrows stamped with the same root share an `ArrowId` even where they are
separate occurrences, such as an annotation's arrow and the matching arrow of
the body.

-}
ensureArrowIdForRoot : Int -> Ctx -> ( TypeIds.ArrowId, Ctx )
ensureArrowIdForRoot rootIdx ctx =
    let
        key =
            ( ctx.moduleKey, rootIdx )
    in
    case Dict.get key ctx.state.arrowRootEnv of
        Just arrowId ->
            ( arrowId, ctx )

        Nothing ->
            let
                ( arrowId, ctx1 ) =
                    freshArrowId ctx

                st =
                    ctx1.state
            in
            ( arrowId, { ctx1 | state = { st | arrowRootEnv = Dict.insert key arrowId st.arrowRootEnv } } )


{-| Runs `work` in a new, empty scope and returns its result with the outer
scope restored and the state `work` left behind.
-}
withFreshBinding : Ctx -> (Ctx -> ( a, Ctx )) -> ( a, Ctx )
withFreshBinding outerCtx work =
    let
        bindingCtx =
            { outerCtx | env = Dict.empty }

        ( result, bindingCtx1 ) =
            work bindingCtx
    in
    ( result, { outerCtx | state = bindingCtx1.state } )



-- ============================================================================
-- ENTRY POINT
-- ============================================================================


{-| Returns `graph` with an identity given to every type variable, lambda and
arrow, as the module docstring describes, and the state the supplies ended in.

The first flag makes arrows of one module stamped with the same `SolverRoot`
share an `ArrowId`; the second turns the census on. The output graph's
scheme-roots table is empty, and so are `rootEnv`, `arrowRootEnv` and
`sharedTypes` in the returned state.

-}
assignIds : Bool -> Bool -> TOpt.GlobalGraph SharedType.Var -> ( TOpt.GlobalGraph TypeIds.MVarId, GlobalMVarState )
assignIds useSolverRoots censusOn (TOpt.GlobalGraph nodes fields annotations allSchemeRoots) =
    let
        state0 =
            { nextId = TypeIds.firstMVarId
            , superVars = Dict.empty
            , rootEnv = Dict.empty
            , nextLam = TypeIds.firstSrcLambdaId
            , nextArrow = TypeIds.firstArrowId
            , arrowRootEnv = Dict.empty
            , sharedModule = ""
            , sharedTypes = Dict.empty
            , stampCensusOn = censusOn
            , arrowsStamped = 0
            , typesAll = 0
            , typesNone = 0
            , typesPartial = 0
            , arrowsInNone = 0
            , arrowsUnstampedInPartial = 0
            }

        ( newAnnotations, state1 ) =
            rewriteAnnotationsByGlobal useSolverRoots allSchemeRoots annotations state0

        ( newNodes, state2 ) =
            rewriteNodes useSolverRoots allSchemeRoots nodes state1
    in
    ( TOpt.GlobalGraph newNodes fields newAnnotations DMap.empty
    , { state2 | rootEnv = Dict.empty, arrowRootEnv = Dict.empty, sharedModule = "", sharedTypes = Dict.empty }
    )


-- ============================================================================
-- ID ALLOCATION
-- ============================================================================


{-| Returns the next MVarId and the state with the supply advanced and
`maybeSuper`, when present, recorded for it in the super table.
-}
freshMVarId : Maybe Vars.SuperType -> GlobalMVarState -> ( TypeIds.MVarId, GlobalMVarState )
freshMVarId maybeSuper state =
    let
        currentId =
            state.nextId

        newSuperVars =
            case maybeSuper of
                Just s ->
                    Dict.insert (Id.toComparable currentId) s state.superVars

                Nothing ->
                    state.superVars
    in
    ( currentId
    , { state
        | nextId = Id.succ currentId
        , superVars = newSuperVars
      }
    )


{-| Returns the MVarId of `name` in the current scope, giving it a fresh one
the first time it is met. A fresh id takes the super-type `superOfName` gives
the name.
-}
ensureMVarId : Name -> Ctx -> ( TypeIds.MVarId, Ctx )
ensureMVarId name ctx =
    case Dict.get name ctx.env of
        Just mvarId ->
            ( mvarId, ctx )

        Nothing ->
            let
                ( mvarId, newState ) =
                    freshMVarId (superOfName name) ctx.state
            in
            ( mvarId
            , { ctx | env = Dict.insert name mvarId ctx.env, state = newState }
            )


{-| Returns the super-type a type variable's name carries, by the prefix tests
of `Compiler.Core.Name`, or `Nothing`.
-}
superOfName : Name -> Maybe Vars.SuperType
superOfName name =
    if Name.isNumberType name then
        Just Vars.Number

    else if Name.isComparableType name then
        Just Vars.Comparable

    else if Name.isAppendableType name then
        Just Vars.Appendable

    else if Name.isCompappendType name then
        Just Vars.CompAppend

    else
        Nothing


{-| Returns the MVarId of `rooted`'s solver root in the current module, giving
the root a fresh one, with the super-type recorded on `rooted`, the first time
it is met.

All names backed by one root share the id, and the super-type of whichever name
reaches the root first is the one recorded.

-}
ensureMVarIdForRoot : Vars.RootedVar -> Ctx -> ( TypeIds.MVarId, Ctx )
ensureMVarIdForRoot rooted ctx =
    let
        rootIdx =
            case rooted.var of
                Vars.Pt idx ->
                    idx

        key =
            ( ctx.moduleKey, rootIdx )
    in
    case Dict.get key ctx.state.rootEnv of
        Just mvarId ->
            ( mvarId, ctx )

        Nothing ->
            let
                ( mvarId, newState ) =
                    freshMVarId rooted.super ctx.state

                rootEnv1 =
                    Dict.insert key mvarId newState.rootEnv
            in
            ( mvarId
            , { ctx | state = { newState | rootEnv = rootEnv1 } }
            )


{-| Returns the MVarId of the type variable `name`: through its solver root when
the global's scheme roots record one, and through the current scope otherwise.
-}
ensureBinder : Name -> Ctx -> ( TypeIds.MVarId, Ctx )
ensureBinder name ctx =
    case Dict.get name ctx.schemeRootsForDef of
        Just rooted ->
            ensureMVarIdForRoot rooted ctx

        Nothing ->
            ensureMVarId name ctx



-- ============================================================================
-- ANNOTATIONS
-- ============================================================================


{-| Returns every global's annotation with ids assigned, in key order, each in
its own scope.
-}
rewriteAnnotationsByGlobal :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> TOpt.AnnotationsByGlobal SharedType.Var
    -> GlobalMVarState
    -> ( TOpt.AnnotationsByGlobal TypeIds.MVarId, GlobalMVarState )
rewriteAnnotationsByGlobal useSolverRoots allSchemeRoots annotations state =
    DMap.mapAccumL
        (\key global ann st ->
            let
                -- `annotations` and `allSchemeRoots` are both filed under
                -- `TOpt.toComparableGlobal`, so `key` finds `global`'s roots.
                schemeRootsForDef =
                    DMap.getProjected key allSchemeRoots
                        |> Maybe.withDefault Dict.empty
            in
            rewriteAnnotation useSolverRoots (moduleKeyOf global) schemeRootsForDef ann st
        )
        state
        annotations


{-| Returns the key of `global`'s home module, which scopes solver root indices.
-}
moduleKeyOf : TOpt.Global -> String
moduleKeyOf global =
    case global of
        TOpt.Global home _ ->
            ModuleName.toComparableCanonical home


{-| Returns the annotation with ids assigned to its type in a new scope. Its
declared variables are given their ids first, in name order, before the type is
walked, but are still listed by name in the result.
-}
rewriteAnnotation :
    Bool
    -> String
    -> SolverRoots.SchemeRootsForDef
    -> Can.Annotation SharedType.Var
    -> GlobalMVarState
    -> ( Can.Annotation TypeIds.MVarId, GlobalMVarState )
rewriteAnnotation useSolverRoots moduleKey schemeRootsForDef (Can.Forall freeVars tipe) state =
    let
        ctx0 =
            { env = Dict.empty
            , state = state
            , schemeRootsForDef = schemeRootsForDef
            , moduleKey = moduleKey
            , useSolverRoots = useSolverRoots
            }

        -- A rooted variable bound here keeps its id in this global's node, which
        -- has its own scope.
        ctxSeeded =
            Dict.foldl (\name _ c -> Tuple.second (ensureBinder name c)) ctx0 freeVars

        ( newType, ctx1 ) =
            rewriteCanTypeTop ctxSeeded tipe
    in
    ( Can.Forall freeVars newType, ctx1.state )



-- ============================================================================
-- NODES
-- ============================================================================


{-| Returns every global's node with ids assigned, in key order, each in its own
scope.
-}
rewriteNodes :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> DMap.Dict String TOpt.Global (TOpt.Node SharedType.Var)
    -> GlobalMVarState
    -> ( DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId), GlobalMVarState )
rewriteNodes useSolverRoots allSchemeRoots nodes state =
    DMap.mapAccumL
        (\key global node st ->
            let
                -- `nodes` and `allSchemeRoots` are both filed under
                -- `TOpt.toComparableGlobal`, so `key` finds `global`'s roots.
                schemeRootsForDef =
                    DMap.getProjected key allSchemeRoots
                        |> Maybe.withDefault Dict.empty

                ctx =
                    { env = Dict.empty
                    , state = st
                    , schemeRootsForDef = schemeRootsForDef
                    , moduleKey = moduleKeyOf global
                    , useSolverRoots = useSolverRoots
                    }

                rootsOfMember name =
                    case global of
                        TOpt.Global home _ ->
                            DMap.getProjected (TOpt.toComparableGlobal (TOpt.Global home name)) allSchemeRoots
                                |> Maybe.withDefault Dict.empty

                ( newNode, ctx1 ) =
                    rewriteNode rootsOfMember ctx node
            in
            ( newNode, ctx1.state )
        )
        state
        nodes


{-| Returns `node` with ids assigned. `Link` and `Manager` nodes carry no types
and are returned unchanged.

The global of a `Cycle` stands for a group of definitions and has no scheme roots,
so each definition of the group is walked with those that `rootsOfMember` gives for
its name. Without them the definition's node and its annotation would give one type
variable two ids.

-}
rewriteNode : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> TOpt.Node SharedType.Var -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteNode rootsOfMember ctx node =
    case node of
        TOpt.Define expr deps meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newExpr, ctx2 ) =
                    rewriteExpr ctx1 expr
            in
            ( TOpt.Define newExpr deps newMeta, ctx2 )

        TOpt.TrackedDefine region expr deps meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newExpr, ctx2 ) =
                    rewriteExpr ctx1 expr
            in
            ( TOpt.TrackedDefine region newExpr deps newMeta, ctx2 )

        TOpt.Ctor index arity canType ->
            let
                ( newType, ctx1 ) =
                    rewriteCanTypeTop ctx canType
            in
            ( TOpt.Ctor index arity newType, ctx1 )

        TOpt.Enum index canType ->
            let
                ( newType, ctx1 ) =
                    rewriteCanTypeTop ctx canType
            in
            ( TOpt.Enum index newType, ctx1 )

        TOpt.Box canType ->
            let
                ( newType, ctx1 ) =
                    rewriteCanTypeTop ctx canType
            in
            ( TOpt.Box newType, ctx1 )

        TOpt.Link global ->
            ( TOpt.Link global, ctx )

        TOpt.Cycle names valueDefs funcDefs deps ->
            let
                ( newValueDefs, ctx1 ) =
                    rewriteValueDefs rootsOfMember ctx valueDefs

                ( newFuncDefs, ctx2 ) =
                    rewriteFuncDefs rootsOfMember ctx1 funcDefs
            in
            ( TOpt.Cycle names newValueDefs newFuncDefs deps, ctx2 )

        TOpt.Manager ->
            ( TOpt.Manager, ctx )

        TOpt.PortIncoming meta ->
            Tuple.mapFirst TOpt.PortIncoming (rewriteMeta ctx meta)

        TOpt.PortOutgoing meta ->
            Tuple.mapFirst TOpt.PortOutgoing (rewriteMeta ctx meta)



-- ============================================================================
-- META
-- ============================================================================


{-| Returns `meta` with ids assigned in its type; its `tvar` is kept.
-}
rewriteMeta : Ctx -> TOpt.Meta SharedType.Var -> ( TOpt.Meta TypeIds.MVarId, Ctx )
rewriteMeta ctx meta =
    let
        ( newType, ctx1 ) =
            rewriteCanTypeTop ctx meta.tipe
    in
    ( { tipe = newType, tvar = meta.tvar }, ctx1 )



-- ============================================================================
-- EXPRESSIONS
-- ============================================================================


{-| Returns `expr` with ids assigned throughout, each function getting a fresh
source-lambda id. An expression's own type is walked before its subexpressions.
-}
rewriteExpr : Ctx -> TOpt.Expr SharedType.Var -> ( TOpt.Expr TypeIds.MVarId, Ctx )
rewriteExpr ctx expr =
    case expr of
        TOpt.Bool region val meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Bool region val newMeta, ctx1 )

        TOpt.Chr region val meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Chr region val newMeta, ctx1 )

        TOpt.Str region val meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Str region val newMeta, ctx1 )

        TOpt.Int region val wide meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Int region val wide newMeta, ctx1 )

        TOpt.Float region val meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Float region val newMeta, ctx1 )

        TOpt.VarLocal name meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarLocal name newMeta, ctx1 )

        TOpt.TrackedVarLocal region name meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.TrackedVarLocal region name newMeta, ctx1 )

        TOpt.VarGlobal region global meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarGlobal region global newMeta, ctx1 )

        TOpt.VarEnum region global index meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarEnum region global index newMeta, ctx1 )

        TOpt.VarBox region global meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarBox region global newMeta, ctx1 )

        TOpt.VarCycle region canonical name meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarCycle region canonical name newMeta, ctx1 )

        TOpt.VarDebug region name canonical maybeName meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarDebug region name canonical maybeName newMeta, ctx1 )

        TOpt.VarKernel region home name1 name2 meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.VarKernel region home name1 name2 newMeta, ctx1 )

        TOpt.List region items meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newItems, ctx2 ) =
                    rewriteExprList ctx1 items
            in
            ( TOpt.List region newItems newMeta, ctx2 )

        TOpt.Function _ args body meta ->
            let
                ( lamId, ctx0a ) =
                    freshLamId ctx

                ( newMeta, ctx1 ) =
                    rewriteMeta ctx0a meta

                ( newArgs, ctx2 ) =
                    rewriteTypedArgs ctx1 args

                ( newBody, ctx3 ) =
                    rewriteExpr ctx2 body
            in
            ( TOpt.Function (Just lamId) newArgs newBody newMeta, ctx3 )

        TOpt.TrackedFunction _ args body meta ->
            let
                ( lamId, ctx0a ) =
                    freshLamId ctx

                ( newMeta, ctx1 ) =
                    rewriteMeta ctx0a meta

                ( newArgs, ctx2 ) =
                    rewriteTrackedArgs ctx1 args

                ( newBody, ctx3 ) =
                    rewriteExpr ctx2 body
            in
            ( TOpt.TrackedFunction (Just lamId) newArgs newBody newMeta, ctx3 )

        TOpt.Call region func args meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newFunc, ctx2 ) =
                    rewriteExpr ctx1 func

                ( newArgs, ctx3 ) =
                    rewriteExprList ctx2 args
            in
            ( TOpt.Call region newFunc newArgs newMeta, ctx3 )

        TOpt.TailCall name args meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newArgs, ctx2 ) =
                    rewriteNamedExprList ctx1 args
            in
            ( TOpt.TailCall name newArgs newMeta, ctx2 )

        TOpt.If branches final meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newBranches, ctx2 ) =
                    rewriteBranches ctx1 branches

                ( newFinal, ctx3 ) =
                    rewriteExpr ctx2 final
            in
            ( TOpt.If newBranches newFinal newMeta, ctx3 )

        TOpt.Let grouping def body meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newDef, ctx2 ) =
                    rewriteDef ctx1 def

                ( newBody, ctx3 ) =
                    rewriteExpr ctx2 body
            in
            ( TOpt.Let grouping newDef newBody newMeta, ctx3 )

        TOpt.Destruct destructor body meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newDestructor, ctx2 ) =
                    rewriteDestructor ctx1 destructor

                ( newBody, ctx3 ) =
                    rewriteExpr ctx2 body
            in
            ( TOpt.Destruct newDestructor newBody newMeta, ctx3 )

        TOpt.Case scrutName scrutVarName decider jumps meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newDecider, ctx2 ) =
                    rewriteDecider ctx1 decider

                ( newJumps, ctx3 ) =
                    rewriteJumps ctx2 jumps
            in
            ( TOpt.Case scrutName scrutVarName newDecider newJumps newMeta, ctx3 )

        TOpt.Accessor region name meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Accessor region name newMeta, ctx1 )

        TOpt.Access subExpr region name meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newSubExpr, ctx2 ) =
                    rewriteExpr ctx1 subExpr
            in
            ( TOpt.Access newSubExpr region name newMeta, ctx2 )

        TOpt.Update region subExpr updates meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newSubExpr, ctx2 ) =
                    rewriteExpr ctx1 subExpr

                ( newUpdates, ctx3 ) =
                    rewriteDataMapExprs ctx2 updates
            in
            ( TOpt.Update region newSubExpr newUpdates newMeta, ctx3 )

        TOpt.Record fields meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newFields, ctx2 ) =
                    rewriteDictExprs ctx1 fields
            in
            ( TOpt.Record newFields newMeta, ctx2 )

        TOpt.TrackedRecord region fields meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newFields, ctx2 ) =
                    rewriteDataMapExprs ctx1 fields
            in
            ( TOpt.TrackedRecord region newFields newMeta, ctx2 )

        TOpt.Unit meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Unit newMeta, ctx1 )

        TOpt.Tuple region a b rest meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta

                ( newA, ctx2 ) =
                    rewriteExpr ctx1 a

                ( newB, ctx3 ) =
                    rewriteExpr ctx2 b

                ( newRest, ctx4 ) =
                    case rest of
                        Just c ->
                            Tuple.mapFirst Just (rewriteExpr ctx3 c)

                        Nothing ->
                            ( Nothing, ctx3 )
            in
            ( TOpt.Tuple region newA newB newRest newMeta, ctx4 )

        TOpt.Shader src attributes uniforms meta ->
            let
                ( newMeta, ctx1 ) =
                    rewriteMeta ctx meta
            in
            ( TOpt.Shader src attributes uniforms newMeta, ctx1 )



-- ============================================================================
-- HELPERS: Lists and collections
-- ============================================================================


{-| Returns the expressions with ids assigned, in order.
-}
rewriteExprList : Ctx -> List (TOpt.Expr SharedType.Var) -> ( List (TOpt.Expr TypeIds.MVarId), Ctx )
rewriteExprList ctx exprs =
    List.foldl
        (\e ( acc, c ) ->
            let
                ( newE, c1 ) =
                    rewriteExpr c e
            in
            ( newE :: acc, c1 )
        )
        ( [], ctx )
        exprs
        |> Tuple.mapFirst List.reverse


{-| Returns the named expressions with ids assigned, in order.
-}
rewriteNamedExprList : Ctx -> List ( Name, TOpt.Expr SharedType.Var ) -> ( List ( Name, TOpt.Expr TypeIds.MVarId ), Ctx )
rewriteNamedExprList ctx pairs =
    List.foldl
        (\( name, e ) ( acc, c ) ->
            let
                ( newE, c1 ) =
                    rewriteExpr c e
            in
            ( ( name, newE ) :: acc, c1 )
        )
        ( [], ctx )
        pairs
        |> Tuple.mapFirst List.reverse


{-| Returns the `if` branches with ids assigned, each condition before its body.
-}
rewriteBranches : Ctx -> List ( TOpt.Expr SharedType.Var, TOpt.Expr SharedType.Var ) -> ( List ( TOpt.Expr TypeIds.MVarId, TOpt.Expr TypeIds.MVarId ), Ctx )
rewriteBranches ctx branches =
    List.foldl
        (\( cond, body ) ( acc, c ) ->
            let
                ( newCond, c1 ) =
                    rewriteExpr c cond

                ( newBody, c2 ) =
                    rewriteExpr c1 body
            in
            ( ( newCond, newBody ) :: acc, c2 )
        )
        ( [], ctx )
        branches
        |> Tuple.mapFirst List.reverse


{-| Returns the function arguments with ids assigned in their types.
-}
rewriteTypedArgs : Ctx -> List ( Name, Can.Type SharedType.Var ) -> ( List ( Name, Can.Type TypeIds.MVarId ), Ctx )
rewriteTypedArgs ctx args =
    List.foldl
        (\( name, tipe ) ( acc, c ) ->
            let
                ( newType, c1 ) =
                    rewriteCanTypeTop c tipe
            in
            ( ( name, newType ) :: acc, c1 )
        )
        ( [], ctx )
        args
        |> Tuple.mapFirst List.reverse


{-| Returns the located function arguments with ids assigned in their types.
-}
rewriteTrackedArgs : Ctx -> List ( A.Located Name, Can.Type SharedType.Var ) -> ( List ( A.Located Name, Can.Type TypeIds.MVarId ), Ctx )
rewriteTrackedArgs ctx args =
    List.foldl
        (\( locName, tipe ) ( acc, c ) ->
            let
                ( newType, c1 ) =
                    rewriteCanTypeTop c tipe
            in
            ( ( locName, newType ) :: acc, c1 )
        )
        ( [], ctx )
        args
        |> Tuple.mapFirst List.reverse


{-| Returns the record fields with ids assigned, in field-name order.
-}
rewriteDictExprs : Ctx -> Dict Name (TOpt.Expr SharedType.Var) -> ( Dict Name (TOpt.Expr TypeIds.MVarId), Ctx )
rewriteDictExprs ctx dict =
    Dict.foldl
        (\key e ( acc, c ) ->
            let
                ( newE, c1 ) =
                    rewriteExpr c e
            in
            ( Dict.insert key newE acc, c1 )
        )
        ( Dict.empty, ctx )
        dict


{-| Returns the located record fields with ids assigned, in field-name order.
-}
rewriteDataMapExprs : Ctx -> DMap.Dict String (A.Located Name) (TOpt.Expr SharedType.Var) -> ( DMap.Dict String (A.Located Name) (TOpt.Expr TypeIds.MVarId), Ctx )
rewriteDataMapExprs ctx dmap =
    let
        toComparable (A.At _ name) =
            name
    in
    DMap.foldl
        (\key e ( acc, c ) ->
            let
                ( newE, c1 ) =
                    rewriteExpr c e
            in
            ( DMap.insert toComparable key newE acc, c1 )
        )
        ( DMap.empty, ctx )
        dmap


{-| Returns a `Cycle`'s value definitions with ids assigned, each in a new scope.
-}
rewriteValueDefs : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> List ( Name, TOpt.Expr SharedType.Var ) -> ( List ( Name, TOpt.Expr TypeIds.MVarId ), Ctx )
rewriteValueDefs rootsOfMember ctx defs =
    List.foldl
        (\( name, expr ) ( acc, outerCtx ) ->
            let
                ( newExpr, outerCtx1 ) =
                    withFreshBinding outerCtx (\bindingCtx -> rewriteExpr { bindingCtx | schemeRootsForDef = rootsOfMember name } expr)
            in
            ( ( name, newExpr ) :: acc, outerCtx1 )
        )
        ( [], ctx )
        defs
        |> Tuple.mapFirst List.reverse


{-| Returns a `Cycle`'s function definitions with ids assigned, each in a new scope.
-}
rewriteFuncDefs : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> List (TOpt.Def SharedType.Var) -> ( List (TOpt.Def TypeIds.MVarId), Ctx )
rewriteFuncDefs rootsOfMember ctx defs =
    List.foldl
        (\d ( acc, c ) ->
            let
                ( newD, c1 ) =
                    withFreshBinding c (\bindingCtx -> rewriteDef { bindingCtx | schemeRootsForDef = rootsOfMember (defName d) } d)
            in
            ( newD :: acc, c1 )
        )
        ( [], ctx )
        defs
        |> Tuple.mapFirst List.reverse


{-| Returns the name a definition binds.
-}
defName : TOpt.Def a -> Name
defName def =
    case def of
        TOpt.Def _ name _ _ ->
            name

        TOpt.TailDef _ name _ _ _ _ ->
            name


{-| Returns the definition with ids assigned in the current scope: its type
first, then any arguments, then its body. A `TailDef`'s `tvar` is kept.
-}
rewriteDef : Ctx -> TOpt.Def SharedType.Var -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDef ctx def =
    case def of
        TOpt.Def region name body canType ->
            let
                ( newType, ctx1 ) =
                    rewriteCanTypeTop ctx canType

                ( newBody, ctx2 ) =
                    rewriteExpr ctx1 body
            in
            ( TOpt.Def region name newBody newType, ctx2 )

        TOpt.TailDef region name args body canType maybeTvar ->
            let
                ( newType, ctx1 ) =
                    rewriteCanTypeTop ctx canType

                ( newArgs, ctx2 ) =
                    rewriteTrackedArgs ctx1 args

                ( newBody, ctx3 ) =
                    rewriteExpr ctx2 body
            in
            ( TOpt.TailDef region name newArgs newBody newType maybeTvar, ctx3 )


{-| Returns the destructor with ids assigned in its type.
-}
rewriteDestructor : Ctx -> TOpt.Destructor SharedType.Var -> ( TOpt.Destructor TypeIds.MVarId, Ctx )
rewriteDestructor ctx (TOpt.Destructor name path meta) =
    let
        ( newMeta, ctx1 ) =
            rewriteMeta ctx meta
    in
    ( TOpt.Destructor name path newMeta, ctx1 )


{-| Returns the decision tree with ids assigned in its inline branches.
-}
rewriteDecider : Ctx -> TOpt.Decider (TOpt.Choice SharedType.Var) -> ( TOpt.Decider (TOpt.Choice TypeIds.MVarId), Ctx )
rewriteDecider ctx decider =
    case decider of
        TOpt.Leaf choice ->
            let
                ( newChoice, ctx1 ) =
                    rewriteChoice ctx choice
            in
            ( TOpt.Leaf newChoice, ctx1 )

        TOpt.Chain tests yes no ->
            let
                ( newYes, ctx1 ) =
                    rewriteDecider ctx yes

                ( newNo, ctx2 ) =
                    rewriteDecider ctx1 no
            in
            ( TOpt.Chain tests newYes newNo, ctx2 )

        TOpt.FanOut path options fallback ->
            let
                ( ctx1, newOptions ) =
                    NE.mapAccuml
                        (\c ( test, dec ) ->
                            let
                                ( newDec, c1 ) =
                                    rewriteDecider c dec
                            in
                            ( c1, ( test, newDec ) )
                        )
                        ctx
                        options

                ( newFallback, ctx2 ) =
                    rewriteDecider ctx1 fallback
            in
            ( TOpt.FanOut path newOptions newFallback, ctx2 )


{-| Returns the choice with ids assigned; a jump is unchanged.
-}
rewriteChoice : Ctx -> TOpt.Choice SharedType.Var -> ( TOpt.Choice TypeIds.MVarId, Ctx )
rewriteChoice ctx choice =
    case choice of
        TOpt.Inline expr ->
            let
                ( newExpr, ctx1 ) =
                    rewriteExpr ctx expr
            in
            ( TOpt.Inline newExpr, ctx1 )

        TOpt.Jump idx ->
            ( TOpt.Jump idx, ctx )


{-| Returns the jump targets with ids assigned, in order.
-}
rewriteJumps : Ctx -> List ( Int, TOpt.Expr SharedType.Var ) -> ( List ( Int, TOpt.Expr TypeIds.MVarId ), Ctx )
rewriteJumps ctx jumps =
    List.foldl
        (\( idx, e ) ( acc, c ) ->
            let
                ( newE, c1 ) =
                    rewriteExpr c e
            in
            ( ( idx, newE ) :: acc, c1 )
        )
        ( [], ctx )
        jumps
        |> Tuple.mapFirst List.reverse



-- ============================================================================
-- CANONICAL TYPE REWRITING
-- ============================================================================


{-| Returns `canType` with ids assigned, and, when the census is on, counts it
in the census by how many new `ArrowId`s it drew from the supply.

Only a type the walk starts on is counted, not its subtrees, so this is called
for each such type and `rewriteCanType` recurses without it. The arrow count is
the advance of the `ArrowId` supply during the call, and the stamped count the
advance of `arrowsStamped`, which nothing increments.

-}
rewriteCanTypeTop : Ctx -> Can.Type SharedType.Var -> ( Can.Type TypeIds.MVarId, Ctx )
rewriteCanTypeTop ctx canType =
    let
        arrowsBefore =
            Id.toComparable ctx.state.nextArrow

        stampedBefore =
            ctx.state.arrowsStamped

        ( out, ctx1 ) =
            rewriteCanType ctx canType

        st =
            ctx1.state

        arrows =
            Id.toComparable st.nextArrow - arrowsBefore

        stamped =
            st.arrowsStamped - stampedBefore
    in
    if not st.stampCensusOn || arrows == 0 then
        -- Census off, or no new ArrowId drawn: not counted.
        ( out, ctx1 )

    else if stamped == arrows then
        ( out, { ctx1 | state = { st | typesAll = st.typesAll + 1 } } )

    else if stamped == 0 then
        ( out
        , { ctx1
            | state =
                { st
                    | typesNone = st.typesNone + 1
                    , arrowsInNone = st.arrowsInNone + arrows
                }
          }
        )

    else
        ( out
        , { ctx1
            | state =
                { st
                    | typesPartial = st.typesPartial + 1
                    , arrowsUnstampedInPartial =
                        st.arrowsUnstampedInPartial + (arrows - stamped)
                }
          }
        )


{-| Returns `canType` with every variable resolved by `ensureBinder` and every
arrow given an `ArrowId`. An alias's parameter names are resolved like any
other variable. A type marked as shared is rewritten by `rewriteShared`.
-}
rewriteCanType : Ctx -> Can.Type SharedType.Var -> ( Can.Type TypeIds.MVarId, Ctx )
rewriteCanType ctx canType =
    case canType of
        Can.TVar (SharedType.Shared row tipe) ->
            rewriteShared row tipe ctx

        Can.TVar (SharedType.Named name) ->
            let
                ( mvarId, ctx1 ) =
                    ensureBinder name ctx
            in
            ( Can.TVar mvarId, ctx1 )

        Can.TLambda slot from to ->
            -- The arrow's id is taken before its children's.
            let
                ( arrowId, ctx0 ) =
                    case slot of
                        TypeIds.SolverRoot rootIdx ->
                            if ctx.useSolverRoots then
                                ensureArrowIdForRoot rootIdx ctx

                            else
                                freshArrowId ctx

                        _ ->
                            freshArrowId ctx

                ( newFrom, ctx1 ) =
                    rewriteCanType ctx0 from

                ( newTo, ctx2 ) =
                    rewriteCanType ctx1 to
            in
            ( Can.TLambda (TypeIds.Arrow arrowId) newFrom newTo, ctx2 )

        Can.TType canonical name args ->
            let
                ( newArgs, ctx1 ) =
                    rewriteCanTypeList ctx args
            in
            ( Can.TType canonical name newArgs, ctx1 )

        Can.TRecord fields maybeExt ->
            let
                ( newFields, ctx1 ) =
                    rewriteFieldTypes ctx fields

                ( newExt, ctx2 ) =
                    case maybeExt of
                        Just ext ->
                            let
                                ( mvarId, c ) =
                                    ensureBinder (SharedType.nameOf ext) ctx1
                            in
                            ( Just mvarId, c )

                        Nothing ->
                            ( Nothing, ctx1 )
            in
            ( Can.TRecord newFields newExt, ctx2 )

        Can.TUnit ->
            ( Can.TUnit, ctx )

        Can.TTuple a b rest ->
            let
                ( newA, ctx1 ) =
                    rewriteCanType ctx a

                ( newB, ctx2 ) =
                    rewriteCanType ctx1 b

                ( newRest, ctx3 ) =
                    case rest of
                        Just c ->
                            Tuple.mapFirst Just (rewriteCanType ctx2 c)

                        Nothing ->
                            ( Nothing, ctx2 )
            in
            ( Can.TTuple newA newB newRest, ctx3 )

        Can.TAlias canonical name args aliasType ->
            let
                ( newArgs, ctx1 ) =
                    List.foldl
                        (\( param, t ) ( acc, c ) ->
                            let
                                ( paramId, c0 ) =
                                    ensureBinder (SharedType.nameOf param) c

                                ( newT, c1 ) =
                                    rewriteCanType c0 t
                            in
                            ( ( paramId, newT ) :: acc, c1 )
                        )
                        ( [], ctx )
                        args
                        |> Tuple.mapFirst List.reverse

                ( newAliasType, ctx2 ) =
                    rewriteAliasType ctx1 aliasType
            in
            ( Can.TAlias canonical name newArgs newAliasType, ctx2 )


{-| Returns `tipe`, row `row` of the type table of the current module, with ids
assigned: from `sharedTypes` when the row was met in this module before, and
otherwise by rewriting it. Without solver roots it is rewritten each time.
-}
rewriteShared : Int -> Can.Type SharedType.Var -> Ctx -> ( Can.Type TypeIds.MVarId, Ctx )
rewriteShared row tipe ctx =
    if ctx.useSolverRoots then
        case Dict.get row (sharedTypesOf ctx) of
            Just rewritten ->
                ( rewritten, ctx )

            Nothing ->
                let
                    ( rewritten, ctx1 ) =
                        rewriteCanType ctx tipe

                    st =
                        ctx1.state
                in
                ( rewritten
                , { ctx1
                    | state =
                        { st
                            | sharedModule = ctx.moduleKey
                            , sharedTypes = Dict.insert row rewritten (sharedTypesOf ctx1)
                        }
                  }
                )

    else
        rewriteCanType ctx tipe


{-| Returns the shared types already rewritten in the current module, by row.
-}
sharedTypesOf : Ctx -> Dict Int (Can.Type TypeIds.MVarId)
sharedTypesOf ctx =
    if ctx.state.sharedModule == ctx.moduleKey then
        ctx.state.sharedTypes

    else
        Dict.empty


{-| Returns the types with ids assigned, in order.
-}
rewriteCanTypeList : Ctx -> List (Can.Type SharedType.Var) -> ( List (Can.Type TypeIds.MVarId), Ctx )
rewriteCanTypeList ctx types =
    List.foldl
        (\t ( acc, c ) ->
            let
                ( newT, c1 ) =
                    rewriteCanType c t
            in
            ( newT :: acc, c1 )
        )
        ( [], ctx )
        types
        |> Tuple.mapFirst List.reverse


{-| Returns the record field types with ids assigned, in field-name order.
-}
rewriteFieldTypes : Ctx -> Dict Name (Can.FieldType SharedType.Var) -> ( Dict Name (Can.FieldType TypeIds.MVarId), Ctx )
rewriteFieldTypes ctx fields =
    Dict.foldl
        (\fieldName (Can.FieldType idx t) ( acc, c ) ->
            let
                ( newT, c1 ) =
                    rewriteCanType c t
            in
            ( Dict.insert fieldName (Can.FieldType idx newT) acc, c1 )
        )
        ( Dict.empty, ctx )
        fields


{-| Returns the alias's expansion with ids assigned.
-}
rewriteAliasType : Ctx -> Can.AliasType SharedType.Var -> ( Can.AliasType TypeIds.MVarId, Ctx )
rewriteAliasType ctx aliasType =
    case aliasType of
        Can.Holey t ->
            let
                ( newT, ctx1 ) =
                    rewriteCanType ctx t
            in
            ( Can.Holey newT, ctx1 )

        Can.Filled t ->
            let
                ( newT, ctx1 ) =
                    rewriteCanType ctx t
            in
            ( Can.Filled newT, ctx1 )
