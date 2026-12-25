module Compiler.Monomorphize.Solver.LoopCheck exposing
    ( Results, emptyResults, addCounts, addRows, bit
    , edges
    , Translator, alone
    , contributions, mergeInputs, hidden, hiddenCounts
    )

{-| Checks what reusing a specialization (_spec_) from an earlier build rests
on: that the translation of a spec does not depend on the specs translated
before it, and that what later steps read of the solver's work loop can be put
together from what each spec contributes. These checks are for tests. They run
under `Config.TestConfig.loopCheck`, a bitmask.

A spec is filed under its _key_, its global and the type it was demanded at. The
checks:

  - `edges` compares the specs that the work loop's recorded references lead to
    with those its nodes reach.
  - `alone` translates specs again, each in a state that has translated nothing,
    and compares the results.
  - `contributions` rebuilds tables of the run from what each spec contributes,
    and `mergeInputs` does the same for the merge of equal specs.
  - `hidden` and `hiddenCounts` compare what the steps after the loop make, and what
    the settle passes count, with and without the nodes of some specs, since they should decide everything from the specs' parts
    (`Compiler.Monomorphize.Contribution`).

Ids mean something only within one state. So where `alone` compares two states,
it compares specs, types and members by their hashes in
`Compiler.Monomorphize.Solver.MonoKeys`. The facts that `contributions` collects
stay within one run and hold its ids.

A check adds counts, for the `NAMES` line of `--stats`, whose names start with
`lc`, and may add rows, for the file `test.loopDump`. A count of differences does
not stop the compiler. A guard of `alone` can (`Translator`).


# Results

@docs Results, emptyResults, addCounts, addRows, bit


# Demand edges

@docs edges


# A spec translated alone

@docs Translator, alone


# Contributions

@docs contributions, mergeInputs, hidden, hiddenCounts

-}

import Array
import Bitwise
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.Contribution as Contribution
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


{-| The results of no check.
-}
emptyResults : Results
emptyResults =
    { counts = Dict.empty, rows = [] }


{-| Adds counts to the results. A count replaces an earlier one of the same
name.
-}
addCounts : List ( String, Int ) -> Results -> Results
addCounts counts r =
    { r | counts = List.foldl (\( k, n ) acc -> Dict.insert k n acc) r.counts counts }


{-| Adds rows to the results.
-}
addRows : List String -> Results -> Results
addRows rows r =
    { r | rows = List.foldl (::) r.rows rows }


{-| Tells whether a `loopCheck` mask has any of the bits set in `b`.
-}
bit : Int -> Int -> Bool
bit b mask =
    Bitwise.and mask b /= 0



-- ====== DEMAND EDGES ======


{-| Marks specs from the roots along the recorded demand edges, and compares the
marked set with `live`, the set the loop's nodes reach.

A spec's edges are the references of its node when its item finished, from which
the loop scheduled the next specs (`Engine.scheduleReferenced`,
`StaleLog.edgesOf`). They are taken as they were recorded, while `live` is
computed from the nodes after the loop. A spec that is not a root is translated
only when such an edge leads to it, so a translated spec should be live.

The counts that should be 0 are:

  - `lcEdgeDead`, the translated specs that are not live. It is set to 0 under a
    spec budget;
  - `lcEdgeMissing`, the edges that are not among the demands logged for the last
    translation pass of the item, so that a `SpecId` came from elsewhere;
  - `lcMarkMissing`, the live specs that the mark does not reach, and
    `lcMarkExtra`, the marked specs that are not live.

The others are:

  - `lcEdgeSpecs`, the translated specs, `lcEdgeLive`, those that are live, and
    `lcEdges`, their edges;
  - `lcEdgeDropped`, the demands of last passes that became no edge, and
    `lcEdgeDiscarded`, those made only by a discarded pass;
  - `lcNeverScheduled`, the `SpecId`s without a node;
  - `lcMarkAll`, the translated specs that a mark along edges and other demands
    reaches and that are not live.

The rows are `edge <key> <global> <live> <root> <edges> <dropped> <discarded>
<missing>`, separated by tabs, where the last four are lists of specs joined by
commas. A spec is written by its key, or as `?` and its `SpecId` when it has no
record (`Engine.MonoKeys`). `test/scripts/check-loop.py` marks again from these
rows.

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


{-| What a spec demanded, as sets of `SpecId`s: the edges, the demands of its
last pass that are no edge, those made only by a discarded pass, and the edges
that are in no demand of the last pass.
-}
type alias EdgeRow =
    { edges : Dict Int ()
    , dropped : Dict Int ()
    , discarded : Dict Int ()
    , missing : Dict Int ()
    }


{-| Returns the specs reached from `roots` by following `next`. A spec with no
row in the table is marked and not followed.
-}
markFrom : List Int -> (EdgeRow -> List Int) -> Dict Int EdgeRow -> BitSet
markFrom roots next table =
    markGo next table roots BitSet.empty


{-| Does the work of `markFrom`, with the specs still to visit in `stack`.
-}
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
imports this module.

`seed` files a spec and `process` translates it. `sample` is about how many
specs to take, where 0 is all. With `guard`, each translation runs under the
guard of its spec (`ReadSet.guardFor`), and a guarded read that it does not cover
stops the compiler.

-}
type alias Translator =
    { seed : Mono.Global -> Mono.MonoType -> S -> ( Mono.SpecId, S )
    , process : Mono.SpecId -> S -> Result Engine.Failure S
    , sample : Int
    , guard : Maybe (Int -> Mono.Global -> Engine.ReadGuard)
    }


{-| What a translation gives, by the keys of `MonoKeys`: the hash of its record,
the specs its node names, the demands of its last pass and of its discarded
passes, the hash of the type the registry holds for it afterwards, and its
writes to tables of the run.
-}
type alias ItemResult =
    { node : ( Int, Int )
    , refs : List ( Int, Int )
    , demands : List ( Int, Int )
    , discarded : List ( Int, Int )
    , stored : ( Int, Int )
    , writes : List String
    }


{-| Translates specs again, each in a state that has translated nothing and
given only its key, and compares what comes out with what the loop got.

`fresh` is the state before the roots are filed, with every signature inferred.
The type of the key is carried into it member by member (`importType`). A
difference points to a read of something in the run that the key does not
determine.

The counts are of specs:

  - `lcAlone`, those translated again, and `lcTraced`, those of them whose reads
    were checked, which is there only with a guard;
  - `lcAloneDiffer`, those that differ in anything or fail, and by what differs
    `lcAloneNode`, `lcAloneRefs`, `lcAloneDemands`, `lcAloneDiscarded`,
    `lcAloneStored` and `lcAloneWrites`;
  - `lcAloneFailed`, those whose second translation failed;
  - `lcAloneImport`, those with a member in the key that could not be carried
    over, or whose global or key type is not known;
  - `lcPartialKeys`, those filed under a type with an `LPartial`.

Apart from `lcAlone` and `lcTraced` they should be 0. The rows are `alone <key>
<global> <what differs>`, separated by tabs.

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


{-| Does the work of `alone` for one spec, filed under `global` and `filed`.
-}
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


{-| Returns details for a row of `alone`: the stored types when they differ, and
the demands that only one of the two translations made.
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


{-| Returns a type as text, with the keys of its members, each cut to 200
characters.
-}
typeText : S -> Mono.MonoType -> String
typeText s t =
    StaleCheck.showType t
        ++ String.concat
            (List.map
                (\m -> " " ++ String.fromInt m ++ "=" ++ Maybe.withDefault "?" (Maybe.map (Engine.memberKeyToString >> String.left 200) (Dict.get m s.monoKeys.keyOf)))
                (Mono.collectAnnoMembers t)
            )


{-| Returns the name if `yes`.
-}
differs : String -> Bool -> Maybe String
differs name yes =
    if yes then
        Just name

    else
        Nothing


{-| Adds 1 to a count.
-}
count : String -> Results -> Results
count key r =
    { r | counts = Dict.insert key (1 + Maybe.withDefault 0 (Dict.get key r.counts)) r.counts }


{-| Adds 1 to a count if `yes`.
-}
countIf : Bool -> String -> Results -> Results
countIf yes key r =
    if yes then
        count key r

    else
        r


{-| Returns what the translation of a spec gave, read from the state `s` after
it. `discardedBy` is `discardedDemands` of that state.
-}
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


{-| Returns a write as text, with the keys of `MonoKeys` in place of ids.
-}
stableWrite : S -> Engine.LoopWrite -> String
stableWrite s w =
    case w of
        Engine.WroteMuTied mid ->
            "tied " ++ MonoKeys.showKey (Tuple.first (MonoKeys.memberKey s.registry mid s.monoKeys))

        Engine.WroteFlexCtor sid ->
            "flex " ++ MonoKeys.showKey (Tuple.first (MonoKeys.specKey s.registry sid s.monoKeys))

        Engine.WrotePort reg ->
            portText s reg


{-| Returns a port registration as text: `port`, its key and the hash of its
payload type.
-}
portText : S -> Mono.PortRegistration -> String
portText s reg =
    "port " ++ reg.key ++ " " ++ MonoKeys.showKey (Tuple.first (MonoKeys.keyTypeHash s.registry reg.payloadType s.monoKeys))


{-| Returns the targets of the demands that discarded saturation passes made, by
the spec that made them.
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


{-| Tells whether an arrow of the type has an `LPartial`.
-}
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


{-| A state that members are being carried into, and how many could not be.
-}
type alias Import =
    { s : S, bad : Int }


{-| Carries a type of the state `old` over into another state, with its members as
`importMember` gives them.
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


{-| Carries over each of the types.
-}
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


{-| Carries over the members of a set and sorts their new ids. Another
annotation stays as it is.
-}
importAnno : S -> Mono.LambdaSetAnno -> Import -> ( Mono.LambdaSetAnno, Import )
importAnno old anno imp =
    case anno of
        Mono.LSet ms ->
            Tuple.mapFirst (\xs -> Mono.LSet (List.sort xs)) (importMembers old ms imp)

        Mono.LPartial ms ->
            Tuple.mapFirst (\xs -> Mono.LPartial (List.sort xs)) (importMembers old ms imp)

        _ ->
            ( anno, imp )


{-| Carries over each of the members.
-}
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


{-| Interns a member of `old` in the other state from its key, and returns its
new id. The id of a source lambda is the same in both, since the program numbers
it. A member that cannot be carried over keeps its old id and is counted.
-}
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


{-| Interns a lambda instance, with its capture signature carried over. It
records the instance's family and its raw key, with -1 in place of the spec that
minted it first.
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


{-| Carries over the entries of a capture signature.
-}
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


{-| Carries over the tokens of one entry of a capture signature.
-}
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


{-| Returns the text a member has in a capture signature. `Engine.memberTokens`
writes a set sorted by it.
-}
sigMemberText : Engine.SigMember -> String
sigMemberText m =
    case m of
        Engine.SigFamily f ->
            "f" ++ String.fromInt f

        Engine.SigMember id ->
            String.fromInt id


{-| Carries over the members of a set in a capture signature, giving a family
its number in the other state.
-}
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


{-| Adds what one spec contributes to the store.
-}
addFacts : List String -> Facts -> Facts
addFacts fs store =
    List.foldl (\f acc -> Dict.insert f (1 + Maybe.withDefault 0 (Dict.get f acc)) acc) store fs


{-| Takes what one spec contributes out of the store. A fact that is not there
leaves a `missing` fact behind, which the comparison then shows.
-}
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


{-| Returns what one spec contributes, as facts. A fact is a line of text, and
the ids in it are those of the run. Its first part says what it is:

  - `m|<member>`: a member that its node or stored type names;
  - `u|<member>`: a member it added to `muTied`;
  - `f|<spec>`: a constructor spec it demanded with an unresolved arrow;
  - `p|<port>`: a port it registered, as `portText` writes it;
  - `ha|<member>|<count>`: the parameter count of the closures with that member
    that `SettleInputs.ofParts` finds in it, or `?` when they disagree;
  - `ht|<member>|<path>`, `hv|<member>|<path>`, `hs|<member>|<path>|<member>`:
    what an arrow of such a closure's body type holds, which is ⊤, an `LVar` or
    `LPartial`, or a set;
  - `r|<constructor>|<spec>`: that it is a row of a constructor
    (`SettleInputs.ctorRowGlobal`);
  - `c|<name>|<path>`: that the type of that row has an arrow there;
  - `ct|<name>|<path>`, `cp|<name>|<path>`, `cs|<name>|<path>|<member>`,
    `cl|<name>|<path>|<spec>`: what that arrow holds, which is ⊤, an `LPartial`,
    a set, or an `LVar`.

A `cl` fact names the row, because whether its `LVar` counts depends on the `f`
fact of another spec.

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
            homeFacts (SettleInputs.ofParts (Contribution.ofNodes (Array.fromList [ Just node ])))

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


{-| Returns the `ha`, `ht`, `hv` and `hs` facts of closures (`factsOf`).
-}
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


{-| Adds a fact to the list if `yes`.
-}
factIf : Bool -> String -> List String -> List String
factIf yes f acc =
    if yes then
        f :: acc

    else
        acc


{-| Adds a fact for each member of a set, and one with no member that says there
is a set. So an empty set is not the same as no set.
-}
setFacts : String -> Maybe (List Int) -> List String -> List String
setFacts at sets acc =
    case sets of
        Just ms ->
            List.foldl (\m a -> (at ++ "|" ++ String.fromInt m) :: a) ((at ++ "|") :: acc) ms

        Nothing ->
            acc


{-| Returns the facts about the arrows of a constructor row (`factsOf`). The
cells are computed twice, with the `LVar`s counted and not, to find where they
are.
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


{-| Returns what the run's own tables say, in the form in which `summary`
rebuilds them from facts. `sLive` is `sDrained` after the specs that no root
reaches are dropped.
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
        , ( "Homes", set (homeFacts (SettleInputs.ofParts (Contribution.ofNodes sLive.nodes))) )
        , ( "CtorRows", set (rowTexts (SettleInputs.ctorRows sLive)) )
        , ( "CtorCells", set (cellTexts (SettleInputs.ctorCells sLive)) )
        ]


{-| Returns a line of text for each constructor row.
-}
rowTexts : Dict String (List ( Mono.SpecId, Mono.MonoType )) -> List String
rowTexts rows =
    Dict.foldl (\c ids acc -> List.foldl (\( i, _ ) a -> (c ++ "|" ++ String.fromInt i) :: a) acc ids) [] rows


{-| Returns lines of text for what each constructor cell holds.
-}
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


{-| Rebuilds the tables of `tableSummary` from a store of facts, the live specs,
and the member keys, which say what a member mentions.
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


{-| Stores what each live spec contributes to tables that steps after the loop
read, rebuilds the tables from that store, and compares them with the run's.
Then it takes a sample of the specs out of the store and puts them back.

The counts whose names end in `Bad` are of differences and should be 0. The
counts are:

  - `lcTable<T>`, the entries of the run's table T (`tableSummary`), and
    `lcTable<T>Bad`, how it differs from the rebuilt one (`mismatches`);
  - `lcTableMemberFacts`, the members with a key, and `lcTableMemberFactsBad`,
    those whose entries in the member table are not what their key gives;
  - `lcTableSignatures`, the globals with a node, and `lcTableSignaturesBad`,
    those with a signature other than the one inferred with nothing translated;
  - `lcRemoved`, the specs in the sample, and `lcRemovedBad`, how the store
    differs after each was taken out and put back in turn;
  - `lcRemovedAllBad`, how the store without the whole sample differs from one
    built from the other specs, plus how it differs after the sample is put back;
  - `lcFacts`, the facts of all specs, `lcFacts_<kind>`, those of one kind,
    `lcFactsDistinct`, the different ones, `lcFactChars`, the length of all, and
    `lcExprs`, the expressions in the nodes.

The rows are `size <key> <global> <expressions> <facts> <characters>`, separated
by tabs. The sample has about `sample` specs, or about 200 when that is 0.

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


{-| Makes the choice of the merge of equal specs again from what each spec
contributes to it, and compares the two choices.

Specs are merged when they have the same global and the same type after the
settle passes; here types are compared by their stable hash. The one kept is the
one whose filing type is first in the order of its text
(`MemberNames.canonType`), and among equal texts the one with the lowest
`SpecId`. `remap` is the merge's own choice, and `s0` the state it was made in.

The counts are `lcTableMerge`, the specs merged away, and `lcTableMergeBad`, how
the two choices differ (`mismatches`), which should be 0.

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


{-| Compares the graph that the steps after the loop make from all nodes, `whole`,
with the one they make when only the nodes of the specs in `kept` are there.

They must agree on everything but the nodes that are missing. The counts are
`lcTableHidden`, the specs compared, and `lcTableHiddenBad`, the kept nodes that differ
plus one for each table of the graph that does. They add to the counts of an earlier call.

-}
hidden : (Mono.SpecId -> Bool) -> Mono.MonoGraph -> Mono.MonoGraph -> Results -> Results
hidden kept (Mono.MonoGraph whole) (Mono.MonoGraph some) results =
    let
        shapes : Mono.LayoutMap (List Mono.CtorShape) -> List ( Mono.MonoType, List Mono.CtorShape )
        shapes table =
            Mono.layoutMapFoldl (\t cs acc -> ( t, cs ) :: acc) [] table

        tables : List Bool
        tables =
            [ whole.registry.reverseMapping == some.registry.reverseMapping
            , whole.registry.symbols == some.registry.symbols
            , whole.callEdges == some.callEdges
            , whole.specHasEffects == some.specHasEffects
            , whole.specValueUsed == some.specValueUsed
            , whole.lssMemberHashes == some.lssMemberHashes
            , whole.lssMemberOrigins == some.lssMemberOrigins
            , whole.main == some.main
            , whole.flagsDecoder == some.flagsDecoder
            , shapes whole.ctorShapes == shapes some.ctorShapes
            ]

        nodesBad : Int
        nodesBad =
            Array.foldl
                (\entry ( sid, n ) ->
                    ( sid + 1
                    , if not (kept sid) || Array.get sid some.nodes == Just entry then
                        n

                      else
                        n + 1
                    )
                )
                ( 0, 0 )
                whole.nodes
                |> Tuple.second

        more : String -> Int -> ( String, Int )
        more name n =
            ( name, n + Maybe.withDefault 0 (Dict.get name results.counts) )
    in
    addCounts
        [ more "lcTableHidden" (Array.length whole.nodes)
        , more "lcTableHiddenBad" (nodesBad + List.length (List.filter not tables))
        ]
        results


{-| Compares what the settle passes counted (`SigFlowStats.argFlowCensus`, kept with `lss.report` on) in a state
with all nodes and in one without some of them. The counts are `lcTablePassCounts`, the
different counts there are, and `lcTablePassCountsBad`, how the two differ (`mismatches`).
-}
hiddenCounts : S -> S -> Results -> Results
hiddenCounts whole some results =
    addCounts
        [ ( "lcTablePassCounts", Dict.size whole.lssStats.sigStats.argFlowCensus )
        , ( "lcTablePassCountsBad", mismatches whole.lssStats.sigStats.argFlowCensus some.lssStats.sigStats.argFlowCensus )
        ]
        results


{-| How large a spec's contribution is: the expressions in its node, its facts
and their total length.
-}
type alias Size =
    { exprs : Int, facts : Int, chars : Int }


{-| Returns the size of a spec's contribution, given its node and its facts.
-}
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


{-| Returns how far two dictionaries differ: 1 for each key that is in one only,
and 2 for each that has different values.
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


{-| Counts the members with a key whose entries in the member table are not what
the key gives: their source, the mark that they are provisional, and their raw
lambda key. For a `KeyGround` member the raw lambda key is not looked at.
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
                    -- Minting a root lambda records a raw lambda key, grounding a reference does not.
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


{-| Counts the globals with a signature inferred in `s` that is not the one in
`fresh`, where nothing was translated.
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
