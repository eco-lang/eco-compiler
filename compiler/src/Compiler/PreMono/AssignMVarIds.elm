module Compiler.PreMono.AssignMVarIds exposing
    ( GlobalMVarState, ModuleIds, assignIds, Outside, assignBeside, assignMore, leavingOut, enter, drawn, numbering, Numbering
    , freshMVarId, mintLamId, mintArrowId
    )

{-| Monomorphization works on the whole program at once, but in a typed graph a
type variable is a name, and one name can stand for different variables in
different definitions. This module gives the type variables, lambdas and arrows
of a merged typed graph ids that mean the same throughout the program, turning
a `TOpt.GlobalGraph SharedType.Var` into a `TOpt.GlobalGraph MVarId`.

Three kinds of ids are drawn as the graph is walked. An _MVarId_ names a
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

**Each module has supplies of its own**, so that its ids follow from the module and
from nothing in another one. The modules are numbered in the order of their
names, and the `n`th id that module `m` of `M` draws is `n * M + m`. No two
modules can draw one id, and neither has to know how many the other has drawn.

**Within a module the walk takes first what can be known without the bodies**
(`Compiler.IR.Typed.Stub`), so that this part has the same ids whether the
bodies are there or not. Each step goes through the definitions in key order:

1.  the annotations of the definitions that have a node;
2.  of each node what the stub has: the whole node if its body is one leaf or it
    has none, else its type, or the types of a cycle's members;
3.  the bodies, each in the scope that its node began in step 2;
4.  the annotations without a node, which no stub has.

The returned state holds the supplies where the walk left them. The passes that run
next draw further ids with `freshMVarId`, `mintLamId` and `mintArrowId`, each from
the supplies of the module that was named last with `enter`. What the
monomorphizer makes itself is numbered from `TypeIds.firstRunId`, above all of these.

@docs GlobalMVarState, ModuleIds, assignIds, Outside, assignBeside, assignMore, leavingOut, enter, drawn, numbering, Numbering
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
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.SolverRoots as SolverRoots
import Data.Map as DMap
import Data.NonEmptyList as NE
import Data.Set exposing (EverySet)
import Dict exposing (Dict)
import System.Crash exposing (crash)


{-| The id supplies and side tables of one assignment, together with the
counts of an optional census.

`superVars` is the super table, keyed by `Id.toComparable` of an MVarId, for all
modules. `step` is the number of modules, by which each supply advances.

The fields from `moduleKey` to `sharedTypes` are the `ModuleIds` of the module that
the walk is in, whose key `moduleKey` is; `others` has those of the other
modules, and what it has for this one is out of date. `enter` changes from one to
another.

The census, kept only when `stampCensusOn` is set, classifies each type the walk
starts on (not each subtree) by the number of new `ArrowId`s it drew from the
supply: all of them stamped (`typesAll`), none (`typesNone`, with
`arrowsInNone`), or some (`typesPartial`, with `arrowsUnstampedInPartial`). A
type that draws no new `ArrowId` (no arrows, or every arrow reusing a root's id)
is not counted. Nothing increments `arrowsStamped`, so every counted type is
counted in `typesNone`.

-}
type alias GlobalMVarState =
    { superVars : Dict Int Vars.SuperType
    , step : Int
    , moduleKey : String
    , nextId : TypeIds.MVarId
    , nextLam : TypeIds.SrcLambdaId
    , nextArrow : TypeIds.ArrowId
    , rootEnv : Dict Int TypeIds.MVarId
    , arrowRootEnv : Dict Int TypeIds.ArrowId
    , sharedTypes : Dict Int (Can.Type TypeIds.MVarId)
    , others : Dict String ModuleIds

    -- The census
    , stampCensusOn : Bool
    , arrowsStamped : Int -- arrows with a SolverRoot stamp; nothing increments it
    , typesAll : Int
    , typesNone : Int
    , typesPartial : Int
    , arrowsInNone : Int
    , arrowsUnstampedInPartial : Int
    }


{-| What the assignment keeps for one module.

`nextId`, `nextLam` and `nextArrow` are the ids that the module's next type
variable, lambda and arrow get. `rootEnv` and `arrowRootEnv` map the index of a
solver root of the module to the MVarId or `ArrowId` given to that root, and
`sharedTypes` the rows of shared types that the walk has met in the module to those
types with ids assigned. These three are empty in the state `assignIds` returns.

-}
type alias ModuleIds =
    { nextId : TypeIds.MVarId
    , nextLam : TypeIds.SrcLambdaId
    , nextArrow : TypeIds.ArrowId
    , rootEnv : Dict Int TypeIds.MVarId
    , arrowRootEnv : Dict Int TypeIds.ArrowId
    , sharedTypes : Dict Int (Can.Type TypeIds.MVarId)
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
the global it is inside: its scheme roots.

`given` is the type of the next expression that the walk comes to, when that type
has got its ids before: the type of a value in a cycle, which stands in the value's
own expression and which the walk takes before the bodies.

-}
type alias Ctx =
    { env : SchemeEnv
    , state : GlobalMVarState
    , schemeRootsForDef : SolverRoots.SchemeRootsForDef
    , given : Maybe (Can.Type TypeIds.MVarId)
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
    , { ctx | state = { st | nextLam = Id.advance st.step lamId } }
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
    , { st | nextLam = Id.advance st.step lamId }
    )


{-| Returns the next `ArrowId` and the state with the supply advanced, for
code that holds a `GlobalMVarState` after assignment.
-}
mintArrowId : GlobalMVarState -> ( TypeIds.ArrowId, GlobalMVarState )
mintArrowId st =
    ( st.nextArrow, { st | nextArrow = Id.advance st.step st.nextArrow } )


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
    ( arrowId, { ctx | state = { st | nextArrow = Id.advance st.step arrowId } } )


{-| Returns the `ArrowId` of the solver root `rootIdx` of the current module,
giving the root a fresh one the first time it is met.

Arrows stamped with the same root share an `ArrowId` even where they are
separate occurrences, such as an annotation's arrow and the matching arrow of
the body.

-}
ensureArrowIdForRoot : Int -> Ctx -> ( TypeIds.ArrowId, Ctx )
ensureArrowIdForRoot rootIdx ctx =
    case Dict.get rootIdx ctx.state.arrowRootEnv of
        Just arrowId ->
            ( arrowId, ctx )

        Nothing ->
            let
                ( arrowId, ctx1 ) =
                    freshArrowId ctx

                st =
                    ctx1.state
            in
            ( arrowId, { ctx1 | state = { st | arrowRootEnv = Dict.insert rootIdx arrowId st.arrowRootEnv } } )



-- ============================================================================
-- ENTRY POINT
-- ============================================================================


{-| Returns `graph` with an identity given to every type variable, lambda and
arrow, as the module docstring describes, and the state the supplies ended in.

The first flag makes arrows of one module stamped with the same `SolverRoot`
share an `ArrowId`; the second turns the census on. The output graph's
scheme-roots table is empty, and so are `rootEnv`, `arrowRootEnv` and
`sharedTypes` of every module in the returned state.

-}
assignIds : Bool -> Bool -> TOpt.GlobalGraph SharedType.Var -> ( TOpt.GlobalGraph TypeIds.MVarId, GlobalMVarState )
assignIds useSolverRoots censusOn graph =
    let
        assigned : { graph : TOpt.GlobalGraph TypeIds.MVarId, outside : Outside TypeIds.MVarId, state : GlobalMVarState }
        assigned =
            assignBeside useSolverRoots censusOn DMap.empty graph
    in
    ( assigned.graph, assigned.state )


{-| The definitions whose bodies are not loaded, each as the stub of its module has it
(`Stub.Body` or `Stub.Group`).
-}
type alias Outside id =
    DMap.Dict String TOpt.Global (Stub.Shape id)


{-| Does what `assignIds` does for a program of which some modules are there as stubs.
`outside` has their definitions with a body. The graph has every other node of these
modules and all of the loaded ones, and the annotations and scheme roots of both.

Every node of the returned graph, the annotation of everything that has a node, and every type of
`outside` has the ids that it has in the whole program: what a stub has is walked first in each module, and
nothing that is drawn later in a module without its bodies is in the result (MONO_075).

-}
assignBeside :
    Bool
    -> Bool
    -> Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> { graph : TOpt.GlobalGraph TypeIds.MVarId, outside : Outside TypeIds.MVarId, state : GlobalMVarState }
assignBeside useSolverRoots censusOn outside ((TOpt.GlobalGraph nodes _ annotations _) as graph) =
    let
        homesOf : DMap.Dict String TOpt.Global a -> Dict String () -> Dict String ()
        homesOf table found =
            DMap.foldl (\global _ acc -> Dict.insert (moduleKeyOf global) () acc) found table

        homes : Dict String ()
        homes =
            Dict.empty |> homesOf nodes |> homesOf annotations |> homesOf outside
    in
    assignNumbered { step = max 1 (Dict.size homes), modules = Dict.foldl (\key () acc -> Dict.insert key (Dict.size acc) acc) Dict.empty homes } useSolverRoots censusOn outside graph


{-| Gives ids to some modules of a program of which others have theirs already. The graph has all
nodes of these modules, their annotations and their scheme roots, and nothing of the other
modules. `numbering` is that of the program. Everything gets the ids that it has in the whole program.
-}
assignMore : Numbering -> Bool -> Bool -> TOpt.GlobalGraph SharedType.Var -> ( TOpt.GlobalGraph TypeIds.MVarId, GlobalMVarState )
assignMore numbers useSolverRoots censusOn graph =
    let
        assigned : { graph : TOpt.GlobalGraph TypeIds.MVarId, outside : Outside TypeIds.MVarId, state : GlobalMVarState }
        assigned =
            assignNumbered numbers useSolverRoots censusOn DMap.empty graph
    in
    ( assigned.graph, assigned.state )


assignNumbered :
    Numbering
    -> Bool
    -> Bool
    -> Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> { graph : TOpt.GlobalGraph TypeIds.MVarId, outside : Outside TypeIds.MVarId, state : GlobalMVarState }
assignNumbered numbers useSolverRoots censusOn outside (TOpt.GlobalGraph nodes fields annotations allSchemeRoots) =
    let
        nothingDrawn : ModuleIds
        nothingDrawn =
            startingAt 0

        state0 : GlobalMVarState
        state0 =
            { superVars = Dict.empty
            , step = numbers.step
            , moduleKey = ""
            , nextId = nothingDrawn.nextId
            , nextLam = nothingDrawn.nextLam
            , nextArrow = nothingDrawn.nextArrow
            , rootEnv = Dict.empty
            , arrowRootEnv = Dict.empty
            , sharedTypes = Dict.empty
            , others = Dict.map (\_ number -> startingAt number) numbers.modules
            , stampCensusOn = censusOn
            , arrowsStamped = 0
            , typesAll = 0
            , typesNone = 0
            , typesPartial = 0
            , arrowsInNone = 0
            , arrowsUnstampedInPartial = 0
            }

        given : DMap.Dict String TOpt.Global (Given SharedType.Var)
        given =
            DMap.foldl (\global shape acc -> DMap.insert TOpt.toComparableGlobal global (InStub shape) acc)
                (DMap.map (\_ node -> Loaded node) nodes)
                outside

        ( annotationsOfNodes, ( state1, withoutNode ) ) =
            rewriteAnnotationsOfNodes useSolverRoots allSchemeRoots given annotations state0

        ( heads, state2 ) =
            rewriteHeads useSolverRoots allSchemeRoots given state1

        ( newNodes, state3 ) =
            rewriteBodies useSolverRoots allSchemeRoots heads state2

        ( newAnnotations, state4 ) =
            List.foldr
                (\( global, ann ) ( acc, st ) ->
                    rewriteAnnotationOf useSolverRoots allSchemeRoots (TOpt.toComparableGlobal global) global ann st
                        |> Tuple.mapFirst (\new -> DMap.insert TOpt.toComparableGlobal global new acc)
                )
                ( annotationsOfNodes, state3 )
                withoutNode
    in
    { graph = TOpt.GlobalGraph newNodes fields newAnnotations DMap.empty
    , outside = DMap.foldl stillOutside DMap.empty heads
    , state =
        { state4
            | rootEnv = Dict.empty
            , arrowRootEnv = Dict.empty
            , sharedTypes = Dict.empty
            , others = Dict.map (\_ ids -> { ids | rootEnv = Dict.empty, arrowRootEnv = Dict.empty, sharedTypes = Dict.empty }) state4.others
        }
    }


{-| Takes the definitions for which `isLeftOut` holds out of a program, in the form that their
stub has. One that the stub has whole stays.
-}
leavingOut : (TOpt.Global -> Bool) -> TOpt.GlobalGraph id -> ( Outside id, TOpt.GlobalGraph id )
leavingOut isLeftOut (TOpt.GlobalGraph nodes fields annotations roots) =
    DMap.foldl
        (\((TOpt.Global home _) as g) node ( out, kept ) ->
            if isLeftOut g then
                case Stub.shapeOf home node of
                    Stub.Whole whole ->
                        ( out, DMap.insert TOpt.toComparableGlobal g whole kept )

                    shape ->
                        ( DMap.insert TOpt.toComparableGlobal g shape out, kept )

            else
                ( out, DMap.insert TOpt.toComparableGlobal g node kept )
        )
        ( DMap.empty, DMap.empty )
        nodes
        |> Tuple.mapSecond (\kept -> TOpt.GlobalGraph kept fields annotations roots)


{-| How the lambdas of each module are numbered: the n-th that the module with number m
draws has the id `first + n * step + m`. A file that says something of a lambda names it by
its module and n, since m and `step` change when the program gets another module.
-}
type alias Numbering =
    { step : Int
    , modules : Dict String Int
    }


{-| Returns the numbering of the program that `assignIds` returned this state for. The modules
are known by `ModuleName.toComparableCanonical`.
-}
numbering : GlobalMVarState -> Numbering
numbering state =
    { step = state.step
    , modules = Dict.foldl (\key _ acc -> Dict.insert key (Dict.size acc) acc) Dict.empty state.others
    }


{-| A definition as the walk is given it: its node, or what the stub has of one whose body
is not loaded.
-}
type Given id
    = Loaded (TOpt.Node id)
    | InStub (Stub.Shape id)


{-| Adds a definition whose body is not loaded, with the ids of its types.
-}
stillOutside : TOpt.Global -> Head -> Outside TypeIds.MVarId -> Outside TypeIds.MVarId
stillOutside global head acc =
    case head of
        OutsideHead shape ->
            DMap.insert TOpt.toComparableGlobal global shape acc

        _ ->
            acc


{-| The supplies of the module with this number before it has drawn an id.
-}
startingAt : Int -> ModuleIds
startingAt number =
    { nextId = Id.advance number TypeIds.firstMVarId
    , nextLam = Id.advance number TypeIds.firstSrcLambdaId
    , nextArrow = Id.advance number TypeIds.firstArrowId
    , rootEnv = Dict.empty
    , arrowRootEnv = Dict.empty
    , sharedTypes = Dict.empty
    }


{-| Makes the module of `global` the one from whose supplies ids are drawn. A pass
calls this for each node before it draws an id for it, so that the ids of the node
follow from its own module.

A module that `assignIds` has not seen has no supplies, and the state is returned as
it is. No pass adds a global in a new module.

-}
enter : TOpt.Global -> GlobalMVarState -> GlobalMVarState
enter global state =
    let
        key : String
        key =
            moduleKeyOf global
    in
    if key == state.moduleKey then
        state

    else
        case Dict.get key state.others of
            Just ids ->
                { superVars = state.superVars
                , step = state.step
                , moduleKey = key
                , nextId = ids.nextId
                , nextLam = ids.nextLam
                , nextArrow = ids.nextArrow
                , rootEnv = ids.rootEnv
                , arrowRootEnv = ids.arrowRootEnv
                , sharedTypes = ids.sharedTypes
                , others = withCurrent state
                , stampCensusOn = state.stampCensusOn
                , arrowsStamped = state.arrowsStamped
                , typesAll = state.typesAll
                , typesNone = state.typesNone
                , typesPartial = state.typesPartial
                , arrowsInNone = state.arrowsInNone
                , arrowsUnstampedInPartial = state.arrowsUnstampedInPartial
                }

            Nothing ->
                state


{-| Returns `others` with the module that the walk is in among them.
-}
withCurrent : GlobalMVarState -> Dict String ModuleIds
withCurrent state =
    if state.moduleKey == "" then
        state.others

    else
        Dict.insert state.moduleKey
            { nextId = state.nextId
            , nextLam = state.nextLam
            , nextArrow = state.nextArrow
            , rootEnv = state.rootEnv
            , arrowRootEnv = state.arrowRootEnv
            , sharedTypes = state.sharedTypes
            }
            state.others


{-| Returns how many type variables, lambdas and arrows all modules together have
drawn so far.
-}
drawn : GlobalMVarState -> { variables : Int, lambdas : Int, arrows : Int }
drawn state =
    Dict.foldl
        (\_ ids acc ->
            { variables = acc.variables + Id.toComparable ids.nextId // state.step
            , lambdas = acc.lambdas + Id.toComparable ids.nextLam // state.step
            , arrows = acc.arrows + Id.toComparable ids.nextArrow // state.step
            }
        )
        { variables = 0, lambdas = 0, arrows = 0 }
        (withCurrent state)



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
        | nextId = Id.advance state.step currentId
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
    in
    case Dict.get rootIdx ctx.state.rootEnv of
        Just mvarId ->
            ( mvarId, ctx )

        Nothing ->
            let
                ( mvarId, newState ) =
                    freshMVarId rooted.super ctx.state

                rootEnv1 =
                    Dict.insert rootIdx mvarId newState.rootEnv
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


{-| Returns the annotations of the globals that have a node with ids assigned, in
key order, each in its own scope. The other annotations are returned beside the
state, the last one first, and have `()` in their place in the table.
-}
rewriteAnnotationsOfNodes :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> DMap.Dict String TOpt.Global (Given SharedType.Var)
    -> TOpt.AnnotationsByGlobal SharedType.Var
    -> GlobalMVarState
    -> ( TOpt.AnnotationsByGlobal TypeIds.MVarId, ( GlobalMVarState, List ( TOpt.Global, Can.Annotation SharedType.Var ) ) )
rewriteAnnotationsOfNodes useSolverRoots allSchemeRoots nodes annotations state =
    DMap.mapAccumL
        (\key global ann ( st, withoutNode ) ->
            -- All three tables are filed under `TOpt.toComparableGlobal`.
            case DMap.getProjected key nodes of
                Just _ ->
                    case rewriteAnnotationOf useSolverRoots allSchemeRoots key global ann st of
                        ( new, st1 ) ->
                            ( new, ( st1, withoutNode ) )

                Nothing ->
                    ( Can.Forall Dict.empty Can.TUnit, ( st, ( global, ann ) :: withoutNode ) )
        )
        ( state, [] )
        annotations


{-| Returns the annotation of `global`, whose key is `key`, with ids of its module.
-}
rewriteAnnotationOf :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> String
    -> TOpt.Global
    -> Can.Annotation SharedType.Var
    -> GlobalMVarState
    -> ( Can.Annotation TypeIds.MVarId, GlobalMVarState )
rewriteAnnotationOf useSolverRoots allSchemeRoots key global ann state =
    rewriteAnnotation useSolverRoots
        (Maybe.withDefault Dict.empty (DMap.getProjected key allSchemeRoots))
        ann
        (enter global state)


{-| Returns the key of `global`'s home module, by which the modules are numbered.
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
    -> SolverRoots.SchemeRootsForDef
    -> Can.Annotation SharedType.Var
    -> GlobalMVarState
    -> ( Can.Annotation TypeIds.MVarId, GlobalMVarState )
rewriteAnnotation useSolverRoots schemeRootsForDef (Can.Forall freeVars tipe) state =
    let
        ctx0 =
            { env = Dict.empty
            , state = state
            , schemeRootsForDef = schemeRootsForDef
            , given = Nothing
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


{-| A node after the first of its two steps: what the stub has of it has its ids, and
its bodies are as they were.

  - `Done`: a node without a body, or whose body is one leaf. Nothing is left to do.
  - `Definition`: a definition, tracked if it has a region, with its type and the scope
    that the type began.
  - `Group`: a cycle, whose members have each a type and a scope.
  - `OutsideHead`: a definition or a cycle whose bodies are not loaded. It gets no more ids.

-}
type Head
    = Done (TOpt.Node TypeIds.MVarId)
    | Definition (Maybe A.Region) (TOpt.Expr SharedType.Var) (EverySet String TOpt.Global) (Maybe Vars.Variable) Begun
    | Group (List Name) (List ( Name, TOpt.Expr SharedType.Var, Begun )) (List ( TOpt.Def SharedType.Var, Begun )) (EverySet String TOpt.Global)
    | OutsideHead (Stub.Shape TypeIds.MVarId)


{-| The type of a definition with its ids, and the scope after the walk through it.
-}
type alias Begun =
    { tipe : Can.Type TypeIds.MVarId
    , env : SchemeEnv
    }


{-| Returns every global's node with the ids of what a stub has of it, in key order,
each in its own scope.

The global of a `Cycle` stands for a group of definitions and has no scheme roots,
so each definition of the group is walked with those of its own name. Without them
the definition's node and its annotation would give one type variable two ids.

-}
rewriteHeads :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> DMap.Dict String TOpt.Global (Given SharedType.Var)
    -> GlobalMVarState
    -> ( DMap.Dict String TOpt.Global Head, GlobalMVarState )
rewriteHeads useSolverRoots allSchemeRoots nodes state =
    DMap.mapAccumL
        (\key global given st ->
            let
                ctx : Ctx
                ctx =
                    scopeOf useSolverRoots (rootsAt allSchemeRoots key) (enter global st)
            in
            (case given of
                Loaded node ->
                    rewriteHead (rootsBeside allSchemeRoots global) ctx node

                InStub shape ->
                    rewriteShape (rootsBeside allSchemeRoots global) ctx shape
            )
                |> Tuple.mapSecond .state
        )
        state
        nodes


{-| Returns every node with the ids of its bodies too, in key order.
-}
rewriteBodies :
    Bool
    -> TOpt.SchemeRootsByGlobal
    -> DMap.Dict String TOpt.Global Head
    -> GlobalMVarState
    -> ( DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId), GlobalMVarState )
rewriteBodies useSolverRoots allSchemeRoots heads state =
    DMap.foldl
        (\global head ( acc, st ) ->
            case head of
                Done node ->
                    ( DMap.insert TOpt.toComparableGlobal global node acc, st )

                OutsideHead _ ->
                    ( acc, st )

                _ ->
                    rewriteBody (rootsBeside allSchemeRoots global)
                        (scopeOf useSolverRoots (rootsAt allSchemeRoots (TOpt.toComparableGlobal global)) (enter global st))
                        head
                        |> Tuple.mapBoth (\node -> DMap.insert TOpt.toComparableGlobal global node acc) .state
        )
        ( DMap.empty, state )
        heads


{-| The context at the start of a scope.
-}
scopeOf : Bool -> SolverRoots.SchemeRootsForDef -> GlobalMVarState -> Ctx
scopeOf useSolverRoots schemeRootsForDef state =
    { env = Dict.empty
    , state = state
    , schemeRootsForDef = schemeRootsForDef
    , given = Nothing
    , useSolverRoots = useSolverRoots
    }


{-| Returns the scheme roots of the global with this key, none if it has no entry.
-}
rootsAt : TOpt.SchemeRootsByGlobal -> String -> SolverRoots.SchemeRootsForDef
rootsAt allSchemeRoots key =
    DMap.getProjected key allSchemeRoots
        |> Maybe.withDefault Dict.empty


{-| Returns the scheme roots of a definition in the same module as the global.
-}
rootsBeside : TOpt.SchemeRootsByGlobal -> TOpt.Global -> Name -> SolverRoots.SchemeRootsForDef
rootsBeside allSchemeRoots (TOpt.Global home _) name =
    rootsAt allSchemeRoots (TOpt.toComparableGlobal (TOpt.Global home name))


{-| Assigns the ids of what the stub has of a node. `Link` and `Manager` nodes carry
no types. `Stub.isLeaf` decides which bodies belong to it, as it does for the stub.
-}
rewriteHead : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> TOpt.Node SharedType.Var -> ( Head, Ctx )
rewriteHead rootsOfMember ctx node =
    case node of
        TOpt.Define expr deps meta ->
            if Stub.isLeaf expr then
                let
                    ( newMeta, ctx1 ) =
                        rewriteMeta ctx meta

                    ( newExpr, ctx2 ) =
                        rewriteExpr ctx1 expr
                in
                ( Done (TOpt.Define newExpr deps newMeta), ctx2 )

            else
                Tuple.mapFirst (Definition Nothing expr deps meta.tvar) (begin ctx meta.tipe)

        TOpt.TrackedDefine region expr deps meta ->
            if Stub.isLeaf expr then
                let
                    ( newMeta, ctx1 ) =
                        rewriteMeta ctx meta

                    ( newExpr, ctx2 ) =
                        rewriteExpr ctx1 expr
                in
                ( Done (TOpt.TrackedDefine region newExpr deps newMeta), ctx2 )

            else
                Tuple.mapFirst (Definition (Just region) expr deps meta.tvar) (begin ctx meta.tipe)

        TOpt.Ctor index arity canType ->
            Tuple.mapFirst (TOpt.Ctor index arity >> Done) (rewriteCanTypeTop ctx canType)

        TOpt.Enum index canType ->
            Tuple.mapFirst (TOpt.Enum index >> Done) (rewriteCanTypeTop ctx canType)

        TOpt.Box canType ->
            Tuple.mapFirst (TOpt.Box >> Done) (rewriteCanTypeTop ctx canType)

        TOpt.Link global ->
            ( Done (TOpt.Link global), ctx )

        TOpt.Cycle names valueDefs funcDefs deps ->
            let
                member : Name -> Can.Type SharedType.Var -> Ctx -> ( Begun, Ctx )
                member name tipe c =
                    begin { c | env = Dict.empty, schemeRootsForDef = rootsOfMember name } tipe

                ( values, ctx1 ) =
                    mapAccum (\( name, expr ) c -> Tuple.mapFirst (\begun -> ( name, expr, begun )) (member name (TOpt.typeOf expr) c)) ctx valueDefs

                ( functions, ctx2 ) =
                    mapAccum (\def c -> Tuple.mapFirst (Tuple.pair def) (member (defName def) (defType def) c)) ctx1 funcDefs
            in
            ( Group names values functions deps, ctx2 )

        TOpt.Manager ->
            ( Done TOpt.Manager, ctx )

        TOpt.PortIncoming meta ->
            Tuple.mapFirst (TOpt.PortIncoming >> Done) (rewriteMeta ctx meta)

        TOpt.PortOutgoing meta ->
            Tuple.mapFirst (TOpt.PortOutgoing >> Done) (rewriteMeta ctx meta)


{-| Assigns the ids of what the stub has of a node, in the order in which `rewriteHead` does
it for the node.
-}
rewriteShape : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> Stub.Shape SharedType.Var -> ( Head, Ctx )
rewriteShape rootsOfMember ctx shape =
    let
        member : Stub.Member SharedType.Var -> Ctx -> ( Stub.Member TypeIds.MVarId, Ctx )
        member m c =
            begin { c | env = Dict.empty, schemeRootsForDef = rootsOfMember m.name } m.tipe
                |> Tuple.mapFirst (\begun -> { name = m.name, tipe = begun.tipe, callee = m.callee })
    in
    case shape of
        Stub.Whole node ->
            rewriteHead rootsOfMember ctx node

        Stub.Body definition ->
            begin ctx definition.tipe
                |> Tuple.mapFirst
                    (\begun ->
                        OutsideHead (Stub.Body { tipe = begun.tipe, tracked = definition.tracked, callee = definition.callee, names = definition.names })
                    )

        Stub.Group cycle ->
            let
                ( values, ctx1 ) =
                    mapAccum member ctx cycle.values

                ( functions, ctx2 ) =
                    mapAccum member ctx1 cycle.functions
            in
            ( OutsideHead (Stub.Group { members = cycle.members, values = values, functions = functions, names = cycle.names }), ctx2 )


{-| Assigns the ids of a definition's type in the scope of the context.
-}
begin : Ctx -> Can.Type SharedType.Var -> ( Begun, Ctx )
begin ctx tipe =
    let
        ( newType, ctx1 ) =
            rewriteCanTypeTop ctx tipe
    in
    ( { tipe = newType, env = ctx1.env }, ctx1 )


{-| Assigns the ids of the bodies of a node, each in the scope that its type began.
-}
rewriteBody : (Name -> SolverRoots.SchemeRootsForDef) -> Ctx -> Head -> ( TOpt.Node TypeIds.MVarId, Ctx )
rewriteBody rootsOfMember ctx head =
    case head of
        Done node ->
            ( node, ctx )

        OutsideHead _ ->
            crash "AssignMVarIds.rewriteBody: a definition whose body is not loaded"

        Definition maybeRegion expr deps tvar begun ->
            let
                meta : TOpt.Meta TypeIds.MVarId
                meta =
                    { tipe = begun.tipe, tvar = tvar }
            in
            rewriteExpr { ctx | env = begun.env } expr
                |> Tuple.mapFirst
                    (\body ->
                        case maybeRegion of
                            Just region ->
                                TOpt.TrackedDefine region body deps meta

                            Nothing ->
                                TOpt.Define body deps meta
                    )

        Group names values functions deps ->
            let
                scope : Name -> Begun -> Ctx -> Ctx
                scope name begun c =
                    { c | env = begun.env, schemeRootsForDef = rootsOfMember name }

                ( newValues, ctx1 ) =
                    mapAccum
                        (\( name, expr, begun ) c ->
                            let
                                c1 =
                                    scope name begun c
                            in
                            Tuple.mapFirst (Tuple.pair name) (rewriteExpr { c1 | given = Just begun.tipe } expr)
                        )
                        ctx
                        values

                ( newFunctions, ctx2 ) =
                    mapAccum (\( def, begun ) c -> rewriteDefBody (scope (defName def) begun c) def begun.tipe) ctx1 functions
            in
            ( TOpt.Cycle names newValues newFunctions deps, ctx2 )


{-| Maps a list from its first element to its last, handing on the context.
-}
mapAccum : (a -> Ctx -> ( b, Ctx )) -> Ctx -> List a -> ( List b, Ctx )
mapAccum f ctx list =
    List.foldl
        (\x ( acc, c ) ->
            case f x c of
                ( y, c1 ) ->
                    ( y :: acc, c1 )
        )
        ( [], ctx )
        list
        |> Tuple.mapFirst List.reverse



-- ============================================================================
-- META
-- ============================================================================


{-| Returns `meta` with ids assigned in its type; its `tvar` is kept. The type is
the one that the context has for this place (`Ctx.given`), if there is one.
-}
rewriteMeta : Ctx -> TOpt.Meta SharedType.Var -> ( TOpt.Meta TypeIds.MVarId, Ctx )
rewriteMeta ctx meta =
    case ctx.given of
        Just tipe ->
            ( { tipe = tipe, tvar = meta.tvar }, { ctx | given = Nothing } )

        Nothing ->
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
    let
        ( newType, ctx1 ) =
            rewriteCanTypeTop ctx (defType def)
    in
    rewriteDefBody ctx1 def newType


{-| Returns the type of a definition.
-}
defType : TOpt.Def id -> Can.Type id
defType def =
    case def of
        TOpt.Def _ _ _ tipe ->
            tipe

        TOpt.TailDef _ _ _ _ tipe _ ->
            tipe


{-| Returns the definition with `newType` for its type, and ids assigned to any
arguments and then to its body.
-}
rewriteDefBody : Ctx -> TOpt.Def SharedType.Var -> Can.Type TypeIds.MVarId -> ( TOpt.Def TypeIds.MVarId, Ctx )
rewriteDefBody ctx def newType =
    case def of
        TOpt.Def region name body _ ->
            rewriteExpr ctx body
                |> Tuple.mapFirst (\newBody -> TOpt.Def region name newBody newType)

        TOpt.TailDef region name args body _ maybeTvar ->
            let
                ( newArgs, ctx1 ) =
                    rewriteTrackedArgs ctx args

                ( newBody, ctx2 ) =
                    rewriteExpr ctx1 body
            in
            ( TOpt.TailDef region name newArgs newBody newType maybeTvar, ctx2 )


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
        case Dict.get row ctx.state.sharedTypes of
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
                            | sharedTypes = Dict.insert row rewritten st.sharedTypes
                        }
                  }
                )

    else
        rewriteCanType ctx tipe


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
