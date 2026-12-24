module Compiler.Monomorphize.Solver.SpecState exposing
    ( Input, noInput, Output, noOutput, outputLine, modeFor
    , File, parse, encode
    , Warm, load, install, isTaken
    , Written, write, unchanged
    , Verdict, verify, ReadBack, readBack
    , keepFacts
    )

{-| The state file of an entry point: what the solver's work loop made of each
specialization of the last build, in a form a later build can use
(plans/incremental-front-end-05-skip-global-phase.md, S5 to S7;
design\_docs/incremental-builds/stable-ids/m3-global-phase-reuse-design.md).

The file holds one record per live spec: its filing key, that is its global and
the type it was demanded at; a hash of everything its translation read of the
program (`Compiler.Monomorphize.Solver.ReadSet`); its node, its completed type
and the writes it made to the run's tables, as
`Compiler.Monomorphize.Solver.SpecCodec` writes them; and the specs its node
references. It also names, with no record, the constructor specs that only a
write names.

A record _holds_ in this program when the facts its translation read have the
values they had, and everything it names still exists. A translation is a
function of its filing key and those facts (MONO\_040, MONO\_042), so the stored
item is then what the translation would give.

**The warm loop** is the work loop itself: the same worklist, started from the
same roots. Only the treatment of one work item differs: if the record filed
under the item's key holds, the stored item is installed, and otherwise the spec
is translated. Either way the specs its node references are scheduled next, so
the loop marks what the roots reach over stored and new edges alike, reads no
record nothing reaches, and drops what an edit made unreachable. The result is
that of some order of translating every spec, and the output does not depend on
the order (MONO\_039).

**One file.** The tables, the facts and the nodes are in one file, written under
a temporary name and renamed (`Compiler.GenerateMlir.Store`), so there is no
second file it could disagree with. It is written only when it would change.

**Order.** Specs are written by the names of their globals, then by their filing
keys, and the tables fill in that order (`SpecCodec`), so the file depends on the
program alone: a build that installed records writes the bytes that a build from
nothing does. `write` therefore copies an installed record's node without
reading it, and only renumbers the lists that lead from it to the tables.

@docs Input, noInput, Output, noOutput, outputLine, modeFor
@docs keepFacts


# The file

@docs File, parse, encode


# The warm loop

@docs Warm, load, install, isTaken


# Writing

@docs Written, write, unchanged


# Checks

@docs Verdict, verify, ReadBack, readBack

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..), Val(..))
import Compiler.Monomorphize.Solver.Translate as Translate
import Dict exposing (Dict)
import Eco.Hash
import Utils.Bytes.Encode as UE



-- ====== IN AND OUT ======


{-| What a build gives the monomorphizer: what to do with the state file
(`Config.NamesConfig.specState`), and the file of the last build, if there is
one.
-}
type alias Input =
    { mode : Config.UnitCache
    , bytes : Maybe Bytes
    }


{-| No state file.
-}
noInput : Input
noInput =
    { mode = Config.CacheOff, bytes = Nothing }


{-| What the monomorphizer gives back: the file to write, if it changed, and
counts for the `STATE` line of `--stats`.
-}
type alias Output =
    { bytes : Maybe Bytes
    , counts : List ( String, Int )
    }


{-| Nothing to write or to report.
-}
noOutput : Output
noOutput =
    { bytes = Nothing, counts = [] }


{-| The counts as one line.
-}
outputLine : Output -> String
outputLine o =
    String.join " " (List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n) o.counts)


{-| What the state file does in a build: `names.specState`, but nothing where a
record would not cover what the loop reads or a check needs the loop to run:

  - without the solver engine or stable names (NAME\_001), or on a host whose
    compiler has no hash of itself, which the file's stamp needs;
  - with a spec budget, which makes a filing key depend on the specs before it;
  - with a check, probe or fault of `test`; `test.shuffle` may be on, since no
    record depends on the order of the work;
  - with `lss.report`, `names.monoKeys` or `names.dump`, whose counts and rows
    come from translating.

-}
modeFor : Config.EcoConfig -> Config.UnitCache
modeFor ecoConfig =
    let
        test : Config.TestConfig
        test =
            ecoConfig.test

        plain : Config.TestConfig
        plain =
            Config.default.test
    in
    if
        (ecoConfig.mono.engine == Config.EngineSolver)
            && ecoConfig.names.stable
            && (Eco.Hash.executableHash /= "")
            && (ecoConfig.mono.lss.maxSpecsPerGlobal <= 0)
            && ({ test | shuffle = plain.shuffle, shuffleSolver = plain.shuffleSolver } == plain)
            && not ecoConfig.mono.lss.report
            && not ecoConfig.names.monoKeys
            && String.isEmpty ecoConfig.names.dump
    then
        ecoConfig.names.specState

    else
        Config.CacheOff


{-| The state with the facts of each item kept from here on: what it reads and
writes (`Engine.StaleLog.facts`), and the filing types and member keys
(`Engine.MonoKeys`), but no record hashes.
-}
keepFacts : S -> S
keepFacts s =
    let
        l : Engine.StaleLog
        l =
            s.staleLog

        off : Engine.MonoKeys
        off =
            Engine.disabledMonoKeys
    in
    { s
        | staleLog = { l | facts = True }
        , monoKeys =
            if s.monoKeys.enabled then
                s.monoKeys

            else
                { off | enabled = True, holders = s.env.lambdaHolders }
    }



-- ====== THE FILE ======


{-| A state file. `specs` are in the file's order, and refer to `strings` and
`rows` by index.
-}
type alias File =
    { entry : String
    , strings : List String
    , rows : List Row
    , specs : List Stored
    }


{-| A spec. `names` are the strings of its global: author, project, module and
name, or the field of an accessor.
-}
type alias Stored =
    { names : List Int
    , filing : Int
    , key : ( Int, Int )
    , body : Maybe Body
    }


{-| A spec's record: the hash of its definition's facts; the names of the facts
its translation logged, and their hash; and its item (`SpecCodec.Item`), whose
`specs` are indexes into the file's.
-}
type alias Body =
    { static : ( Int, Int )
    , reads : List Int
    , logged : ( Int, Int )
    , rows : List Int
    , strings : List Int
    , specs : List Int
    , edges : Int
    , lambdas : Int
    , blob : Bytes
    }


{-| The version of the layout below.
-}
formatVersion : Int
formatVersion =
    1


{-| A key's two parts are below 2^52, so a float holds each exactly.
-}
hashE : ( Int, Int ) -> BE.Encoder
hashE ( a, b ) =
    BE.sequence [ BE.float64 Bytes.LE (toFloat a), BE.float64 Bytes.LE (toFloat b) ]


hashD : BD.Decoder ( Int, Int )
hashD =
    BD.map2 (\a b -> ( floor a, floor b )) (BD.float64 Bytes.LE) (BD.float64 Bytes.LE)


stringE : String -> BE.Encoder
stringE s =
    BE.sequence [ UE.uintV (BE.getStringWidth s), BE.string s ]


stringD : BD.Decoder String
stringD =
    Codec.tok |> BD.andThen BD.string


{-| The bytes of a file. A spec's names and its static hash are left out where
they are those of the spec before it, as they are for the specs of one global.
-}
encode : File -> Bytes
encode file =
    let
        specE : Stored -> ( List BE.Encoder, List Int, ( Int, Int ) ) -> ( List BE.Encoder, List Int, ( Int, Int ) )
        specE spec ( acc, names, static ) =
            let
                sameNames : Bool
                sameNames =
                    spec.names == names

                newStatic : ( Int, Int )
                newStatic =
                    Maybe.withDefault static (Maybe.map .static spec.body)

                flag : Bool -> Int -> Int
                flag b n =
                    if b then
                        n

                    else
                        0
            in
            ( BE.sequence
                [ UE.uintV (flag sameNames 1 + flag (spec.body /= Nothing) 2 + flag (newStatic == static) 4)
                , if sameNames then
                    BE.sequence []

                  else
                    Codec.listE UE.uintV spec.names
                , UE.uintV spec.filing
                , hashE spec.key
                , case spec.body of
                    Nothing ->
                        BE.sequence []

                    Just body ->
                        BE.sequence
                            [ if newStatic == static then
                                BE.sequence []

                              else
                                hashE body.static
                            , Codec.listE UE.uintV body.reads
                            , if List.isEmpty body.reads then
                                BE.sequence []

                              else
                                hashE body.logged
                            , Codec.listE UE.uintV body.rows
                            , Codec.listE UE.uintV body.strings
                            , Codec.listE UE.uintV body.specs
                            , UE.uintV body.edges
                            , UE.uintV body.lambdas
                            , UE.uintV (Bytes.width body.blob)
                            , BE.bytes body.blob
                            ]
                ]
                :: acc
            , spec.names
            , newStatic
            )

        ( specsRev, _, _ ) =
            List.foldl specE ( [], [], ( 0, 0 ) ) file.specs
    in
    BE.encode
        (BE.sequence
            [ UE.uintV formatVersion
            , stringE file.entry
            , Codec.listE stringE file.strings
            , Codec.listE Codec.rowEncoder file.rows
            , UE.uintV (List.length specsRev)
            , BE.sequence (List.reverse specsRev)
            ]
        )


{-| Reads a file; `Nothing` for bytes that `encode` does not write.
-}
parse : Bytes -> Maybe File
parse bytes =
    let
        when : Bool -> a -> BD.Decoder a -> BD.Decoder a
        when present other d =
            if present then
                d

            else
                BD.succeed other

        bodyD : Bool -> ( Int, Int ) -> BD.Decoder Body
        bodyD sameStatic static =
            BD.map2 Tuple.pair (when (not sameStatic) static hashD) (Codec.listD Codec.tok)
                |> BD.andThen
                    (\( static1, reads ) ->
                        BD.map2 (\f ( edges, lambdas, blob ) -> f edges lambdas blob)
                            (BD.map4 (Body static1 reads)
                                (when (not (List.isEmpty reads)) ( 0, 0 ) hashD)
                                (Codec.listD Codec.tok)
                                (Codec.listD Codec.tok)
                                (Codec.listD Codec.tok)
                            )
                            (BD.map3 (\a b c -> ( a, b, c )) Codec.tok Codec.tok (Codec.tok |> BD.andThen BD.bytes))
                    )

        specD : List Int -> ( Int, Int ) -> BD.Decoder Stored
        specD names static =
            Codec.tok
                |> BD.andThen
                    (\flags ->
                        BD.map4 Stored
                            (when (modBy 2 flags == 0) names (Codec.listD Codec.tok))
                            Codec.tok
                            hashD
                            (when (modBy 2 (flags // 2) == 1) Nothing (BD.map Just (bodyD (modBy 2 (flags // 4) == 1) static)))
                    )

        specsD : Int -> BD.Decoder (List Stored)
        specsD count =
            BD.loop { left = count, names = [], static = ( 0, 0 ), acc = [] }
                (\st ->
                    if st.left <= 0 then
                        BD.succeed (BD.Done (List.reverse st.acc))

                    else
                        BD.map
                            (\spec ->
                                BD.Loop
                                    { left = st.left - 1
                                    , names = spec.names
                                    , static = Maybe.withDefault st.static (Maybe.map .static spec.body)
                                    , acc = spec :: st.acc
                                    }
                            )
                            (specD st.names st.static)
                )
    in
    BD.decode
        (Codec.tok
            |> BD.andThen
                (\version ->
                    if version == formatVersion then
                        BD.map4 File stringD (Codec.listD stringD) (Codec.listD Codec.rowDecoder) (Codec.tok |> BD.andThen specsD)

                    else
                        BD.fail
                )
        )
        bytes


{-| What a file is for: the entry module, and whether the first type variable of
the program is a `number`, which every boxed variable of a filing type then
counts as (`SpecCodec.varRow`).
-}
entryOf : S -> String
entryOf s =
    MonoKeys.monoGlobalName (Mono.Global s.env.currentModule "")
        ++ (if Dict.get 0 s.env.superStatic == Just Vars.Number then
                "number"

            else
                ""
           )


globalOf : Array String -> List Int -> Maybe Mono.Global
globalOf strings names =
    case List.filterMap (\i -> Array.get i strings) names of
        [ author, project, moduleName, name ] ->
            Just (Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name)

        [ field ] ->
            Just (Mono.Accessor field)

        _ ->
            Nothing



-- ====== LOADING ======


{-| A file as this run can use it. `vals` and `specOf` give what each row and
each spec of the file is here (-1 for a spec whose type cannot be read);
`filed` the index of the record filed under each spec that has one, and `usable`
of those that hold.
-}
type alias Warm =
    { file : File
    , strings : Array String
    , specs : Array Stored
    , rows : Array Row
    , vals : Array Val
    , rawOf : Dict String Int
    , specOf : Array Int
    , filed : Dict Int Int
    , usable : Dict Int Int
    , reader : ReadSet.Reader
    , table : ReadSet.Table
    , counts : Counts
    }


{-| The records of a file: how many there are, and how many do not hold because
of a fact of their definition, of a fact their translation logged, or of
something they name that is gone.
-}
type alias Counts =
    { bodies : Int
    , badStatic : Int
    , badLogged : Int
    , badNames : Int
    }


{-| Reads a file into the run `s`, whose signatures are all inferred, and tells
which records hold. `Nothing` for the file of another entry point.

Every spec the file names is filed in the registry, so that a demand for it,
from a stored item or a new one, finds it under its number. Nothing is
scheduled: a spec that is filed but that no finished item references gets no
node, like one that a discarded translation demanded (MONO\_041).

-}
load : File -> S -> Maybe ( Warm, S )
load file s0 =
    if file.entry /= entryOf s0 then
        Nothing

    else
        let
            strings : Array String
            strings =
                Array.fromList file.strings

            rawOf : Dict String Int
            rawOf =
                Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

            ( vals, s1 ) =
                importRows rawOf strings file.rows s0

            ( specOfRev, filed, s2 ) =
                List.foldl (fileSpec rawOf strings (Array.fromList file.rows) vals) ( [], ( 0, Dict.empty ), s1 ) file.specs

            specOf : Array Int
            specOf =
                Array.fromList (List.reverse specOfRev)

            s3 : S
            s3 =
                MonoKeys.drainLogs s2

            ( reader, table0 ) =
                ReadSet.reader s3

            check : Stored -> Checked -> Checked
            check spec acc =
                checkRecord strings vals specOf reader spec acc

            checked : Checked
            checked =
                List.foldl check { index = 0, usable = Dict.empty, table = table0, counts = { bodies = 0, badStatic = 0, badLogged = 0, badNames = 0 } } file.specs
        in
        Just
            ( { file = file
              , strings = strings
              , specs = Array.fromList file.specs
              , rows = Array.fromList file.rows
              , vals = vals
              , rawOf = rawOf
              , specOf = specOf
              , filed = Tuple.second filed
              , usable = checked.usable
              , reader = reader
              , table = checked.table
              , counts = checked.counts
              }
            , { s3 | monoKeys = checked.table.keys }
            )


importRows : Dict String Int -> Array String -> List Row -> S -> ( Array Val, S )
importRows rawOf strings rows s0 =
    List.foldl
        (\row ( vals, s ) ->
            case Codec.importRow rawOf strings vals row s of
                ( val, s1 ) ->
                    ( Array.push val vals, s1 )
        )
        ( Array.empty, s0 )
        rows


{-| Files one spec of the file in the registry, with its stored key.
-}
fileSpec : Dict String Int -> Array String -> Array Row -> Array Val -> Stored -> ( List Int, ( Int, Dict Int Int ), S ) -> ( List Int, ( Int, Dict Int Int ), S )
fileSpec rawOf strings rows vals spec ( acc, ( index, filed ), s0 ) =
    let
        ( filing, s ) =
            Codec.importRowsFor rawOf strings rows vals [ spec.filing ] s0
    in
    case ( globalOf strings spec.names, filing ) of
        ( Just global, [ VType t ] ) ->
            case Engine.enqueueSpec global t s of
                ( sid, s1 ) ->
                    let
                        mk : Engine.MonoKeys
                        mk =
                            s1.monoKeys
                    in
                    ( sid :: acc
                    , ( index + 1
                      , if spec.body == Nothing then
                            filed

                        else
                            Dict.insert sid index filed
                      )
                    , { s1 | monoKeys = { mk | specKeys = Dict.insert sid spec.key mk.specKeys } }
                    )

        _ ->
            ( -1 :: acc, ( index + 1, filed ), s )


type alias Checked =
    { index : Int
    , usable : Dict Int Int
    , table : ReadSet.Table
    , counts : Counts
    }


checkRecord : Array String -> Array Val -> Array Int -> ReadSet.Reader -> Stored -> Checked -> Checked
checkRecord strings vals specOf reader spec acc =
    let
        counts : Counts
        counts =
            acc.counts

        counted : Counts
        counted =
            { counts | bodies = counts.bodies + 1 }

        rowKnown : Int -> Bool
        rowKnown i =
            case Array.get i vals of
                Just VBad ->
                    False

                Just _ ->
                    True

                Nothing ->
                    False

        specKnown : Int -> Bool
        specKnown i =
            Maybe.withDefault -1 (Array.get i specOf) >= 0
    in
    case ( spec.body, globalOf strings spec.names ) of
        ( Just body, Just global ) ->
            case ReadSet.staticHash reader global acc.table of
                ( static, table1 ) ->
                    if static /= body.static then
                        { acc | index = acc.index + 1, table = table1, counts = { counted | badStatic = counts.badStatic + 1 } }

                    else
                        case ReadSet.loggedHash reader global (List.filterMap (\i -> Array.get i strings) body.reads) table1 of
                            ( logged, table2 ) ->
                                if logged /= body.logged then
                                    { acc | index = acc.index + 1, table = table2, counts = { counted | badLogged = counts.badLogged + 1 } }

                                else if specKnown acc.index && List.all rowKnown body.rows && List.all specKnown body.specs then
                                    { index = acc.index + 1
                                    , table = table2
                                    , usable = Dict.insert (Maybe.withDefault -1 (Array.get acc.index specOf)) acc.index acc.usable
                                    , counts = counted
                                    }

                                else
                                    { acc | index = acc.index + 1, table = table2, counts = { counted | badNames = counts.badNames + 1 } }

        _ ->
            { acc | index = acc.index + 1 }



-- ====== INSTALLING A RECORD ======


{-| Tells whether the spec's item is taken from the file.
-}
isTaken : Warm -> Mono.SpecId -> Bool
isTaken warm specId =
    Dict.member specId warm.usable


{-| Finishes the work item of a spec from its record instead of translating it:
its node, its completed type, its writes, and the specs its node references are
scheduled (`Engine.scheduleReferenced`). `Nothing` when no record of it holds;
an error when the record cannot be read.
-}
install : Warm -> Mono.SpecId -> S -> Maybe (Result String S)
install warm specId s0 =
    case Dict.get specId warm.usable |> Maybe.andThen (\i -> Array.get i warm.specs) |> Maybe.andThen .body of
        Nothing ->
            Nothing

        Just body ->
            let
                base : Int
                base =
                    s0.lambdaCounter

                specs : List Int
                specs =
                    List.filterMap (\i -> Array.get i warm.specOf) body.specs

                ( vals, sV ) =
                    Codec.importRowsFor warm.rawOf warm.strings warm.rows warm.vals body.rows s0
            in
            case
                Codec.decodeItem
                    { vals = Array.fromList vals
                    , strings = Array.fromList (List.filterMap (\i -> Array.get i warm.strings) body.strings)
                    , specs = Array.fromList specs
                    , uidOf = \k -> base + k
                    , rawOf = warm.rawOf
                    }
                    body.blob
            of
                Nothing ->
                    Just (Err "a record of the state file cannot be read")

                Just item ->
                    let
                        s1 : S
                        s1 =
                            Engine.resetItem sV

                        aux : Engine.ItemAux
                        aux =
                            s1.itemAux

                        s2 : S
                        s2 =
                            List.foldl applyWrite
                                { s1
                                    | itemAux = { aux | currentSpecId = Just specId }
                                    , lambdaCounter = base + body.lambdas
                                    , registry = Registry.updateRegistryType specId item.completed s1.registry
                                    , nodes = Engine.arraySetGrowing specId (Just item.node) s1.nodes
                                }
                                item.writes

                        s3 : S
                        s3 =
                            Engine.scheduleReferenced (List.take body.edges specs) s2

                        aux3 : Engine.ItemAux
                        aux3 =
                            s3.itemAux
                    in
                    Just (Ok { s3 | itemAux = { aux3 | currentSpecId = Nothing } })


applyWrite : Engine.LoopWrite -> S -> S
applyWrite w s =
    case w of
        Engine.WroteMuTied mid ->
            Engine.recordMuTied mid s

        Engine.WroteFlexCtor sid ->
            Engine.markFlexCtorSpec sid s

        Engine.WrotePort reg ->
            Translate.recordPort reg s



-- ====== WRITING ======


{-| Tells whether the file the run started from is the one `write` would make:
every live spec was installed, and every record was reached.
-}
unchanged : Warm -> List Mono.SpecId -> Bool
unchanged warm live =
    List.length live == warm.counts.bodies && List.all (isTaken warm) live


{-| A file being made: the file; the tables as they were filled; what each of
its specs is in the run; and the run's closure numbers and the number of type
variables of each record that was encoded, by its spec.
-}
type alias Written =
    { file : File
    , tables : Codec.Tables
    , specIds : Array Int
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    }


type alias Filling =
    { t : Codec.Tables
    , table : ReadSet.Table
    , rowMap : Array Int
    , stringMap : Array Int
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    }


ctxOf : S -> Codec.Ctx
ctxOf s =
    { reg = s.registry, sources = s.lssMemberTable.sources, classes = s.env.superStatic }


readsOf : S -> Int -> List String
readsOf s specId =
    Maybe.withDefault [] (Dict.get specId s.staleLog.readsOf)


writesOf : S -> Int -> List Engine.LoopWrite
writesOf s specId =
    Maybe.withDefault [] (Dict.get specId s.staleLog.writes)


{-| Makes the file of a drained run `s`, whose signatures are all inferred and
whose reachable specs are `live`. The records of the specs that were installed
from `warm` are taken from its file.
-}
write : Maybe Warm -> List Mono.SpecId -> S -> Written
write maybeWarm live s =
    let
        ( reader, table0 ) =
            case maybeWarm of
                Just warm ->
                    ( warm.reader, warm.table )

                Nothing ->
                    ReadSet.reader s

        takenBody : Int -> Maybe ( Warm, Body )
        takenBody specId =
            case maybeWarm of
                Just warm ->
                    Dict.get specId warm.usable
                        |> Maybe.andThen (\i -> Array.get i warm.specs)
                        |> Maybe.andThen .body
                        |> Maybe.map (Tuple.pair warm)

                Nothing ->
                    Nothing

        named : Int -> List Int
        named specId =
            case takenBody specId of
                Just ( warm, body ) ->
                    List.filterMap (\i -> Array.get i warm.specOf) (List.drop body.edges body.specs)

                Nothing ->
                    List.filterMap
                        (\w ->
                            case w of
                                Engine.WroteFlexCtor sid ->
                                    Just sid

                                _ ->
                                    Nothing
                        )
                        (writesOf s specId)

        liveSet : Dict Int ()
        liveSet =
            Dict.fromList (List.map (\sid -> ( sid, () )) live)

        everySpec : List Int
        everySpec =
            Dict.keys (List.foldl (\sid acc -> List.foldl (\x -> Dict.insert x ()) acc (named sid)) liveSet live)

        ( keyed, keys1 ) =
            List.foldl
                (\sid ( acc, keys ) ->
                    case ( Registry.lookupSpecKey sid s.registry, MonoKeys.specKey s.registry sid keys ) of
                        ( Just ( global, _ ), ( key, keysNext ) ) ->
                            ( ( MonoKeys.monoGlobalName global, key, sid ) :: acc, keysNext )

                        ( Nothing, _ ) ->
                            ( acc, keys )
                )
                ( [], s.monoKeys )
                everySpec

        ordered : List ( String, ( Int, Int ), Int )
        ordered =
            List.sort keyed

        indexOf : Dict Int Int
        indexOf =
            List.foldl (\( _, _, sid ) ( i, acc ) -> ( i + 1, Dict.insert sid i acc )) ( 0, Dict.empty ) ordered
                |> Tuple.second

        ctx : Codec.Ctx
        ctx =
            ctxOf s

        ( headsRev, t1 ) =
            List.foldl (headOf ctx s) ( [], Codec.emptyTables keys1 ) ordered

        blank : List a -> Array Int
        blank xs =
            Array.repeat (List.length xs) -1

        filling0 : Filling
        filling0 =
            { t = t1
            , table = table0
            , rowMap = Maybe.withDefault Array.empty (Maybe.map (\w -> Array.repeat (Array.length w.rows) -1) maybeWarm)
            , stringMap = Maybe.withDefault Array.empty (Maybe.map (\w -> Array.repeat (Array.length w.strings) -1) maybeWarm)
            , encoded = Dict.empty
            , taken = 0
            }

        body_ : ( Int, Stored ) -> ( List Stored, Filling ) -> ( List Stored, Filling )
        body_ ( sid, head ) ( acc, f ) =
            if not (Dict.member sid liveSet) then
                ( head :: acc, f )

            else
                case takenBody sid of
                    Just ( warm, body ) ->
                        case copyBody warm indexOf body f of
                            ( copied, f1 ) ->
                                ( { head | body = Just copied } :: acc, { f1 | taken = f1.taken + 1 } )

                    Nothing ->
                        case newBody ctx reader indexOf s sid f of
                            ( made, f1 ) ->
                                ( { head | body = made } :: acc, f1 )

        ( specsRev, filled ) =
            List.foldl body_ ( [], filling0 ) (List.reverse headsRev)
    in
    { file =
        { entry = entryOf s
        , strings = List.reverse filled.t.strings
        , rows = List.reverse filled.t.rows
        , specs = List.reverse specsRev
        }
    , tables = filled.t
    , specIds = Array.fromList (List.map (\( _, _, sid ) -> sid) ordered)
    , encoded = filled.encoded
    , taken = filled.taken
    }


{-| A spec without its record.
-}
headOf : Codec.Ctx -> S -> ( String, ( Int, Int ), Int ) -> ( List ( Int, Stored ), Codec.Tables ) -> ( List ( Int, Stored ), Codec.Tables )
headOf ctx s ( _, key, sid ) ( acc, t ) =
    case ( Registry.lookupSpecKey sid s.registry, Array.get sid s.monoKeys.filing ) of
        ( Just ( global, _ ), Just (Just filing) ) ->
            let
                names : List String
                names =
                    case global of
                        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
                            [ author, project, moduleName, name ]

                        Mono.Accessor field ->
                            [ field ]

                ( is, t1 ) =
                    addStrings names t

                ( row, t2 ) =
                    Codec.filingRow ctx
                        (if s.env.lss.enabled then
                            -- What the registry stores for a demand; a root was filed under its own type.
                            Mono.specKeyType filing

                         else
                            filing
                        )
                        t1
            in
            ( ( sid, { names = is, filing = row, key = key, body = Nothing } ) :: acc, t2 )

        _ ->
            -- Every spec has a filing type while facts are kept.
            case Codec.addRow Codec.badRow t of
                ( row, t1 ) ->
                    ( ( sid, { names = [], filing = row, key = key, body = Nothing } ) :: acc, t1 )


addStrings : List String -> Codec.Tables -> ( List Int, Codec.Tables )
addStrings ss t0 =
    List.foldl
        (\x ( acc, t ) ->
            case Codec.addString x t of
                ( i, t1 ) ->
                    ( i :: acc, t1 )
        )
        ( [], t0 )
        ss
        |> Tuple.mapFirst List.reverse


{-| The record of a spec this run translated.
-}
newBody : Codec.Ctx -> ReadSet.Reader -> Dict Int Int -> S -> Int -> Filling -> ( Maybe Body, Filling )
newBody ctx reader indexOf s sid f =
    case ( Registry.lookupSpecKey sid s.registry, Array.get sid s.nodes ) of
        ( Just ( global, completed ), Just (Just node) ) ->
            let
                reads : List String
                reads =
                    readsOf s sid

                ( item, t1 ) =
                    Codec.encodeItem ctx node completed (writesOf s sid) f.t

                ( readNames, t2 ) =
                    addStrings reads t1

                ( static, table1 ) =
                    ReadSet.staticHash reader global f.table

                ( logged, table2 ) =
                    ReadSet.loggedHash reader global reads table1
            in
            ( Just
                { static = static
                , reads = readNames
                , logged = logged
                , rows = item.rows
                , strings = item.strings
                , specs = List.map (\x -> Maybe.withDefault -1 (Dict.get x indexOf)) item.specs
                , edges = item.edges
                , lambdas = item.lambdas
                , blob = item.blob
                }
            , { f | t = t2, table = table2, encoded = Dict.insert sid ( item.uids, item.vars ) f.encoded }
            )

        _ ->
            ( Nothing, f )


{-| The record of an installed spec, its lists renumbered for the new file.
-}
copyBody : Warm -> Dict Int Int -> Body -> Filling -> ( Body, Filling )
copyBody warm indexOf body f0 =
    let
        ( rows, f1 ) =
            copyRows warm body.rows f0

        ( strings, f2 ) =
            copyStrings warm body.strings f1

        ( reads, f3 ) =
            copyStrings warm body.reads f2

        newSpec : Int -> Int
        newSpec i =
            Array.get i warm.specOf
                |> Maybe.andThen (\sid -> Dict.get sid indexOf)
                |> Maybe.withDefault -1
    in
    ( { body | rows = rows, strings = strings, reads = reads, specs = List.map newSpec body.specs }, f3 )


copyRows : Warm -> List Int -> Filling -> ( List Int, Filling )
copyRows warm is f0 =
    List.foldl
        (\i ( acc, f ) ->
            case copyRow warm i f of
                ( j, f1 ) ->
                    ( j :: acc, f1 )
        )
        ( [], f0 )
        is
        |> Tuple.mapFirst List.reverse


copyStrings : Warm -> List Int -> Filling -> ( List Int, Filling )
copyStrings warm is f0 =
    List.foldl
        (\i ( acc, f ) ->
            case copyString warm i f of
                ( j, f1 ) ->
                    ( j :: acc, f1 )
        )
        ( [], f0 )
        is
        |> Tuple.mapFirst List.reverse


copyString : Warm -> Int -> Filling -> ( Int, Filling )
copyString warm i f =
    let
        known : Int
        known =
            Maybe.withDefault -1 (Array.get i f.stringMap)
    in
    if known >= 0 then
        ( known, f )

    else
        case Codec.addString (Maybe.withDefault "" (Array.get i warm.strings)) f.t of
            ( j, t1 ) ->
                ( j, { f | t = t1, stringMap = Array.set i j f.stringMap } )


{-| A row after the rows it is made of, then its strings: the order in which
encoding a type or a member adds them.
-}
copyRow : Warm -> Int -> Filling -> ( Int, Filling )
copyRow warm i f0 =
    let
        known : Int
        known =
            Maybe.withDefault -1 (Array.get i f0.rowMap)
    in
    if known >= 0 then
        ( known, f0 )

    else
        case Array.get i warm.rows of
            Nothing ->
                ( -1, f0 )

            Just (Row tag nums ss kids) ->
                let
                    ( kids1, f1 ) =
                        copyRows warm kids f0

                    ( ss1, f2 ) =
                        copyStrings warm ss f1

                    ( j, t1 ) =
                        Codec.addRow (Row tag nums ss1 kids1) f2.t
                in
                ( j, { f2 | t = t1, rowMap = Array.set i j f2.rowMap } )



-- ====== CHECKS ======


{-| How the records of an old file stand against those a build from nothing
made. `kept` hold and are what was made; `wrong` hold and are not, which must
never be; `changed` do not hold and differ; `idle` do not hold and are the same;
`fresh` were made and have none in the old file; `gone` are in the old file for
specs that are no longer live. `examples` name the first wrong ones.
-}
type alias Verdict =
    { kept : Int
    , wrong : Int
    , changed : Int
    , idle : Int
    , fresh : Int
    , gone : Int
    , examples : List String
    }


{-| Compares the records of `warm`, an old file loaded into a copy of the
drained run, with those of the file `written` that the run made (`write` with
no old file).
-}
verify : Warm -> Written -> Verdict
verify warm written =
    let
        indexOf : Dict Int Int
        indexOf =
            Array.foldl (\sid ( i, acc ) -> ( i + 1, Dict.insert sid i acc )) ( 0, Dict.empty ) written.specIds
                |> Tuple.second

        same : Body -> Body -> Bool
        same a b =
            List.isEmpty (differences a b)

        step : Stored -> { i : Int, f : Filling, v : Verdict } -> { i : Int, f : Filling, v : Verdict }
        step made acc =
            let
                sid : Int
                sid =
                    Maybe.withDefault -1 (Array.get acc.i written.specIds)

                v : Verdict
                v =
                    acc.v
            in
            case ( made.body, Dict.get sid warm.filed |> Maybe.andThen (\i -> Array.get i warm.specs) |> Maybe.andThen .body ) of
                ( Nothing, _ ) ->
                    { acc | i = acc.i + 1 }

                ( Just _, Nothing ) ->
                    { acc | i = acc.i + 1, v = { v | fresh = v.fresh + 1 } }

                ( Just body, Just old ) ->
                    case copyBody warm indexOf old acc.f of
                        ( copied, f1 ) ->
                            { i = acc.i + 1
                            , f = f1
                            , v =
                                case ( isTaken warm sid, same copied body ) of
                                    ( True, True ) ->
                                        { v | kept = v.kept + 1 }

                                    ( True, False ) ->
                                        { v | wrong = v.wrong + 1, examples = List.take 10 (v.examples ++ [ nameOf written made ++ ": " ++ String.join ", " (differences copied body) ]) }

                                    ( False, _ ) ->
                                        if same copied body then
                                            { v | idle = v.idle + 1 }

                                        else
                                            { v | changed = v.changed + 1 }
                            }

        final : Verdict
        final =
            (List.foldl step
                { i = 0
                , f =
                    { t = written.tables
                    , table = warm.table
                    , rowMap = Array.repeat (Array.length warm.rows) -1
                    , stringMap = Array.repeat (Array.length warm.strings) -1
                    , encoded = Dict.empty
                    , taken = 0
                    }
                , v = { kept = 0, wrong = 0, changed = 0, idle = 0, fresh = 0, gone = 0, examples = [] }
                }
                written.file.specs
            ).v
    in
    { final | gone = warm.counts.bodies - final.kept - final.wrong - final.changed - final.idle }


{-| The parts in which two records of one file differ.
-}
differences : Body -> Body -> List String
differences a b =
    List.filterMap
        (\( label, same ) ->
            if same then
                Nothing

            else
                Just label
        )
        [ ( "static facts", a.static == b.static )
        , ( "logged facts", a.reads == b.reads && a.logged == b.logged )
        , ( "types and members", a.rows == b.rows )
        , ( "strings", a.strings == b.strings )
        , ( "specs", a.specs == b.specs && a.edges == b.edges )
        , ( "closures", a.lambdas == b.lambdas )
        , ( "node", Eco.Hash.bytes128 a.blob == Eco.Hash.bytes128 b.blob )
        ]


nameOf : Written -> Stored -> String
nameOf written spec =
    Maybe.withDefault "?" (Maybe.map MonoKeys.monoGlobalName (globalOf (Array.fromList written.file.strings) spec.names)) ++ " " ++ MonoKeys.showKey spec.key


{-| The result of reading a written file back into the run that made it: `exact`
nodes are `==` to the run's, source positions aside; `withVars` hold type
variables, which get new ids, and were compared by encoding them again, as every
node is; `differ` and `unread` must be 0. `nodeBytes` is the size of the blobs.
-}
type alias ReadBack =
    { exact : Int
    , withVars : Int
    , differ : Int
    , unread : Int
    , nodeBytes : Int
    , examples : List String
    }


{-| Checks the codec on every record of a file (S6): the file's rows are read
into the run again, each blob is decoded, and the item is compared with the
run's and encoded again, which must give the same lists and the same blob.
-}
readBack : Written -> File -> S -> ReadBack
readBack written file s0 =
    let
        strings : Array String
        strings =
            Array.fromList file.strings

        rawOf : Dict String Int
        rawOf =
            Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

        ( vals, s1 ) =
            importRows rawOf strings file.rows s0

        s : S
        s =
            MonoKeys.drainLogs s1

        tables0 : Codec.Tables
        tables0 =
            written.tables

        rows : Array Row
        rows =
            Array.fromList file.rows

        step : Stored -> { i : Int, t : Codec.Tables, r : ReadBack } -> { i : Int, t : Codec.Tables, r : ReadBack }
        step spec acc =
            let
                sid : Int
                sid =
                    Maybe.withDefault -1 (Array.get acc.i written.specIds)

                r : ReadBack
                r =
                    acc.r
            in
            case ( spec.body, Dict.get sid written.encoded, ( Array.get sid s.nodes, Registry.lookupSpecKey sid s.registry ) ) of
                ( Just body, Just ( uids, vars ), ( Just (Just node), Just ( _, completed ) ) ) ->
                    let
                        uidArray : Array Int
                        uidArray =
                            Array.fromList uids

                        r1 : ReadBack
                        r1 =
                            { r | nodeBytes = r.nodeBytes + Bytes.width body.blob }

                        specs : List Int
                        specs =
                            List.filterMap (\i -> Array.get i written.specIds) body.specs

                        -- New variables of each item may share ids with those of another here: nothing keeps the items.
                        ( itemVals, sItem ) =
                            Codec.importRowsFor rawOf strings rows vals body.rows s

                        ctx : Codec.Ctx
                        ctx =
                            ctxOf sItem
                    in
                    case
                        Codec.decodeItem
                            { vals = Array.fromList itemVals
                            , strings = Array.fromList (List.filterMap (\i -> Array.get i strings) body.strings)
                            , specs = Array.fromList specs
                            , uidOf = \k -> Maybe.withDefault -1 (Array.get k uidArray)
                            , rawOf = rawOf
                            }
                            body.blob
                    of
                        Nothing ->
                            { acc | i = acc.i + 1, r = { r1 | unread = r1.unread + 1, examples = List.take 10 (r1.examples ++ [ nameOf written spec ++ ": unread" ]) } }

                        Just item ->
                            case Codec.encodeItem ctx item.node item.completed item.writes acc.t of
                                ( again, t1 ) ->
                                    let
                                        sameBytes : Bool
                                        sameBytes =
                                            (again.rows == body.rows)
                                                && (again.strings == body.strings)
                                                && (again.specs == specs)
                                                && (again.edges == body.edges)
                                                && (Eco.Hash.bytes128 again.blob == Eco.Hash.bytes128 body.blob)

                                        sameNode : Bool
                                        sameNode =
                                            vars > 0 || (item.node == withoutPositions node && item.completed == completed)
                                    in
                                    { i = acc.i + 1
                                    , t = t1
                                    , r =
                                        if not (sameBytes && sameNode) then
                                            { r1 | differ = r1.differ + 1, examples = List.take 10 (r1.examples ++ [ nameOf written spec ++ (if sameBytes then ": read back as another node" else ": encoded again differently") ]) }

                                        else if vars > 0 then
                                            { r1 | withVars = r1.withVars + 1 }

                                        else
                                            { r1 | exact = r1.exact + 1 }
                                    }

                _ ->
                    { acc | i = acc.i + 1 }
    in
    (List.foldl step
        { i = 0
        , t = { tables0 | keys = s.monoKeys, typeOf = (Codec.emptyTables s.monoKeys).typeOf }
        , r = { exact = 0, withVars = 0, differ = 0, unread = 0, nodeBytes = 0, examples = [] }
        }
        file.specs
    ).r


{-| A node with every source position the zero one.
-}
withoutPositions : Mono.MonoNode -> Mono.MonoNode
withoutPositions node =
    case node of
        Mono.MonoDefine e t ->
            Mono.MonoDefine (positionless e) t

        Mono.MonoTailFunc params e t ->
            Mono.MonoTailFunc params (positionless e) t

        Mono.MonoPortIncoming e t ->
            Mono.MonoPortIncoming (positionless e) t

        Mono.MonoPortOutgoing e t ->
            Mono.MonoPortOutgoing (positionless e) t

        _ ->
            node


positionless : Mono.MonoExpr -> Mono.MonoExpr
positionless expr =
    Traverse.mapExpr
        (\e ->
            case e of
                Mono.MonoVarGlobal _ specId t ->
                    Just (Mono.MonoVarGlobal A.zero specId t)

                Mono.MonoVarKernel _ prefix home name t ->
                    Just (Mono.MonoVarKernel A.zero prefix home name t)

                Mono.MonoList _ es t ->
                    Just (Mono.MonoList A.zero es t)

                Mono.MonoCall _ f args t info ->
                    Just (Mono.MonoCall A.zero f args t info)

                Mono.MonoTupleCreate _ shape t ->
                    Just (Mono.MonoTupleCreate A.zero shape t)

                Mono.MonoAccessorValue _ n t ->
                    Just (Mono.MonoAccessorValue A.zero n t)

                _ ->
                    Nothing
        )
        expr
