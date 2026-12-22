module Compiler.Monomorphize.Solver.Monomorphize exposing (monomorphizeWithReportAssigned, monomorphizeWithKeys, monomorphizeShuffled, Dumps)

{-| The driver of the solver-based monomorphizer: it turns a typed optimized
program graph into a monomorphized one, in which every function is used at one
concrete type.

Monomorphization proceeds one work item at a time, as
`Compiler.Monomorphize.Solver.Engine` describes: a work item is one _spec_, a global at
one concrete `MonoType`, named by a `SpecId` in the specialization registry.
This module creates the first specs, for the entry point and for its flags
init when it has one, and drains the worklist, handing each item's node to
`Compiler.Monomorphize.Solver.Translate`. Translating an item can create and schedule
further specs. When the worklist is empty the graph is assembled from the
translated nodes and passed to `Prune.pruneUnreachableSpecs`, which drops the
specs no root reaches (the entry point and the flags init) and closes the
remaining number variables.

Most failures do not come back through the `Result`. A construct the engine
cannot translate, or a failed unification, aborts the process through
`Engine.crashFailure`. The `Err` cases are: no entry point of the given name; a
spec watchdog trip (the limits in `Config.SpecLimits`), reported once the item
that tripped it has finished; and three broken invariants of this module, each
an `EngineBug`: too many flush rounds, too many saturation passes, and an
accessor spec whose type is not a function of one record.

Two loops translate again. A _saturation pass_ translates one item again
against the same store, when a read-back that gave an erased type variable
turns out to have been made before that variable was bound, later in the same
item; the next pass reads the binding. A _flush round_ starts when the
worklist is empty but some specs are _dirty_: with lambda-set specialization
(LSS) on, a spec's stored type is the join of every demand made for it, and a
spec whose stored type grew after it was scheduled is translated again with
the joined type. Each loop has a cap, past which it fails with an `Err`.

With LSS on, function types carry lambda sets (see `Compiler.Monomorphize.Solver.Engine`).
After the drain, four _settle passes_ rewrite registry types, filling set
variables (`LVar`) and ⊤ annotations from evidence elsewhere in the registry or
in the translated closures. They run after the drain because only then has
every spec contributed, so a union over all of them covers every value that can
reach a position; a union taken earlier could leave out a construction not yet
translated. Their order matters: `settleVarCtorRows` reads the ⊤ annotations
that `settleCtorRows` then fills, and the second `settleVarSuccessors` extends
sets that `settleVarLambda` writes. With LSS off every settle pass returns its
input. After them, specs whose stored types have become one key are merged
(`mergeConvergedSpecs`).

The settle passes and the census name an arrow inside a type by its _position
path_: `/aN` is the Nth argument of a function, `/r` its result, `/l` a list
element, `/tN` a tuple element, `/f:name` a record field and `/cN` a custom-type
argument, and the empty path is the type itself. A _cell_ (`VarCell`, and the
records the settle passes build alike) gathers what several types hold at one
path: whether any has ⊤, whether any has a set that is not known, and the union
of the sets.

Nearly half of the file is `renderLssReport`, which renders census counters as
text when `lss.report` is on. It reads the final state and the pruned graph and
changes neither.

@docs monomorphizeWithReportAssigned, monomorphizeWithKeys, monomorphizeShuffled, Dumps

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Id as Id
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Intern as Intern
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.KernelAbi as KernelAbi
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.ResolveAccessorValues as ResolveAccessorValues
import Compiler.Monomorphize.Shuffle as Shuffle
import Compiler.Monomorphize.Solver.Engine as Engine exposing (Failure(..), S, WorkItem(..))
import Compiler.Monomorphize.Solver.GlobalIds as GlobalIds
import Compiler.Monomorphize.Solver.KernelSetFacts as KernelSetFacts
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.Store as Store
import Compiler.Monomorphize.Solver.Translate as Translate
import Compiler.Monomorphize.Solver.Zonk as Zonk
import Compiler.Monomorphize.State as State
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.Type.State.IO as IO
import Compiler.Type.UnionFind as UF
import Data.BitSet as BitSet
import Data.Map as DMap
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict
import Hash
import Kv exposing (Kv)


{-| Returns the monomorphized graph of an id-assigned graph, entered from the
definition named `entryPointName` in the root module `assigned.entryHome`,
together with the LSS census text, which is `Just` exactly when `lss.report` is
on.

With `stableNames` (`names.stable`), every spec that survives pruning gets its
stable symbol (NAME\_001, `Compiler.Monomorphize.Solver.MemberNames`), from
its key before pruning.

The entry point, and the flags init `assigned` carries when the entry is a
`Program` whose flags are eco/system's `Environment`, are seeded as specs at
their annotation types, read with an empty super table. A `Program` whose flags
come from the host records their type, the first argument of the entry's
`Program` type, as the graph's `flagsType`. The result is `Err` when no definition has that name, or when the
drain fails as the module docstring describes.

-}
monomorphizeWithReportAssigned : Bool -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String )
monomorphizeWithReportAssigned stableNames lssConfig limits entryPointName globalTypeEnv assigned =
    monomorphizeWithKeys { stable = stableNames, typeDescs = False, monoKeys = False, monoKeysDump = "", monoKeysParts = 0, dump = "", unitsDump = "", bundle = True, slicesDump = "" } lssConfig limits entryPointName globalTypeEnv assigned
        |> Result.map (\( graph, report, _ ) -> ( graph, report ))


{-| `monomorphizeWithReportAssigned`, with the `names` settings: `stable` as
there, and `monoKeys` (NAME\_002), which computes the stable monomorphization
keys of `Compiler.Monomorphize.Solver.MonoKeys` alongside the run, adds their
census (`mk*`) to the graph's `nameCensus`, and returns the keys dump in the
third component when `monoKeysDump` is not empty. Nothing the run decides
depends on the keys. With `names.dump` set and `stable` on, the third component
also holds the monomorphization part of the names dump
(`MemberNames.dumpRows`).
-}
monomorphizeWithKeys : Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, Dumps )
monomorphizeWithKeys =
    monomorphizeShuffled 0


{-| `monomorphizeWithKeys` under the order-shuffle switch: a `seed` other than
0 takes work items in a drawn order (`pickShuffled`) and puts each flush
round's dirty specs back in a drawn order, so the solver's internal orders
(member ids, the `$ka` counter, the μ-tie, which spec of a converged class is
kept) differ from seed 0's. Test only (`test.shuffle` with `test.shuffleSolver`).
-}
monomorphizeShuffled : Int -> Config.NamesConfig -> Config.LssConfig -> Config.SpecLimits -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String ( Mono.MonoGraph, Maybe String, Dumps )
monomorphizeShuffled seed names lssConfig limits entryPointName globalTypeEnv assigned =
    let
        stableNames =
            names.stable

        (TOpt.GlobalGraph nodesWithIds _ annotationsWithIds _) =
            assigned.graph

        flags =
            assigned.flags

        mvarState =
            assigned.mvarState
    in
    case EntryPrep.findEntryPointId assigned.entryHome entryPointName nodesWithIds of
        Nothing ->
            Err ("No " ++ entryPointName ++ " function found")

        Just ( mainGlobal, mainType ) ->
            let
                mainHome : ModuleName.Canonical
                mainHome =
                    case mainGlobal of
                        TOpt.Global home _ ->
                            home

                s0 : S
                s0 =
                    if names.monoKeys then
                        { s0plain | monoKeys = MonoKeys.init names nodesWithIds }

                    else
                        s0plain

                s0plain : S
                s0plain =
                    case initState lssConfig limits mainHome nodesWithIds annotationsWithIds globalTypeEnv mvarState of
                        sInit ->
                            let
                                env0 =
                                    sInit.env
                            in
                            { sInit | env = { env0 | shuffleSeed = seed } }

                mainMonoType : Mono.MonoType
                mainMonoType =
                    Zonk.canTypeToMono mainType

                -- Seeds bypass `Engine.enqueueSpec`, so their own spine is stamped here.
                ( mainSpecId, s1 ) =
                    case Translate.stampSelfSpine mainGlobal mainMonoType s0 of
                        ( stampedMain, s0b ) ->
                            seedSpec (toptToMonoGlobal mainGlobal) stampedMain s0b

                ( maybeFlagsSpecId, s2 ) =
                    seedFlagsInit flags s1
            in
            case drain s2 of
                Err failure ->
                    Err (Engine.renderFailure failure)

                Ok sDrained ->
                    let
                        -- The order of the settle passes matters; see the module docstring.
                        sSettled =
                            settleVarSuccessors
                                (settleVarLambda
                                    (settleVarSuccessors (settleCtorRows (settleVarCtorRows sDrained)))
                                )

                        ( ( finalMainSpecId, finalFlagsSpecId ), sFinal ) =
                            mergeConvergedSpecs mainSpecId maybeFlagsSpecId sSettled

                        rawGraph =
                            assembleRawGraph sFinal finalMainSpecId finalFlagsSpecId flagsType

                        holders =
                            if names.monoKeys then
                                sFinal.monoKeys.holders

                            else
                                FreeLocals.lambdaHolders nodesWithIds

                        graph =
                            withMergeCensus sFinal.lssStats
                                (if stableNames then
                                    MemberNames.nameSpecs holders sFinal.lssMemberTable rawGraph (pruneGraph sFinal rawGraph)

                                 else
                                    pruneGraph sFinal rawGraph
                                )

                        namesRows =
                            if stableNames && names.dump /= "" then
                                MemberNames.dumpRows holders sFinal.lssMemberTable rawGraph graph

                            else
                                []

                        flagsType =
                            case flags of
                                EntryPrep.FlagsFromHost ->
                                    Mono.programFlagsType mainMonoType

                                _ ->
                                    Nothing

                        report =
                            if lssConfig.report then
                                Just (renderLssReport sFinal graph)

                            else
                                Nothing
                    in
                    if names.monoKeys then
                        case MonoKeys.finish (names.monoKeysDump /= "") sDrained.registry sDrained.monoKeys of
                            ( entries, dump ) ->
                                case ( graph, Maybe.withDefault 0 (Dict.get "mkMemberCycles" entries) ) of
                                    ( Mono.MonoGraph gr, 0 ) ->
                                        Ok ( Mono.MonoGraph { gr | nameCensus = Dict.union entries gr.nameCensus }, report, { keys = dump, names = namesRows } )

                                    ( _, cycles ) ->
                                        -- A cycle marker depends on where the cycle was entered
                                        -- (plans/incremental-front-end-03-order-free-output.md B6).
                                        Err ("names.monoKeys: " ++ String.fromInt cycles ++ " member-key cycle markers (mkMemberCycles; order-dependent, expected 0)")

                    else
                        Ok ( graph, report, { keys = Nothing, names = namesRows } )


{-| What `monomorphizeWithKeys` dumps on request: the monomorphization keys
(`names.monoKeysDump`) and the monomorphization part of the names dump
(`names.dump`, `MemberNames.dumpRows`, empty when off).
-}
type alias Dumps =
    { keys : Maybe String
    , names : List String
    }


{-| Merges every spec whose registry entry has become the same specialization
as that of a lower SpecId into that lower spec, so that one (global, type) key
has one SpecId (MONO\_005). Returns the main and flags-init SpecIds, either
of which may have been merged, and the state.

With LSS on, a spec is filed under the type of the demand that created it, and
its stored type then moves: a later demand under the same key joins into it,
and when the spec is translated its node's type is joined in and the global's
own spine stamped on the result (`processItem`). Two demands whose types differ
only in lambda sets get two specs, and both stored types can end up equal. A
value whose body chooses between lambdas is an example: a call demands it with
the lambdas' members on its head arrow, a bare reference with the global's own
member, and both specs end with the stored type that the stamp gives.

Specs are equal when they have the same global and types that `Mono.eqKeySpec`
counts as one key, the equality the registry files keys under. Within each
class the smallest SpecId is kept. The node and registry entry of every other
spec become `Nothing`, as for a spec that was never created, and every
`MonoVarGlobal` naming one, `main` and the flags init are pointed at the kept
spec. The bodies of the specs of one class were
translated from the same definition and have the same type, so either one
stands for the other. Merging changes no type, so one sweep finds every class.

-}
mergeConvergedSpecs : Mono.SpecId -> Maybe Mono.SpecId -> S -> ( ( Mono.SpecId, Maybe Mono.SpecId ), S )
mergeConvergedSpecs mainSpecId maybeFlagsSpecId s =
    let
        remap =
            Registry.foldlLive
                (\idx global monoType ( seen, acc ) ->
                    let
                        key =
                            Mono.SpecKey global monoType
                    in
                    case Mono.specKeyMapGet key seen of
                        Just keptId ->
                            ( seen, Dict.insert idx keptId acc )

                        Nothing ->
                            ( Mono.specKeyMapInsert key idx seen, acc )
                )
                ( Mono.specKeyMapEmpty, Dict.empty )
                s.registry
                |> Tuple.second
    in
    if Dict.isEmpty remap then
        ( ( mainSpecId, maybeFlagsSpecId ), s )

    else
        let
            remapId specId =
                Maybe.withDefault specId (Dict.get specId remap)

            remapExpr =
                Traverse.mapExpr
                    (\expr ->
                        case expr of
                            Mono.MonoVarGlobal region specId monoType ->
                                Dict.get specId remap
                                    |> Maybe.map (\keptId -> Mono.MonoVarGlobal region keptId monoType)

                            _ ->
                                Nothing
                    )

            remapNode node =
                case node of
                    Mono.MonoDefine expr monoType ->
                        Mono.MonoDefine (remapExpr expr) monoType

                    Mono.MonoTailFunc params expr monoType ->
                        Mono.MonoTailFunc params (remapExpr expr) monoType

                    Mono.MonoPortIncoming expr monoType ->
                        Mono.MonoPortIncoming (remapExpr expr) monoType

                    Mono.MonoPortOutgoing expr monoType ->
                        Mono.MonoPortOutgoing (remapExpr expr) monoType

                    _ ->
                        node

            nodes1 =
                Array.indexedMap
                    (\specId maybeNode ->
                        if Dict.member specId remap then
                            Nothing

                        else
                            Maybe.map remapNode maybeNode
                    )
                    s.nodes

            -- plans/incremental-front-end-03-order-free-output.md B6: the kept body is
            -- the smallest SpecId's, so count the merged bodies that differ from it once
            -- references are merged and closures numbered in order of appearance.
            differ =
                Dict.foldl
                    (\victim kept n ->
                        case ( Array.get victim s.nodes, Array.get kept s.nodes ) of
                            ( Just (Just victimNode), Just (Just keptNode) ) ->
                                if canonMergedNode (remapNode victimNode) == canonMergedNode (remapNode keptNode) then
                                    n

                                else
                                    n + 1

                            _ ->
                                n
                    )
                    0
                    remap

            stats0 =
                s.lssStats

            registry0 =
                s.registry

            reverseMapping1 =
                Array.indexedMap
                    (\specId entry ->
                        if Dict.member specId remap then
                            Nothing

                        else
                            entry
                    )
                    registry0.reverseMapping
        in
        ( ( remapId mainSpecId, Maybe.map remapId maybeFlagsSpecId )
        , { s
            | nodes = nodes1
            , registry = { registry0 | reverseMapping = reverseMapping1 }
            , lssStats = { stats0 | mergedSpecs = Dict.size remap, mergeBodiesDiffer = differ }
          }
        )


{-| Adds `mergedSpecs` and `mergeBodiesDiffer` (`Engine.LssStats`) to the
graph's `nameCensus`, the `NAMES` line of `--stats`.
-}
withMergeCensus : Engine.LssStats -> Mono.MonoGraph -> Mono.MonoGraph
withMergeCensus stats (Mono.MonoGraph g) =
    Mono.MonoGraph
        { g
            | nameCensus =
                g.nameCensus
                    |> Dict.insert "mergedSpecs" stats.mergedSpecs
                    |> Dict.insert "mergeBodiesDiffer" stats.mergeBodiesDiffer
        }


{-| A node with its closures numbered 0, 1, ... in order of first appearance
(`Traverse.foldExpr`), and its boxed type variables (`MVar _ CEcoValue`)
numbered 0, 1, ... in order of first appearance (`Traverse.mapNodeTypesMaybe`),
and every ⊤ lambda set with the provenance code 0, so that two translations of one definition compare equal under `==` when they
differ only in the closure numbers and fresh variable ids they drew, or in
where a ⊤ came from. A boxed variable is lowered as a boxed value whatever its
id, and a ⊤'s provenance code only labels reports, so neither hides anything
code generation sees.
-}
canonMergedNode : Mono.MonoNode -> Mono.MonoNode
canonMergedNode node =
    let
        canon e =
            let
                order =
                    Traverse.foldExpr
                        (\x acc ->
                            case x of
                                Mono.MonoClosure info _ _ ->
                                    case info.lambdaId of
                                        Mono.AnonymousLambda _ u ->
                                            if Dict.member u acc then
                                                acc

                                            else
                                                Dict.insert u (Dict.size acc) acc

                                _ ->
                                    acc
                        )
                        Dict.empty
                        e
            in
            Traverse.mapExpr
                (\x ->
                    case x of
                        Mono.MonoClosure info b t ->
                            case info.lambdaId of
                                Mono.AnonymousLambda h u ->
                                    Just (Mono.MonoClosure { info | lambdaId = Mono.AnonymousLambda h (Maybe.withDefault u (Dict.get u order)) } b t)

                        _ ->
                            Nothing
                )
                e

        closuresDone =
            case node of
                Mono.MonoDefine e t ->
                    Mono.MonoDefine (canon e) t

                Mono.MonoTailFunc ps e t ->
                    Mono.MonoTailFunc ps (canon e) t

                Mono.MonoPortIncoming e t ->
                    Mono.MonoPortIncoming (canon e) t

                Mono.MonoPortOutgoing e t ->
                    Mono.MonoPortOutgoing (canon e) t

                _ ->
                    node
    in
    Traverse.mapNodeTypesMaybe (\t vars -> Tuple.mapFirst Just (canonBoxedVars t vars)) ( Dict.empty, Id.first ) closuresDone
        |> Tuple.first
        |> Maybe.withDefault closuresDone


{-| `canonMergedNode`'s renumbering of boxed type variables in one type, with
the numbers given so far; it also writes every ⊤ with one provenance code
(`canonTop`).
-}
canonBoxedVars : Mono.MonoType -> ( Dict.Dict Int TypeIds.MVarId, TypeIds.MVarId ) -> ( Mono.MonoType, ( Dict.Dict Int TypeIds.MVarId, TypeIds.MVarId ) )
canonBoxedVars t vars =
    let
        many ts acc =
            List.foldr
                (\a ( out, st ) ->
                    let
                        ( a1, st1 ) =
                            canonBoxedVars (Hash.value a) st
                    in
                    ( a1 :: out, st1 )
                )
                ( [], acc )
                ts
    in
    case t of
        Mono.MVar mid Mono.CEcoValue ->
            let
                ( seen, next ) =
                    vars
            in
            case Dict.get (Id.toComparable mid) seen of
                Just n ->
                    ( Mono.MVar n Mono.CEcoValue, vars )

                Nothing ->
                    ( Mono.MVar next Mono.CEcoValue, ( Dict.insert (Id.toComparable mid) next seen, Id.succ next ) )

        Mono.MFunction anno args r ->
            let
                ( args1, v1 ) =
                    many args vars

                ( r1, v2 ) =
                    canonBoxedVars (Hash.value r) v1
            in
            ( Mono.mFunction (canonTop anno) args1 r1, v2 )

        Mono.MList e ->
            Tuple.mapFirst Mono.mList (canonBoxedVars (Hash.value e) vars)

        Mono.MTuple es ->
            Tuple.mapFirst Mono.mTuple (Mono.tupleMapAccumR (\e st -> canonBoxedVars (Hash.value e) st) vars es)

        Mono.MCustom h n args ->
            Tuple.mapFirst (Mono.mCustom h n) (many args vars)

        Mono.MRecord fields ->
            Dict.foldr
                (\k v ( out, st ) ->
                    let
                        ( v1, st1 ) =
                            canonBoxedVars (Hash.value v) st
                    in
                    ( Dict.insert k v1 out, st1 )
                )
                ( Dict.empty, vars )
                fields
                |> Tuple.mapFirst Mono.mRecord

        _ ->
            ( t, vars )


{-| A ⊤ lambda set with its provenance code replaced by 0; any other set as it is.
-}
canonTop : Mono.LambdaSetAnno -> Mono.LambdaSetAnno
canonTop anno =
    case anno of
        Mono.LTop _ ->
            Mono.LTop 0

        _ ->
            anno


{-| Returns the state with every constructor row of the registry that carries a
⊤ enriched from the other rows of the same constructor. Does nothing with LSS
off.

A constructor row is a registry entry whose global is a `Ctor` or `Box` node.
For each constructor, all of its rows are first folded into one type with
`Mono.enrichAnnotations`, so the sets at one position are united and a ⊤ or set
variable gives way to a set another row has there. Each row carrying a ⊤
anywhere is then enriched from that union with `Mono.enrichAnnotationsTopOnly`,
which replaces a ⊤ with the union's set where the union has one, adds the
union's members to `LPartial` and set annotations, a set becoming an `LPartial`
where the union is one, and leaves every `LVar` alone; set variables are `settleVarCtorRows`'s concern. One sweep is
enough, because every union is computed before any row is rewritten.

-}
settleCtorRows : S -> S
settleCtorRows s =
    if not s.env.lss.enabled then
        s

    else
        let
            -- Each constructor's rows, in ascending SpecId order, keyed by its comparable global.
            rowsByCtor : Dict.Dict String (List ( Mono.SpecId, Mono.MonoType ))
            rowsByCtor =
                Registry.foldlLive
                    (\idx key monoType acc ->
                        case ctorRowGlobal s key of
                            Just ( home, name ) ->
                                Dict.update (Mono.toComparableGlobal (Mono.Global home name))
                                    (\v -> Just (( idx, monoType ) :: Maybe.withDefault [] v))
                                    acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    s.registry
                    |> Dict.map (\_ rows -> List.reverse rows)

            enrichRows rows reg =
                case rows of
                    [] ->
                        reg

                    ( _, first ) :: rest ->
                        let
                            union =
                                List.foldl (\( _, monoType ) u -> Mono.enrichAnnotations u monoType) first rest
                        in
                        List.foldl
                            (\( idx, monoType ) r ->
                                if Mono.hasTopAnno monoType then
                                    let
                                        enriched =
                                            Mono.enrichAnnotationsTopOnly monoType union
                                    in
                                    if enriched == monoType then
                                        r

                                    else
                                        Registry.updateRegistryType idx enriched r

                                else
                                    r
                            )
                            reg
                            rows
        in
        { s | registry = Dict.foldl (\_ rows reg -> enrichRows rows reg) s.registry rowsByCtor }


{-| Returns the home and name of a registry key that is a constructor row, a
`Ctor` or `Box` node, or `Nothing` for any other key.
-}
ctorRowGlobal : S -> Mono.Global -> Maybe ( ModuleName.Canonical, Name )
ctorRowGlobal s key =
    case key of
        Mono.Global home name ->
            case Engine.nodeOfMono key s.env of
                Just (TOpt.Ctor _ _ _) ->
                    Just ( home, name )

                Just (TOpt.Box _) ->
                    Just ( home, name )

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the state with set variables in the constructor rows of the
registry replaced by the union of the sets the constructor's rows hold at the
same position, where those rows show the union is complete. Does nothing with
LSS off.

A constructor row is a registry entry whose global is a `Ctor` or `Box` node.
For each constructor, a cell is gathered at every position path over all of its
rows. Rows of one constructor can differ in shape, so cells are keyed by path
rather than by walking two types in step, and a ⊤ in a row of another shape
still reaches the cell. A cell is contaminated by a ⊤, by an `LPartial` (a
lower bound, so other members may exist), or by an `LVar` in a row whose spec
is in `flexCtorSpecs`, the constructions whose argument carried an unresolved
arrow. An `LVar` in an unmarked row contaminates nothing. An `LVar` is replaced
by its cell's union only when the cell is not contaminated and has seen a set.

Cells are keyed by the constructor's name and the path, without the module, so
constructors of the same name in different modules share cells.

The numbers of writes and of each kind of skip go to the census, and the writes
also by module.

-}
settleVarCtorRows : S -> S
settleVarCtorRows s =
    if not s.env.lss.enabled then
        s

    else
        let
            emptyCell =
                { top = False, flexVar = False, sets = Nothing }

            collectCell marked anno cell =
                case anno of
                    Mono.LTop _ ->
                        { cell | top = True }

                    Mono.LSet ms ->
                        { cell | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] cell.sets)) }

                    -- A lower bound: the value may hold members it does not list.
                    Mono.LPartial _ ->
                        { cell | flexVar = True }

                    Mono.LVar _ ->
                        if marked then
                            { cell | flexVar = True }

                        else
                            cell

            collectWalk marked gname path t acc =
                case t of
                    Mono.MFunction anno args result ->
                        let
                            acc1 =
                                Dict.update (gname ++ "|" ++ path)
                                    (\v -> Just (collectCell marked anno (Maybe.withDefault emptyCell v)))
                                    acc

                            accR =
                                collectWalk marked gname (path ++ "/r") (Hash.value result) acc1
                        in
                        List.foldl
                            (\( i, a ) accA -> collectWalk marked gname (path ++ "/a" ++ String.fromInt i) (Hash.value a) accA)
                            accR
                            (List.indexedMap Tuple.pair args)

                    Mono.MList inner ->
                        collectWalk marked gname (path ++ "/l") (Hash.value inner) acc

                    Mono.MTuple elems ->
                        List.foldl
                            (\( i, e ) accE -> collectWalk marked gname (path ++ "/t" ++ String.fromInt i) (Hash.value e) accE)
                            acc
                            (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                    Mono.MRecord fields ->
                        Dict.foldl (\fname ft a -> collectWalk marked gname (path ++ "/f:" ++ fname) (Hash.value ft) a) acc fields

                    Mono.MCustom _ _ args ->
                        List.foldl
                            (\( i, a ) accA -> collectWalk marked gname (path ++ "/c" ++ String.fromInt i) (Hash.value a) accA)
                            acc
                            (List.indexedMap Tuple.pair args)

                    _ ->
                        acc

            cells =
                Registry.foldlLive
                    (\idx key monoType acc ->
                        case ctorRowGlobal s key of
                            Just ( _, name ) ->
                                collectWalk (Dict.member idx s.lssStats.flexCtorSpecs) name "" monoType acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    s.registry

            rewriteWalk gname path t st =
                case t of
                    Mono.MFunction anno args result ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/a" ++ String.fromInt i) (Hash.value a) accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)

                            ( result1, st2 ) =
                                rewriteWalk gname (path ++ "/r") (Hash.value result) st1

                            ( anno1, st3 ) =
                                case anno of
                                    Mono.LVar _ ->
                                        let
                                            -- `collectWalk` made a cell at every arrow of these rows, so the get always hits.
                                            cell =
                                                Maybe.withDefault emptyCell (Dict.get (gname ++ "|" ++ path) cells)
                                        in
                                        if cell.top then
                                            ( anno, { st2 | skipTop = st2.skipTop + 1 } )

                                        else if cell.flexVar then
                                            ( anno, { st2 | skipFlexVar = st2.skipFlexVar + 1 } )

                                        else
                                            case cell.sets of
                                                Just union ->
                                                    ( Mono.LSet union, { st2 | wrote = st2.wrote + 1 } )

                                                Nothing ->
                                                    ( anno, { st2 | skipNoInfo = st2.skipNoInfo + 1 } )

                                    _ ->
                                        ( anno, st2 )
                        in
                        ( Mono.mFunction anno1 args1 result1, st3 )

                    Mono.MList inner ->
                        let
                            ( inner1, st1 ) =
                                rewriteWalk gname (path ++ "/l") (Hash.value inner) st
                        in
                        ( Mono.mList inner1, st1 )

                    Mono.MTuple elems ->
                        let
                            ( elems1, st1 ) =
                                Mono.tupleMapAccumR
                                    (\( i, e ) accSt ->
                                        rewriteWalk gname (path ++ "/t" ++ String.fromInt i) (Hash.value e) accSt
                                    )
                                    st
                                    (Mono.tupleIndexedMap Tuple.pair elems)
                        in
                        ( Mono.mTuple elems1, st1 )

                    Mono.MRecord fields ->
                        let
                            ( fields1, st1 ) =
                                Dict.foldl
                                    (\fname ft ( accD, accSt ) ->
                                        let
                                            ( ft1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/f:" ++ fname) (Hash.value ft) accSt
                                        in
                                        ( Dict.insert fname ft1 accD, accSt1 )
                                    )
                                    ( Dict.empty, st )
                                    fields
                        in
                        ( Mono.mRecord fields1, st1 )

                    Mono.MCustom vcHome vcName args ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewriteWalk gname (path ++ "/c" ++ String.fromInt i) (Hash.value a) accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)
                        in
                        ( Mono.mCustom vcHome vcName args1, st1 )

                    _ ->
                        ( t, st )

            ( registry1, totals ) =
                Registry.foldlLive
                    (\idx key monoType ( reg, tAcc ) ->
                        case ctorRowGlobal s key of
                            Just ( ModuleName.Canonical _ moduleName, name ) ->
                                let
                                    ( rewritten, stEnd ) =
                                        rewriteWalk name
                                            ""
                                            monoType
                                            { wrote = 0, skipTop = 0, skipFlexVar = 0, skipNoInfo = 0 }

                                    tAcc1 =
                                        { wrote = tAcc.wrote + stEnd.wrote
                                        , skipTop = tAcc.skipTop + stEnd.skipTop
                                        , skipFlexVar = tAcc.skipFlexVar + stEnd.skipFlexVar
                                        , skipNoInfo = tAcc.skipNoInfo + stEnd.skipNoInfo
                                        , byModule =
                                            if stEnd.wrote > 0 then
                                                Dict.update moduleName
                                                    (\c -> Just (stEnd.wrote + Maybe.withDefault 0 c))
                                                    tAcc.byModule

                                            else
                                                tAcc.byModule
                                        }
                                in
                                if stEnd.wrote > 0 then
                                    ( Registry.updateRegistryType idx rewritten reg, tAcc1 )

                                else
                                    ( reg, tAcc1 )

                            Nothing ->
                                ( reg, tAcc )
                    )
                    ( s.registry, { wrote = 0, skipTop = 0, skipFlexVar = 0, skipNoInfo = 0, byModule = Dict.empty } )
                    s.registry

            bumpN key n acc =
                List.foldl (\_ a -> Engine.bumpArgFlowCensus key a) acc (List.repeat n ())

            s1 =
                { s | registry = registry1 }
                    |> bumpN "varctor|wrote" totals.wrote
                    |> bumpN "varctor|skipTop" totals.skipTop
                    |> bumpN "varctor|skipFlexVar" totals.skipFlexVar
                    |> bumpN "varctor|skipNoInfo" totals.skipNoInfo
        in
        Dict.foldl (\m n acc -> bumpN ("varctor|mod|" ++ m) n acc) s1 totals.byModule


{-| Returns the state with set variables in registry types filled from the
result types of the closures in the translated nodes. Does nothing with LSS
off.

A closure's result set is held in one place: the type of its body, inside the
node that contains the closure. Registry rows hold the types of specs, not of
values inside their bodies, so this pass reads the closures, through
`lambdaHomesOf`.

In each row, an arrow whose annotation is an `LSet` opens a context when every
member of the set is a closure member recorded with as many parameters as the
arrow takes arguments; the context is the merged cells of those closures'
bodies. Below that arrow, along its result and through lists, tuples, records
and custom types, an `LVar` is replaced by the union in the matching cell when
that cell has no ⊤ and no unresolved set. Arguments get no context from above,
and any `LSet` met below opens its own context or, if its members fail the
test, none.

-}
settleVarLambda : S -> S
settleVarLambda s =
    if not s.env.lss.enabled then
        s

    else
        let
            homes =
                lambdaHomesOf s.nodes

            -- Nothing unless every member has a closure entry of arity `nargs`.
            openCtx ms nargs =
                List.foldl
                    (\m acc ->
                        case acc of
                            Nothing ->
                                Nothing

                            Just cm ->
                                case Dict.get m homes of
                                    Just home ->
                                        if home.arity == Just nargs then
                                            Just (varMapMerge cm home.cells)

                                        else
                                            Nothing

                                    Nothing ->
                                        Nothing
                    )
                    (Just Dict.empty)
                    ms

            rewrite t ctx st =
                case t of
                    Mono.MFunction anno args result ->
                        let
                            ( anno1, st1 ) =
                                case ( anno, ctx ) of
                                    ( Mono.LVar _, Just ( cm, rp ) ) ->
                                        case Dict.get rp cm of
                                            Just cell ->
                                                if cell.top || cell.var then
                                                    ( anno, { st | blocked = st.blocked + 1 } )

                                                else
                                                    case cell.sets of
                                                        Just ss ->
                                                            ( Mono.LSet ss, { st | wrote = st.wrote + 1 } )

                                                        Nothing ->
                                                            ( anno, st )

                                            Nothing ->
                                                ( anno, st )

                                    _ ->
                                        ( anno, st )

                            -- Opened by the annotation as it was, so a set just written here does not reopen.
                            ctxR =
                                case anno of
                                    Mono.LSet ms ->
                                        Maybe.map (\cm -> ( cm, "/r" )) (openCtx ms (List.length args))

                                    _ ->
                                        Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/r" )) ctx

                            ( result1, st2 ) =
                                rewrite (Hash.value result) ctxR st1

                            ( args1, st3 ) =
                                List.foldr
                                    (\a ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewrite (Hash.value a) Nothing accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st2 )
                                    args
                        in
                        ( Mono.mFunction anno1 args1 result1, st3 )

                    Mono.MList inner ->
                        let
                            ( inner1, st1 ) =
                                rewrite (Hash.value inner) (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/l" )) ctx) st
                        in
                        ( Mono.mList inner1, st1 )

                    Mono.MTuple elems ->
                        let
                            ( elems1, st1 ) =
                                Mono.tupleMapAccumR
                                    (\( i, e ) accSt ->
                                        rewrite (Hash.value e)
                                            (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/t" ++ String.fromInt i )) ctx)
                                            accSt
                                    )
                                    st
                                    (Mono.tupleIndexedMap Tuple.pair elems)
                        in
                        ( Mono.mTuple elems1, st1 )

                    Mono.MRecord fields ->
                        let
                            ( fields1, st1 ) =
                                Dict.foldl
                                    (\fn ft ( accD, accSt ) ->
                                        let
                                            ( ft1, accSt1 ) =
                                                rewrite (Hash.value ft)
                                                    (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/f:" ++ fn )) ctx)
                                                    accSt
                                        in
                                        ( Dict.insert fn ft1 accD, accSt1 )
                                    )
                                    ( Dict.empty, st )
                                    fields
                        in
                        ( Mono.mRecord fields1, st1 )

                    Mono.MCustom vlHome vlName args ->
                        let
                            ( args1, st1 ) =
                                List.foldr
                                    (\( i, a ) ( accL, accSt ) ->
                                        let
                                            ( a1, accSt1 ) =
                                                rewrite (Hash.value a)
                                                    (Maybe.map (\( cm, rp ) -> ( cm, rp ++ "/c" ++ String.fromInt i )) ctx)
                                                    accSt
                                        in
                                        ( a1 :: accL, accSt1 )
                                    )
                                    ( [], st )
                                    (List.indexedMap Tuple.pair args)
                        in
                        ( Mono.mCustom vlHome vlName args1, st1 )

                    _ ->
                        ( t, st )

            ( registry1, totals ) =
                Registry.foldlLive
                    (\idx _ monoType ( reg, tAcc ) ->
                        let
                            ( rewritten, stEnd ) =
                                rewrite monoType Nothing { wrote = 0, blocked = 0 }

                            tAcc1 =
                                { wrote = tAcc.wrote + stEnd.wrote
                                , blocked = tAcc.blocked + stEnd.blocked
                                }
                        in
                        if stEnd.wrote > 0 then
                            ( Registry.updateRegistryType idx rewritten reg, tAcc1 )

                        else
                            ( reg, tAcc1 )
                    )
                    ( s.registry, { wrote = 0, blocked = 0 } )
                    s.registry

            bumpN key n acc =
                List.foldl (\_ a -> Engine.bumpArgFlowCensus key a) acc (List.repeat n ())
        in
        { s | registry = registry1 }
            |> bumpN "varlam|wrote" totals.wrote
            |> bumpN "varlam|blocked" totals.blocked
            |> bumpN "varlam|mids" (Dict.size homes)


{-| Returns, by member id, every closure with an LSS member in the translated
nodes, except closures inside a closure's captures: its parameter count and
the cells of its body's type, keyed by position path relative to the closure's
own arrow, so that `/r` is the body's type.

Closures with the same member have their cells merged. Where they disagree on
the parameter count the count is `Nothing`, since a path would then name
different parts of their types.

-}
lambdaHomesOf : Array (Maybe Mono.MonoNode) -> Dict.Dict Int { arity : Maybe Int, cells : Dict.Dict String VarCell }
lambdaHomesOf nodes =
    Array.foldl
        (\entry acc ->
            case entry of
                Just (Mono.MonoDefine expr _) ->
                    lambdaHomesExpr expr acc

                Just (Mono.MonoTailFunc _ expr _) ->
                    lambdaHomesExpr expr acc

                Just (Mono.MonoPortIncoming expr _) ->
                    lambdaHomesExpr expr acc

                Just (Mono.MonoPortOutgoing expr _) ->
                    lambdaHomesExpr expr acc

                _ ->
                    acc
        )
        Dict.empty
        nodes


{-| Returns `acc` with every closure in `e` recorded by `recordLambdaHome`,
closures nested in other closures included, though not closures in a closure's
captures.
-}
lambdaHomesExpr : Mono.MonoExpr -> Dict.Dict Int { arity : Maybe Int, cells : Dict.Dict String VarCell } -> Dict.Dict Int { arity : Maybe Int, cells : Dict.Dict String VarCell }
lambdaHomesExpr e acc =
    case e of
        Mono.MonoClosure info body _ ->
            lambdaHomesExpr body (recordLambdaHome info body acc)

        Mono.MonoList _ items _ ->
            List.foldl lambdaHomesExpr acc items

        Mono.MonoCall _ f args _ _ ->
            List.foldl lambdaHomesExpr (lambdaHomesExpr f acc) args

        Mono.MonoTailCall _ entries _ ->
            List.foldl (\( _, x ) aa -> lambdaHomesExpr x aa) acc entries

        Mono.MonoIf branches final _ ->
            lambdaHomesExpr final
                (List.foldl (\( c, th ) aa -> lambdaHomesExpr th (lambdaHomesExpr c aa)) acc branches)

        Mono.MonoLet def body _ ->
            lambdaHomesExpr body
                (case def of
                    Mono.MonoDef _ bound ->
                        lambdaHomesExpr bound acc

                    Mono.MonoTailDef _ _ bound ->
                        lambdaHomesExpr bound acc
                )

        Mono.MonoDestruct _ inner _ ->
            lambdaHomesExpr inner acc

        Mono.MonoCase _ _ decider branches _ ->
            List.foldl (\( _, x ) aa -> lambdaHomesExpr x aa)
                (List.foldl lambdaHomesExpr acc (lambdaHomeDeciderExprs decider []))
                branches

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( _, x ) aa -> lambdaHomesExpr x aa) acc fields

        Mono.MonoRecordAccess inner _ _ ->
            lambdaHomesExpr inner acc

        Mono.MonoRecordUpdate inner updates _ ->
            List.foldl (\( _, x ) aa -> lambdaHomesExpr x aa) (lambdaHomesExpr inner acc) updates

        Mono.MonoTupleCreate _ items _ ->
            List.foldl lambdaHomesExpr acc (Mono.tupleToList items)

        _ ->
            acc


{-| Returns the expressions at the `Inline` leaves of a decision tree, consed
onto `acc`.
-}
lambdaHomeDeciderExprs : Mono.Decider Mono.MonoChoice -> List Mono.MonoExpr -> List Mono.MonoExpr
lambdaHomeDeciderExprs d acc =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            e :: acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            lambdaHomeDeciderExprs failure (lambdaHomeDeciderExprs success acc)

        Mono.FanOut _ tests fallback ->
            lambdaHomeDeciderExprs fallback
                (List.foldl (\( _, dd ) aa -> lambdaHomeDeciderExprs dd aa) acc (NE.toList tests))


{-| Returns `acc` with the closure described by `info` and `body` recorded under
its LSS member, as `lambdaHomesOf` describes. A closure without a member leaves
`acc` unchanged.
-}
recordLambdaHome : Mono.ClosureInfo -> Mono.MonoExpr -> Dict.Dict Int { arity : Maybe Int, cells : Dict.Dict String VarCell } -> Dict.Dict Int { arity : Maybe Int, cells : Dict.Dict String VarCell }
recordLambdaHome info body acc =
    case info.lssMember of
        Just mid ->
            let
                bodyType =
                    Mono.typeOf body

                thisArity =
                    List.length info.params

                cells =
                    varCellWalk "/r" bodyType Dict.empty
            in
            Dict.update mid
                (\v ->
                    Just
                        (case v of
                            Just cur ->
                                { arity =
                                    if cur.arity == Just thisArity then
                                        cur.arity

                                    else
                                        Nothing
                                , cells = varMapMerge cur.cells cells
                                }

                            Nothing ->
                                { arity = Just thisArity, cells = cells }
                        )
                )
                acc

        Nothing ->
            acc


{-| What the arrows at one position path hold, gathered over several types:
whether any carries ⊤, whether any carries an `LVar` or `LPartial` (`var`), and
the union of the members of every `LSet` there, `Nothing` when there is none.
-}
type alias VarCell =
    { top : Bool, var : Bool, sets : Maybe (List Int) }


{-| The cell of a position at which nothing has been seen.
-}
varCellEmpty : VarCell
varCellEmpty =
    { top = False, var = False, sets = Nothing }


{-| Returns the cell holding what both cells hold.
-}
varCellMerge : VarCell -> VarCell -> VarCell
varCellMerge ca cb =
    { top = ca.top || cb.top
    , var = ca.var || cb.var
    , sets =
        case ( ca.sets, cb.sets ) of
            ( Just xs, Just ys ) ->
                Just (Mono.unionSortedInts xs ys)

            ( Just xs, Nothing ) ->
                Just xs

            ( Nothing, sb ) ->
                sb
    }


{-| Returns the two cell maps combined, with the cells at a path both have
merged.
-}
varMapMerge : Dict.Dict String VarCell -> Dict.Dict String VarCell -> Dict.Dict String VarCell
varMapMerge a b =
    Dict.foldl
        (\k cell d -> Dict.update k (\v -> Just (varCellMerge (Maybe.withDefault varCellEmpty v) cell)) d)
        a
        b


{-| Returns `acc` with the annotation of every arrow in `t` added to the cell of
its position path, `t` itself being at `path`.
-}
varCellWalk : String -> Mono.MonoType -> Dict.Dict String VarCell -> Dict.Dict String VarCell
varCellWalk path t acc =
    case t of
        Mono.MFunction anno args result ->
            let
                acc1 =
                    Dict.update path
                        (\v ->
                            let
                                c =
                                    Maybe.withDefault varCellEmpty v
                            in
                            Just
                                (case anno of
                                    Mono.LTop _ ->
                                        { c | top = True }

                                    Mono.LVar _ ->
                                        { c | var = True }

                                    -- A lower bound counts as unresolved.
                                    Mono.LPartial _ ->
                                        { c | var = True }

                                    Mono.LSet ms ->
                                        { c | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] c.sets)) }
                                )
                        )
                        acc

                accR =
                    varCellWalk (path ++ "/r") (Hash.value result) acc1
            in
            List.foldl (\( i, a ) aa -> varCellWalk (path ++ "/a" ++ String.fromInt i) (Hash.value a) aa)
                accR
                (List.indexedMap Tuple.pair args)

        Mono.MList inner ->
            varCellWalk (path ++ "/l") (Hash.value inner) acc

        Mono.MTuple elems ->
            List.foldl (\( i, e ) aa -> varCellWalk (path ++ "/t" ++ String.fromInt i) (Hash.value e) aa)
                acc
                (List.indexedMap Tuple.pair (Mono.tupleToList elems))

        Mono.MRecord fields ->
            Dict.foldl (\fn ft aa -> varCellWalk (path ++ "/f:" ++ fn) (Hash.value ft) aa) acc fields

        Mono.MCustom _ _ args ->
            List.foldl (\( i, a ) aa -> varCellWalk (path ++ "/c" ++ String.fromInt i) (Hash.value a) aa)
                acc
                (List.indexedMap Tuple.pair args)

        _ ->
            acc


{-| Returns the state with set variables below sets of partially applicable
members filled with the members' next partial applications. Does nothing with
LSS off.

A member is _pap-able_ when it is a global (`g|X`), a constructor (`c|X`) or a
partial application (`p|X|k`). Applying it to `j` more arguments, short of X's
declared arity, can only give the partial application `p|X|k+j`, with `k` taken
as 0 for a global or constructor. So where an arrow's set holds only pap-able
members and its result arrow has an `LVar`, that result is given the set of
those successors, `j` being the number of arguments the arrow takes. It is all
or nothing: if any member is not pap-able, or `k + j` reaches
`LssInfer.declaredArityOf X`, the position is left alone, because the arrow past
the last parameter belongs to whatever the body returns.

The successor ids come from `Engine.papMemberIdFor`, so they are the ids every
other part of the engine gives those partial applications. Each row is walked
from the top of its result spine down, so a chain of any depth is filled in one
pass. With `lss.report` on, a second pass checks that nothing is left to do;
its registry and member table are discarded; its census counts, including the
verify count, are kept.

-}
settleVarSuccessors : S -> S
settleVarSuccessors s0 =
    if not s0.env.lss.enabled then
        s0

    else
        let
            ( s1, _ ) =
                varSuccPass s0
        in
        if s0.env.lss.report then
            let
                ( s2, changed2 ) =
                    varSuccPass s1
            in
            Engine.bumpArgFlowCensus
                (if changed2 then
                    "varsucc|verifyCHANGED"

                 else
                    "varsucc|verifyClean"
                )
                (Engine.bumpArgFlowCensus "varsucc|rounds" { s1 | lssStats = s2.lssStats })

        else
            Engine.bumpArgFlowCensus "varsucc|rounds" s1


{-| Returns the state after one successor pass over every registry row, as
`settleVarSuccessors` describes, and whether any row changed.
-}
varSuccPass : S -> ( S, Bool )
varSuccPass s =
    let
        midKeys =
            Kv.foldUnordered (\k mid acc -> Dict.insert mid k acc) Dict.empty s.lssMemberTable.byKey

        -- A key's global counts only when it has a node, as `Engine.nodeGlobals` lists them.
        withNode vsG d =
            case Engine.nodeOf vsG s.env of
                Just _ ->
                    Just ( vsG, d )

                Nothing ->
                    Nothing

        -- Minted successors join the key map at once, so the walk can go on below them.
        succSetFor j ms sIn =
            List.foldl
                (\m ( maybeAcc, ( sAcc, keysAcc ) ) ->
                    case maybeAcc of
                        Nothing ->
                            ( Nothing, ( sAcc, keysAcc ) )

                        Just acc ->
                            case Dict.get m keysAcc of
                                Nothing ->
                                    ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipNoSucc" sAcc, keysAcc ) )

                                Just mkey ->
                                    let
                                        papable =
                                            case mkey of
                                                Engine.KeyPap vsG k ->
                                                    withNode vsG k

                                                Engine.KeyGlobal vsG ->
                                                    withNode vsG 0

                                                Engine.KeyGround vsG _ ->
                                                    withNode vsG 0

                                                Engine.KeyCtor vsG ->
                                                    withNode vsG 0

                                                _ ->
                                                    Nothing
                                    in
                                    case papable of
                                        Nothing ->
                                            ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipNoSucc" sAcc, keysAcc ) )

                                        Just ( vsG, d ) ->
                                            if d + j < LssInfer.declaredArityOf vsG sAcc then
                                                let
                                                    succKey =
                                                        LssInfer.papMemberKey vsG (d + j)
                                                in
                                                case Engine.papMemberIdFor vsG (d + j) sAcc of
                                                    ( mid, sAcc1 ) ->
                                                        ( Just (Mono.unionSortedInts [ mid ] acc)
                                                        , ( sAcc1, Dict.insert mid succKey keysAcc )
                                                        )

                                            else
                                                ( Nothing, ( Engine.bumpArgFlowCensus "varsucc|skipBeyond" sAcc, keysAcc ) )
                )
                ( Just [], sIn )
                ms

        succType t sIn =
            case t of
                Mono.MFunction anno args result ->
                    let
                        ( resultW, sW, chW ) =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet ms, Mono.MFunction (Mono.LVar _) rArgs rRes ) ->
                                    case succSetFor (List.length args) ms sIn of
                                        ( Just succ, ( s1, k1 ) ) ->
                                            ( Mono.mFunction (Mono.LSet succ) (List.map Hash.value rArgs) (Hash.value rRes)
                                            , ( Engine.bumpArgFlowCensus
                                                    (if List.length ms == 1 then
                                                        "varsucc|wrote1"

                                                     else
                                                        "varsucc|wroteN"
                                                    )
                                                    s1
                                              , k1
                                              )
                                            , True
                                            )

                                        ( Nothing, sSkip ) ->
                                            ( Hash.value result, sSkip, False )

                                _ ->
                                    ( Hash.value result, sIn, False )

                        ( result1, sR, chR ) =
                            succType resultW sW

                        ( args1, sA, chA ) =
                            List.foldr
                                (\a ( accL, accS, accCh ) ->
                                    let
                                        ( a1, accS1, ch1 ) =
                                            succType (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1, accCh || ch1 )
                                )
                                ( [], sR, False )
                                args
                    in
                    -- An unchanged subtree is returned as it was rather than rebuilt.
                    if chW || chR || chA then
                        ( Mono.mFunction anno args1 result1, sA, True )

                    else
                        ( t, sA, False )

                Mono.MList inner ->
                    let
                        ( inner1, s1, ch ) =
                            succType (Hash.value inner) sIn
                    in
                    if ch then
                        ( Mono.mList inner1, s1, True )

                    else
                        ( t, s1, False )

                Mono.MTuple elems ->
                    let
                        ( elems1, ( s1, ch ) ) =
                            Mono.tupleMapAccumR
                                (\e ( accS, accCh ) ->
                                    let
                                        ( e1, accS1, ch1 ) =
                                            succType (Hash.value e) accS
                                    in
                                    ( e1, ( accS1, accCh || ch1 ) )
                                )
                                ( sIn, False )
                                elems
                    in
                    if ch then
                        ( Mono.mTuple elems1, s1, True )

                    else
                        ( t, s1, False )

                Mono.MRecord fields ->
                    let
                        ( fields1, s1, ch ) =
                            Dict.foldl
                                (\fname ft ( accD, accS, accCh ) ->
                                    let
                                        ( ft1, accS1, ch1 ) =
                                            succType (Hash.value ft) accS
                                    in
                                    if ch1 then
                                        ( Dict.insert fname (Mono.hashChild ft1) accD, accS1, True )

                                    else
                                        ( accD, accS1, accCh )
                                )
                                ( fields, sIn, False )
                                fields
                    in
                    if ch then
                        ( Mono.mRecord (Dict.map (\_ ft -> Hash.value ft) fields1), s1, True )

                    else
                        ( t, s1, False )

                Mono.MCustom vsHome vsName args ->
                    let
                        ( args1, s1, ch ) =
                            List.foldr
                                (\a ( accL, accS, accCh ) ->
                                    let
                                        ( a1, accS1, ch1 ) =
                                            succType (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1, accCh || ch1 )
                                )
                                ( [], sIn, False )
                                args
                    in
                    if ch then
                        ( Mono.mCustom vsHome vsName args1, s1, True )

                    else
                        ( t, s1, False )

                _ ->
                    ( t, sIn, False )

        ( ( sEnd, _ ), changed ) =
            Registry.foldlLive
                (\idx _ monoType ( stAcc, chAcc ) ->
                    let
                        ( rewritten, ( sAcc1, kAcc1 ), ch ) =
                            succType monoType stAcc
                    in
                    if ch then
                        ( ( { sAcc1 | registry = Registry.updateRegistryType idx rewritten sAcc1.registry }
                          , kAcc1
                          )
                        , True
                        )

                    else
                        ( ( sAcc1, kAcc1 ), chAcc )
                )
                ( ( s, midKeys ), False )
                s.registry
    in
    ( sEnd, changed )


{-| Returns the LSS census as text, from the final state and the pruned graph.

Among other things the lines count the members, the lambda sets read back by
size, the arrows in the pruned registry's types by the form of their annotation
(`coverage:`), and every set read-back by its outcome (`ledger:`, and
`ledger-settled:` for the same read-backs replayed when each item had
finished). Several lines check their own totals and print `RECONCILES=yes` or
`NO`. The lines from `stampwalk:` to the `pos|` rows appear only with
`lss.arrowCensus`, and the `Q-infer:` and `Q-shadow:` lines only with
`lss.qCensus`.

-}
renderLssReport : S -> Mono.MonoGraph -> String
renderLssReport sFinal (Mono.MonoGraph g) =
    let
        stats =
            sFinal.lssStats

        lambdaCount =
            sFinal.env.lambdaTotal

        internedCount =
            Kv.size sFinal.lssMemberTable.byKey

        -- Counts, so the order of the fold over ids does not matter.
        ( sigCount, trivialCount ) =
            Array.foldl
                (\maybeSig ( n, t ) ->
                    case maybeSig of
                        Just sig ->
                            if sig.trivial then
                                ( n + 1, t + 1 )

                            else
                                ( n + 1, t )

                        Nothing ->
                            ( n, t )
                )
                ( 0, 0 )
                sFinal.lssSignatures

        histLine =
            if Dict.isEmpty stats.sizeHist then
                "(none)"

            else
                String.join " "
                    (Dict.foldr (\size count acc -> (String.fromInt size ++ "->" ++ String.fromInt count) :: acc) [] stats.sizeHist)

        specCounts =
            Array.foldl
                (\maybeEntry acc ->
                    case maybeEntry of
                        Just ( global, _ ) ->
                            let
                                k =
                                    Mono.toComparableGlobal global
                            in
                            Dict.insert k (1 + Maybe.withDefault 0 (Dict.get k acc)) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        topSpecs =
            Dict.toList specCounts
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 5
                |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                |> String.join " "

        widenedHistLine =
            if Dict.isEmpty stats.widenedSizeHist then
                "(none)"

            else
                String.join " "
                    (Dict.foldr (\size count acc -> (String.fromInt size ++ "->" ++ String.fromInt count) :: acc) [] stats.widenedSizeHist)

        kernelMissLine =
            if Dict.isEmpty stats.kernelMissHist then
                "(none)"

            else
                Dict.toList stats.kernelMissHist
                    |> List.sortBy (\( _, n ) -> negate n)
                    |> List.take 12
                    |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                    |> String.join " "

        -- Every set read-back falls in one of five buckets, which must sum to `setsZonked`.
        censusAt key =
            Maybe.withDefault 0 (Dict.get key stats.sigStats.argFlowCensus)

        ledgerK1 =
            Maybe.withDefault 0 (Dict.get 1 stats.sizeHist)

        ledgerKN =
            Dict.foldl
                (\size count acc ->
                    if size >= 2 then
                        acc + count

                    else
                        acc
                )
                0
                stats.sizeHist

        ledgerTop =
            censusAt "zc|all|poison" + censusAt "zc|all|edgeTop"

        -- The read-backs that gave an `LVar`.
        ledgerUnknown =
            censusAt "zc|all|flex" + censusAt "zc|all|edgeEmpty"

        ledgerSum =
            ledgerK1 + ledgerKN + stats.widenedBySize + ledgerTop + ledgerUnknown

        multiSetArrowHist =
            let
                h =
                    Dict.foldl (\_ ms acc -> Dict.insert (List.length ms) (1 + Maybe.withDefault 0 (Dict.get (List.length ms) acc)) acc) Dict.empty stats.sigStats.multiSetsByArrow
            in
            if Dict.isEmpty h then
                "(none)"

            else
                String.join " " (Dict.foldr (\k v acc -> (String.fromInt k ++ "->" ++ String.fromInt v) :: acc) [] h)

        -- The same read-backs replayed when each item had finished (`Store.rezonkSettled`).
        settled =
            stats.sigStats.settled

        settledK1 =
            Maybe.withDefault 0 (Dict.get 1 settled.hist)

        settledKN =
            Dict.foldl
                (\size count acc ->
                    if size >= 2 then
                        acc + count

                    else
                        acc
                )
                0
                settled.hist

        settledSum =
            settledK1 + settledKN + settled.widenedBySize + settled.causeTop + settled.causeVar

        q =
            stats.sigStats.qShadow

        qi =
            stats.sigStats.qInfer

        qiDiverge =
            qi.divergeSuper + qi.divergeSub + qi.divergeTop + qi.divergeOther

        qInferLine =
            "Q-infer: constraints="
                ++ String.fromInt (qi.members + qi.tops + qi.edges)
                ++ " (members="
                ++ String.fromInt qi.members
                ++ " tops="
                ++ String.fromInt qi.tops
                ++ " edges="
                ++ String.fromInt qi.edges
                ++ ") units="
                ++ String.fromInt qi.items
                ++ " classes="
                ++ String.fromInt qi.classes
                ++ " agree="
                ++ String.fromInt qi.agree
                ++ " diverge="
                ++ String.fromInt qiDiverge
                ++ "(super="
                ++ String.fromInt qi.divergeSuper
                ++ " sub="
                ++ String.fromInt qi.divergeSub
                ++ "[merged="
                ++ String.fromInt qi.subMerged
                ++ " unseen="
                ++ String.fromInt qi.subUnseen
                ++ "] top="
                ++ String.fromInt qi.divergeTop
                ++ " other="
                ++ String.fromInt qi.divergeOther
                ++ ") | partition reaching="
                ++ String.fromInt qi.reaching
                ++ " internal="
                ++ String.fromInt qi.internal
                ++ "(agree="
                ++ String.fromInt qi.internAgree
                ++ " diverge="
                ++ String.fromInt qi.internDiverge
                ++ ") REPRODUCES="
                ++ (if qiDiverge == 0 then
                        "yes"

                    else
                        "NO"
                   )

        qDiverge =
            q.divergeSuper + q.divergeSub + q.divergeTop + q.divergeOther

        qDefined =
            q.classes - q.unresolved

        qLine =
            "Q-shadow: constraints="
                ++ String.fromInt (q.members + q.tops + q.edges)
                ++ " (members="
                ++ String.fromInt q.members
                ++ " tops="
                ++ String.fromInt q.tops
                ++ " edges="
                ++ String.fromInt q.edges
                ++ ") items="
                ++ String.fromInt q.items
                ++ " classes="
                ++ String.fromInt q.classes
                ++ " defined="
                ++ String.fromInt qDefined
                ++ " agree="
                ++ String.fromInt q.agree
                ++ " diverge="
                ++ String.fromInt qDiverge
                ++ "(super="
                ++ String.fromInt q.divergeSuper
                ++ " sub="
                ++ String.fromInt q.divergeSub
                ++ "[merged="
                ++ String.fromInt q.subMerged
                ++ " unseen="
                ++ String.fromInt q.subUnseen
                ++ "]"
                ++ " top="
                ++ String.fromInt q.divergeTop
                ++ " other="
                ++ String.fromInt q.divergeOther
                ++ ") unresolved="
                ++ String.fromInt q.unresolved
                ++ " edgeOnly="
                ++ String.fromInt q.edgeClasses
                ++ " scratchDropped="
                ++ String.fromInt q.scratchDropped
                ++ " | partition sigRoots="
                ++ String.fromInt q.sigRoots
                ++ " reaching="
                ++ String.fromInt q.reaching
                ++ " internal="
                ++ String.fromInt q.internal
                ++ "(agree="
                ++ String.fromInt q.internAgree
                ++ " diverge="
                ++ String.fromInt q.internDiverge
                ++ ")"
                ++ " REPRODUCES="
                ++ (if qDiverge == 0 then
                        "yes"

                    else
                        "NO"
                   )

        qSampleLines =
            String.join "\n" q.divergeSamples

        settledLine =
            "ledger-settled: k1="
                ++ String.fromInt settledK1
                ++ " kN="
                ++ String.fromInt settledKN
                ++ " overcap="
                ++ String.fromInt settled.widenedBySize
                ++ " top="
                ++ String.fromInt settled.causeTop
                ++ " var="
                ++ String.fromInt settled.causeVar
                ++ " total="
                ++ String.fromInt settled.zonked
                ++ " items="
                ++ String.fromInt settled.items
                ++ " RECONCILES="
                ++ (if settledSum == settled.zonked then
                        "yes"

                    else
                        "NO(" ++ String.fromInt settledSum ++ ")"
                   )
                ++ " MATCHES="
                ++ (if settled.zonked == stats.setsZonked then
                        "yes"

                    else
                        -- Read-backs made in a scratch store cannot be replayed; `scratchCalls` counts them.
                        "NO(inflight="
                            ++ String.fromInt stats.setsZonked
                            ++ " short="
                            ++ String.fromInt (stats.setsZonked - settled.zonked)
                            ++ " scratchCalls="
                            ++ String.fromInt settled.scratchDropped
                            ++ ")"
                   )
                ++ " dVar="
                ++ String.fromInt (settled.causeVar - ledgerUnknown)
                ++ " dK1="
                ++ String.fromInt (settledK1 - ledgerK1)
                ++ " dKN="
                ++ String.fromInt (settledKN - ledgerKN)

        -- Settled `LVar` arrows, by whether the same arrow read back a set anywhere in the run.
        settledKnownElsewhere =
            Dict.foldl
                (\akey n ( known, unknown ) ->
                    if Dict.member akey settled.setArrows then
                        ( known + n, unknown )

                    else
                        ( known, unknown + n )
                )
                ( 0, 0 )
                settled.varArrows

        settledArrowLine =
            let
                ( known, unknown ) =
                    settledKnownElsewhere

                knownArrows =
                    Dict.foldl
                        (\akey _ n ->
                            if Dict.member akey settled.setArrows then
                                n + 1

                            else
                                n
                        )
                        0
                        settled.varArrows
            in
            "settled-var-arrows: varArrows="
                ++ String.fromInt (Dict.size settled.varArrows)
                ++ " setArrows="
                ++ String.fromInt (Dict.size settled.setArrows)
                ++ " attributed="
                ++ String.fromInt (known + unknown)
                ++ " ofVar="
                ++ String.fromInt settled.causeVar
                ++ " knownElsewhere="
                ++ String.fromInt known
                ++ "/"
                ++ String.fromInt knownArrows
                ++ "arr unknownEverywhere="
                ++ String.fromInt unknown
                ++ "/"
                ++ String.fromInt (Dict.size settled.varArrows - knownArrows)
                ++ "arr"

        -- One count per arrow of each type in the pruned registry, however often it was read.
        coverage =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( _, monoType ) ->
                            Mono.annoCoverage monoType acc

                        Nothing ->
                            acc
                )
                Mono.emptyAnnoCoverage
                g.registry.reverseMapping

        coverageLine =
            let
                concrete =
                    coverage.k1 + coverage.kN

                -- An `LPartial` is counted as a position but not as covered.
                positions =
                    concrete + coverage.var + coverage.top + coverage.part + coverage.row
            in
            "coverage: positions="
                ++ String.fromInt positions
                ++ " k1="
                ++ String.fromInt coverage.k1
                ++ " kN="
                ++ String.fromInt coverage.kN
                ++ " var="
                ++ String.fromInt coverage.var
                ++ " top="
                ++ String.fromInt coverage.top
                ++ " part="
                ++ String.fromInt coverage.part
                ++ " row="
                ++ String.fromInt coverage.row
                ++ " coveredBp="
                ++ String.fromInt
                    (if positions == 0 then
                        0

                     else
                        (10000 * concrete) // positions
                    )

        -- One `pos|` row per arrow: global, path, annotation form, registry index.
        memberKeyOf =
            Kv.foldUnordered (\k mid acc -> Dict.insert mid (Engine.memberKeyToString k) acc) Dict.empty sFinal.lssMemberTable.byKey

        posWalk path monoType acc =
            case monoType of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case anno of
                                Mono.LSet [ m ] ->
                                    ( path
                                      -- `|` in a member key becomes `;`, keeping five fields per row.
                                    , "k1:"
                                        ++ (case Dict.get m memberKeyOf of
                                                Just mk ->
                                                    String.replace "|" ";" mk

                                                Nothing ->
                                                    "m" ++ String.fromInt m
                                           )
                                    )
                                        :: acc

                                Mono.LSet _ ->
                                    ( path, "kN" ) :: acc

                                Mono.LPartial ms ->
                                    ( path, "part@" ++ String.fromInt (List.length ms) ) :: acc

                                Mono.LVar vn ->
                                    ( path, "var@" ++ String.fromInt vn ) :: acc

                                Mono.LTop tpK ->
                                    ( path, "top@" ++ Mono.topKindLabel tpK ) :: acc

                        accR =
                            posWalk (path ++ "/r") (Hash.value result) acc1
                    in
                    List.foldl
                        (\( i, a ) accA ->
                            posWalk (path ++ "/a" ++ String.fromInt i) (Hash.value a) accA
                        )
                        accR
                        (List.indexedMap Tuple.pair args)

                Mono.MList inner ->
                    posWalk (path ++ "/l") (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl
                        (\( i, e ) accE ->
                            posWalk (path ++ "/t" ++ String.fromInt i) (Hash.value e) accE
                        )
                        acc
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl (\fname t a -> posWalk (path ++ "/f:" ++ fname) (Hash.value t) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl
                        (\( i, a ) accA ->
                            posWalk (path ++ "/c" ++ String.fromInt i) (Hash.value a) accA
                        )
                        acc
                        (List.indexedMap Tuple.pair args)

                _ ->
                    acc

        posRows =
            Tuple.second
                (Array.foldl
                    (\entry ( idx, acc ) ->
                        case entry of
                            Just ( key, monoType ) ->
                                let
                                    gname =
                                        case key of
                                            Mono.Global _ n ->
                                                n

                                            _ ->
                                                "?"

                                    -- An `LVar` number is only meaningful within the type it was read from.
                                    qualify kind =
                                        if String.startsWith "var@" kind then
                                            "var@" ++ String.fromInt idx ++ "." ++ String.dropLeft 4 kind

                                        else
                                            kind
                                in
                                ( idx + 1
                                , List.map (\( pth, kind ) -> "pos|" ++ gname ++ "|" ++ pth ++ "|" ++ qualify kind ++ "|" ++ String.fromInt idx)
                                    (posWalk "" monoType [])
                                    ++ acc
                                )

                            Nothing ->
                                ( idx + 1, acc )
                    )
                    ( 0, [] )
                    g.registry.reverseMapping
                )

        posLine =
            String.join "\n" (List.sort posRows)

        varfixComparableGlobals =
            List.foldl
                (\vfG acc -> Dict.insert (TOpt.toComparableGlobal vfG) vfG acc)
                Dict.empty
                (Engine.nodeGlobals sFinal.env)

        -- The global and arguments supplied, for a `p|`, `g|` or `c|` member.
        varfixPapable mid =
            case Dict.get mid memberKeyOf of
                Nothing ->
                    Nothing

                Just mkey ->
                    case String.split "|" mkey of
                        "p" :: gstr :: dstr :: _ ->
                            Maybe.map2 Tuple.pair
                                (Dict.get gstr varfixComparableGlobals)
                                (String.toInt dstr)

                        "g" :: gstr :: _ ->
                            Maybe.map (\vfG -> ( vfG, 0 )) (Dict.get gstr varfixComparableGlobals)

                        "c" :: gstr :: _ ->
                            Maybe.map (\vfG -> ( vfG, 0 )) (Dict.get gstr varfixComparableGlobals)

                        _ ->
                            Nothing

        -- Set arrows whose result is an `LVar`: 0 successor writable, 1 past arity, 2 no successor.
        varfixWalk rowG t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        accCand =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet ms, Mono.MFunction (Mono.LVar _) _ _ ) ->
                                    let
                                        j =
                                            List.length args

                                        verdict m =
                                            case varfixPapable m of
                                                Nothing ->
                                                    2

                                                Just ( vfG, d ) ->
                                                    if d + j < LssInfer.declaredArityOf vfG sFinal then
                                                        0

                                                    else
                                                        1

                                        worst =
                                            List.foldl (\m w -> max w (verdict m)) 0 ms
                                    in
                                    if worst == 0 then
                                        if List.length ms == 1 then
                                            { acc
                                                | would1 = acc.would1 + 1
                                                , byG = Dict.update rowG (\c -> Just (1 + Maybe.withDefault 0 c)) acc.byG
                                            }

                                        else
                                            { acc
                                                | wouldN = acc.wouldN + 1
                                                , byG = Dict.update rowG (\c -> Just (1 + Maybe.withDefault 0 c)) acc.byG
                                            }

                                    else if worst == 1 then
                                        { acc | beyond = acc.beyond + 1 }

                                    else
                                        { acc | noSucc = acc.noSucc + 1 }

                                _ ->
                                    acc
                    in
                    varfixWalk rowG (Hash.value result) (List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) accCand args)

                Mono.MList inner ->
                    varfixWalk rowG (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft a -> varfixWalk rowG (Hash.value ft) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\child a -> varfixWalk rowG (Hash.value child) a) acc args

                _ ->
                    acc

        -- The `LVar` slots an ungated union over constructor rows would turn into sets.
        varfixIsCtor rowKey =
            case rowKey of
                Mono.Global _ _ ->
                    case Engine.nodeOfMono rowKey sFinal.env of
                        Just (TOpt.Ctor _ _ _) ->
                            True

                        Just (TOpt.Box _) ->
                            True

                        _ ->
                            False

                _ ->
                    False

        varfixGname rowKey =
            case rowKey of
                Mono.Global _ vfName ->
                    vfName

                _ ->
                    "?"

        varfixCtorUnions =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( rowKey, mt ) ->
                            if varfixIsCtor rowKey then
                                Dict.update (varfixGname rowKey)
                                    (\v ->
                                        Just
                                            (case v of
                                                Just u ->
                                                    Mono.enrichAnnotations u mt

                                                Nothing ->
                                                    mt
                                            )
                                    )
                                    acc

                            else
                                acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        varfixCountFlips ta tb =
            case ( ta, tb ) of
                ( Mono.MFunction annoA argsA resA, Mono.MFunction annoB argsB resB ) ->
                    (case ( annoA, annoB ) of
                        ( Mono.LVar _, Mono.LSet _ ) ->
                            1

                        _ ->
                            0
                    )
                        + varfixCountFlips (Hash.value resA) (Hash.value resB)
                        + List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) argsA argsB)

                ( Mono.MList xa, Mono.MList xb ) ->
                    varfixCountFlips (Hash.value xa) (Hash.value xb)

                ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
                    List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) (Mono.tupleToList xsa) (Mono.tupleToList xsb))

                ( Mono.MRecord fa, Mono.MRecord fb ) ->
                    Dict.foldl
                        (\fk fta n ->
                            n
                                + (case Dict.get fk fb of
                                    Just ftb ->
                                        varfixCountFlips (Hash.value fta) (Hash.value ftb)

                                    Nothing ->
                                        0
                                  )
                        )
                        0
                        fa

                ( Mono.MCustom _ _ xsa, Mono.MCustom _ _ xsb ) ->
                    List.sum (List.map2 (\x y -> varfixCountFlips (Hash.value x) (Hash.value y)) xsa xsb)

                _ ->
                    0

        varfixLine =
            let
                mA =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    varfixWalk (varfixGname rowKey) mt acc

                                Nothing ->
                                    acc
                        )
                        { would1 = 0, wouldN = 0, beyond = 0, noSucc = 0, byG = Dict.empty }
                        g.registry.reverseMapping

                flips =
                    Array.foldl
                        (\entry n ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    if varfixIsCtor rowKey && Mono.hasTopAnno mt then
                                        case Dict.get (varfixGname rowKey) varfixCtorUnions of
                                            Just u ->
                                                n + varfixCountFlips mt (Mono.enrichAnnotations mt u)

                                            Nothing ->
                                                n

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        g.registry.reverseMapping

                topG =
                    Dict.toList mA.byG
                        |> List.sortBy (\( _, n ) -> negate n)
                        |> List.take 10
                        |> List.map (\( gn, n ) -> gn ++ "=" ++ String.fromInt n)
                        |> String.join " "
            in
            "varfix: mA|would1="
                ++ String.fromInt mA.would1
                ++ " mA|wouldN="
                ++ String.fromInt mA.wouldN
                ++ " mA|beyond="
                ++ String.fromInt mA.beyond
                ++ " mA|noSucc="
                ++ String.fromInt mA.noSucc
                ++ " hazard|fixBvarflip="
                ++ String.fromInt flips
                ++ "\nvarfixg: "
                ++ topG

        -- For each `LVar` under a set arrow: could the set's members' rows or closures fill it?
        vf3RowsByG =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( Mono.Global vHome vName, mt ) ->
                            Dict.update (TOpt.toComparableGlobal (TOpt.Global vHome vName))
                                (\v -> Just (mt :: Maybe.withDefault [] v))
                                acc

                        _ ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        vf3EmptyCell =
            { top = False, var = False, varShared = False, sets = Nothing }

        -- `LVar` ids met under an argument; one also met result-side is a parameter passed through.
        vf3ArgIds underArg t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case ( underArg, anno ) of
                                ( True, Mono.LVar n ) ->
                                    Dict.insert n () acc

                                _ ->
                                    acc
                    in
                    List.foldl (\a aa -> vf3ArgIds True (Hash.value a) aa) (vf3ArgIds underArg (Hash.value result) acc1) args

                Mono.MList inner ->
                    vf3ArgIds underArg (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\e aa -> vf3ArgIds underArg (Hash.value e) aa) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft aa -> vf3ArgIds underArg (Hash.value ft) aa) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a aa -> vf3ArgIds underArg (Hash.value a) aa) acc args

                _ ->
                    acc

        vf3CellWalk argIds path t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            Dict.update path
                                (\v ->
                                    let
                                        c =
                                            Maybe.withDefault vf3EmptyCell v
                                    in
                                    Just
                                        (case anno of
                                            Mono.LTop _ ->
                                                { c | top = True }

                                            Mono.LVar n ->
                                                { c | var = True, varShared = c.varShared || Dict.member n argIds }

                                            Mono.LPartial _ ->
                                                { c | var = True }

                                            Mono.LSet ms ->
                                                { c | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] c.sets)) }
                                        )
                                )
                                acc

                        accR =
                            vf3CellWalk argIds (path ++ "/r") (Hash.value result) acc1
                    in
                    List.foldl (\( i, a ) aa -> vf3CellWalk argIds (path ++ "/a" ++ String.fromInt i) (Hash.value a) aa)
                        accR
                        (List.indexedMap Tuple.pair args)

                Mono.MList inner ->
                    vf3CellWalk argIds (path ++ "/l") (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\( i, e ) aa -> vf3CellWalk argIds (path ++ "/t" ++ String.fromInt i) (Hash.value e) aa)
                        acc
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl (\fn ft aa -> vf3CellWalk argIds (path ++ "/f:" ++ fn) (Hash.value ft) aa) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\( i, a ) aa -> vf3CellWalk argIds (path ++ "/c" ++ String.fromInt i) (Hash.value a) aa)
                        acc
                        (List.indexedMap Tuple.pair args)

                _ ->
                    acc

        vf3MergeCell ca cb =
            { top = ca.top || cb.top
            , var = ca.var || cb.var
            , varShared = ca.varShared || cb.varShared
            , sets =
                case ( ca.sets, cb.sets ) of
                    ( Just xs, Just ys ) ->
                        Just (Mono.unionSortedInts xs ys)

                    ( Just xs, Nothing ) ->
                        Just xs

                    ( Nothing, s ) ->
                        s
            }

        vf3MergeMaps a b =
            Dict.foldl
                (\k cell d -> Dict.update k (\v -> Just (vf3MergeCell (Maybe.withDefault vf3EmptyCell v) cell)) d)
                a
                b

        -- The path in a row of `X` where a `p|X|k` value's own type starts, after `k` arguments.
        vf3AlignPrefix t k prefix =
            if k <= 0 then
                Just ( prefix, False )

            else
                case t of
                    Mono.MFunction _ args result ->
                        let
                            j =
                                List.length args
                        in
                        if k >= j then
                            vf3AlignPrefix (Hash.value result) (k - j) (prefix ++ "/r")

                        else
                            Just ( prefix, True )

                    _ ->
                        Nothing

        -- The cells of `gstr`'s rows as seen by a value with `k` arguments supplied, cached.
        vf3OffsetFor gstr k cache0 =
            let
                ck =
                    gstr ++ "#" ++ String.fromInt k
            in
            case Dict.get ck cache0 of
                Just cached ->
                    ( cached, cache0 )

                Nothing ->
                    let
                        built =
                            case Dict.get gstr vf3RowsByG of
                                Nothing ->
                                    Err "headNoRows"

                                Just rows ->
                                    List.foldl
                                        (\row acc ->
                                            case acc of
                                                Err e ->
                                                    Err e

                                                Ok ( cm, partial ) ->
                                                    case vf3AlignPrefix row k "" of
                                                        Nothing ->
                                                            Err "alignFail"

                                                        Just ( prefix, isPartial ) ->
                                                            let
                                                                plen =
                                                                    String.length prefix

                                                                rekeyed =
                                                                    Dict.foldl
                                                                        (\key cell d ->
                                                                            if String.startsWith prefix key then
                                                                                Dict.insert (String.dropLeft plen key) cell d

                                                                            else
                                                                                d
                                                                        )
                                                                        Dict.empty
                                                                        (vf3CellWalk (vf3ArgIds False row Dict.empty) "" row Dict.empty)
                                                            in
                                                            Ok ( vf3MergeMaps cm rekeyed, partial || isPartial )
                                        )
                                        (Ok ( Dict.empty, False ))
                                        rows
                    in
                    ( built, Dict.insert ck built cache0 )

        -- Closure body cells by member, as `lambdaHomesOf` builds them, with pass-through marked.
        vf3RecordLambda info body t acc =
            case info.lssMember of
                Just mid ->
                    let
                        bodyType =
                            Mono.typeOf body

                        argIds =
                            vf3ArgIds False t (vf3ArgIds False bodyType Dict.empty)

                        cells =
                            vf3CellWalk argIds "/r" bodyType Dict.empty
                    in
                    Dict.update mid
                        (\v ->
                            Just
                                (case v of
                                    Just cur ->
                                        vf3MergeMaps cur cells

                                    Nothing ->
                                        cells
                                )
                        )
                        acc

                Nothing ->
                    acc

        vf3DeciderExprs d acc =
            case d of
                Mono.Leaf (Mono.Inline e) ->
                    e :: acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ success failure ->
                    vf3DeciderExprs failure (vf3DeciderExprs success acc)

                Mono.FanOut _ tests fallback ->
                    vf3DeciderExprs fallback
                        (List.foldl (\( _, dd ) aa -> vf3DeciderExprs dd aa) acc (NE.toList tests))

        vf3ExprClosures e acc =
            case e of
                Mono.MonoClosure info body t ->
                    vf3ExprClosures body (vf3RecordLambda info body t acc)

                Mono.MonoList _ items _ ->
                    List.foldl vf3ExprClosures acc items

                Mono.MonoCall _ f args _ _ ->
                    List.foldl vf3ExprClosures (vf3ExprClosures f acc) args

                Mono.MonoTailCall _ entries _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) acc entries

                Mono.MonoIf branches final _ ->
                    vf3ExprClosures final
                        (List.foldl (\( c, th ) aa -> vf3ExprClosures th (vf3ExprClosures c aa)) acc branches)

                Mono.MonoLet def body _ ->
                    vf3ExprClosures body
                        (case def of
                            Mono.MonoDef _ bound ->
                                vf3ExprClosures bound acc

                            Mono.MonoTailDef _ _ bound ->
                                vf3ExprClosures bound acc
                        )

                Mono.MonoDestruct _ inner _ ->
                    vf3ExprClosures inner acc

                Mono.MonoCase _ _ decider branches _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa)
                        (List.foldl vf3ExprClosures acc (vf3DeciderExprs decider []))
                        branches

                Mono.MonoRecordCreate fields _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) acc fields

                Mono.MonoRecordAccess inner _ _ ->
                    vf3ExprClosures inner acc

                Mono.MonoRecordUpdate inner updates _ ->
                    List.foldl (\( _, x ) aa -> vf3ExprClosures x aa) (vf3ExprClosures inner acc) updates

                Mono.MonoTupleCreate _ items _ ->
                    List.foldl vf3ExprClosures acc (Mono.tupleToList items)

                _ ->
                    acc

        vf3LambdaHomes =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just (Mono.MonoDefine expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoTailFunc _ expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoPortIncoming expr _) ->
                            vf3ExprClosures expr acc

                        Just (Mono.MonoPortOutgoing expr _) ->
                            vf3ExprClosures expr acc

                        _ ->
                            acc
                )
                Dict.empty
                g.nodes

        -- Which kind of member supplied the cells: "" global or constructor, "p"/"pp", "l", or "mix".
        vf3TagJoin mtag t =
            case mtag of
                Nothing ->
                    Just t

                Just cur ->
                    if cur == t then
                        mtag

                    else
                        Just "mix"

        vf3AddRows gstr k cm mtag c0 =
            case vf3OffsetFor gstr k c0 of
                ( Err e, c1 ) ->
                    ( Err e, c1 )

                ( Ok ( rowCells, isPartial ), c1 ) ->
                    ( Ok
                        ( vf3MergeMaps cm rowCells
                        , vf3TagJoin mtag
                            (if k == 0 then
                                ""

                             else if isPartial then
                                "pp"

                             else
                                "p"
                            )
                        )
                    , c1
                    )

        vf3HeadCtx ms cache0 =
            let
                ( res, cacheEnd ) =
                    List.foldl
                        (\m ( acc, c ) ->
                            case acc of
                                Err e ->
                                    ( Err e, c )

                                Ok ( cm, mtag ) ->
                                    case Dict.get m memberKeyOf of
                                        Nothing ->
                                            ( Err "otherHead", c )

                                        Just mkey ->
                                            case String.split "|" mkey of
                                                "g" :: gstr :: _ ->
                                                    vf3AddRows gstr 0 cm mtag c

                                                "c" :: gstr :: _ ->
                                                    vf3AddRows gstr 0 cm mtag c

                                                "p" :: gstr :: dstr :: _ ->
                                                    case String.toInt dstr of
                                                        Just d ->
                                                            vf3AddRows gstr d cm mtag c

                                                        Nothing ->
                                                            ( Err "otherHead", c )

                                                "l" :: _ ->
                                                    case Dict.get m vf3LambdaHomes of
                                                        Just lcells ->
                                                            ( Ok ( vf3MergeMaps cm lcells, vf3TagJoin mtag "l" ), c )

                                                        Nothing ->
                                                            ( Err "lNoRecord", c )

                                                _ ->
                                                    ( Err "otherHead", c )
                        )
                        ( Ok ( Dict.empty, Nothing ), cache0 )
                        ms
            in
            ( Result.map (\( cm, mtag ) -> ( cm, Maybe.withDefault "" mtag )) res, cacheEnd )

        vf3Bump cls tally =
            { tally | cls = Dict.update cls (\v -> Just (1 + Maybe.withDefault 0 v)) tally.cls }

        vf3Scan rowG t ctx ( tally, cache ) =
            case t of
                Mono.MFunction anno args result ->
                    let
                        tally1 =
                            case anno of
                                Mono.LVar _ ->
                                    case ctx of
                                        Nothing ->
                                            vf3Bump "noHead" tally

                                        Just ( Err cls, _ ) ->
                                            vf3Bump cls tally

                                        Just ( Ok ( cm, tag ), rp ) ->
                                            case Dict.get rp cm of
                                                Nothing ->
                                                    vf3Bump (tag ++ "shapeMiss") tally

                                                Just cell ->
                                                    if cell.top then
                                                        vf3Bump (tag ++ "contamTop") tally

                                                    else if cell.var then
                                                        -- Shared: the same variable also appears under an argument of the row.
                                                        vf3Bump
                                                            (tag
                                                                ++ (if cell.varShared then
                                                                        "contamVarShared"

                                                                    else
                                                                        "contamVarIso"
                                                                   )
                                                            )
                                                            tally

                                                    else
                                                        case cell.sets of
                                                            Just _ ->
                                                                let
                                                                    t2 =
                                                                        vf3Bump (tag ++ "would") tally
                                                                in
                                                                { t2 | byG = Dict.update (tag ++ "|" ++ rowG) (\v -> Just (1 + Maybe.withDefault 0 v)) t2.byG }

                                                            Nothing ->
                                                                vf3Bump (tag ++ "noInfo") tally

                                _ ->
                                    tally

                        ( resultCtx, cache1 ) =
                            case anno of
                                Mono.LSet ms ->
                                    let
                                        ( r, c ) =
                                            vf3HeadCtx ms cache
                                    in
                                    ( Just ( r, "/r" ), c )

                                _ ->
                                    ( Maybe.map (\( r, p ) -> ( r, p ++ "/r" )) ctx, cache )

                        acc2 =
                            vf3Scan rowG (Hash.value result) resultCtx ( tally1, cache1 )
                    in
                    List.foldl (\a aa -> vf3Scan rowG (Hash.value a) Nothing aa) acc2 args

                Mono.MList inner ->
                    vf3Scan rowG (Hash.value inner) (Maybe.map (\( r, p ) -> ( r, p ++ "/l" )) ctx) ( tally, cache )

                Mono.MTuple elems ->
                    List.foldl
                        (\( i, e ) aa -> vf3Scan rowG (Hash.value e) (Maybe.map (\( r, p ) -> ( r, p ++ "/t" ++ String.fromInt i )) ctx) aa)
                        ( tally, cache )
                        (List.indexedMap Tuple.pair (Mono.tupleToList elems))

                Mono.MRecord fields ->
                    Dict.foldl
                        (\fn ft aa -> vf3Scan rowG (Hash.value ft) (Maybe.map (\( r, p ) -> ( r, p ++ "/f:" ++ fn )) ctx) aa)
                        ( tally, cache )
                        fields

                Mono.MCustom _ _ args ->
                    List.foldl
                        (\( i, a ) aa -> vf3Scan rowG (Hash.value a) (Maybe.map (\( r, p ) -> ( r, p ++ "/c" ++ String.fromInt i )) ctx) aa)
                        ( tally, cache )
                        (List.indexedMap Tuple.pair args)

                _ ->
                    ( tally, cache )

        -- Singleton `l|` arrows whose result is still an `LVar`, by the closure's parameter count.
        m2Homes =
            lambdaHomesOf g.nodes

        m2StageWalk t acc =
            case t of
                Mono.MFunction anno args result ->
                    let
                        acc1 =
                            case ( anno, Hash.value result ) of
                                ( Mono.LSet [ m ], Mono.MFunction (Mono.LVar _) _ _ ) ->
                                    case Dict.get m memberKeyOf of
                                        Just mk ->
                                            if String.startsWith "l|" mk then
                                                case Dict.get m m2Homes of
                                                    Just home ->
                                                        case home.arity of
                                                            Just a2 ->
                                                                if a2 >= 2 then
                                                                    { acc | stageVar = acc.stageVar + 1 }

                                                                else
                                                                    { acc | bodyVar = acc.bodyVar + 1 }

                                                            Nothing ->
                                                                { acc | arityMix = acc.arityMix + 1 }

                                                    Nothing ->
                                                        { acc | noHome = acc.noHome + 1 }

                                            else
                                                acc

                                        Nothing ->
                                            acc

                                _ ->
                                    acc
                    in
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) (m2StageWalk (Hash.value result) acc1) args

                Mono.MList inner ->
                    m2StageWalk (Hash.value inner) acc

                Mono.MTuple elems ->
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) acc (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft a -> m2StageWalk (Hash.value ft) a) acc fields

                Mono.MCustom _ _ args ->
                    List.foldl (\child a -> m2StageWalk (Hash.value child) a) acc args

                _ ->
                    acc

        m2StageLine =
            let
                t =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( _, mt ) ->
                                    m2StageWalk mt acc

                                Nothing ->
                                    acc
                        )
                        { stageVar = 0, bodyVar = 0, arityMix = 0, noHome = 0 }
                        g.registry.reverseMapping
            in
            "m2stage: stageVar="
                ++ String.fromInt t.stageVar
                ++ " bodyVar="
                ++ String.fromInt t.bodyVar
                ++ " arityMix="
                ++ String.fromInt t.arityMix
                ++ " noHome="
                ++ String.fromInt t.noHome

        varfix3Line =
            let
                ( vf3T, _ ) =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( rowKey, mt ) ->
                                    vf3Scan
                                        (case rowKey of
                                            Mono.Global _ vf3n ->
                                                vf3n

                                            _ ->
                                                "?"
                                        )
                                        mt
                                        Nothing
                                        acc

                                Nothing ->
                                    acc
                        )
                        ( { cls = Dict.empty, byG = Dict.empty }, Dict.empty )
                        g.registry.reverseMapping

                clsLine =
                    Dict.toList vf3T.cls
                        |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                        |> String.join " "

                gLine =
                    Dict.toList vf3T.byG
                        |> List.sortBy (\( _, n ) -> negate n)
                        |> List.take 12
                        |> List.map (\( gn, n ) -> gn ++ "=" ++ String.fromInt n)
                        |> String.join " "
            in
            "varfix3: "
                ++ clsLine
                ++ "\nvarfix3g: "
                ++ gLine
                ++ "\nvarlam: midsRecorded="
                ++ String.fromInt (Dict.size vf3LambdaHomes)
                ++ " withArrowResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            if Dict.member "/r" cm then
                                n + 1

                            else
                                n
                        )
                        0
                        vf3LambdaHomes
                    )
                ++ " cleanResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            case Dict.get "/r" cm of
                                Just cell ->
                                    if not cell.top && not cell.var && cell.sets /= Nothing then
                                        n + 1

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        vf3LambdaHomes
                    )
                ++ " contamResult="
                ++ String.fromInt
                    (Dict.foldl
                        (\_ cm n ->
                            case Dict.get "/r" cm of
                                Just cell ->
                                    if cell.top || cell.var then
                                        n + 1

                                    else
                                        n

                                Nothing ->
                                    n
                        )
                        0
                        vf3LambdaHomes
                    )

        -- Each remaining `LVar` position against its global's signature: trivial, or fewer arrows.
        sigArrowCountOf t n =
            case t of
                Mono.MFunction _ args result ->
                    List.foldl (\a acc -> sigArrowCountOf (Hash.value a) acc)
                        (sigArrowCountOf (Hash.value result) (n + 1))
                        args

                Mono.MList inner ->
                    sigArrowCountOf (Hash.value inner) n

                Mono.MTuple elems ->
                    List.foldl (\e acc -> sigArrowCountOf (Hash.value e) acc) n (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft acc -> sigArrowCountOf (Hash.value ft) acc) n fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a acc -> sigArrowCountOf (Hash.value a) acc) n args

                _ ->
                    n

        sigVarCountOf t n =
            case t of
                Mono.MFunction anno args result ->
                    List.foldl (\a acc -> sigVarCountOf (Hash.value a) acc)
                        (sigVarCountOf (Hash.value result)
                            (case anno of
                                Mono.LVar _ ->
                                    n + 1

                                _ ->
                                    n
                            )
                        )
                        args

                Mono.MList inner ->
                    sigVarCountOf (Hash.value inner) n

                Mono.MTuple elems ->
                    List.foldl (\e acc -> sigVarCountOf (Hash.value e) acc) n (Mono.tupleToList elems)

                Mono.MRecord fields ->
                    Dict.foldl (\_ ft acc -> sigVarCountOf (Hash.value ft) acc) n fields

                Mono.MCustom _ _ args ->
                    List.foldl (\a acc -> sigVarCountOf (Hash.value a) acc) n args

                _ ->
                    n

        sigfactLine =
            let
                tallied =
                    Array.foldl
                        (\entry acc ->
                            case entry of
                                Just ( Mono.Global sfHome sfName, mt ) ->
                                    let
                                        nvar =
                                            sigVarCountOf mt 0
                                    in
                                    if nvar == 0 then
                                        acc

                                    else
                                        let
                                            nRowArrows =
                                                sigArrowCountOf mt 0

                                            bump k n a =
                                                Dict.update k (\v -> Just (n + Maybe.withDefault 0 v)) a

                                            perG =
                                                Dict.update sfName
                                                    (\v ->
                                                        let
                                                            cur =
                                                                Maybe.withDefault { vars = 0, rows = 0 } v
                                                        in
                                                        Just { vars = cur.vars + nvar, rows = cur.rows + 1 }
                                                    )
                                                    acc.perG
                                        in
                                        case Maybe.andThen (\gid -> Engine.lssSignatureOf gid sFinal) (Engine.globalIdOf (TOpt.Global sfHome sfName) sFinal) of
                                            Nothing ->
                                                { acc | cells = bump "noSig" nvar acc.cells, perG = perG }

                                            Just sig ->
                                                let
                                                    nSigArrows =
                                                        Array.length sig.arrows

                                                    factArrows =
                                                        Array.foldl
                                                            (\f n ->
                                                                if f.members /= [] || f.top then
                                                                    n + 1

                                                                else
                                                                    n
                                                            )
                                                            0
                                                            sig.arrows

                                                    shapeTag =
                                                        if nRowArrows > nSigArrows then
                                                            "|extra"

                                                        else
                                                            "|eq"

                                                    sigTag =
                                                        if sig.trivial then
                                                            "trivial"

                                                        else
                                                            "facts"

                                                    cells1 =
                                                        bump (sigTag ++ shapeTag) nvar acc.cells

                                                    cells2 =
                                                        if not sig.trivial && List.isEmpty sig.residual then
                                                            bump "factsNoQ" nvar cells1

                                                        else
                                                            cells1

                                                    cells3 =
                                                        if not sig.trivial && factArrows == 0 then
                                                            bump "factsRepOnly" nvar cells2

                                                        else
                                                            cells2
                                                in
                                                { acc | cells = cells3, perG = perG }

                                Just ( Mono.Accessor _, mt ) ->
                                    let
                                        nvar =
                                            sigVarCountOf mt 0
                                    in
                                    if nvar == 0 then
                                        acc

                                    else
                                        { acc
                                            | cells =
                                                Dict.update "accessorRow"
                                                    (\v -> Just (nvar + Maybe.withDefault 0 v))
                                                    acc.cells
                                        }

                                Nothing ->
                                    acc
                        )
                        { cells = Dict.empty, perG = Dict.empty }
                        g.registry.reverseMapping

                cellsLine =
                    Dict.toList tallied.cells
                        |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                        |> String.join " "

                topLine =
                    Dict.toList tallied.perG
                        |> List.sortBy (\( _, r ) -> negate r.vars)
                        |> List.take 10
                        |> List.map
                            (\( gn, r ) ->
                                let
                                    -- Detail comes from the signature with the smallest global key
                                    -- ending in the name, whatever order the fold takes (here
                                    -- global id order).
                                    sigDesc =
                                        Array.foldl
                                            (\maybeSig ( gid, ( bestKey, found ) as best ) ->
                                                ( gid + 1
                                                , case ( maybeSig, GlobalIds.globalAt gid sFinal.globalIds ) of
                                                    ( Just sig, Just (Mono.Global kHome kName) ) ->
                                                        let
                                                            key =
                                                                TOpt.toComparableGlobal (TOpt.Global kHome kName)
                                                        in
                                                        if String.endsWith ("." ++ gn) key && (found == "" || key < bestKey) then
                                                            ( key
                                                            , (if sig.trivial then
                                                                "triv"

                                                               else
                                                                "facts"
                                                              )
                                                                ++ ":"
                                                                ++ String.fromInt (Array.length sig.arrows)
                                                                ++ "a/"
                                                                ++ String.fromInt (List.length sig.residual)
                                                                ++ "q"
                                                            )

                                                        else
                                                            best

                                                    _ ->
                                                        best
                                                )
                                            )
                                            ( 0, ( "", "" ) )
                                            sFinal.lssSignatures
                                            |> Tuple.second
                                            |> Tuple.second
                                in
                                gn
                                    ++ "="
                                    ++ String.fromInt r.vars
                                    ++ "("
                                    ++ (if sigDesc == "" then
                                            "noSig"

                                        else
                                            sigDesc
                                       )
                                    ++ ")"
                            )
                        |> String.join " "
            in
            "sigfact: " ++ cellsLine ++ "\nsigfactg: " ++ topLine

        -- Each ⊤ position of the final registry, classified by the kind of node its global is.
        topSiteClassOf key =
            case key of
                Mono.Global tsHome tsName ->
                    topSiteClassOfGlobal (TOpt.Global tsHome tsName)

                _ ->
                    "accessor"

        topSiteClassOfGlobal tsGlobal =
            case Engine.nodeOf tsGlobal sFinal.env of
                Nothing ->
                    "none"

                Just node ->
                    case LssInfer.kernelAliasOf tsGlobal sFinal of
                        Just ( kPrefix, kHome, kName ) ->
                            if licensedKernelAliasNode node sFinal then
                                "licAlias"

                            else
                                case KernelSetFacts.factFor kPrefix kHome kName of
                                    Just _ ->
                                        "refAlias"

                                    Nothing ->
                                        "unlicAlias"

                        Nothing ->
                            case node of
                                TOpt.Define _ _ _ ->
                                    "elm"

                                TOpt.TrackedDefine _ _ _ _ ->
                                    "elm"

                                TOpt.Cycle _ _ _ _ ->
                                    "cycle"

                                TOpt.Ctor _ _ _ ->
                                    "ctor"

                                TOpt.Enum _ _ ->
                                    "ctor"

                                TOpt.Box _ ->
                                    "ctor"

                                TOpt.Manager ->
                                    "manager"

                                TOpt.PortIncoming _ ->
                                    "port"

                                TOpt.PortOutgoing _ ->
                                    "port"

                                TOpt.Link target ->
                                    topSiteClassOfGlobal target

        topPosClassOf pth =
            if pth == "" then
                "head"

            else if List.all (\seg -> seg == "r") (List.filter (\x -> x /= "") (String.split "/" pth)) then
                "spine"

            else
                "nested"

        topSiteAndKindCounts =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case List.filter (\( _, kind ) -> String.startsWith "top" kind) (posWalk "" monoType []) of
                                [] ->
                                    acc

                                tops ->
                                    let
                                        cls =
                                            topSiteClassOf key
                                    in
                                    List.foldl
                                        (\( pth, kindTag ) ( accSite, accKind ) ->
                                            let
                                                kindLabel =
                                                    String.dropLeft 4 kindTag

                                                bump k d =
                                                    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d
                                            in
                                            ( bump (cls ++ "|" ++ topPosClassOf pth) accSite
                                            , bump (kindLabel ++ "|" ++ cls) accKind
                                            )
                                        )
                                        acc
                                        tops

                        Nothing ->
                            acc
                )
                ( Dict.empty, Dict.empty )
                g.registry.reverseMapping

        -- Each ⊤ in a constructor row, against what the union of that constructor's rows holds.
        ctorGlobalKeyOf key =
            case key of
                Mono.Global cgHome cgName ->
                    if topSiteClassOf key == "ctor" then
                        Just (TOpt.toComparableGlobal (TOpt.Global cgHome cgName))

                    else
                        Nothing

                _ ->
                    Nothing

        ctorUnions =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case ctorGlobalKeyOf key of
                                Just gk ->
                                    Dict.update gk
                                        (\v ->
                                            Just
                                                (case v of
                                                    Just u ->
                                                        Mono.enrichAnnotations u monoType

                                                    Nothing ->
                                                        monoType
                                                )
                                        )
                                        acc

                                Nothing ->
                                    acc

                        Nothing ->
                            acc
                )
                Dict.empty
                g.registry.reverseMapping

        destrBendCounts =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( key, monoType ) ->
                            case ctorGlobalKeyOf key of
                                Just gk ->
                                    case Dict.get gk ctorUnions of
                                        Just u ->
                                            countTopCells monoType u acc

                                        Nothing ->
                                            acc

                                Nothing ->
                                    acc

                        Nothing ->
                            acc
                )
                ( 0, 0, 0 )
                g.registry.reverseMapping

        countTopCells a b acc =
            case ( a, b ) of
                ( Mono.MFunction annoA argsA retA, Mono.MFunction annoB argsB retB ) ->
                    if List.length argsA == List.length argsB then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac)
                            (countTopCells (Hash.value retA) (Hash.value retB) (countTopCell annoA annoB acc))
                            (List.map2 Tuple.pair argsA argsB)

                    else
                        acc

                ( Mono.MList xa, Mono.MList xb ) ->
                    countTopCells (Hash.value xa) (Hash.value xb) acc

                ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
                    if Mono.tupleArity xsa == Mono.tupleArity xsb then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac) acc (List.map2 Tuple.pair (Mono.tupleToList xsa) (Mono.tupleToList xsb))

                    else
                        acc

                ( Mono.MRecord fa, Mono.MRecord fb ) ->
                    Dict.foldl
                        (\k va ac ->
                            case Dict.get k fb of
                                Just vb ->
                                    countTopCells (Hash.value va) (Hash.value vb) ac

                                Nothing ->
                                    ac
                        )
                        acc
                        fa

                ( Mono.MCustom _ _ xsa, Mono.MCustom _ _ xsb ) ->
                    if List.length xsa == List.length xsb then
                        List.foldl (\( x, y ) ac -> countTopCells (Hash.value x) (Hash.value y) ac) acc (List.map2 Tuple.pair xsa xsb)

                    else
                        acc

                _ ->
                    acc

        countTopCell annoA annoB acc =
            let
                ( nK1, nKN, nNo ) =
                    acc
            in
            case ( annoA, annoB ) of
                ( Mono.LTop _, Mono.LSet [ _ ] ) ->
                    ( nK1 + 1, nKN, nNo )

                ( Mono.LTop _, Mono.LSet _ ) ->
                    ( nK1, nKN + 1, nNo )

                ( Mono.LTop _, _ ) ->
                    ( nK1, nKN, nNo + 1 )

                _ ->
                    acc

        destrBendLine =
            let
                ( bK1, bKN, bNo ) =
                    destrBendCounts
            in
            "destrBend: k1=" ++ String.fromInt bK1 ++ " kN=" ++ String.fromInt bKN ++ " no=" ++ String.fromInt bNo

        topSiteLine =
            "top sites: "
                ++ String.join " "
                    (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                        (Dict.toList (Tuple.first topSiteAndKindCounts))
                    )

        topKindLine =
            "top kinds: "
                ++ String.join " "
                    (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                        (Dict.toList (Tuple.second topSiteAndKindCounts))
                    )

        -- How many settled `LVar` arrows some call applies; `controlBp` is the same for set arrows.
        livenessLine =
            let
                applied =
                    stats.sigStats.appliedArrows

                countIn arrows =
                    Dict.foldl
                        (\akey _ n ->
                            if Dict.member akey applied then
                                n + 1

                            else
                                n
                        )
                        0
                        arrows

                varApplied =
                    countIn settled.varArrows

                setApplied =
                    countIn settled.setArrows

                bp num den =
                    if den <= 0 then
                        0

                    else
                        (10000 * num) // den
            in
            "liveness: attempts="
                ++ String.fromInt (censusAt "apply|attempt")
                ++ " hit="
                ++ String.fromInt (censusAt "apply|hit")
                ++ " noSlot="
                ++ String.fromInt (censusAt "apply|noSlot")
                ++ " noArrowId="
                ++ String.fromInt (censusAt "apply|noArrowId")
                ++ " hitBp="
                ++ String.fromInt (bp (censusAt "apply|hit") (censusAt "apply|attempt"))
                ++ " | appliedArrows="
                ++ String.fromInt (Dict.size applied)
                ++ " varArrows="
                ++ String.fromInt (Dict.size settled.varArrows)
                ++ " varApplied="
                ++ String.fromInt varApplied
                ++ " setArrows="
                ++ String.fromInt (Dict.size settled.setArrows)
                ++ " setApplied="
                ++ String.fromInt setApplied
                ++ " liveBp="
                ++ String.fromInt (bp varApplied (Dict.size settled.varArrows))
                ++ " controlBp="
                ++ String.fromInt (bp setApplied (Dict.size settled.setArrows))

        -- Arrows that got no solver-root stamp; RECONCILES compares them with all `ArrowId`s drawn.
        stampWalkLine =
            let
                lost =
                    sFinal.env.stampArrowsInNone + sFinal.env.stampArrowsUnstampedInPartial

                expected =
                    sFinal.env.arrowTotal
            in
            "stampwalk: types="
                ++ String.fromInt
                    (sFinal.env.stampTypesAll + sFinal.env.stampTypesNone + sFinal.env.stampTypesPartial)
                ++ " all="
                ++ String.fromInt sFinal.env.stampTypesAll
                ++ " none="
                ++ String.fromInt sFinal.env.stampTypesNone
                ++ " partial="
                ++ String.fromInt sFinal.env.stampTypesPartial
                ++ " | arrowsNone="
                ++ String.fromInt sFinal.env.stampArrowsInNone
                ++ " arrowsPartialUnstamped="
                ++ String.fromInt sFinal.env.stampArrowsUnstampedInPartial
                ++ " lostTotal="
                ++ String.fromInt lost
                ++ " expected="
                ++ String.fromInt expected
                ++ " RECONCILES="
                ++ (if lost == expected then
                        "yes"

                    else
                        "NO"
                   )

        ledgerLine =
            "ledger: k1="
                ++ String.fromInt ledgerK1
                ++ " kN="
                ++ String.fromInt ledgerKN
                ++ " overcap="
                ++ String.fromInt stats.widenedBySize
                ++ " top="
                ++ String.fromInt ledgerTop
                ++ " var="
                ++ String.fromInt ledgerUnknown
                ++ " total="
                ++ String.fromInt stats.setsZonked
                ++ " RECONCILES="
                ++ (if ledgerSum == stats.setsZonked then
                        "yes"

                    else
                        "NO(" ++ String.fromInt ledgerSum ++ ")"
                   )
    in
    String.join "\n"
        ([ "=== LSS census ==="
         , "members: " ++ String.fromInt sFinal.nextMemberId ++ " total (" ++ String.fromInt lambdaCount ++ " source lambdas, " ++ String.fromInt internedCount ++ " interned)"
         , "signatures: " ++ String.fromInt sigCount ++ " memoized (" ++ String.fromInt trivialCount ++ " trivial)"
         , "sets zonked: " ++ String.fromInt stats.setsZonked ++ "; size histogram: " ++ histLine
         , coverageLine
         , ledgerLine
         , settledLine
         ]
            -- Each block is printed only when its flag is on (lss.arrowCensus, lss.qCensus).
            ++ (if sFinal.env.lss.arrowCensus then
                    [ stampWalkLine, livenessLine, topSiteLine, topKindLine, destrBendLine, varfixLine, varfix3Line, sigfactLine, m2StageLine, posLine ]

                else
                    []
               )
            ++ (if sFinal.env.lss.qCensus then
                    [ qInferLine, qLine, qSampleLines ]

                else
                    []
               )
            ++ [ settledArrowLine
               , "widened: bySize=" ++ String.fromInt stats.widenedBySize ++ " byKernel=" ++ String.fromInt stats.widenedByKernel ++ " byBudget=" ++ String.fromInt stats.widenedByBudget ++ " bySigSize=" ++ String.fromInt stats.sigStats.widenedBySigSize
               , "widened sizes: " ++ widenedHistLine
               , "join flush: rounds=" ++ String.fromInt stats.joinRounds ++ " retranslations=" ++ String.fromInt stats.retranslations
               , "set-writes: skip=" ++ String.fromInt stats.setWriteSkip ++ " flex=" ++ String.fromInt stats.setWriteFlex ++ " topJoin=" ++ String.fromInt stats.setWriteTopJoin ++ " union=" ++ String.fromInt stats.setWriteUnion ++ " slotsMinted=" ++ String.fromInt stats.slotsMinted
               , "joins: identical=" ++ String.fromInt stats.joinIdenticalHit ++ " noop=" ++ String.fromInt stats.joinNoop ++ " changed=" ++ String.fromInt stats.joinChanged ++ " completion=" ++ String.fromInt stats.completionJoins ++ " completionNoop=" ++ String.fromInt stats.completionJoinNoop
               , "devirtDirect=" ++ String.fromInt stats.devirtDirect ++ " devirtKernel=" ++ String.fromInt stats.devirtKernel ++ " unqualifiedLambdaMints=" ++ String.fromInt stats.unqualifiedLambdaMints
               , "muTie: tied=" ++ String.fromInt (Dict.size sFinal.lssMemberTable.muTied) ++ " qualifiedRecorded=" ++ String.fromInt (Kv.size sFinal.lssMemberTable.lambdaQualified)
               , "grounding: grounded=" ++ String.fromInt stats.grounding.grounded ++ " deferred=" ++ String.fromInt stats.grounding.deferred
               , "layoutQual: mints=" ++ String.fromInt stats.layoutQual.mints ++ " shared=" ++ String.fromInt stats.layoutQual.shared ++ " fallback=" ++ String.fromInt stats.layoutQual.fallback ++ " tieBypass=" ++ String.fromInt stats.layoutQual.tieBypass ++ " tieChoice=" ++ String.fromInt stats.layoutQual.tieChoice ++ " capQual=" ++ String.fromInt stats.layoutQual.capQualified ++ " capOpaque=" ++ String.fromInt stats.layoutQual.capOpaque ++ " capMissing=" ++ String.fromInt stats.layoutQual.capMissing ++ " memoHit=" ++ String.fromInt stats.layoutQual.memoHit ++ " sigDrift=" ++ String.fromInt stats.layoutQual.sigDrift ++ " capFamiliesSplit=" ++ String.fromInt (capFamiliesSplit sFinal.lssMemberTable)
               , "instanceQual: applied=" ++ String.fromInt stats.layoutQual.instApplied ++ " capped=" ++ String.fromInt stats.layoutQual.instCapped ++ " rootSkip=" ++ String.fromInt stats.layoutQual.instRootSkip
               , "sigflow: widenedByCf=" ++ String.fromInt stats.sigStats.widenedByCf ++ " kernelFactHits=" ++ String.fromInt stats.sigStats.kernelFactHits ++ " kernelLicensed=" ++ String.fromInt stats.sigStats.kernelLicensed ++ " edges=" ++ String.fromInt stats.sigStats.edgesInstalled ++ " degraded=" ++ String.fromInt stats.sigStats.flowDegraded
               , "honestSources: topMixedFlex=" ++ String.fromInt stats.sigStats.topMixedFlexSig ++ "/" ++ String.fromInt stats.sigStats.topMixedFlexDemand

               -- Distinct arrows with a multi-member set, beside the number of such read-backs.
               , "multisets: arrows=" ++ String.fromInt (Dict.size stats.sigStats.multiSetsByArrow) ++ " readbacks=" ++ String.fromInt ledgerKN ++ " byK=" ++ multiSetArrowHist
               , argFlowCensusBlock stats.sigStats.argFlowCensus
               , multiSetCensusBlock stats.sigStats.multiSetsByArrow sFinal.lssMemberTable
               , "kernel declines: shape=" ++ String.fromInt stats.declinedKernelShape ++ " cnumber=" ++ String.fromInt stats.declinedKernelCNumber ++ " emission=" ++ String.fromInt stats.declinedKernelEmission ++ " arity=" ++ String.fromInt stats.declinedKernelArity
               , "kernel whitelist misses: " ++ kernelMissLine
               , "kernel licenses REFUSED at the occurrence: "
                    ++ (if Dict.isEmpty stats.kernelUnsolvedHist then
                            "(none)"

                        else
                            String.join " "
                                (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
                                    (List.sortBy (\( _, v ) -> -v) (Dict.toList stats.kernelUnsolvedHist))
                                )
                       )
               , "top specs/global: " ++ topSpecs
               , "=================="
               ]
        )


{-| Returns one `MSET` line per arrow in `byArrow`, a table of arrow ids to the
members of the multi-member sets read back at them: the arrow id, the number of
members and their keys joined by `|`, tab-separated, in arrow-id order. A member
with no key is shown as `?` and its id. An empty table gives the single line
`MSET`, `(none)`, `0`, tab-separated with a trailing tab.

Members are shown by key rather than by id because ids are numbered in the
order they are minted.

-}
multiSetCensusBlock : Dict.Dict Int (List Int) -> Engine.LssMemberTable -> String
multiSetCensusBlock byArrow memberTable =
    if Dict.isEmpty byArrow then
        "MSET\t(none)\t0\t"

    else
        let
            keyOf =
                Kv.foldUnordered (\k mid acc -> Dict.insert mid (Engine.memberKeyToString k) acc) Dict.empty memberTable.byKey
        in
        String.join "\n"
            (List.map
                (\( akey, members ) ->
                    "MSET\t"
                        ++ String.fromInt akey
                        ++ "\t"
                        ++ String.fromInt (List.length members)
                        ++ "\t"
                        ++ String.join "|" (List.map (\m -> Maybe.withDefault ("?" ++ String.fromInt m) (Dict.get m keyOf)) members)
                )
                (Dict.toList byArrow)
            )


{-| Returns one `ARGF` line per census key, with its count, tab-separated and
sorted by key, or the single line `ARGF (none) 0` for an empty census.
-}
argFlowCensusBlock : Dict.Dict String Int -> String
argFlowCensusBlock census =
    if Dict.isEmpty census then
        "ARGF\t(none)\t0"

    else
        String.join "\n"
            (List.map (\( k, v ) -> "ARGF\t" ++ k ++ "\t" ++ String.fromInt v)
                (List.sortBy Tuple.first (Dict.toList census))
            )



-- ====== INITIAL STATE ======


{-| Returns the engine state before any spec exists, for an entry point in
`currentModule`. The type-variable supply continues from the assignment's next
id and the member-id supply from its next source-lambda id, so no member id
equals a source lambda's id. The super table starts as the assignment's.
-}
initState : Config.LssConfig -> Config.SpecLimits -> ModuleName.Canonical -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> TOpt.AnnotationsByGlobal TypeIds.MVarId -> TypeEnv.GlobalTypeEnv -> AssignMVarIds.GlobalMVarState -> S
initState lssConfig limits currentModule nodes annotations globalTypeEnv mvarState =
    let
        seeded =
            seedGlobalIds nodes annotations
    in
    { worklist = []
    , nodes = Array.empty
    , scheduled = BitSet.empty
    , registry = Registry.emptyRegistry
    , ports = []
    , lambdaCounter = 0
    , kernelArgCounter = 0
    , superTable = mvarState.superVars
    , nextMVarId = mvarState.nextId
    , globalIds = seeded.globalIds
    , lssSignatures = Array.empty
    , lssInProgress = BitSet.empty
    , lssMemberTable = Engine.emptyMemberTable
    , nextMemberId = Id.toComparable mvarState.nextLam
    , lssStats = Engine.emptyLssStats
    , monoMemo = Engine.emptyMonoMemo
    , nodeResolution = Array.empty
    , intern = Intern.empty
    , env =
        { globalIds = seeded.globalIds
        , nodesById = seeded.nodesById
        , annotationsById = seeded.annotationsById
        , globalTypeEnv = globalTypeEnv
        , currentModule = currentModule
        , superStatic = mvarState.superVars
        , lss = lssConfig

        -- How many source-lambda ids the assignment drew.
        , lambdaTotal =
            Id.toComparable mvarState.nextLam - Id.toComparable TypeIds.firstSrcLambdaId

        -- How many `ArrowId`s the assignment drew.
        , arrowTotal =
            Id.toComparable mvarState.nextArrow - Id.toComparable TypeIds.firstArrowId
        , stampTypesAll = mvarState.typesAll
        , stampTypesNone = mvarState.typesNone
        , stampTypesPartial = mvarState.typesPartial
        , stampArrowsInNone = mvarState.arrowsInNone
        , stampArrowsUnstampedInPartial = mvarState.arrowsUnstampedInPartial
        , limits = limits
        , lambdaFreeLocals =
            if lssConfig.enabled then
                -- Ascending ids, so each insert is a push or a short pad.
                Dict.foldl (\raw names acc -> arraySetGrowing raw (Just names) acc)
                    Array.empty
                    (FreeLocals.lambdaTable nodes)

            else
                Array.empty
        , kernelAliasArities = LssInfer.kernelAliasArities (DMap.toList nodes)
        , shuffleSeed = 0
        }
    , currentGlobal = Nothing
    , monoKeys = Engine.disabledMonoKeys
    , store = Engine.freshStore
    , memo = Dict.empty
    , revMemo = Array.empty
    , varEnv = Dict.empty
    , numberMulti = []
    , localMulti = []
    , derivedDestructors = Dict.empty
    , localCanTypes = Dict.empty
    , dirtySpecs = BitSet.empty
    , dirtyList = []
    , specCountByGlobal = Array.empty
    , specParent = Array.empty
    , itemAux = Engine.emptyItemAux
    }


{-| Numbers the program's globals for `Engine.Env`: the globals of `nodes` in
their sorted order, so that each one's id is its index in `nodesById`, then
those of `annotations` that have no node, in their sorted order. Both maps are
sorted by `TOpt.toComparableGlobal`, so the ids are the same on both backends,
although nothing lets them reach the output.
-}
seedGlobalIds :
    DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
    -> TOpt.AnnotationsByGlobal TypeIds.MVarId
    ->
        { globalIds : GlobalIds.GlobalIds
        , nodesById : Array (TOpt.Node TypeIds.MVarId)
        , annotationsById : Array (Maybe (Can.Annotation TypeIds.MVarId))
        }
seedGlobalIds nodes annotations =
    let
        nodeList =
            DMap.toList nodes

        nodeIds =
            GlobalIds.fromSorted (List.map (\( TOpt.Global home name, _ ) -> Mono.Global home name) nodeList)

        ( globalIds, annotationsById ) =
            DMap.foldl
                (\(TOpt.Global home name) anno ( ids, arr ) ->
                    case GlobalIds.mint (Mono.Global home name) ids of
                        ( id, ids1 ) ->
                            ( ids1, arraySetGrowing id (Just anno) arr )
                )
                ( nodeIds, Array.repeat (GlobalIds.size nodeIds) Nothing )
                annotations
    in
    { globalIds = globalIds
    , nodesById = Array.fromList (List.map Tuple.second nodeList)
    , annotationsById = annotationsById
    }


{-| Returns the `SpecId` of `global` at `monoType`, and the state with that spec
scheduled at the head of the worklist.

The spec is created in the registry directly, not through
`Engine.enqueueSpec`, so no spec limit is checked for it. With LSS on its
annotation-widened key is recorded, which the lambdas minted in its body are
qualified by (see `Engine.lambdaInstanceMemberId`).

-}
seedSpec : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
seedSpec global monoType s =
    let
        ( specId, reg1 ) =
            Registry.getOrCreateSpecId global monoType s.registry

        s1 =
            if s.env.lss.enabled then
                Engine.recordSpecWidenedKey specId
                    (Engine.specWidenedKeyOf (Mono.widenSets monoType))
                    (Engine.recordFilingType specId monoType s)

            else
                Engine.recordFilingType specId monoType s
    in
    ( specId
    , { s1
        | registry = reg1
        , worklist = SpecializeGlobal specId :: s1.worklist
        , scheduled = BitSet.insertGrowing specId s1.scheduled
      }
    )


{-| Returns the flags init's `SpecId`, seeded like the entry point at its
annotation type with its own spine stamped, and the state with it scheduled.
Returns `Nothing` when the program's flags are not eco/system's `Environment`,
which is the only kind with a flags init.
-}
seedFlagsInit : EntryPrep.Flags -> S -> ( Maybe Mono.SpecId, S )
seedFlagsInit flags s =
    case flags of
        EntryPrep.FlagsEnvironment flagsInit ->
            let
                initMonoType =
                    Zonk.canTypeToMono flagsInit.tipe

                ( specId, s1 ) =
                    case Translate.stampSelfSpine flagsInit.global initMonoType s of
                        ( stampedInit, sb ) ->
                            seedSpec (toptToMonoGlobal flagsInit.global) stampedInit sb
            in
            ( Just specId, s1 )

        _ ->
            ( Nothing, s )



-- ====== WORKLIST DRAIN ======


{-| Returns the state once every work item has been translated, or the first
failure.

Items are taken from the head of the worklist, so the spec scheduled last is
translated first. After each item, a watchdog failure the item recorded ends the
drain. When the worklist is empty and some specs are dirty, a flush round puts
all of them back on the worklist; starting a round once `maxJoinRounds` have run
is an `EngineBug`, which names up to five of the dirty specs.

-}
drain : S -> Result Failure S
drain s =
    case s.worklist of
        [] ->
            case s.dirtyList of
                [] ->
                    Ok s

                dirty ->
                    if s.lssStats.joinRounds >= maxJoinRounds then
                        Err
                            (EngineBug
                                ("LSS_010 join flush exceeded "
                                    ++ String.fromInt maxJoinRounds
                                    ++ " rounds ("
                                    ++ String.fromInt (List.length dirty)
                                    ++ " specs still dirty: "
                                    ++ String.join ", "
                                        (List.map
                                            (\sid ->
                                                case Registry.lookupSpecKey sid s.registry of
                                                    Just ( g, _ ) ->
                                                        Mono.toComparableGlobal g ++ "#" ++ String.fromInt sid

                                                    Nothing ->
                                                        "#" ++ String.fromInt sid
                                            )
                                            (List.take 5 dirty)
                                        )
                                    ++ ") — non-monotone join or registry/actualType oscillation"
                                )
                            )

                    else
                        let
                            stats0 =
                                s.lssStats
                        in
                        drain
                            { s
                                | worklist = List.map SpecializeGlobal (Shuffle.permuteList (s.env.shuffleSeed * 101 + stats0.joinRounds) dirty)
                                , dirtyList = []
                                , lssStats = { stats0 | joinRounds = stats0.joinRounds + 1 }
                            }

        first :: others ->
            let
                ( SpecializeGlobal specId, rest ) =
                    if s.env.shuffleSeed == 0 then
                        ( first, others )

                    else
                        pickShuffled s.env.shuffleSeed s.worklist
            in
            case processItem specId { s | worklist = rest } of
                Err e ->
                    Err e

                Ok s1 ->
                    case s1.itemAux.pendingFailure of
                        Just f ->
                            Err f

                        Nothing ->
                            drain s1


{-| Takes a work item out of a non-empty worklist under the order-shuffle switch
(`test.shuffleSolver`, plans/incremental-front-end-03-order-free-output.md B4): one of
the first eight, drawn from `seed` and their SpecIds, instead of the head. The
worklist is a set of pending specs, so every order is one the algorithm allows.
The result still depends on it: under this switch E2E programs get other
specializations, representations and folds than under seed 0 (part 05 step M7
owns that). Test only.
-}
pickShuffled : Int -> List WorkItem -> ( WorkItem, List WorkItem )
pickShuffled seed work =
    let
        front =
            List.take 8 work

        mix =
            List.foldl (\(SpecializeGlobal sid) h -> modBy 2147483647 ((h + sid + 1) * 48271)) (modBy 2147483647 (abs seed * 7919 + 1)) front

        i =
            modBy (max 1 (List.length front)) mix
    in
    case List.drop i front of
        w :: _ ->
            ( w, List.take i work ++ List.drop (i + 1) work )

        [] ->
            case work of
                w :: rest ->
                    ( w, rest )

                [] ->
                    ( SpecializeGlobal 0, [] )


{-| The number of flush rounds a drain may run; needing another is an
`EngineBug`.
-}
maxJoinRounds : Int
maxJoinRounds =
    100


{-| Returns the state after translating the spec `specId`: its node stored and
its registry type updated.

A spec that already has a node is skipped unless it is dirty. A dirty one is
translated again with its stored type, except one whose node has no body (see
`nodeSupportsRetranslation`), which keeps its node. An accessor spec becomes a
one-parameter function reading the field from its record argument. A global
with no node in the graph becomes a `MonoExtern`.

After translation, the item's `number` constraints are added to the super table
as `Engine.harvestSuperTableExcept` describes, leaving out the global's own
annotation variables, and accessor values in the node are resolved
(`ResolveAccessorValues.rewriteNode`). For a node with a body the registry type
becomes the node's type, or with LSS on the join of the node's type with the
stored type, so that no member a demand brought is dropped; at a licensed
kernel alias (`licensedKernelAliasNode`) a ⊤ the join produced where the stored
type had a set takes that set back, and the global's own spine is stamped on the
joined type again. A node without a body leaves the stored type as it is: for
a constructor, the node's type is the value it builds, not the function type
that was demanded.

-}
processItem : Mono.SpecId -> S -> Result Failure S
processItem specId s =
    if nodeAlreadyDone specId s && not (BitSet.member specId s.dirtySpecs) then
        -- Already translated and not dirty: a repeated work item.
        Ok s

    else
        case Registry.lookupSpecKey specId s.registry of
            Nothing ->
                Ok s

            Just ( global, monoType ) ->
                let
                    stats0 =
                        s.lssStats

                    stats1 =
                        if nodeAlreadyDone specId s then
                            { stats0 | retranslations = stats0.retranslations + 1 }

                        else
                            stats0

                    sItemR =
                        Engine.resetItem
                            { s
                                | currentGlobal = Just global
                                , lssStats = stats1

                                -- A join made during this translation marks the spec dirty again.
                                , dirtySpecs = BitSet.removeGrowing specId s.dirtySpecs
                            }

                    auxR =
                        sItemR.itemAux

                    ( ( demandQ, tieChoices ), sItemK ) =
                        demandQualifiedFor monoType sItemR

                    -- Set after `resetItem`, which rebuilds `itemAux`.
                    sItem =
                        { sItemK
                            | itemAux =
                                { auxR
                                    | currentSpecId = Just specId
                                    , demandQualified = demandQ
                                }
                            , lssStats =
                                if tieChoices > 0 then
                                    let
                                        st =
                                            sItemR.lssStats

                                        lq =
                                            st.layoutQual
                                    in
                                    { st | layoutQual = { lq | tieChoice = lq.tieChoice + 1 } }

                                else
                                    sItemR.lssStats
                        }
                in
                case global of
                    Mono.Accessor fieldName ->
                        case monoType of
                            Mono.MFunction _ [ param ] fieldType ->
                                case Hash.value param of
                                    Mono.MRecord fields ->
                                        let
                                            recordType =
                                                Mono.mRecord (Dict.map (\_ t -> Hash.value t) fields)
                                        in
                                        Ok
                                            (finishNode specId
                                                (Mono.MonoTailFunc
                                                    [ ( "record", recordType ) ]
                                                    (Mono.MonoRecordAccess (Mono.MonoVarLocal "record" recordType) fieldName (Hash.value fieldType))
                                                    monoType
                                                )
                                                sItem
                                            )

                                    _ ->
                                        Err (EngineBug ("accessor global " ++ fieldName ++ ": expected Mono.mFunction [Mono.mRecord] fieldType"))

                            _ ->
                                Err (EngineBug ("accessor global " ++ fieldName ++ ": expected Mono.mFunction [Mono.mRecord] fieldType"))

                    Mono.Global home name ->
                        let
                            ( resolution, sItem2 ) =
                                resolveGlobalNode home name sItem
                        in
                        case resolution.node of
                            Nothing ->
                                Ok (finishNode specId (Mono.MonoExtern monoType) sItem2)

                            Just node ->
                                if nodeAlreadyDone specId s && not (nodeSupportsRetranslation node) then
                                    -- A node without a body keeps its node; the dirty mark is already consumed.
                                    Ok
                                        (let
                                            aux2 =
                                                sItem2.itemAux
                                         in
                                         { sItem2
                                            | currentGlobal = Nothing
                                            , itemAux = { aux2 | currentSpecId = Nothing }
                                         }
                                        )

                                else
                                    case specializeNodeSaturating 1 name name home node monoType sItem2 of
                                        Err e ->
                                            Err e

                                        Ok ( monoNode0, s1raw ) ->
                                            let
                                                -- The global's own annotation variables are left out: each spec binds them differently.
                                                s1 =
                                                    Engine.harvestSuperTableExcept resolution.annIds s1raw

                                                ( monoNode, newLambdaCounter ) =
                                                    ResolveAccessorValues.rewriteNode home s1.lambdaCounter monoNode0

                                                actualType =
                                                    Mono.nodeType monoNode

                                                completionJoin =
                                                    if s1.env.lss.enabled && nodeSupportsRetranslation node then
                                                        case Registry.lookupSpecKey specId s1.registry of
                                                            Just ( _, storedT ) ->
                                                                let
                                                                    ( changedJ, joined0 ) =
                                                                        Mono.joinAnnotationsChanged actualType storedT

                                                                    -- Report only: positions where the body's type and the stored type disagree.
                                                                    censusCells =
                                                                        if s1.env.lss.report then
                                                                            Mono.joinCollisionCells
                                                                                (LssInfer.declaredArityOf (TOpt.Global home name) s1)
                                                                                actualType
                                                                                storedT

                                                                        else
                                                                            []

                                                                    -- At a licensed kernel alias, a ⊤ the join made over a stored set takes the set back.
                                                                    ( joinedR, recoveredN ) =
                                                                        if licensedKernelAliasNode node s1 then
                                                                            Mono.recoverStoredSets joined0 storedT

                                                                        else
                                                                            ( joined0, 0 )

                                                                    -- The global's own spine, stamped again on the joined type; `changedJ` stays as it was.
                                                                    joined1 =
                                                                        Tuple.first (Translate.stampSelfSpine (TOpt.Global home name) joinedR s1)

                                                                    censusCells1 =
                                                                        List.repeat recoveredN "rsTop|recovered" ++ censusCells
                                                                in
                                                                Just ( changedJ, joined1, censusCells1 )

                                                            Nothing ->
                                                                Just ( False, actualType, [] )

                                                    else
                                                        Nothing

                                                registry2 =
                                                    if nodeSupportsRetranslation node then
                                                        case completionJoin of
                                                            Just ( _, joined, _ ) ->
                                                                Registry.updateRegistryType specId joined s1.registry

                                                            Nothing ->
                                                                Registry.updateRegistryType specId actualType s1.registry

                                                    else
                                                        s1.registry

                                                s2 =
                                                    { s1
                                                        | registry = registry2
                                                        , lambdaCounter = newLambdaCounter
                                                    }

                                                s3 =
                                                    case completionJoin of
                                                        Just ( True, _, _ ) ->
                                                            Engine.bumpCompletionJoin s2

                                                        Just ( False, _, _ ) ->
                                                            Engine.bumpCompletionJoinNoop s2

                                                        Nothing ->
                                                            s2

                                                s4 =
                                                    case completionJoin of
                                                        Just ( _, _, cells ) ->
                                                            List.foldl Engine.bumpArgFlowCensus s3 cells

                                                        Nothing ->
                                                            s3
                                            in
                                            Ok (finishNode specId monoNode s4)


{-| Returns, for each lambda key, the member id that the sets in `monoType`
carry for a qualified instance of that lambda, according to the member table's
`lambdaQualified`; empty with LSS off. It becomes `ItemAux.demandQualified`,
which the μ-tie in `Engine.lambdaInstanceMemberId` consults. Also returns how
many lambda keys the type carries two or more ids for (`LayoutQualStats.tieChoice`),
and the state, whose `monoKeys` memo may have grown.

When the type carries several ids for one lambda, the one taken is the one
with the least stable member key (K4, `MonoKeys.memberKey`) under
`names.monoKeys`, and otherwise the smallest id. Member ids are handed out in
the order the solver meets the members, so only the first choice is
independent of that order (plans/incremental-front-end-03-order-free-output.md
B4). The census `tieChoice` counts the items where the choice is made at all.
-}
demandQualifiedFor : Mono.MonoType -> S -> ( ( Dict.Dict Int Int, Int ), S )
demandQualifiedFor monoType s =
    if not s.env.lss.enabled then
        ( ( Dict.empty, 0 ), s )

    else
        let
            idsByRaw : Dict.Dict Int (List Int)
            idsByRaw =
                List.foldl
                    (\mid acc ->
                        case Kv.get mid s.lssMemberTable.lambdaQualified of
                            Just ( raw, _ ) ->
                                Dict.update raw
                                    (\cur ->
                                        case cur of
                                            Nothing ->
                                                Just [ mid ]

                                            Just ids ->
                                                if List.member mid ids then
                                                    Just ids

                                                else
                                                    Just (mid :: ids)
                                    )
                                    acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    (Mono.collectAnnoMembers monoType)

            pick ids mk =
                case ids of
                    [ only ] ->
                        ( only, mk )

                    _ ->
                        if mk.enabled then
                            List.foldl
                                (\mid ( acc, m ) ->
                                    let
                                        ( key, m1 ) =
                                            MonoKeys.memberKey s.registry mid m
                                    in
                                    ( ( key, mid ) :: acc, m1 )
                                )
                                ( [], mk )
                                ids
                                |> Tuple.mapFirst (\keyed -> List.minimum keyed |> Maybe.map Tuple.second |> Maybe.withDefault 0)

                        else
                            ( List.minimum ids |> Maybe.withDefault 0, mk )

            ( chosen, ties, mkFinal ) =
                Dict.foldl
                    (\raw ids ( acc, n, mk ) ->
                        let
                            ( mid, mk1 ) =
                                pick ids mk
                        in
                        ( Dict.insert raw mid acc
                        , if List.length ids > 1 then
                            n + 1

                          else
                            n
                        , mk1
                        )
                    )
                    ( Dict.empty, 0, s.monoKeys )
                    idsByRaw
        in
        ( ( chosen, ties ), { s | monoKeys = mkFinal } )


{-| Returns how many lambda families hold two or more member ids
(`LssMemberTable.familyOf`): the source-lambda instances that capture signatures
split (plans/lss-capture-qualified-members.md).
-}
capFamiliesSplit : Engine.LssMemberTable -> Int
capFamiliesSplit table =
    Kv.foldUnordered (\_ fam acc -> Dict.update fam (\n -> Just (Maybe.withDefault 0 n + 1)) acc) Dict.empty table.familyOf
        |> Dict.filter (\_ n -> n >= 2)
        |> Dict.size


{-| Returns the node `specializeNode` gives, translating again against the same
store for as long as a recorded read-back of an erased type variable has been
bound since (`staleResidualRead`).

The store only gains bindings during an item, so the next pass reads them. It
has to happen here, with the store in hand, because a later flush round would
start from a fresh store and repeat the same read. When pass `attempt` reaches
`maxSaturationPasses` with a stale read left, the result is an `EngineBug`.
Specs enqueued by an earlier pass remain, and pruning drops any that nothing
references.

-}
specializeNodeSaturating : Int -> Name -> Name -> ModuleName.Canonical -> TOpt.Node TypeIds.MVarId -> Mono.MonoType -> S -> Result Failure ( Mono.MonoNode, S )
specializeNodeSaturating attempt reqName name home node monoType s =
    case specializeNode reqName name home node monoType s of
        ( monoNode, s1 ) ->
            if not (staleResidualRead s1) then
                Ok ( monoNode, s1 )

            else if attempt >= maxSaturationPasses then
                Err
                    (EngineBug
                        ("MONO_029 stale-read saturation exceeded "
                            ++ String.fromInt maxSaturationPasses
                            ++ " passes for "
                            ++ name
                            ++ " — residual reads keep preceding their bindings"
                        )
                    )

            else
                specializeNodeSaturating (attempt + 1) reqName name home node monoType (Engine.clearResidualReads s1)


{-| The most translation passes `specializeNodeSaturating` makes for one item.
-}
maxSaturationPasses : Int
maxSaturationPasses =
    5


{-| Returns the node for one spec of the global `name` of `home` at `monoType`,
by the kind of the global's node. `reqName` is the name of the global the spec
demands: `name` itself, or the global whose link led here.

A definition is translated by `defineFrom`; a constructor, enum or box by
`Translate`, with its tag from `CtorTag.effective`, a box being a one-field
constructor with tag 0. A cycle is translated for the member the spec demands,
`reqName` rather than `name`. A port goes to `portNode`. A link is followed to its target. A link to a global with no node
becomes a `MonoExtern`, and an effect manager a
`MonoManagerLeaf` named after its module.

-}
specializeNode : Name -> Name -> ModuleName.Canonical -> TOpt.Node TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
specializeNode reqName name home node monoType s =
    case node of
        TOpt.Define expr _ meta ->
            defineFrom meta.tipe expr monoType s

        TOpt.TrackedDefine _ expr _ meta ->
            defineFrom meta.tipe expr monoType s

        TOpt.Ctor index arity canType ->
            Translate.specializeCtorViaScheme home name (CtorTag.effective home name index) arity canType monoType s

        TOpt.Enum index canType ->
            Translate.enumNode home name (CtorTag.effective home name index) canType monoType s

        TOpt.Box canType ->
            -- A box is a one-field constructor with tag 0.
            Translate.specializeCtorViaScheme home name 0 1 canType monoType s

        TOpt.Link linkedGlobal ->
            case Engine.nodeOf linkedGlobal s.env of
                Nothing ->
                    ( Mono.MonoExtern monoType, s )

                Just linkedNode ->
                    case linkedGlobal of
                        TOpt.Global linkedHome linkedName ->
                            specializeNode reqName linkedName linkedHome linkedNode monoType s

        TOpt.Manager ->
            ( Mono.MonoManagerLeaf home monoType, s )

        TOpt.Cycle _ valueDefs funcDefs _ ->
            -- `name` is the cycle's own; the member demanded is `reqName`.
            Translate.specializeCycle reqName valueDefs funcDefs monoType s

        TOpt.PortIncoming meta ->
            portNode True home name meta.tipe monoType s

        TOpt.PortOutgoing meta ->
            portNode False home name meta.tipe monoType s


{-| Returns the node of the port `name` of `home` demanded at the function type
`monoType`, by `Translate.specializePort`. A port's type is a function of one
argument (Canonicalize/Effects), and its arrows are classified one argument per
stage, so any other demand is an engine bug and aborts the build.
-}
portNode : Bool -> ModuleName.Canonical -> Name -> Can.Type TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
portNode incoming home name canType monoType s =
    case monoType of
        Mono.MFunction _ [ paramType ] resultType ->
            Translate.specializePort incoming home name canType monoType (Hash.value paramType) (Hash.value resultType) s

        _ ->
            ( Engine.crashFailure
                (EngineBug
                    ("port '"
                        ++ Name.toElmString name
                        ++ "' must have a single-parameter function type; got "
                        ++ Mono.monoTypeToDebugString monoType
                    )
                )
            , s
            )


{-| Returns the node of the global `name` of `home` and its annotation variable
ids (`nodeAnnotationIds`), memoized per global id in `nodeResolution`, which
`resetItem` keeps, so every spec of a global after the first reuses them. A
global that `env.globalIds` does not number has no node, so its resolution is
empty and is not memoized.
-}
resolveGlobalNode : ModuleName.Canonical -> Name -> S -> ( Engine.NodeResolution, S )
resolveGlobalNode home name s =
    case GlobalIds.idOf (Mono.Global home name) s.env.globalIds of
        Nothing ->
            ( { node = Nothing, annIds = EverySet.empty }, s )

        Just gid ->
            case Array.get gid s.nodeResolution of
                Just (Just resolution) ->
                    ( resolution, s )

                _ ->
                    let
                        node =
                            Engine.nodeOfId gid s.env

                        annIds =
                            case node of
                                Just n ->
                                    nodeAnnotationIds s.env 8 n

                                Nothing ->
                                    EverySet.empty

                        resolution =
                            { node = node, annIds = annIds }
                    in
                    ( resolution, { s | nodeResolution = arraySetGrowing gid (Just resolution) s.nodeResolution } )


{-| Returns the ids of the type variables in the types of `node`: its
annotation, the types of every member of a cycle, and those of a link's target,
following at most `depth` links. A kernel or effect manager has none.
-}
nodeAnnotationIds : Engine.Env -> Int -> TOpt.Node TypeIds.MVarId -> EverySet.EverySet Int Int
nodeAnnotationIds env depth node =
    let
        fromCans ts =
            EverySet.fromList identity (List.map Id.toComparable (List.foldl (\t acc -> KernelAbi.freeVarIds t acc) [] ts))

        defType def =
            case def of
                TOpt.Def _ _ _ t ->
                    t

                TOpt.TailDef _ _ _ _ t _ ->
                    t
    in
    case node of
        TOpt.Define _ _ meta ->
            fromCans [ meta.tipe ]

        TOpt.TrackedDefine _ _ _ meta ->
            fromCans [ meta.tipe ]

        TOpt.Cycle _ valueDefs funcDefs _ ->
            fromCans (List.map (\( _, vexpr ) -> TOpt.typeOf vexpr) valueDefs ++ List.map defType funcDefs)

        TOpt.PortIncoming meta ->
            fromCans [ meta.tipe ]

        TOpt.PortOutgoing meta ->
            fromCans [ meta.tipe ]

        TOpt.Ctor _ _ canType ->
            fromCans [ canType ]

        TOpt.Enum _ canType ->
            fromCans [ canType ]

        TOpt.Box canType ->
            fromCans [ canType ]

        TOpt.Link target ->
            if depth <= 0 then
                EverySet.empty

            else
                case Engine.nodeOf target env of
                    Just targetNode ->
                        nodeAnnotationIds env (depth - 1) targetNode

                    Nothing ->
                        EverySet.empty

        _ ->
            EverySet.empty


{-| Returns a `MonoDefine` of `expr` at `demand`. The definition's annotation is
unified with `demand` first (`Translate.demandUnifyRoot`), so the body is read
at that instantiation, and the node's type is the translated body's type.
-}
defineFrom : Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> S -> ( Mono.MonoNode, S )
defineFrom annCanType expr demand s =
    case Translate.demandUnifyRoot annCanType demand expr s of
        s1 ->
            case Translate.translate expr s1 of
                ( monoExpr, s2 ) ->
                    ( Mono.MonoDefine monoExpr (Mono.typeOf monoExpr), s2 )


{-| Tells whether a spec of `node` can be translated again with a joined stored
type: true for definitions, cycles, ports and links, false for constructors,
enums, boxes, kernels and effect managers.

A node of the second kind has no body that reads lambda sets, and its registry
type is left as it was stored. A link is accepted whatever its target; links lead
to cycles and, for an effect module's `command` and `subscription`, to its
manager.

-}
nodeSupportsRetranslation : TOpt.Node TypeIds.MVarId -> Bool
nodeSupportsRetranslation node =
    case node of
        TOpt.Define _ _ _ ->
            True

        TOpt.TrackedDefine _ _ _ _ ->
            True

        TOpt.Cycle _ _ _ _ ->
            True

        TOpt.PortIncoming _ ->
            True

        TOpt.PortOutgoing _ ->
            True

        TOpt.Link _ ->
            True

        _ ->
            False


{-| Tells whether `nd` is a kernel alias, a definition whose whole body is a
kernel reference (following links), whose kernel has a `TypeFaithful` fact that
`KernelSetFacts.licenseApplies` accepts at the reference's type.

At such a node `processItem` lets a stored set replace a ⊤ that the join
produced. The alias adds no members of its own, and the license says the kernel
makes no function values beyond those its type passes through, so the stored
set is taken as complete.

-}
licensedKernelAliasNode : TOpt.Node TypeIds.MVarId -> S -> Bool
licensedKernelAliasNode nd s =
    let
        licensed kPrefix kHome kName kMeta =
            case KernelSetFacts.factFor kPrefix kHome kName of
                Just (KernelSetFacts.TypeFaithful license) ->
                    KernelSetFacts.licenseApplies (Engine.isScalarVar s) license kMeta.tipe

                _ ->
                    False
    in
    case nd of
        TOpt.Define (TOpt.VarKernel _ kPrefix kHome kName kMeta) _ _ ->
            licensed kPrefix kHome kName kMeta

        TOpt.TrackedDefine _ (TOpt.VarKernel _ kPrefix kHome kName kMeta) _ _ ->
            licensed kPrefix kHome kName kMeta

        TOpt.Link target ->
            case Engine.nodeOf target s.env of
                Just nd2 ->
                    licensedKernelAliasNode nd2 s

                Nothing ->
                    False

        _ ->
            False


{-| Returns the state with `monoNode` stored as the node of `specId` and the
item closed: no global or spec is current,
and `qLog` is empty; with `names.monoKeys` on the item's record is taken
(`MonoKeys.endItem`). First the item's read-backs are replayed
(`Store.rezonkSettled`) and its constraints checked against the store
(`Store.qShadowCensus`); both only add to the census, and both must run now,
since the next item starts with a fresh store.
-}
finishNode : Mono.SpecId -> Mono.MonoNode -> S -> S
finishNode specId monoNode s =
    let
        -- Before `itemAux` is changed below: the replay reads its logs.
        sSettled =
            Store.rezonkSettled s

        sQ =
            Store.qShadowCensus sSettled

        aux =
            sQ.itemAux
    in
    -- With names.monoKeys on, the item's stable record is taken here (NAME_002).
    MonoKeys.endItem specId
        monoNode
        { sQ
            | nodes = arraySetGrowing specId (Just monoNode) sQ.nodes
            , currentGlobal = Nothing

            -- So a member minted between items is not qualified by this spec.
            , itemAux = { aux | currentSpecId = Nothing, qLog = [] }
        }


{-| Tells whether a read-back recorded in this item, which gave an erased type
variable, has since been bound, so that translating again against the same
store would read it bound.

A read recorded by Point counts when the variable is now bound (`varResolvedNow`)
and is still equivalent to the item memo's Point for its MVarId. A Point not
equivalent to the memo's, such as one loaded for a single call site, does not
count. A read recorded by MVarId counts when the memo now holds a bound Point
for it.

-}
staleResidualRead : S -> Bool
staleResidualRead s =
    List.any (staleVarRead s) s.itemAux.ecoResidualReads
        || List.any
            (\key ->
                case Dict.get key s.memo of
                    Just pt ->
                        varResolvedNow s.store pt

                    Nothing ->
                        False
            )
            s.itemAux.ecoResidualKeyReads


{-| Tells whether the read of `var` counts as stale, as `staleResidualRead`
describes for reads recorded by Point.
-}
staleVarRead : S -> Vars.Variable -> Bool
staleVarRead s var =
    varResolvedNow s.store var
        && (case Maybe.andThen identity (Array.get (Engine.pointKey var) s.revMemo) of
                Nothing ->
                    False

                Just mid ->
                    case Dict.get (Engine.mvarIdKey mid) s.memo of
                        Nothing ->
                            False

                        Just memoPoint ->
                            let
                                ( _, eq ) =
                                    UF.equivalent memoPoint var s.store
                            in
                            eq
           )


{-| Tells whether `var` is bound in `store`: to a structure, an alias, or the
`number` super type, flexible or rigid.
-}
varResolvedNow : IO.State -> Vars.Variable -> Bool
varResolvedNow store var =
    let
        ( _, desc ) =
            UF.get var store
    in
    case desc.content of
        Vars.Structure _ ->
            True

        Vars.Alias _ _ _ _ ->
            True

        Vars.FlexSuper Vars.Number _ ->
            True

        Vars.RigidSuper Vars.Number _ ->
            True

        _ ->
            False


{-| Tells whether a node has been stored for `specId`.
-}
nodeAlreadyDone : Mono.SpecId -> S -> Bool
nodeAlreadyDone specId s =
    case Array.get specId s.nodes of
        Just (Just _) ->
            True

        _ ->
            False



-- ====== ASSEMBLY ======


{-| Returns the unpruned graph of the drained state, with `mainSpecId` as its
main, `flagsDecoderSpecId` as its flags init and `flagsType` as its host flags'
type.

The call edges of a node are the specs it references, and a node that
references a kernel of the `Debug` module is marked as having effects. Every
referenced spec, and main, is marked as used as a value. The registry keeps only
its reverse mapping, and `ctorShapes` is left empty. `lssMemberKinds`, member id
to full key, is filled only with `lss.report`. `lssBlockedMembers` are the ids
the μ-tie reused.

-}
assembleRawGraph : S -> Mono.SpecId -> Maybe Mono.SpecId -> Maybe Mono.MonoType -> Mono.MonoGraph
assembleRawGraph s mainSpecId flagsDecoderSpecId flagsType =
    let
        nextId : Int
        nextId =
            s.registry.nextId

        -- Every created spec has a node (MONO_017), so `nodes` already reaches `nextId`.
        nodesArray : Array (Maybe Mono.MonoNode)
        nodesArray =
            s.nodes

        ( callEdgesArray, specHasEffects, specValueUsed ) =
            Array.foldl
                (\maybeNode ( specId, ( edgesAcc, effectsAcc, valueUsedAcc ) ) ->
                    case maybeNode of
                        Nothing ->
                            ( specId + 1, ( edgesAcc, effectsAcc, valueUsedAcc ) )

                        Just node ->
                            let
                                ( neighbors, hasEffects ) =
                                    collectEdgesAndEffectsFromNode node

                                newEdges =
                                    Array.set specId (Just neighbors) edgesAcc

                                newEffects =
                                    if hasEffects then
                                        BitSet.insertGrowing specId effectsAcc

                                    else
                                        effectsAcc

                                newValueUsed =
                                    List.foldl (\calleeId acc -> BitSet.insertGrowing calleeId acc) valueUsedAcc neighbors
                            in
                            ( specId + 1, ( newEdges, newEffects, newValueUsed ) )
                )
                ( 0, ( Array.repeat nextId Nothing, BitSet.empty, BitSet.empty ) )
                nodesArray
                |> Tuple.second

        valueUsedWithMain : BitSet.BitSet
        valueUsedWithMain =
            BitSet.insertGrowing mainSpecId specValueUsed
    in
    Mono.MonoGraph
        { nodes = nodesArray
        , registry = { nextId = nextId, mapping = Mono.specKeyMapEmpty, reverseMapping = s.registry.reverseMapping, countByGlobal = Kv.empty, symbols = s.registry.symbols }
        , main = Mono.StaticMain mainSpecId
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = s.lambdaCounter
        , callEdges = callEdgesArray
        , specHasEffects = specHasEffects
        , specValueUsed = valueUsedWithMain
        , -- By key, not in the order the solver met them
          -- (plans/incremental-front-end-03-order-free-output.md B4).
          ports = List.sortBy .key s.ports
        , flagsDecoder = flagsDecoderSpecId
        , flagsType = flagsType
        , lssMemberOrigins = buildMemberOrigins s.env s.lssMemberTable
        , lssMemberKinds =
            if s.env.lss.report then
                Kv.foldUnordered (\key mid acc -> Dict.insert mid (Engine.memberKeyToString key) acc) Dict.empty s.lssMemberTable.byKey

            else
                Dict.empty
        , lssBlockedMembers = s.lssMemberTable.muTied
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , repr = Mono.emptyReprInfo
        }


{-| Returns what each member that is not a lambda stands for, by member id, from
its key's form (`Engine.MemberKey`) and its recorded source: a `g|` member is a global, or a
constructor when `globalOrigin` finds one behind it; `c|` a constructor; `k|` a
kernel; `a|` an accessor, named by the rest of its key; `p|` a partial
application. Lambda (`l|`) members, and members whose recorded source is not of
the kind the prefix calls for, are left out.
-}
buildMemberOrigins : Engine.Env -> Engine.LssMemberTable -> Dict.Dict Int Mono.MemberOrigin
buildMemberOrigins env table =
    -- One entry per member id (`byKey` is injective), so the fold order does
    -- not reach the result.
    Kv.foldUnordered
        (\key mid acc ->
            case key of
                Engine.KeyGlobal _ ->
                    globalMemberOrigin env table mid acc

                Engine.KeyGround _ _ ->
                    globalMemberOrigin env table mid acc

                Engine.KeyCtor _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourceGlobal (TOpt.Global home name)) ->
                            Dict.insert mid (Mono.OriginCtor home name) acc

                        _ ->
                            acc

                Engine.KeyKernel _ _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourceKernel ( prefix, home, name )) ->
                            Dict.insert mid (Mono.OriginKernel prefix home name) acc

                        _ ->
                            acc

                Engine.KeyAccessor field ->
                    Dict.insert mid (Mono.OriginAccessor field) acc

                Engine.KeyPap _ _ ->
                    case Kv.get mid table.sources of
                        Just (Engine.SourcePap (TOpt.Global home name) supplied) ->
                            Dict.insert mid (Mono.OriginPap home name supplied) acc

                        _ ->
                            acc

                Engine.KeyLambda _ _ ->
                    acc
        )
        Dict.empty
        table.byKey


{-| Adds the origin of member `mid`, a `g|` member, when its recorded source is
a global: `globalOrigin` of that global.
-}
globalMemberOrigin : Engine.Env -> Engine.LssMemberTable -> Int -> Dict.Dict Int Mono.MemberOrigin -> Dict.Dict Int Mono.MemberOrigin
globalMemberOrigin env table mid acc =
    case Kv.get mid table.sources of
        Just (Engine.SourceGlobal g) ->
            Dict.insert mid (globalOrigin env g) acc

        _ ->
            acc


{-| Returns `OriginCtor` for a global that is a constructor or box, through
links and aliases (`ctorBackedGlobal`), and `OriginGlobal` otherwise.

A constructor can be a `g|` member, not only a `c|` one: a reference to it as
an ordinary global, such as `Just`, is minted under `g|`.

-}
globalOrigin : Engine.Env -> TOpt.Global -> Mono.MemberOrigin
globalOrigin env ((TOpt.Global home name) as g) =
    if ctorBackedGlobal env 8 g then
        Mono.OriginCtor home name

    else
        Mono.OriginGlobal home name


{-| Tells whether `g` is a constructor or box node, following links, and
source definitions (`TrackedDefine`) whose whole body is a reference to another
global or a box, for at most `fuel` steps. An untracked `Define` is a
record-alias constructor or the flags init, neither of which refers to a
constructor.
-}
ctorBackedGlobal : Engine.Env -> Int -> TOpt.Global -> Bool
ctorBackedGlobal env fuel g =
    if fuel <= 0 then
        False

    else
        case Engine.nodeOf g env of
            Just (TOpt.Ctor _ _ _) ->
                True

            Just (TOpt.Box _) ->
                True

            Just (TOpt.Link target) ->
                ctorBackedGlobal env (fuel - 1) target

            Just (TOpt.TrackedDefine _ (TOpt.VarBox _ target _) _ _) ->
                ctorBackedGlobal env (fuel - 1) target

            Just (TOpt.TrackedDefine _ (TOpt.VarGlobal _ target _) _ _) ->
                ctorBackedGlobal env (fuel - 1) target

            _ ->
                False


{-| Returns `rawGraph` pruned and closed by `Prune.pruneUnreachableSpecs`, given
the drained state's type-variable supply and super table.
-}
pruneGraph : S -> Mono.MonoGraph -> Mono.MonoGraph
pruneGraph s rawGraph =
    Prune.pruneUnreachableSpecs
        (State.initMVarEnv s.nextMVarId s.superTable)
        s.env.globalTypeEnv
        rawGraph



-- ====== CALL EDGES AND EFFECTS ======


{-| Returns `acc` with one expression's contribution, as the step of a fold over
every expression of a body: a global reference adds its spec to the edges, and a
reference to a kernel of the `Debug` module sets the effects flag.
-}
collectEdgesAndEffects : Mono.MonoExpr -> ( List Int, Bool ) -> ( List Int, Bool )
collectEdgesAndEffects expr (( edges, effects ) as acc) =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            ( specId :: edges, effects )

        Mono.MonoVarKernel _ _ "Debug" _ _ ->
            ( edges, True )

        _ ->
            acc


{-| Returns the specs a node's body references, with repeats, and whether it
references a kernel of the `Debug` module. A node without a body references
nothing.
-}
collectEdgesAndEffectsFromNode : Mono.MonoNode -> ( List Int, Bool )
collectEdgesAndEffectsFromNode node =
    case node of
        Mono.MonoDefine expr _ ->
            Traverse.foldExpr collectEdgesAndEffects ( [], False ) expr

        Mono.MonoTailFunc _ expr _ ->
            Traverse.foldExpr collectEdgesAndEffects ( [], False ) expr

        Mono.MonoPortIncoming expr _ ->
            Traverse.foldExpr collectEdgesAndEffects ( [], False ) expr

        Mono.MonoPortOutgoing expr _ ->
            Traverse.foldExpr collectEdgesAndEffects ( [], False ) expr

        _ ->
            ( [], False )



-- ====== HELPERS ======


{-| Returns the same global as a `Mono.Global`.
-}
toptToMonoGlobal : TOpt.Global -> Mono.Global
toptToMonoGlobal (TOpt.Global home name) =
    Mono.Global home name


{-| Returns `arr` with `value` at `index`, padded with `Nothing` first when the
array is too short.
-}
arraySetGrowing : Int -> Maybe a -> Array (Maybe a) -> Array (Maybe a)
arraySetGrowing index value arr =
    let
        len =
            Array.length arr
    in
    if index < len then
        Array.set index value arr

    else
        Array.set index value (Array.append arr (Array.repeat (index - len + 1) Nothing))
