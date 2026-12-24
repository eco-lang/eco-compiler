module Compiler.Monomorphize.Solver.StaleCheck exposing
    ( startItem, discardPass, commit, report
    , inject, pruneDeadMembers, mentionsOpen
    , liveMemberSet, directMembers, closeMembers, showType
    )

{-| The stale-demand check of the solver engine and its probes
(plans/incremental-front-end-05-skip-global-phase.md, step M-1). Test only: with
`Config.TestConfig` at its defaults nothing here does any work.

The solver's output must not depend on the order it takes its work items in
(MONO\_039). One way it could is a _stale demand_: a translation of a spec that is
later superseded by another translation of it, or a saturation pass that is
discarded, has already demanded other specs, and what it demanded stays in
their stored types. With `test.staleCheck` on, the engine logs every demand
(`Engine.StaleLog`), and `report` counts at the end of the drain what no final
translation of a reachable spec accounts for. The counts go to the `NAMES` line
of `--stats` as `sd...`, with example rows in the names dump. These must be 0:

  - `sdRetransChecked`: specs translated more than once (MONO\_040), and
    `sdMultiIn`, `sdGrew`, the same seen from the stored types.
  - `sdEndUncSup`, `sdEndUncDead`: demands of a superseded or unreachable
    translation that the final demands of the same spec do not cover.
  - `sdEndNoFinal`, `sdSupOnlyLive`: reachable specs no final translation
    demands.
  - `sdSccCand`: reachable specs whose stored type has `Int` where every demand
    from outside the spec's own cycle has an open number.
  - `sdInNotKey`, `sdSetCand`, `sdDemandNotKey`: specs translated from, or
    demanded at, a type with another key than the one they were filed under.

`test.inject` breaks the bookkeeping or the solver on purpose, to show that the
counts can be other than 0.


# The log

@docs startItem, discardPass, commit, report


# Probes

@docs inject, pruneDeadMembers, mentionsOpen
@docs liveMemberSet, directMembers, closeMembers, showType

-}

import Array
import Bitwise
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Data.BitSet as BitSet
import Dict
import Hash
import Kv



{-| Notes that a translation of `specId` starts from the stored type `stored`.
-}
startItem : Mono.SpecId -> Mono.MonoType -> Engine.StaleLog -> Engine.StaleLog
startItem specId stored l =
    if l.on then
        { l | curWrites = [], reads = Dict.empty, ins = Dict.update specId (\v -> Just (stored :: Maybe.withDefault [] v)) l.ins }

    else if l.facts then
        { l | curWrites = [], reads = Dict.empty }

    else
        l


{-| Files the demands made so far in the current item, whose translation pass is
discarded (`Monomorphize.specializeNodeSaturating`), as demands that are never
final.
-}
discardPass : Maybe Mono.SpecId -> Engine.StaleLog -> Engine.StaleLog
discardPass currentSpecId l =
    let
        from =
            Maybe.withDefault -1 currentSpecId
    in
    { l
        | cur = []
        , satDiscarded = l.satDiscarded + List.length l.cur
        , all = List.foldl (\( t, d ) acc -> { from = from, serial = -2, target = t, tipe = d } :: acc) l.all l.cur
    }


{-| The log after the translation of `specId` produced `monoNode`: its demands are
compared with those of its previous translation, if any, and become its latest.
-}
commit : Mono.SpecId -> Mono.MonoNode -> S -> Engine.StaleLog
commit specId monoNode s =
    let
        l =
            s.staleLog
    in
    if not l.on then
        if l.facts then
            { l
                | curWrites = []
                , writes =
                    if List.isEmpty l.curWrites then
                        l.writes

                    else
                        Dict.insert specId l.curWrites l.writes
                , reads = Dict.empty
                , readsOf =
                    if Dict.isEmpty l.reads then
                        l.readsOf

                    else
                        Dict.insert specId (Dict.keys l.reads) l.readsOf
            }

        else
            l

    else
        let
            newD =
                l.cur

            serial =
                l.serial + 1

            newJ =
                joinByTarget newD Dict.empty

            ( ( unc, noT ), ex ) =
                case Dict.get specId l.last of
                    Nothing ->
                        ( ( 0, 0 ), [] )

                    Just oldD ->
                        List.foldl
                            (\( t, d ) ( ( u, n ), e ) ->
                                case Dict.get t newJ of
                                    Nothing ->
                                        ( ( u + 1, n + 1 ), (example s "retrans-notarget" specId t d Nothing ++ sameGlobal s t newD) :: e )

                                    Just j ->
                                        if covers j d then
                                            ( ( u, n ), e )

                                        else
                                            ( ( u + 1, n ), example s "retrans-uncovered" specId t d (Just j) :: e )
                            )
                            ( ( 0, 0 ), [] )
                            oldD

            isRetrans =
                Dict.member specId l.last
        in
        { l
            | cur = []
            , curWrites = []
            , writes = Dict.insert specId l.curWrites l.writes
            , reads = Dict.empty
            , readsOf = Dict.insert specId (Dict.keys l.reads) l.readsOf
            , last = Dict.insert specId newD l.last
            , serialOf = Dict.insert specId serial l.serialOf
            , serial = serial
            , all =
                let
                    -- Positive control (`test.inject` bit 1): the accounting fault that every
                    -- translation is logged as superseded; the root demands stay final.
                    logged =
                        if Bitwise.and s.env.test.inject 1 /= 0 then
                            -4

                        else
                            serial
                in
                List.foldl (\( t, d ) acc -> { from = specId, serial = logged, target = t, tipe = d } :: acc) l.all newD
            , actuals = Dict.update specId (\v -> Just (Mono.nodeType monoNode :: Maybe.withDefault [] v)) l.actuals
            , checked =
                if isRetrans then
                    l.checked + 1

                else
                    l.checked
            , uncovered = l.uncovered + unc
            , uncoveredNoTarget = l.uncoveredNoTarget + noT
            , uncoveredRetrans =
                if unc > 0 then
                    l.uncoveredRetrans + 1

                else
                    l.uncoveredRetrans
            , examples =
                List.take 200
                    ((if isRetrans then
                        List.map (\( t, d ) -> "stale retr-old-demand " ++ specName s specId ++ " -> " ++ specName s t ++ " " ++ showType d) (Maybe.withDefault [] (Dict.get specId l.last))
                            ++ List.map (\( t, d ) -> "stale retr-new-demand " ++ specName s specId ++ " -> " ++ specName s t ++ " " ++ showType d) newD
                            ++ List.map (\t -> "stale retr-old-result " ++ specName s specId ++ " " ++ showType t) (Maybe.withDefault [] (Dict.get specId l.actuals))
                            ++ [ "stale retr-new-result " ++ specName s specId ++ " " ++ showType (Mono.nodeType monoNode) ]
                            ++ List.map (\t -> "stale retr-in " ++ specName s specId ++ " " ++ showType t) (Maybe.withDefault [] (Dict.get specId l.ins))
                            ++ [ "stale retranslated " ++ specName s specId ++ " stored=" ++ Maybe.withDefault "-" (Maybe.map (\( _, ty ) -> showType ty) (Registry.lookupSpecKey specId s.registry)) ]

                      else
                        []
                     )
                        ++ ex
                        ++ l.examples
                    )
        }


{-| The positive control for lambda sets (`test.inject` bit 2): after the first translation of a
spec, the stored type of each spec it demanded gets one more member in every lambda set, as if a
superseded translation had joined a wider set, and that spec is marked dirty.
-}
inject : Mono.SpecId -> S -> S
inject specId s =
    if not s.staleLog.on || Bitwise.and s.env.test.inject 2 == 0 || Dict.member specId s.staleLog.last then
        s

    else
        List.foldl
            (\( t, d ) sAcc ->
                case ( Array.get t sAcc.registry.reverseMapping, List.minimum (Mono.collectAnnoMembers d), Kv.foldUnordered (\_ mid acc -> max mid acc) 0 sAcc.lssMemberTable.byKey ) of
                    ( Just (Just ( g, stored )), Just _, extra ) ->
                        let
                            wide =
                                addMember extra stored

                            reg =
                                sAcc.registry

                            l0 =
                                sAcc.staleLog
                        in
                        if wide == stored then
                            sAcc

                        else
                            Engine.markDirty t
                                { reg | reverseMapping = Array.set t (Just ( g, wide )) reg.reverseMapping }
                                { sAcc | staleLog = { l0 | injectedSets = l0.injectedSets + 1, all = { from = specId, serial = -3, target = t, tipe = addMember extra d } :: l0.all } }

                    _ ->
                        sAcc
            )
            s
            s.staleLog.cur


addMember : Int -> Mono.MonoType -> Mono.MonoType
addMember m t =
    let
        go h =
            addMember m (Hash.value h)
    in
    case t of
        Mono.MFunction anno args r ->
            Mono.mFunction
                (case anno of
                    Mono.LSet xs ->
                        if List.member m xs then
                            anno

                        else
                            Mono.LSet (List.sort (m :: xs))

                    _ ->
                        anno
                )
                (List.map go args)
                (go r)

        Mono.MList x ->
            Mono.mList (go x)

        Mono.MCustom h n args ->
            Mono.mCustom h n (List.map go args)

        _ ->
            t


{-| The end-of-drain stale-demand census and example rows.

A demand is _final_ when it is a root demand or was made by the latest translation of its
demander, and _final-live_ when its demander is also reachable from the roots. For each live
spec, every demand ever joined into it that is not final-live must be covered by the join of its
final-live demands (`sdEndUnc*` counts those that are not). `sdSupOnly` counts specs that only
superseded translations demanded (`sdSupOnlyLive` of them reachable); `sdDead` the specs with a
node that the roots do not reach; `sdCompUnc` the earlier node types of a live spec not covered
by its final node type joined with its final-live demands.
-}
report : List Mono.SpecId -> BitSet.BitSet -> S -> ( Dict.Dict String Int, List String )
report roots live s =
    let
        l =
            s.staleLog

        isFinal d =
            d.from < 0 || Dict.get d.from l.serialOf == Just d.serial

        isLive sid =
            sid < 0 || BitSet.member sid live

        isFinalLive d =
            isFinal d && isLive d.from

        jFinal =
            List.foldl
                (\d acc ->
                    if isFinalLive d then
                        joinInto d.target d.tipe acc

                    else
                        acc
                )
                Dict.empty
                l.all

        finalTargets =
            List.foldl
                (\d acc ->
                    if isFinal d then
                        Dict.insert d.target () acc

                    else
                        acc
                )
                Dict.empty
                l.all

        allTargets =
            List.foldl (\d acc -> Dict.insert d.target () acc) Dict.empty l.all

        supOnly =
            Dict.filter (\t _ -> not (Dict.member t finalTargets)) allTargets

        supOnlyLive =
            Dict.filter (\t _ -> isLive t) supOnly

        ( ( uncSup, uncDead, noFinal ), ( uncSpecs, ex ) ) =
            List.foldl
                (\d ( ( a, b, c ), ( sp, e ) ) ->
                    if isFinalLive d || not (isLive d.target) then
                        ( ( a, b, c ), ( sp, e ) )

                    else
                        case Dict.get d.target jFinal of
                            Nothing ->
                                ( ( a, b, c + 1 ), ( Dict.insert d.target () sp, example s "end-nofinal" d.from d.target d.tipe Nothing :: e ) )

                            Just j ->
                                if covers j d.tipe then
                                    ( ( a, b, c ), ( sp, e ) )

                                else if isLive d.from then
                                    ( ( a + 1, b, c ), ( Dict.insert d.target () sp, example s "end-superseded" d.from d.target d.tipe (Just j) :: e ) )

                                else
                                    ( ( a, b + 1, c ), ( Dict.insert d.target () sp, example s "end-dead" d.from d.target d.tipe (Just j) :: e ) )
                )
                ( ( 0, 0, 0 ), ( Dict.empty, [] ) )
                l.all

        liveNoFinal =
            Dict.foldl
                (\t _ n ->
                    if isLive t && not (Dict.member t jFinal) && not (List.member t roots) then
                        n + 1

                    else
                        n
                )
                0
                allTargets

        compUnc =
            Dict.foldl
                (\t types n ->
                    case types of
                        latest :: olds ->
                            if isLive t then
                                let
                                    base =
                                        case Dict.get t jFinal of
                                            Just j ->
                                                Tuple.second (Registry.joinStored latest j)

                                            Nothing ->
                                                latest
                                in
                                n + List.length (List.filter (\o -> not (covers base o)) olds)

                            else
                                n

                        [] ->
                            n
                )
                0
                l.actuals

        ( dead, nodesWith ) =
            Array.foldl
                (\n ( i, ( dd, w ) ) ->
                    ( i + 1
                    , case n of
                        Just _ ->
                            ( if BitSet.member i live then
                                dd

                              else
                                dd + 1
                            , w + 1
                            )

                        Nothing ->
                            ( dd, w )
                    )
                )
                ( 0, ( 0, 0 ) )
                s.nodes
                |> Tuple.second

        census =
            Dict.fromList
                [ ( "sdItems", l.serial )
                , ( "sdDemands", List.length l.all )
                , ( "sdRetransChecked", l.checked )
                , ( "sdRetransUnc", l.uncovered )
                , ( "sdRetransUncNoTarget", l.uncoveredNoTarget )
                , ( "sdRetransWithUnc", l.uncoveredRetrans )
                , ( "sdSupOnly", Dict.size supOnly )
                , ( "sdSupOnlyLive", Dict.size supOnlyLive )
                , ( "sdDead", dead )
                , ( "sdNodes", nodesWith )
                , ( "sdEndUncSup", uncSup )
                , ( "sdEndUncDead", uncDead )
                , ( "sdEndNoFinal", noFinal )
                , ( "sdEndUncSpecs", Dict.size uncSpecs )
                , ( "sdLiveNoFinal", liveNoFinal )
                , ( "sdCompUnc", compUnc )
                , ( "sdSccCand", sccCand )
                , ( "sdSccInternalOnly", sccInternal )
                , ( "sdSccs", sccCount )
                , ( "sdSatDiscarded", l.satDiscarded )
                , ( "sdGrew", List.length l.grew )
                , ( "sdInjectedSets", l.injectedSets )
                , ( "sdInNotKey", List.length inNotKey )
                , ( "sdSetCand", List.length (List.filter (\( i, _, _ ) -> Dict.member i setCand) inNotKey) )
                , ( "sdDemandNotKey", Dict.size demandNotKey )
                , ( "sdVarSharing", Dict.size varSharing )
                , ( "sdMultiIn", Dict.foldl (\i ts n -> if isLive i && List.length ts > 1 then n + 1 else n) 0 l.ins )
                , ( "sdMembers", Kv.size s.lssMemberTable.byKey )
                , ( "sdLiveMembers", Dict.size liveMembers )
                , ( "sdDeadMembers", Kv.foldUnordered (\_ mid n -> if Dict.member mid liveMembers then n else n + 1) 0 s.lssMemberTable.byKey )
                , ( "sdDeadMuTied", Dict.foldl (\mid _ n -> if Dict.member mid liveMembers then n else n + 1) 0 s.lssMemberTable.muTied )
                , ( "sdFamilies", s.lssMemberTable.familyCount )
                , ( "sdLiveFamilies", Dict.size (Kv.foldUnordered (\mid fam acc -> if Dict.member mid liveMembers then Dict.insert fam () acc else acc) Dict.empty s.lssMemberTable.familyOf) )
                ]

        liveMembers =
            liveMemberSet live s

        -- Lambda sets (and everything else the spec key sees): the key each spec was filed under
        -- is the one thing every demand on it agrees on, inside its own cycle or not. A live
        -- spec whose final translation started from a type with another key took something in
        -- that is not in its demands (`inNotKey`); `setCand` are those with a lambda set wider
        -- than the join of all final live demands.
        filed =
            List.foldl (\( Mono.SpecKey _ t, i ) acc -> Dict.insert i t acc) Dict.empty (Mono.specKeyMapToList s.registry.mapping)

        inNotKey =
            Dict.foldl
                (\i ts acc ->
                    case ( ts, Dict.get i filed ) of
                        ( t :: _, Just k ) ->
                            if isLive i && not (sameKey t k) then
                                ( i, t, k ) :: acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
                l.ins

        setCand =
            Dict.fromList
                (List.filterMap
                    (\( i, t, k ) ->
                        if Tuple.first (Mono.joinAnnotationsChanged k t) then
                            Just ( i, () )

                        else
                            Nothing
                    )
                    inNotKey
                )

        demandNotKey =
            List.foldl
                (\d acc ->
                    case Dict.get d.target filed of
                        Just k ->
                            if sameKey d.tipe k then
                                acc

                            else
                                Dict.insert d.target () acc

                        Nothing ->
                            acc
                )
                Dict.empty
                l.all

        varSharing =
            List.foldl
                (\d ( firsts, acc ) ->
                    let
                        p =
                            varPattern d.tipe
                    in
                    case Dict.get d.target firsts of
                        Nothing ->
                            ( Dict.insert d.target p firsts, acc )

                        Just q ->
                            if p == q || not (isLive d.target) then
                                ( firsts, acc )

                            else
                                ( firsts, Dict.insert d.target ( q, p ) acc )
                )
                ( Dict.empty, Dict.empty )
                l.all
                |> Tuple.second

        growRows =
            List.map
                (\g -> "stale grew " ++ specName s g.target ++ " from=" ++ specName s g.from ++ " old=" ++ showType g.old ++ " demand=" ++ showType g.demand ++ " new=" ++ showType g.new ++ " key=" ++ Maybe.withDefault "-" (Maybe.map showType (Dict.get g.target filed)))
                (List.take 100 l.grew)
                ++ List.map (\( i, t, k ) -> "stale in-not-key " ++ specName s i ++ " in=" ++ showType t ++ " key=" ++ showType k) (List.take 100 inNotKey)
                ++ List.map (\( i, ( p, q ) ) -> "stale var-sharing " ++ specName s i ++ " " ++ String.join "," (List.map String.fromInt p) ++ " | " ++ String.join "," (List.map String.fromInt q)) (List.take 100 (Dict.toList varSharing))

        -- The reference join without demands made from inside the target's own
        -- strongly connected component of the final, live demand graph.
        finalLive =
            List.filter isFinalLive l.all

        succs =
            List.foldl
                (\d acc ->
                    if d.from >= 0 then
                        Dict.update d.from (\v -> Just (d.target :: Maybe.withDefault [] v)) acc

                    else
                        acc
                )
                Dict.empty
                finalLive

        preds =
            List.foldl
                (\d acc ->
                    if d.from >= 0 then
                        Dict.update d.target (\v -> Just (d.from :: Maybe.withDefault [] v)) acc

                    else
                        acc
                )
                Dict.empty
                finalLive

        comp =
            components succs preds

        jExt =
            List.foldl
                (\d acc ->
                    if d.from < 0 || Dict.get d.from comp /= Dict.get d.target comp then
                        joinInto d.target d.tipe acc

                    else
                        acc
                )
                Dict.empty
                finalLive

        ( ( sccCand, sccInternal ), sccRows ) =
            Array.foldl
                (\e ( i, acc ) ->
                    ( i + 1
                    , case e of
                        Just ( _, stored ) ->
                            if not (BitSet.member i live) || List.member i roots then
                                acc

                            else
                                let
                                    ( ( c, n ), rows ) =
                                        acc
                                in
                                case Dict.get i jExt of
                                    Just j ->
                                        if Tuple.first (Mono.joinNumbersChanged j stored) then
                                            ( ( c + 1, n ), ("stale scc-candidate " ++ specName s i ++ " stored=" ++ showType stored ++ " ext=" ++ showType j) :: rows )

                                        else
                                            acc

                                    Nothing ->
                                        ( ( c, n + 1 ), rows )

                        Nothing ->
                            acc
                    )
                )
                ( 0, ( ( 0, 0 ), [] ) )
                s.registry.reverseMapping
                |> Tuple.second

        sccCount =
            Dict.foldl (\_ c acc -> Dict.insert c () acc) Dict.empty comp |> Dict.size

        deadMemberRows =
            Kv.foldUnordered
                (\key mid acc ->
                    if Dict.member mid liveMembers then
                        acc

                    else
                        ("stale deadmember " ++ String.fromInt mid ++ " " ++ Engine.memberKeyToString key) :: acc
                )
                []
                s.lssMemberTable.byKey
                |> List.sort
                |> List.take 200

        supRows =
            List.map (\t -> "stale suponly target=" ++ specName s t ++ (if isLive t then " LIVE" else " dead")) (List.take 100 (Dict.keys supOnly))
    in
    ( census, List.reverse l.examples ++ List.take 200 ex ++ growRows ++ supRows ++ List.take 200 sccRows ++ deadMemberRows )


{-| The probe `test.pruneDead`: the member table restricted to the members live specs reference
(`liveMemberSet`), as if no dead spec or superseded translation had minted anything.
-}
pruneDeadMembers : BitSet.BitSet -> S -> S
pruneDeadMembers live s =
    let
        liveM =
            liveMemberSet live s

        keepK kv =
            Kv.foldUnordered (\k v acc -> if Dict.member k liveM then Kv.insert k v acc else acc) Kv.empty kv

        t =
            s.lssMemberTable
    in
    { s
        | lssMemberTable =
            { t
                | byKey = Kv.foldUnordered (\k mid acc -> if Dict.member mid liveM then Kv.insert k mid acc else acc) Kv.empty t.byKey
                , sources = keepK t.sources
                , lambdaQualified = keepK t.lambdaQualified
                , muTied = Dict.filter (\mid _ -> Dict.member mid liveM) t.muTied
                , familyOf = keepK t.familyOf
                , provisionalStandalone = keepK t.provisionalStandalone
                , firstMint = Kv.foldUnordered (\k ( mid, mk ) acc -> if Dict.member mid liveM then Kv.insert k ( mid, mk ) acc else acc) Kv.empty t.firstMint
            }
    }


{-| The member ids referenced from the live specs: every lambda-set member in the types of their
nodes' expressions and of their registry entries, every closure's own member, closed under the
members and types their member keys mention.
-}
liveMemberSet : BitSet.BitSet -> S -> Dict.Dict Int ()
liveMemberSet live s =
    Array.foldl
        (\_ ( i, acc ) ->
            ( i + 1
            , if BitSet.member i live then
                directMembers s i acc

              else
                acc
            )
        )
        ( 0, Dict.empty )
        s.nodes
        |> Tuple.second
        |> closeMembers s


{-| Adds the members spec `specId`'s node and registry entry name.
-}
directMembers : S -> Mono.SpecId -> Dict.Dict Int () -> Dict.Dict Int ()
directMembers s specId members =
    let
        addType t acc =
            List.foldl (\m a -> Dict.insert m () a) acc (Mono.collectAnnoMembers t)

        addExpr e acc =
            let
                acc1 =
                    addType (Mono.typeOf e) acc
            in
            case e of
                Mono.MonoClosure info _ _ ->
                    case info.lssMember of
                        Just m ->
                            Dict.insert m () (List.foldl (\( _, pt ) a -> addType pt a) acc1 info.params)

                        Nothing ->
                            List.foldl (\( _, pt ) a -> addType pt a) acc1 info.params

                _ ->
                    acc1

        addNode node acc =
            let
                walk e a =
                    Traverse.foldExpr addExpr a e
            in
            case node of
                Mono.MonoDefine e t ->
                    walk e (addType t acc)

                Mono.MonoTailFunc ps e t ->
                    walk e (List.foldl (\( _, pt ) a -> addType pt a) (addType t acc) ps)

                Mono.MonoPortIncoming e t ->
                    walk e (addType t acc)

                Mono.MonoPortOutgoing e t ->
                    walk e (addType t acc)

                _ ->
                    addType (Mono.nodeType node) acc

        withNode : Dict.Dict Int ()
        withNode =
            case Array.get specId s.nodes of
                Just (Just node) ->
                    addNode node members

                _ ->
                    members
    in
    case Registry.lookupSpecKey specId s.registry of
        Just ( _, t ) ->
            addType t withNode

        Nothing ->
            withNode


{-| Closes a set of members under the members their keys mention.
-}
closeMembers : S -> Dict.Dict Int () -> Dict.Dict Int ()
closeMembers s direct =
    let
        keyOf =
            Kv.foldUnordered (\key mid acc -> Dict.insert mid key acc) Dict.empty s.lssMemberTable.byKey

        famMembers =
            Kv.foldUnordered (\mid fam acc -> Dict.update fam (\v -> Just (mid :: Maybe.withDefault [] v)) acc) Dict.empty s.lssMemberTable.familyOf

        qualMembers q =
            case q of
                Engine.QualType t ->
                    Mono.collectAnnoMembers (Hash.value t)

                Engine.QualSpecId _ ->
                    []

        mentions mid =
            case Dict.get mid keyOf of
                Just (Engine.KeyGround _ q) ->
                    qualMembers q

                Just (Engine.KeyLambda (Engine.FamilyKey _ q _) sig) ->
                    qualMembers q
                        ++ (case Engine.parseCaptureSig sig of
                                Just entries ->
                                    List.concatMap
                                        (\( _, toks ) ->
                                            List.concatMap
                                                (\tok ->
                                                    case tok of
                                                        Engine.SigSet _ ms ->
                                                            List.concatMap
                                                                (\sm ->
                                                                    case sm of
                                                                        Engine.SigMember m ->
                                                                            [ m ]

                                                                        Engine.SigFamily f ->
                                                                            Maybe.withDefault [] (Dict.get f famMembers)
                                                                )
                                                                ms

                                                        Engine.SigUnknown ->
                                                            []
                                                )
                                                toks
                                        )
                                        entries

                                Nothing ->
                                    []
                           )

                _ ->
                    []

        close stack seen =
            case stack of
                [] ->
                    seen

                m :: rest ->
                    let
                        new =
                            List.filter (\x -> not (Dict.member x seen)) (mentions m)
                    in
                    close (new ++ rest) (List.foldl (\x a -> Dict.insert x () a) seen new)
    in
    close (Dict.keys direct) direct


{-| Tells whether a type mentions a type variable or an arrow with a lambda set or
a set variable (`Monomorphize.pickAdversarial`).
-}
mentionsOpen : Mono.MonoType -> Bool
mentionsOpen t =
    case t of
        Mono.MVar _ _ ->
            True

        Mono.MList x ->
            mentionsOpen (Hash.value x)

        Mono.MTuple xs ->
            List.any (\x -> mentionsOpen (Hash.value x)) (Mono.tupleToList xs)

        Mono.MRecord fs ->
            List.any (\x -> mentionsOpen (Hash.value x)) (Dict.values fs)

        Mono.MCustom _ _ args ->
            List.any (\x -> mentionsOpen (Hash.value x)) args

        Mono.MFunction (Mono.LTop _) args r ->
            List.any (\x -> mentionsOpen (Hash.value x)) args || mentionsOpen (Hash.value r)

        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Strongly connected components (Kosaraju, iterative) of the graph given by `succs` and its
reverse `preds`: node to component number.
-}
components : Dict.Dict Int (List Int) -> Dict.Dict Int (List Int) -> Dict.Dict Int Int
components succs preds =
    let
        nodes =
            Dict.keys (Dict.union succs preds)

        get : Int -> Dict.Dict Int (List Int) -> List Int
        get k d =
            Maybe.withDefault [] (Dict.get k d)

        -- frames: (node, successors still to visit)
        dfs1 frames seen order =
            case frames of
                [] ->
                    ( seen, order )

                ( n, next ) :: rest ->
                    case next of
                        [] ->
                            dfs1 rest seen (n :: order)

                        m :: more ->
                            if Dict.member m seen then
                                dfs1 (( n, more ) :: rest) seen order

                            else
                                dfs1 (( m, get m succs ) :: ( n, more ) :: rest) (Dict.insert m () seen) order

        ( _, finishOrder ) =
            List.foldl
                (\n ( seen, order ) ->
                    if Dict.member n seen then
                        ( seen, order )

                    else
                        dfs1 [ ( n, get n succs ) ] (Dict.insert n () seen) order
                )
                ( Dict.empty, [] )
                nodes

        dfs2 stack c compAcc =
            case stack of
                [] ->
                    compAcc

                n :: rest ->
                    let
                        new =
                            List.filter (\m -> not (Dict.member m compAcc)) (get n preds)
                    in
                    dfs2 (new ++ rest) c (List.foldl (\m a -> Dict.insert m c a) compAcc new)
    in
    -- finishOrder has the last finished node first
    List.foldl
        (\n ( c, compAcc ) ->
            if Dict.member n compAcc then
                ( c, compAcc )

            else
                ( c + 1, dfs2 [ n ] c (Dict.insert n c compAcc) )
        )
        ( 0, Dict.empty )
        finishOrder
        |> Tuple.second


{-| Joins each demanded type into the entry of its target, as the registry joins demands.
-}
joinByTarget : List ( Int, Mono.MonoType ) -> Dict.Dict Int Mono.MonoType -> Dict.Dict Int Mono.MonoType
joinByTarget demands acc0 =
    List.foldl (\( t, d ) acc -> joinInto t d acc) acc0 demands


joinInto : Int -> Mono.MonoType -> Dict.Dict Int Mono.MonoType -> Dict.Dict Int Mono.MonoType
joinInto t d acc =
    Dict.update t
        (\v ->
            case v of
                Nothing ->
                    Just d

                Just j ->
                    Just (Tuple.second (Registry.joinStored j d))
        )
        acc


{-| Whether demand `d` adds nothing to the join `j`.
-}
covers : Mono.MonoType -> Mono.MonoType -> Bool
covers j d =
    j == d || not (Tuple.first (Registry.joinStored j d))


sameKey : Mono.MonoType -> Mono.MonoType -> Bool
sameKey a b =
    a == b || Mono.specKeyMapGet (Mono.SpecKey (Mono.Accessor "") b) (Mono.specKeyMapInsert (Mono.SpecKey (Mono.Accessor "") a) () Mono.specKeyMapEmpty) /= Nothing


{-| The ids of a type's variables, renumbered 0, 1, ... by first appearance: which of its open
positions share one variable. The spec key does not see it.
-}
varPattern : Mono.MonoType -> List Int
varPattern t0 =
    let
        kid h acc =
            go (Hash.value h) acc

        go t acc =
            case t of
                Mono.MVar id _ ->
                    Engine.mvarIdKey id :: acc

                Mono.MList x ->
                    kid x acc

                Mono.MTuple xs ->
                    List.foldl kid acc (Mono.tupleToList xs)

                Mono.MRecord fs ->
                    Dict.foldl (\_ x a -> kid x a) acc fs

                Mono.MCustom _ _ args ->
                    List.foldl kid acc args

                Mono.MFunction _ args r ->
                    kid r (List.foldl kid acc args)

                _ ->
                    acc
    in
    List.foldl
        (\i ( seen, out ) ->
            case Dict.get i seen of
                Just n ->
                    ( seen, n :: out )

                Nothing ->
                    ( Dict.insert i (Dict.size seen) seen, Dict.size seen :: out )
        )
        ( Dict.empty, [] )
        (List.reverse (go t0 []))
        |> Tuple.second


specName : S -> Int -> String
specName s sid =
    if sid < 0 then
        "ROOT"

    else
        case Registry.lookupSpecKey sid s.registry of
            Just ( g, _ ) ->
                String.replace "\u{0000}" "." (Mono.toComparableGlobal g) ++ "#" ++ String.fromInt sid

            Nothing ->
                "#" ++ String.fromInt sid


example : S -> String -> Int -> Int -> Mono.MonoType -> Maybe Mono.MonoType -> String
example s kind from target d mj =
    "stale "
        ++ kind
        ++ " from="
        ++ specName s from
        ++ " target="
        ++ specName s target
        ++ " demand="
        ++ showType d
        ++ (case mj of
                Just j ->
                    " cover=" ++ showType j

                Nothing ->
                    ""
           )


sameGlobal : S -> Int -> List ( Int, Mono.MonoType ) -> String
sameGlobal s t newD =
    let
        globalOf sid =
            Maybe.map Tuple.first (Registry.lookupSpecKey sid s.registry)

        g =
            globalOf t

        stored sid =
            Maybe.withDefault "-" (Maybe.map (\( _, ty ) -> showType ty) (Registry.lookupSpecKey sid s.registry))
    in
    " oldTargetStored="
        ++ stored t
        ++ String.concat
            (List.map (\( t2, d2 ) -> " | new: " ++ specName s t2 ++ " demand=" ++ showType d2 ++ " stored=" ++ stored t2)
                (List.filter (\( t2, _ ) -> g /= Nothing && globalOf t2 == g) newD)
            )


{-| A type as text, for the rows of the checks.
-}
showType : Mono.MonoType -> String
showType t =
    case t of
        Mono.MInt ->
            "Int"

        Mono.MFloat ->
            "Float"

        Mono.MVar _ Mono.CNumber ->
            "num"

        Mono.MVar _ Mono.CEcoValue ->
            "v"

        Mono.MList x ->
            "List(" ++ showType (Hash.value x) ++ ")"

        Mono.MTuple xs ->
            "(" ++ String.join "," (List.map (\x -> showType (Hash.value x)) (Mono.tupleToList xs)) ++ ")"

        Mono.MCustom _ n args ->
            n ++ "(" ++ String.join "," (List.map (\x -> showType (Hash.value x)) args) ++ ")"

        Mono.MFunction anno args r ->
            "("
                ++ String.join "," (List.map (\x -> showType (Hash.value x)) args)
                ++ " -"
                ++ showAnno anno
                ++ "> "
                ++ showType (Hash.value r)
                ++ ")"

        _ ->
            Mono.toComparableMonoType t


showAnno : Mono.LambdaSetAnno -> String
showAnno anno =
    case anno of
        Mono.LTop c ->
            "T" ++ String.fromInt c

        Mono.LVar i ->
            "v" ++ String.fromInt i

        Mono.LSet xs ->
            "{" ++ String.join " " (List.map String.fromInt xs) ++ "}"

        Mono.LPartial xs ->
            "{" ++ String.join " " (List.map String.fromInt xs) ++ " +}"
