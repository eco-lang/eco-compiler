module Compiler.Monomorphize.Solver.LoopCheck exposing
    ( Results, emptyResults, addCounts, addRows, bit
    , edges
    , Translator, alone
    , contributions, mergeInputs
    )

{-| Checks and measurements of the solver's work loop
(plans/incremental-front-end-05-skip-global-phase.md, steps R1 to R3 and S1).
Test only: they run under `Config.TestConfig.loopCheck`, a bitmask, and change
nothing in the output.

Every check compares things in the stable form of `names.monoKeys`
(`Compiler.Monomorphize.Solver.MonoKeys`, NAME\_002), which holds no SpecId,
member id or type-variable id, so the run turns the monomorphization keys on.
Counts go to the `NAMES` line of `--stats` as `lc...`; rows to
`test.loopDump`.


# Results

@docs Results, emptyResults, addCounts, addRows, bit


# Demand edges (step R1)

@docs edges


# A spec translated alone (step R2)

@docs Translator, alone


# Contributions (step R3)

@docs contributions, mergeInputs

-}

import Array
import Bitwise
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.MemberNames as MemberNames
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SettleInputs as SettleInputs
import Compiler.Monomorphize.Solver.StaleCheck as StaleCheck
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Hash
import Kv



-- ====== RESULTS ======


{-| What the checks found: counts for the `NAMES` line and rows for the dump,
newest first.
-}
type alias Results =
    { counts : Dict String Int
    , rows : List String
    }


emptyResults : Results
emptyResults =
    { counts = Dict.empty, rows = [] }


addCounts : List ( String, Int ) -> Results -> Results
addCounts counts r =
    { r | counts = List.foldl (\( k, n ) acc -> Dict.insert k n acc) r.counts counts }


addRows : List String -> Results -> Results
addRows rows r =
    { r | rows = List.foldl (::) r.rows rows }


{-| Tells whether bit `b` of a `loopCheck` mask is set.
-}
bit : Int -> Int -> Bool
bit b mask =
    Bitwise.and mask b /= 0



-- ====== DEMAND EDGES ======


{-| Marks the specs from the roots along the recorded demand edges and compares
the marked set with `live`, the set the loop's nodes reach (step R1).

A spec's edges are what its item scheduled from, the references of its node when
the item finished (`Engine.scheduleReferenced`, `StaleLog.edgesOf`), taken as
they stand; `live` is computed from the nodes after the loop. A spec is
translated only when such an edge leads to it, so every translated spec is live:
`lcEdgeDead` counts the others and must be 0 without a spec budget. Each edge
must also be in the demand log, or the translation got a `SpecId` in a way the
log does not know (`lcEdgeMissing`, expected 0). The demands that became no edge
are counted (`lcEdgeDropped`, made by the item's last translation pass;
`lcEdgeDiscarded`, only by a discarded one); a spec that has only such demands
is never translated (`lcNeverScheduled`).

Counts: `lcMarkMissing`, live specs the mark does not reach, and `lcMarkExtra`,
marked specs that are not live, both expected 0; `lcMarkAll`, the specs a mark
along every demand reaches beyond `live`, translated or not.

Rows: `edge <key> <global> <live> <root> <edges> <dropped> <discarded> <missing>`,
the last four lists of filing keys joined by commas.
`test/scripts/check-loop.sh` marks from these rows again on its own.

-}
edges : List Mono.SpecId -> BitSet -> S -> Results -> Results
edges roots live s results =
    let
        keyOf : Int -> String
        keyOf sid =
            case Dict.get sid s.monoKeys.records of
                Just r ->
                    MonoKeys.showKey r.key

                Nothing ->
                    "?" ++ String.fromInt sid

        discardedBy : Dict Int (Dict Int ())
        discardedBy =
            List.foldl
                (\d acc ->
                    if d.serial == -2 then
                        Dict.insert d.from (Dict.insert d.target () (Maybe.withDefault Dict.empty (Dict.get d.from acc))) acc

                    else
                        acc
                )
                Dict.empty
                s.staleLog.all

        rowOf : Int -> EdgeRow
        rowOf sid =
            let
                demanded : Dict Int ()
                demanded =
                    List.foldl (\( t, _ ) acc -> Dict.insert t () acc) Dict.empty (Maybe.withDefault [] (Dict.get sid s.staleLog.last))

                refs : Dict Int ()
                refs =
                    Dict.fromList (List.map (\t -> ( t, () )) (Maybe.withDefault [] (Dict.get sid s.staleLog.edgesOf)))
            in
            { edges = refs
            , dropped = Dict.diff demanded refs
            , discarded = Dict.diff (Maybe.withDefault Dict.empty (Dict.get sid discardedBy)) demanded
            , missing = Dict.diff refs demanded
            }

        table : Dict Int EdgeRow
        table =
            Array.foldl
                (\entry ( sid, acc ) ->
                    ( sid + 1
                    , case entry of
                        Just _ ->
                            Dict.insert sid (rowOf sid) acc

                        Nothing ->
                            acc
                    )
                )
                ( 0, Dict.empty )
                s.nodes
                |> Tuple.second

        marked : BitSet
        marked =
            markFrom roots (\r -> Dict.keys r.edges) table

        markedAll : BitSet
        markedAll =
            markFrom roots (\r -> Dict.keys r.edges ++ Dict.keys r.dropped ++ Dict.keys r.discarded) table

        total : (Int -> EdgeRow -> Int) -> Int
        total f =
            Dict.foldl (\sid r n -> n + f sid r) 0 table

        flag : Bool -> Int
        flag b =
            if b then
                1

            else
                0

        keyList : Dict Int () -> String
        keyList d =
            String.join "," (List.map keyOf (Dict.keys d))

        row : Int -> EdgeRow -> String
        row sid r =
            String.join "\t"
                [ "edge"
                , keyOf sid
                , Maybe.withDefault "?" (Maybe.map .global (Dict.get sid s.monoKeys.records))
                , String.fromInt (flag (BitSet.member sid live))
                , String.fromInt (flag (List.member sid roots))
                , keyList r.edges
                , keyList r.dropped
                , keyList r.discarded
                , keyList r.missing
                ]
    in
    results
        |> addCounts
            [ ( "lcEdgeSpecs", Dict.size table )
            , ( "lcEdgeLive", total (\sid _ -> flag (BitSet.member sid live)) )
            , ( "lcEdgeDead"
              , if s.env.lss.maxSpecsPerGlobal > 0 then
                    0

                else
                    total (\sid _ -> flag (not (BitSet.member sid live)))
              )
            , ( "lcNeverScheduled", s.registry.nextId - Dict.size table )
            , ( "lcEdges", total (\_ r -> Dict.size r.edges) )
            , ( "lcEdgeDropped", total (\_ r -> Dict.size r.dropped) )
            , ( "lcEdgeDiscarded", total (\_ r -> Dict.size r.discarded) )
            , ( "lcEdgeMissing", total (\_ r -> Dict.size r.missing) )
            , ( "lcMarkMissing", total (\sid _ -> flag (BitSet.member sid live && not (BitSet.member sid marked))) )
            , ( "lcMarkExtra", total (\sid _ -> flag (BitSet.member sid marked && not (BitSet.member sid live))) )
            , ( "lcMarkAll", total (\sid _ -> flag (BitSet.member sid markedAll && not (BitSet.member sid live))) )
            ]
        |> addRows (List.map (\( sid, r ) -> row sid r) (Dict.toList table))


type alias EdgeRow =
    { edges : Dict Int ()
    , dropped : Dict Int ()
    , discarded : Dict Int ()
    , missing : Dict Int ()
    }


markFrom : List Int -> (EdgeRow -> List Int) -> Dict Int EdgeRow -> BitSet
markFrom roots next table =
    markGo next table roots BitSet.empty


markGo : (EdgeRow -> List Int) -> Dict Int EdgeRow -> List Int -> BitSet -> BitSet
markGo next table stack seen =
    case stack of
        [] ->
            seen

        sid :: rest ->
            if BitSet.member sid seen then
                markGo next table rest seen

            else
                case Dict.get sid table of
                    Just r ->
                        markGo next table (next r ++ rest) (BitSet.insertGrowing sid seen)

                    Nothing ->
                        markGo next table rest (BitSet.insertGrowing sid seen)



-- ====== A SPEC TRANSLATED ALONE ======


{-| What `alone` needs of `Compiler.Monomorphize.Solver.Monomorphize`, which
imports this module: `seedSpec`, `processItem`, and how many specs to take
(0 is all). With `guard`, the reads each translation makes of the program are
checked against the record of its spec (`ReadSet.guardFor`, S1).
-}
type alias Translator =
    { seed : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
    , process : Mono.SpecId -> S -> Result Engine.Failure S
    , sample : Int
    , guard : Maybe (Int -> Mono.Global -> Engine.ReadGuard)
    }


{-| What a translation gives, in stable form: the hash of its node, the specs
the node names, the demands of its last pass and of its discarded passes, the
type the registry holds for it afterwards, and its writes to run-wide tables.
-}
type alias ItemResult =
    { node : ( Int, Int )
    , refs : List ( Int, Int )
    , demands : List ( Int, Int )
    , discarded : List ( Int, Int )
    , stored : ( Int, Int )
    , writes : List String
    }


{-| Translates each spec again in a state that has translated nothing, given only
its filing key, and compares what comes out with what the loop got (step R2).

`fresh` is the state before the seeds, with every signature inferred. The key's
type is carried over member by member (`importType`), each interned in `fresh`
from its own key, so nothing of the run reaches the second translation but the
key. A difference is a read of run-wide state the key does not determine.

Counts: `lcAlone`, the specs compared; `lcAloneDiffer`, those that differ in
anything; `lcAloneNode`, `...Refs`, `...Demands`, `...Discarded`, `...Stored`,
`...Writes`, by what differs; `lcAloneImport`, members of keys that could not be
carried over; `lcAloneFailed`; `lcPartialKeys`, the specs filed under a type
with an `LPartial`; and `lcTraced`, the specs whose reads of the program were
checked: a read their record does not name stops the compiler. All but the first
and `lcTraced` are expected 0. Rows:
`alone <key> <global> <what differs>`.

-}
alone : Translator -> S -> S -> Results -> Results
alone tr fresh s results =
    let
        discardedBy : Dict Int (List Int)
        discardedBy =
            discardedDemands s

        total : Int
        total =
            Dict.size s.monoKeys.records

        step : Int
        step =
            if tr.sample <= 0 then
                1

            else
                max 1 (total // tr.sample)

        visit : Int -> Engine.MonoKeysRecord -> Results -> Results
        visit sid record acc =
            if modBy step (Tuple.first record.key) /= 0 then
                acc

            else
                case ( Registry.lookupSpecKey sid s.registry, Array.get sid s.monoKeys.filing ) of
                    ( Just ( global, _ ), Just (Just filed) ) ->
                        aloneOne tr fresh s discardedBy sid record global filed acc

                    _ ->
                        count "lcAloneImport" acc

        zero : Results
        zero =
            addCounts
                (List.map (\k -> ( k, 0 ))
                    [ "lcAlone", "lcAloneDiffer", "lcAloneNode", "lcAloneRefs", "lcAloneDemands", "lcAloneDiscarded", "lcAloneStored", "lcAloneWrites", "lcAloneImport", "lcAloneFailed", "lcPartialKeys" ]
                )
                results
    in
    Dict.foldl visit zero s.monoKeys.records


aloneOne : Translator -> S -> S -> Dict Int (List Int) -> Int -> Engine.MonoKeysRecord -> Mono.Global -> Mono.MonoType -> Results -> Results
aloneOne tr fresh s discardedBy sid record global filed acc0 =
    let
        imported : ( Mono.MonoType, Import )
        imported =
            importType s filed { s = fresh, bad = 0 }

        ( newId, seeded ) =
            tr.seed global (Tuple.first imported) (Tuple.second imported).s

        acc1 : Results
        acc1 =
            count "lcAlone" acc0
                |> countIf (Maybe.withDefault False (Maybe.map (\_ -> True) tr.guard)) "lcTraced"
                |> countIf ((Tuple.second imported).bad > 0) "lcAloneImport"
                |> countIf (hasPartial filed) "lcPartialKeys"

        row : List String -> Results -> Results
        row what acc =
            addRows [ String.join "\t" [ "alone", MonoKeys.showKey record.key, record.global, String.join "; " what ] ] acc
    in
    case tr.process newId (Engine.withGuard (Maybe.map (\guard -> guard sid global) tr.guard) seeded) of
        Err failure ->
            acc1 |> count "lcAloneDiffer" |> count "lcAloneFailed" |> row [ "failed: " ++ Engine.renderFailure failure ]

        Ok guarded ->
            let
                done : S
                done =
                    Engine.withGuard Nothing guarded

                inLoop : ItemResult
                inLoop =
                    itemResult s discardedBy sid

                byItself : ItemResult
                byItself =
                    itemResult done (discardedDemands done) newId

                what : List String
                what =
                    List.filterMap identity
                        [ differs "Node" (inLoop.node /= byItself.node)
                        , differs "Refs" (inLoop.refs /= byItself.refs)
                        , differs "Demands" (inLoop.demands /= byItself.demands)
                        , differs "Discarded" (inLoop.discarded /= byItself.discarded)
                        , differs "Stored" (inLoop.stored /= byItself.stored)
                        , differs "Writes" (inLoop.writes /= byItself.writes)
                        ]
            in
            if List.isEmpty what then
                acc1

            else
                List.foldl (\w acc -> count ("lcAlone" ++ w) acc) (count "lcAloneDiffer" acc1) what
                    |> row (what ++ explain what s sid done newId)


{-| For the rows of `alone`: the stored types when they differ, and the demands
only one of the two translations made.
-}
explain : List String -> S -> Int -> S -> Int -> List String
explain what s sid done newId =
    let
        demandTexts : S -> Int -> Dict ( Int, Int ) String
        demandTexts st from =
            List.foldl
                (\( target, t ) acc ->
                    Dict.insert (Tuple.first (MonoKeys.specKey st.registry target st.monoKeys))
                        (Maybe.withDefault "?" (Maybe.map (\( g, _ ) -> Mono.toComparableGlobal g) (Registry.lookupSpecKey target st.registry))
                            ++ " "
                            ++ typeText st t
                        )
                        acc
                )
                Dict.empty
                (Maybe.withDefault [] (Dict.get from st.staleLog.last))

        only : String -> Dict ( Int, Int ) String -> Dict ( Int, Int ) String -> List String
        only label a b =
            List.map (\x -> label ++ x) (Dict.values (Dict.diff a b))

        inLoop : Dict ( Int, Int ) String
        inLoop =
            demandTexts s sid

        byItself : Dict ( Int, Int ) String
        byItself =
            demandTexts done newId

        storedText : S -> Int -> String
        storedText st i =
            Maybe.withDefault "-" (Maybe.map (\( _, t ) -> typeText st t) (Registry.lookupSpecKey i st.registry))
    in
    (if List.member "Stored" what then
        [ "stored in loop " ++ storedText s sid, "stored alone " ++ storedText done newId ]

     else
        []
    )
        ++ only "demand in loop " inLoop byItself
        ++ only "demand alone " byItself inLoop


{-| A type and its members' keys as text.
-}
typeText : S -> Mono.MonoType -> String
typeText s t =
    StaleCheck.showType t
        ++ String.concat
            (List.map
                (\m -> " " ++ String.fromInt m ++ "=" ++ Maybe.withDefault "?" (Maybe.map (Engine.memberKeyToString >> String.left 200) (Dict.get m s.monoKeys.keyOf)))
                (Mono.collectAnnoMembers t)
            )


differs : String -> Bool -> Maybe String
differs name yes =
    if yes then
        Just name

    else
        Nothing


count : String -> Results -> Results
count key r =
    { r | counts = Dict.insert key (1 + Maybe.withDefault 0 (Dict.get key r.counts)) r.counts }


countIf : Bool -> String -> Results -> Results
countIf yes key r =
    if yes then
        count key r

    else
        r


itemResult : S -> Dict Int (List Int) -> Int -> ItemResult
itemResult s discardedBy sid =
    let
        keysOf : List Int -> List ( Int, Int )
        keysOf ids =
            List.foldl (\t acc -> Dict.insert (Tuple.first (MonoKeys.specKey s.registry t s.monoKeys)) () acc) Dict.empty ids
                |> Dict.keys

        none : ( Int, Int )
        none =
            ( 0, 0 )
    in
    { node = Maybe.withDefault none (Maybe.map .hash (Dict.get sid s.monoKeys.records))
    , refs = Maybe.withDefault [] (Maybe.map .refs (Dict.get sid s.monoKeys.records))
    , demands = keysOf (List.map Tuple.first (Maybe.withDefault [] (Dict.get sid s.staleLog.last)))
    , discarded = keysOf (Maybe.withDefault [] (Dict.get sid discardedBy))
    , stored =
        case Registry.lookupSpecKey sid s.registry of
            Just ( _, t ) ->
                Tuple.first (MonoKeys.keyTypeHash s.registry t s.monoKeys)

            Nothing ->
                none
    , writes =
        List.foldl (\w acc -> Dict.insert (stableWrite s w) () acc) Dict.empty (Maybe.withDefault [] (Dict.get sid s.staleLog.writes))
            |> Dict.keys
    }


stableWrite : S -> Engine.LoopWrite -> String
stableWrite s w =
    case w of
        Engine.WroteMuTied mid ->
            "tied " ++ MonoKeys.showKey (Tuple.first (MonoKeys.memberKey s.registry mid s.monoKeys))

        Engine.WroteFlexCtor sid ->
            "flex " ++ MonoKeys.showKey (Tuple.first (MonoKeys.specKey s.registry sid s.monoKeys))

        Engine.WrotePort reg ->
            portText s reg


portText : S -> Mono.PortRegistration -> String
portText s reg =
    "port " ++ reg.key ++ " " ++ MonoKeys.showKey (Tuple.first (MonoKeys.keyTypeHash s.registry reg.payloadType s.monoKeys))


{-| The demands of discarded saturation passes, by the spec that made them.
-}
discardedDemands : S -> Dict Int (List Int)
discardedDemands s =
    List.foldl
        (\d acc ->
            if d.serial == -2 then
                Dict.insert d.from (d.target :: Maybe.withDefault [] (Dict.get d.from acc)) acc

            else
                acc
        )
        Dict.empty
        s.staleLog.all


hasPartial : Mono.MonoType -> Bool
hasPartial t =
    List.any
        (\anno ->
            case anno of
                Mono.LPartial _ ->
                    True

                _ ->
                    False
        )
        (Mono.arrowAnnosInOrder t)


{-| A state members are being carried into, and how many could not be.
-}
type alias Import =
    { s : S, bad : Int }


{-| A type of the run `old`, its members interned again in another state from
their keys.
-}
importType : S -> Mono.MonoType -> Import -> ( Mono.MonoType, Import )
importType old t imp =
    case t of
        Mono.MFunction anno args ret ->
            let
                ( anno1, imp1 ) =
                    importAnno old anno imp

                ( args1, imp2 ) =
                    importTypes old (List.map Hash.value args) imp1

                ( ret1, imp3 ) =
                    importType old (Hash.value ret) imp2
            in
            ( Mono.mFunction anno1 args1 ret1, imp3 )

        Mono.MList x ->
            Tuple.mapFirst Mono.mList (importType old (Hash.value x) imp)

        Mono.MTuple xs ->
            case xs of
                Mono.T2 a b ->
                    let
                        ( a1, imp1 ) =
                            importType old (Hash.value a) imp

                        ( b1, imp2 ) =
                            importType old (Hash.value b) imp1
                    in
                    ( Mono.mTuple (Mono.T2 a1 b1), imp2 )

                Mono.T3 a b c ->
                    let
                        ( a1, imp1 ) =
                            importType old (Hash.value a) imp

                        ( b1, imp2 ) =
                            importType old (Hash.value b) imp1

                        ( c1, imp3 ) =
                            importType old (Hash.value c) imp2
                    in
                    ( Mono.mTuple (Mono.T3 a1 b1 c1), imp3 )

        Mono.MRecord fields ->
            Dict.foldl
                (\name x ( acc, i ) ->
                    case importType old (Hash.value x) i of
                        ( x1, i1 ) ->
                            ( Dict.insert name x1 acc, i1 )
                )
                ( Dict.empty, imp )
                fields
                |> Tuple.mapFirst Mono.mRecord

        Mono.MCustom home name args ->
            Tuple.mapFirst (Mono.mCustom home name) (importTypes old (List.map Hash.value args) imp)

        _ ->
            ( t, imp )


importTypes : S -> List Mono.MonoType -> Import -> ( List Mono.MonoType, Import )
importTypes old ts imp =
    case ts of
        [] ->
            ( [], imp )

        t :: rest ->
            let
                ( t1, imp1 ) =
                    importType old t imp

                ( rest1, imp2 ) =
                    importTypes old rest imp1
            in
            ( t1 :: rest1, imp2 )


importAnno : S -> Mono.LambdaSetAnno -> Import -> ( Mono.LambdaSetAnno, Import )
importAnno old anno imp =
    case anno of
        Mono.LSet ms ->
            Tuple.mapFirst (\xs -> Mono.LSet (List.sort xs)) (importMembers old ms imp)

        Mono.LPartial ms ->
            Tuple.mapFirst (\xs -> Mono.LPartial (List.sort xs)) (importMembers old ms imp)

        _ ->
            ( anno, imp )


importMembers : S -> List Int -> Import -> ( List Int, Import )
importMembers old ms imp =
    case ms of
        [] ->
            ( [], imp )

        m :: rest ->
            let
                ( m1, imp1 ) =
                    importMember old m imp

                ( rest1, imp2 ) =
                    importMembers old rest imp1
            in
            ( m1 :: rest1, imp2 )


importMember : S -> Int -> Import -> ( Int, Import )
importMember old mid imp =
    let
        bad : ( Int, Import )
        bad =
            ( mid, { imp | bad = imp.bad + 1 } )

        within : ( Int, S ) -> ( Int, Import )
        within ( m, s ) =
            ( m, { imp | s = s } )
    in
    case Dict.get mid old.monoKeys.keyOf of
        Nothing ->
            -- A source lambda's own id, used as a member without being interned: the program numbers it.
            if Dict.member mid old.monoKeys.holders then
                ( mid, imp )

            else
                bad

        Just key ->
            case key of
                Engine.KeyGlobal g ->
                    within (Engine.standaloneMemberIdFor key g imp.s)

                Engine.KeyCtor g ->
                    within (Engine.standaloneMemberIdFor key g imp.s)

                Engine.KeyGround g (Engine.QualType t) ->
                    let
                        s : S
                        s =
                            imp.s

                        ( m, table, next ) =
                            Engine.groundStandaloneMemberIdFor g t s.lssMemberTable s.nextMemberId
                    in
                    ( m, { imp | s = { s | lssMemberTable = table, nextMemberId = next } } )

                Engine.KeyGround _ (Engine.QualSpecId _) ->
                    bad

                Engine.KeyKernel _ _ ->
                    case Kv.get mid old.lssMemberTable.sources of
                        Just (Engine.SourceKernel k) ->
                            within (Engine.kernelMemberIdFor k imp.s)

                        _ ->
                            bad

                Engine.KeyAccessor _ ->
                    within (Engine.memberIdFor key imp.s)

                Engine.KeyPap g n ->
                    within (Engine.papMemberIdFor g n imp.s)

                Engine.KeyLambda familyKey sig ->
                    importLambda old mid familyKey sig imp


{-| A lambda member: its capture signature carried over, its family numbered, and
the entries its first mint makes.
-}
importLambda : S -> Int -> Engine.FamilyKey -> String -> Import -> ( Int, Import )
importLambda old mid familyKey sig imp =
    case ( familyKey, Engine.parseCaptureSig sig ) of
        ( Engine.FamilyKey raw (Engine.QualType _) tag, Just entries ) ->
            let
                ( entries1, imp1 ) =
                    importEntries old entries imp

                ( m, s1 ) =
                    Engine.memberIdFor (Engine.KeyLambda familyKey (Engine.printCaptureSig entries1)) imp1.s

                ( fam, table ) =
                    Engine.familyNumber familyKey s1.lssMemberTable
            in
            ( m
            , { imp1
                | s =
                    { s1
                        | lssMemberTable =
                            { table
                                | familyOf = Kv.insert m fam table.familyOf
                                , lambdaQualified = Kv.insert m ( Engine.qualifiedRawKey raw tag, -1 ) table.lambdaQualified
                            }
                    }
              }
            )

        _ ->
            ( mid, { imp | bad = imp.bad + 1 } )


importEntries : S -> List Engine.CaptureSigEntry -> Import -> ( List Engine.CaptureSigEntry, Import )
importEntries old entries imp =
    case entries of
        [] ->
            ( [], imp )

        ( name, toks ) :: rest ->
            let
                ( toks1, imp1 ) =
                    importTokens old toks imp

                ( rest1, imp2 ) =
                    importEntries old rest imp1
            in
            ( ( name, toks1 ) :: rest1, imp2 )


importTokens : S -> List Engine.SigToken -> Import -> ( List Engine.SigToken, Import )
importTokens old toks imp =
    case toks of
        [] ->
            ( [], imp )

        tok :: rest ->
            let
                ( tok1, imp1 ) =
                    case tok of
                        Engine.SigUnknown ->
                            ( tok, imp )

                        Engine.SigSet partial ms ->
                            importSigMembers old ms imp
                                |> Tuple.mapFirst (\xs -> Engine.SigSet partial (List.sortBy sigMemberText xs))

                ( rest1, imp2 ) =
                    importTokens old rest imp1
            in
            ( tok1 :: rest1, imp2 )


{-| A set's members are written sorted by their text (`Engine.memberTokens`).
-}
sigMemberText : Engine.SigMember -> String
sigMemberText m =
    case m of
        Engine.SigFamily f ->
            "f" ++ String.fromInt f

        Engine.SigMember id ->
            String.fromInt id


importSigMembers : S -> List Engine.SigMember -> Import -> ( List Engine.SigMember, Import )
importSigMembers old ms imp =
    case ms of
        [] ->
            ( [], imp )

        m :: rest ->
            let
                ( m1, imp1 ) =
                    case m of
                        Engine.SigMember id ->
                            Tuple.mapFirst Engine.SigMember (importMember old id imp)

                        Engine.SigFamily fam ->
                            case Dict.get fam old.monoKeys.familyKeyOf of
                                Just fk ->
                                    let
                                        s : S
                                        s =
                                            imp.s

                                        ( fam1, table ) =
                                            Engine.familyNumber fk s.lssMemberTable
                                    in
                                    ( Engine.SigFamily fam1, { imp | s = { s | lssMemberTable = table } } )

                                Nothing ->
                                    ( m, { imp | bad = imp.bad + 1 } )

                ( rest1, imp2 ) =
                    importSigMembers old rest imp1
            in
            ( m1 :: rest1, imp2 )



-- ====== CONTRIBUTIONS ======


{-| A store of facts, each with how many specs contribute it.
-}
type alias Facts =
    Dict String Int


addFacts : List String -> Facts -> Facts
addFacts fs store =
    List.foldl (\f acc -> Dict.insert f (1 + Maybe.withDefault 0 (Dict.get f acc)) acc) store fs


removeFacts : List String -> Facts -> Facts
removeFacts fs store =
    List.foldl
        (\f acc ->
            case Dict.get f acc of
                Just n ->
                    if n <= 1 then
                        Dict.remove f acc

                    else
                        Dict.insert f (n - 1) acc

                Nothing ->
                    -- Not a fact of the store: an error the comparison shows.
                    Dict.insert ("missing " ++ f) 1 acc
        )
        store
        fs


{-| One spec's contributions, by table. A fact is a line of text naming run ids:

  - `m|<member>`: a member its node or stored type names;
  - `u|<member>`: a member it μ-tied;
  - `f|<spec>`: a constructor spec it demanded with an unresolved arrow;
  - `p|<port and payload>`: a port it registered;
  - `ha|<member>|<count>`, `ht|<member>|<path>`, `hv|...`, `hs|...|<member>`: the
    parameter count of a closure and what an arrow of its body's type holds;
  - `r|<constructor>|<spec>`: that it is a row of a constructor;
  - `ct|<name>|<path>`, `cp|...`, `cs|...|<member>`, `cl|...|<spec>`: what an arrow
    of that row holds: ⊤, a lower bound, a set, a set variable. The last names
    the row, because whether a set variable counts depends on another spec's
    `f|` fact.

-}
factsOf : S -> S -> Int -> Mono.MonoNode -> List String
factsOf sDrained sLive sid node =
    let
        id : Int -> String
        id =
            String.fromInt

        members : List String
        members =
            StaleCheck.directMembers sLive sid Dict.empty
                |> Dict.keys
                |> List.map (\m -> "m|" ++ id m)

        writes : List String
        writes =
            Maybe.withDefault [] (Dict.get sid sDrained.staleLog.writes)
                |> List.foldl
                    (\w acc ->
                        Dict.insert
                            (case w of
                                Engine.WroteMuTied m ->
                                    "u|" ++ id m

                                Engine.WroteFlexCtor c ->
                                    "f|" ++ id c

                                Engine.WrotePort reg ->
                                    "p|" ++ portText sDrained reg
                            )
                            ()
                            acc
                    )
                    Dict.empty
                |> Dict.keys

        homes : List String
        homes =
            homeFacts (SettleInputs.ofNodes (Array.fromList [ Just node ]))

        rows : List String
        rows =
            case Registry.lookupSpecKey sid sLive.registry of
                Just ( global, t ) ->
                    case SettleInputs.ctorRowGlobal sLive global of
                        Just ( home, name ) ->
                            ("r|" ++ Mono.toComparableGlobal (Mono.Global home name) ++ "|" ++ id sid)
                                :: rowFacts name sid t

                        Nothing ->
                            []

                Nothing ->
                    []
    in
    members ++ writes ++ homes ++ rows


homeFacts : SettleInputs.Homes -> List String
homeFacts homes =
    Dict.foldl
        (\mid h acc ->
            let
                m : String
                m =
                    String.fromInt mid

                arity : String
                arity =
                    "ha|"
                        ++ m
                        ++ "|"
                        ++ (case h.arity of
                                Just n ->
                                    String.fromInt n

                                Nothing ->
                                    "?"
                           )
            in
            Dict.foldl
                (\path cell acc1 ->
                    let
                        at : String
                        at =
                            "|" ++ m ++ "|" ++ path
                    in
                    factIf cell.top ("ht" ++ at) acc1
                        |> factIf cell.var ("hv" ++ at)
                        |> setFacts ("hs" ++ at) cell.sets
                )
                (arity :: acc)
                h.cells
        )
        []
        homes


factIf : Bool -> String -> List String -> List String
factIf yes f acc =
    if yes then
        f :: acc

    else
        acc


{-| An empty set is a fact of its own: it is not the same as no set.
-}
setFacts : String -> Maybe (List Int) -> List String -> List String
setFacts at sets acc =
    case sets of
        Just ms ->
            List.foldl (\m a -> (at ++ "|" ++ String.fromInt m) :: a) ((at ++ "|") :: acc) ms

        Nothing ->
            acc


{-| The cell facts of a constructor row. Its cells are computed twice, with its
set variables counted and not, to find where they are.
-}
rowFacts : String -> Int -> Mono.MonoType -> List String
rowFacts name sid t =
    let
        plain : Dict String SettleInputs.CtorCell
        plain =
            SettleInputs.ctorCellsOf False name t Dict.empty

        marked : Dict String SettleInputs.CtorCell
        marked =
            SettleInputs.ctorCellsOf True name t Dict.empty
    in
    Dict.foldl
        (\at cell acc ->
            factIf cell.top ("ct|" ++ at) (("c|" ++ at) :: acc)
                |> factIf cell.flexVar ("cp|" ++ at)
                |> factIf (not cell.flexVar && Maybe.withDefault False (Maybe.map .flexVar (Dict.get at marked))) ("cl|" ++ at ++ "|" ++ String.fromInt sid)
                |> setFacts ("cs|" ++ at) cell.sets
        )
        []
        plain


{-| What the run's own tables say, in the form `summary` gives a store of facts.

`contributed` are the live specs' facts. The tables are read as the settle
passes and the naming read them: after the specs no root reaches are dropped.

-}
tableSummary : BitSet -> S -> S -> Dict String (Dict String ())
tableSummary live sDrained sLive =
    let
        liveMembers : Dict Int ()
        liveMembers =
            StaleCheck.liveMemberSet live sLive

        set : List String -> Dict String ()
        set xs =
            List.foldl (\x acc -> Dict.insert x () acc) Dict.empty xs
    in
    Dict.fromList
        [ ( "Members", set (List.map String.fromInt (Dict.keys liveMembers)) )
        , ( "MuTied", set (List.map String.fromInt (List.filter (\m -> Dict.member m liveMembers) (Dict.keys sDrained.lssMemberTable.muTied))) )
        , ( "FlexCtors", set (List.map String.fromInt (List.filter (\c -> BitSet.member c live) (Dict.keys sDrained.lssStats.flexCtorSpecs))) )
        , ( "Ports", set (List.map (portText sDrained) sDrained.ports) )
        , ( "Homes", set (homeFacts (SettleInputs.ofNodes sLive.nodes)) )
        , ( "CtorRows", set (rowTexts (SettleInputs.ctorRows sLive)) )
        , ( "CtorCells", set (cellTexts (SettleInputs.ctorCells sLive)) )
        ]


rowTexts : Dict String (List ( Mono.SpecId, Mono.MonoType )) -> List String
rowTexts rows =
    Dict.foldl (\c ids acc -> List.foldl (\( i, _ ) a -> (c ++ "|" ++ String.fromInt i) :: a) acc ids) [] rows


cellTexts : Dict String SettleInputs.CtorCell -> List String
cellTexts cells =
    Dict.foldl
        (\at cell acc ->
            factIf cell.top ("top " ++ at) (at :: acc)
                |> factIf cell.flexVar ("flex " ++ at)
                |> setFacts ("set " ++ at) cell.sets
        )
        []
        cells


{-| The tables rebuilt from a store of facts alone (and, for the members, from
the member keys, which say what a member mentions).
-}
summary : BitSet -> S -> Facts -> Dict String (Dict String ())
summary live sDrained facts =
    let
        withTag : String -> Dict String ()
        withTag tag =
            Dict.foldl
                (\f _ acc ->
                    if String.startsWith tag f then
                        Dict.insert (String.dropLeft (String.length tag) f) () acc

                    else
                        acc
                )
                Dict.empty
                facts

        ints : Dict String () -> Dict Int ()
        ints d =
            Dict.foldl (\k _ acc -> Dict.insert (Maybe.withDefault -1 (String.toInt k)) () acc) Dict.empty d

        texts : Dict Int () -> Dict String ()
        texts d =
            Dict.foldl (\k _ acc -> Dict.insert (String.fromInt k) () acc) Dict.empty d

        members : Dict Int ()
        members =
            StaleCheck.closeMembers sDrained (ints (withTag "m|"))

        flex : Dict Int ()
        flex =
            Dict.filter (\c _ -> BitSet.member c live) (ints (withTag "f|"))

        -- Two different counts for one member are no count.
        arities : Dict String ()
        arities =
            Dict.foldl
                (\k _ acc ->
                    case String.split "|" k of
                        [ m, n ] ->
                            Dict.update m
                                (\v ->
                                    if v == Nothing || v == Just n then
                                        Just n

                                    else
                                        Just "?"
                                )
                                acc

                        _ ->
                            Dict.insert ("bad " ++ k) "" acc
                )
                Dict.empty
                (withTag "ha|")
                |> Dict.foldl (\m n acc -> Dict.insert ("ha|" ++ m ++ "|" ++ n) () acc) Dict.empty

        tagged : String -> String -> Dict String () -> Dict String ()
        tagged tag as_ acc =
            Dict.foldl (\k _ a -> Dict.insert (as_ ++ k) () a) acc (withTag tag)

        homes : Dict String ()
        homes =
            tagged "ht|" "ht|" arities |> tagged "hv|" "hv|" |> tagged "hs|" "hs|"

        cells : Dict String ()
        cells =
            Dict.foldl
                (\k _ acc ->
                    case List.reverse (String.indexes "|" k) of
                        i :: _ ->
                            if Dict.member (Maybe.withDefault -1 (String.toInt (String.dropLeft (i + 1) k))) flex then
                                Dict.insert ("flex " ++ String.left i k) () acc

                            else
                                acc

                        [] ->
                            Dict.insert ("bad " ++ k) () acc
                )
                (tagged "c|" "" Dict.empty |> tagged "ct|" "top " |> tagged "cp|" "flex " |> tagged "cs|" "set ")
                (withTag "cl|")
    in
    Dict.fromList
        [ ( "Members", texts members )
        , ( "MuTied", texts (Dict.filter (\m _ -> Dict.member m members) (ints (withTag "u|"))) )
        , ( "FlexCtors", texts flex )
        , ( "Ports", withTag "p|" )
        , ( "Homes", homes )
        , ( "CtorRows", withTag "r|" )
        , ( "CtorCells", cells )
        ]


{-| Stores each live spec's contributions to the tables the steps after the loop
read, rebuilds every such table from the stored contributions alone, and compares
it with the run's (step R3). Then it takes a sample of specs out of the store
and puts them back.

Counts: `lcTable<T>`, the entries of table T and `lcTable<T>Bad`, those in one
of the two and not the other, for the tables of `tableSummary`; for `MemberFacts`,
the members whose recorded source, provisional mark or lambda key is not the one
their key gives; for `Signatures`, the globals whose signature differs from the
one inferred with nothing translated. `lcRemoved`, the specs taken out one at a
time and put back; `lcRemovedBad`, the facts wrong after that; `lcRemovedAllBad`,
the facts wrong after the whole sample is taken out at once, against a store built
from the other specs, and after it is put back. All `...Bad` are expected 0.
`lcFacts...`: how many facts of each kind, their total characters, and the
expressions of the same nodes.

Rows: `size <key> <global> <expressions> <facts> <characters>`.

-}
contributions : Int -> BitSet -> S -> S -> S -> Results -> Results
contributions sample live fresh sDrained sLive results =
    let
        parts : Dict Int (List String)
        parts =
            Array.foldl
                (\entry ( sid, acc ) ->
                    ( sid + 1
                    , case entry of
                        Just node ->
                            Dict.insert sid (factsOf sDrained sLive sid node) acc

                        Nothing ->
                            acc
                    )
                )
                ( 0, Dict.empty )
                sLive.nodes
                |> Tuple.second

        store : Facts
        store =
            Dict.foldl (\_ fs acc -> addFacts fs acc) Dict.empty parts

        mine : Dict String (Dict String ())
        mine =
            summary live sDrained store

        tables : Dict String (Dict String ())
        tables =
            tableSummary live sDrained sLive

        step : Int
        step =
            max 1
                (Dict.size parts
                    // (if sample <= 0 then
                            200

                        else
                            sample
                       )
                )

        sampled : Dict Int (List String)
        sampled =
            Dict.filter (\sid _ -> modBy step (Tuple.first (keyOf sid)) == 0) parts

        keyOf : Int -> ( Int, Int )
        keyOf sid =
            Maybe.withDefault ( 0, 0 ) (Maybe.map .key (Dict.get sid sDrained.monoKeys.records))

        singly : Facts
        singly =
            Dict.foldl (\_ fs acc -> addFacts fs (removeFacts fs acc)) store sampled

        without : Facts
        without =
            Dict.foldl (\_ fs acc -> removeFacts fs acc) store sampled

        others : Facts
        others =
            Dict.foldl
                (\sid fs acc ->
                    if Dict.member sid sampled then
                        acc

                    else
                        addFacts fs acc
                )
                Dict.empty
                parts

        again : Facts
        again =
            Dict.foldl (\_ fs acc -> addFacts fs acc) without sampled

        sizes : Dict Int Size
        sizes =
            Dict.map (\sid fs -> sizeOf (Array.get sid sLive.nodes) fs) parts

        kindCounts : Dict String Int
        kindCounts =
            Dict.foldl
                (\_ fs acc ->
                    List.foldl
                        (\f a ->
                            let
                                kind : String
                                kind =
                                    "lcFacts_" ++ Maybe.withDefault "" (List.head (String.split "|" f))
                            in
                            Dict.insert kind (1 + Maybe.withDefault 0 (Dict.get kind a)) a
                        )
                        acc
                        fs
                )
                Dict.empty
                parts

        total : (Size -> Int) -> Int
        total f =
            Dict.foldl (\_ z n -> n + f z) 0 sizes

        tableCounts : List ( String, Int )
        tableCounts =
            Dict.foldl
                (\name t acc ->
                    ( "lcTable" ++ name, Dict.size t )
                        :: ( "lcTable" ++ name ++ "Bad", mismatches t (Maybe.withDefault Dict.empty (Dict.get name mine)) )
                        :: acc
                )
                []
                tables
    in
    results
        |> addCounts tableCounts
        |> addCounts (Dict.toList kindCounts)
        |> addCounts
            [ ( "lcTableMemberFacts", Dict.size sDrained.monoKeys.keyOf )
            , ( "lcTableMemberFactsBad", wrongMemberFacts sDrained )
            , ( "lcTableSignatures", List.length (Engine.nodeGlobals sDrained.env) )
            , ( "lcTableSignaturesBad", wrongSignatures fresh sDrained )
            , ( "lcRemoved", Dict.size sampled )
            , ( "lcRemovedBad", mismatches store singly )
            , ( "lcRemovedAllBad", mismatches others without + mismatches store again )
            , ( "lcFacts", total .facts )
            , ( "lcFactsDistinct", Dict.size store )
            , ( "lcFactChars", total .chars )
            , ( "lcExprs", total .exprs )
            ]
        |> addRows
            (List.map
                (\( sid, z ) ->
                    String.join "\t"
                        [ "size"
                        , MonoKeys.showKey (keyOf sid)
                        , Maybe.withDefault "?" (Maybe.map .global (Dict.get sid sDrained.monoKeys.records))
                        , String.fromInt z.exprs
                        , String.fromInt z.facts
                        , String.fromInt z.chars
                        ]
                )
                (Dict.toList sizes)
            )


{-| Makes the choice of the merge again from what each spec contributes to it
(step R3): its global, its type after the settle passes, by the stable hash of
that type as a key, and, for the choice of the spec kept, the rendering of the
type it was filed under. `remap` is the merge's own choice, `s` the state it was
made in.

Counts: `lcTableMerge`, the specs merged away, and `lcTableMergeBad`, those for
which the two choices differ, expected 0.

-}
mergeInputs : Dict Int String -> Dict Int Int -> S -> Results -> Results
mergeInputs holders remap s0 results =
    let
        s : S
        s =
            MonoKeys.drainLogs s0

        ( groups, _ ) =
            Registry.foldlLive
                (\sid global t ( acc, mk ) ->
                    case MonoKeys.keyTypeHash s.registry t mk of
                        ( h, mk1 ) ->
                            let
                                name : String
                                name =
                                    Mono.toComparableGlobal global ++ "|" ++ MonoKeys.showKey h
                            in
                            ( Dict.insert name (sid :: Maybe.withDefault [] (Dict.get name acc)) acc, mk1 )
                )
                ( Dict.empty, s.monoKeys )
                s.registry

        rank : Int -> MemberNames.Canon -> ( ( String, Int ), MemberNames.Canon )
        rank sid canon =
            case Array.get sid s.monoKeys.filing of
                Just (Just t) ->
                    Tuple.mapFirst (\text -> ( text, sid )) (MemberNames.canonType t canon)

                _ ->
                    ( ( "", sid ), canon )

        ranked : List Int -> MemberNames.Canon -> ( List ( String, Int ), MemberNames.Canon )
        ranked ids canon0 =
            List.foldl
                (\sid ( acc, canon ) ->
                    case rank sid canon of
                        ( r, canon1 ) ->
                            ( r :: acc, canon1 )
                )
                ( [], canon0 )
                ids

        ( mine, _ ) =
            Dict.foldl
                (\_ ids ( acc, canon ) ->
                    case ids of
                        _ :: _ :: _ ->
                            case ranked ids canon of
                                ( rs, canon1 ) ->
                                    case List.sort rs of
                                        ( _, kept ) :: rest ->
                                            ( List.foldl (\( _, sid ) a -> Dict.insert (String.fromInt sid) kept a) acc rest, canon1 )

                                        [] ->
                                            ( acc, canon1 )

                        _ ->
                            ( acc, canon )
                )
                ( Dict.empty, MemberNames.canonInit holders s.lssMemberTable s.registry )
                groups

        theirs : Dict String Int
        theirs =
            Dict.foldl (\sid kept acc -> Dict.insert (String.fromInt sid) kept acc) Dict.empty remap
    in
    addCounts [ ( "lcTableMerge", Dict.size remap ), ( "lcTableMergeBad", mismatches mine theirs ) ] results


type alias Size =
    { exprs : Int, facts : Int, chars : Int }


sizeOf : Maybe (Maybe Mono.MonoNode) -> List String -> Size
sizeOf entry fs =
    let
        plusOne : Mono.MonoExpr -> Int -> Int
        plusOne _ n =
            n + 1

        exprs : Int
        exprs =
            case entry of
                Just (Just (Mono.MonoDefine e _)) ->
                    Traverse.foldExpr plusOne 0 e

                Just (Just (Mono.MonoTailFunc _ e _)) ->
                    Traverse.foldExpr plusOne 0 e

                Just (Just (Mono.MonoPortIncoming e _)) ->
                    Traverse.foldExpr plusOne 0 e

                Just (Just (Mono.MonoPortOutgoing e _)) ->
                    Traverse.foldExpr plusOne 0 e

                _ ->
                    0
    in
    { exprs = exprs, facts = List.length fs, chars = List.foldl (\f n -> n + String.length f) 0 fs }


{-| How many keys have different values in two dictionaries, or are in one only.
-}
mismatches : Dict String v -> Dict String v -> Int
mismatches a b =
    let
        missing : Dict String v -> Dict String v -> Int
        missing x y =
            Dict.foldl
                (\k v n ->
                    if Dict.get k y == Just v then
                        n

                    else
                        n + 1
                )
                0
                x
    in
    missing a b + missing b a


{-| How many members have a recorded source, provisional mark or lambda key other
than the one their member key gives.
-}
wrongMemberFacts : S -> Int
wrongMemberFacts s =
    let
        table : Engine.LssMemberTable
        table =
            s.lssMemberTable

        right : Int -> Engine.MemberKey -> Bool
        right mid key =
            let
                source : Maybe Engine.MemberSource
                source =
                    Kv.get mid table.sources

                provisional : Bool
                provisional =
                    Kv.member mid table.provisionalStandalone

                lambda : Maybe Int
                lambda =
                    Maybe.map Tuple.first (Kv.get mid table.lambdaQualified)
            in
            case key of
                Engine.KeyGlobal g ->
                    source == Just (Engine.SourceGlobal g) && provisional && lambda == Nothing

                Engine.KeyCtor g ->
                    source == Just (Engine.SourceGlobal g) && provisional && lambda == Nothing

                Engine.KeyGround g _ ->
                    -- Its own global reads it by the source, so the lambda key may be there or not.
                    source == Just (Engine.SourceGlobal g) && not provisional

                Engine.KeyKernel home name ->
                    case source of
                        Just (Engine.SourceKernel ( _, h, n )) ->
                            h == home && n == name && not provisional && lambda == Nothing

                        _ ->
                            False

                Engine.KeyAccessor _ ->
                    source == Nothing && not provisional && lambda == Nothing

                Engine.KeyPap g n ->
                    source == Just (Engine.SourcePap g n) && not provisional && lambda == Nothing

                Engine.KeyLambda (Engine.FamilyKey raw _ tag) _ ->
                    source == Nothing && not provisional && lambda == Just (Engine.qualifiedRawKey raw tag)
    in
    Dict.foldl
        (\mid key n ->
            if right mid key then
                n

            else
                n + 1
        )
        0
        s.monoKeys.keyOf


{-| How many globals have a signature that the loop inferred and that is not the
one inferred with nothing translated.
-}
wrongSignatures : S -> S -> Int
wrongSignatures fresh s =
    List.foldl
        (\g n ->
            if (Engine.globalIdOf g s |> Maybe.andThen (\id -> Engine.lssSignatureOf id s)) == Nothing then
                n

            else if Tuple.first (ReadSet.signatureHash s g s.monoKeys) == Tuple.first (ReadSet.signatureHash fresh g fresh.monoKeys) then
                n

            else
                n + 1
        )
        0
        (Engine.nodeGlobals s.env)
