module Compiler.Monomorphize.Solver.SpecState exposing
    ( Input, noInput, Output, noOutput, outputLine, computedLine, modeFor
    , keepFacts
    , File, parse, encode, Section, parseSection, encodeSection
    , Warm, Refusal(..), load, install, isTaken
    , Written, Part, write, unchanged
    , Verdict, verify, ReadBack, readBack
    )

{-| Lets a build reuse what the solver's work loop made of each specialization
(_spec_) in an earlier build, so that a spec whose translation would read the
same facts again need not be translated. This module makes, reads and checks the
_state file_ that carries those results over.

The file has a _record_ for each live spec, a spec that the loop's nodes reach
from the roots. A record holds:

  - the spec's _filing key_, its global and the type it was demanded at;
  - hashes of the facts its translation read of the program
    (`Compiler.Monomorphize.Solver.ReadSet`);
  - its item: its node, the type it ended with and the writes it made to tables
    of the run, in the form of `Compiler.Monomorphize.Solver.SpecCodec`;
  - the specs its node references.

The file also lists, with no record, the constructor specs that are named only
by a write.

A record _holds_ in a program when the facts its translation read have the
values they had, and the types, lambda-set members and specs it names can be
read into the run. The rest of this module rests on a rule of the solver: a
translation depends on nothing but its filing key and those facts. The item of a
record that holds is then what the translation would give.

**The warm loop** is the usual work loop, with the same worklist and the same
roots. It differs in one step: when the record of a work item's spec holds,
`install` puts the stored item in place of a translation. Either way the specs
that the node references are scheduled next. A record that no root leads to is
therefore not installed, and what an edit made unreachable gets no node.

**The sections of the file.** The specs of one module, the _home_ of their
globals, make a _section_ of the file. A section has its own tables of strings
and rows, and names a spec of another section by its filing key. So its bytes
depend on nothing but the module's own specs, their records and those keys, and
`write` copies the bytes of a section in which nothing changed (`plansOf`). The
accessor functions of records have no module and share one section.

**The order of the file.** Sections are written by home. The specs of one are
written by the name of their global and then by the hash of their filing key,
and the tables are filled in that order. So a build that installed records can
write the bytes that a build from nothing would. To do that, `write` copies the
node of an installed record without decoding it, and renumbers only the lists
that lead from it to the tables.

@docs Input, noInput, Output, noOutput, outputLine, computedLine, modeFor
@docs keepFacts


# The file

@docs File, parse, encode, Section, parseSection, encodeSection


# The warm loop

@docs Warm, Refusal, load, install, isTaken


# Writing

@docs Written, Part, write, unchanged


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
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..), Val(..))
import Compiler.Monomorphize.Solver.Translate as Translate
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Eco.Hash
import Utils.Bytes.Encode as UE



-- ====== IN AND OUT ======


{-| What a build gives the monomorphizer: what to do with the state file
(`Config.NamesConfig.specState`), the file of the last build, if there is one,
and what the definitions file needs (`DefFacts`); without it every signature is
inferred and every definition hashed.
-}
type alias Input =
    { mode : Config.UnitCache
    , bytes : Maybe Bytes
    , definitions : Maybe DefFacts.Source
    }


{-| The input of a build that uses no state file.
-}
noInput : Input
noInput =
    { mode = Config.CacheOff, bytes = Nothing, definitions = Nothing }


{-| What the monomorphizer gives back: the state file and the
definitions file to write, each if it changed, and counts for the `STATE` line of `--stats`.
-}
type alias Output =
    { bytes : Maybe Bytes
    , definitions : Maybe Bytes
    , computed : List String -- the modules whose definitions were computed anew
    , counts : List ( String, Int )
    }


{-| The output with nothing to write or report.
-}
noOutput : Output
noOutput =
    { bytes = Nothing, definitions = Nothing, computed = [], counts = [] }


{-| Returns the counts as one line, each as `name=count`.
-}
outputLine : Output -> String
outputLine o =
    String.join " " (List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n) o.counts)


{-| The names of the modules whose definitions were computed anew, when they are
some and few.
-}
computedLine : Output -> Maybe String
computedLine o =
    if List.isEmpty o.computed || List.length o.computed > 40 then
        Nothing

    else
        Just ("DEFINITIONS computed " ++ String.join " " o.computed)


{-| Returns what the state file does in a build. That is `names.specState`, or
`CacheOff` where a record would not cover what the loop reads, or something else
needs the specs to be translated:

  - without the solver engine or without stable names, or when the compiler has
    no build id or hash of its own executable;
  - with a spec budget, which makes a filing key depend on the specs before it;
  - with a setting of `test` that is not the default, except for the two that
    shuffle the work, since no record depends on its order;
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


{-| Returns the state set to keep, from here on, what `write` needs of each
item: what it reads and writes (`Engine.StaleLog.facts`), and the filing types
and stable keys (`Engine.MonoKeys`). If `MonoKeys` was off, it is turned on
without record hashes.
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


{-| A state file, cut into its sections but not decoded. `entry` starts with the
name of the entry module it is for. Each section is its home and its bytes
(`Section`). The home is `author/project/Module`, or empty for the accessors.
-}
type alias File =
    { entry : String
    , sections : List ( String, Bytes )
    }


{-| The section of one home. The `specs` are in the file's order and refer to
`strings` and `rows` by index. `outside` has the filing keys of the specs of
other sections that the records name.
-}
type alias Section =
    { strings : List String
    , rows : List Row
    , outside : List ( Int, Int )
    , specs : List Stored
    }


{-| A spec of a section. `names` are the strings of its global: author, project,
module and name, or the field of an accessor. `filing` is the row of its filing
type and `key` the hash of its filing key. `body` is its record, if it has one.
-}
type alias Stored =
    { names : List Int
    , filing : Int
    , key : ( Int, Int )
    , body : Maybe Body
    }


{-| A spec's record.

`static` is the hash of the facts that follow from its definition. `reads` are
the names of the facts its translation logged, and `logged` is their hash. The
other fields are its item (`SpecCodec.Item`). An index in its `specs` that is
below the number of the section's specs is one of those, and the indexes from
there on are the section's `outside` keys.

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


{-| The version of the file's layout, which includes the layout of `SpecCodec`.
`parse` takes no other.
-}
formatVersion : Int
formatVersion =
    2


{-| Writes the two parts of a hash as floats. Each part is below 2^52, so a
float holds it exactly.
-}
hashE : ( Int, Int ) -> BE.Encoder
hashE ( a, b ) =
    BE.sequence [ BE.float64 Bytes.LE (toFloat a), BE.float64 Bytes.LE (toFloat b) ]


{-| A decoder for a hash written by `hashE`.
-}
hashD : BD.Decoder ( Int, Int )
hashD =
    BD.map2 (\a b -> ( floor a, floor b )) (BD.float64 Bytes.LE) (BD.float64 Bytes.LE)


{-| Writes a string as its length in bytes and its UTF-8 bytes.
-}
stringE : String -> BE.Encoder
stringE s =
    BE.sequence [ UE.uintV (BE.getStringWidth s), BE.string s ]


{-| A decoder for a string written by `stringE`.
-}
stringD : BD.Decoder String
stringD =
    Codec.tok |> BD.andThen BD.string


{-| Returns the bytes of a file: its version and entry, the home and length of
each section, and the sections one after the other.
-}
encode : File -> Bytes
encode file =
    BE.encode
        (BE.sequence
            [ UE.uintV formatVersion
            , stringE file.entry
            , Codec.listE (\( home, bytes ) -> BE.sequence [ stringE home, UE.uintV (Bytes.width bytes) ]) file.sections
            , BE.sequence (List.map (\( _, bytes ) -> BE.bytes bytes) file.sections)
            ]
        )


{-| Cuts the bytes of a file into its sections. It returns `Nothing` for another
format version and for bytes that are cut short. It does not look into the
sections (`parseSection`), nor check that nothing follows the file.
-}
parse : Bytes -> Maybe File
parse bytes =
    let
        sectionsD : List ( String, Int ) -> BD.Decoder (List ( String, Bytes ))
        sectionsD index =
            BD.loop ( index, [] )
                (\( left, acc ) ->
                    case left of
                        [] ->
                            BD.succeed (BD.Done (List.reverse acc))

                        ( home, length ) :: rest ->
                            BD.map (\section -> BD.Loop ( rest, ( home, section ) :: acc )) (BD.bytes length)
                )
    in
    BD.decode
        (Codec.tok
            |> BD.andThen
                (\version ->
                    if version == formatVersion then
                        BD.map2 File stringD (Codec.listD (BD.map2 Tuple.pair stringD Codec.tok) |> BD.andThen sectionsD)

                    else
                        BD.fail
                )
        )
        bytes


{-| Returns the bytes of a section.

Each spec starts with a number that adds up three flags: 1 when its names are
those of the spec before it, 2 when it has a record, and 4 when it has no static
hash other than that of the last record before it. The names and the static hash
are left out where their flag is set. The logged hash is left out when the
record has no logged facts.

-}
encodeSection : Section -> Bytes
encodeSection section =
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
            List.foldl specE ( [], [], ( 0, 0 ) ) section.specs
    in
    BE.encode
        (BE.sequence
            [ Codec.listE stringE section.strings
            , Codec.listE Codec.rowEncoder section.rows
            , Codec.listE hashE section.outside
            , UE.uintV (List.length specsRev)
            , BE.sequence (List.reverse specsRev)
            ]
        )


{-| Reads the bytes of a section. It returns `Nothing` for bytes that are cut
short or cannot be decoded. It does not check that the indexes are in range, nor
that nothing follows the section.
-}
parseSection : Bytes -> Maybe Section
parseSection bytes =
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
        (BD.map4 Section (Codec.listD stringD) (Codec.listD Codec.rowDecoder) (Codec.listD hashD) (Codec.tok |> BD.andThen specsD))
        bytes


{-| Returns the text that a file must have as its `entry` to be used. It names the
entry module, and says whether the program's type variable 0 is a `number`: that
variable also stands for the boxed variables of filing types
(`SpecCodec.varRow`), which then have that class too.
-}
entryOf : S -> String
entryOf s =
    MonoKeys.monoGlobalName (Mono.Global s.env.currentModule "")
        ++ (if Dict.get 0 s.env.superStatic == Just Vars.Number then
                "number"

            else
                ""
           )


{-| Returns the global with these names (`Stored`), or `Nothing` when they are
neither four names nor one.
-}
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


{-| A file as this run can use it.

`filed` leads from the `SpecId` of a spec that has a record to the index of its
section in `sections` and its index there, and `usable` does so where the record
holds. `sectionOf` gives the index of a section by its home. `rawOf` gives a
source lambda's id by its holder name. `reader` and `table` are for hashing
facts (`ReadSet`).

-}
type alias Warm =
    { sections : Array WarmSection
    , sectionOf : Dict String Int
    , rawOf : Dict String Int
    , filed : Dict Int ( Int, Int )
    , usable : Dict Int ( Int, Int )
    , reader : ReadSet.Reader
    , table : ReadSet.Table
    , counts : Counts
    }


{-| A section as this run can use it.

`vals` and `specOf` say what each row and each spec of the section is here, with
-1 for a spec that cannot be read or found. `specOf` has the section's own specs
and then its `outside` ones, so that it covers every index in a record's
`specs`. `bodies` is the number of records, and `bodyless` has the ids of the
specs without one.

-}
type alias WarmSection =
    { home : String
    , bytes : Bytes
    , strings : Array String
    , rows : Array Row
    , vals : Array Val
    , outside : List ( Int, Int )
    , specs : Array Stored
    , specOf : Array Int
    , bodies : Int
    , bodyless : List Int
    }


{-| Why a file is not used: a section cannot be decoded, the file is for another
entry, or that many of its specs have the filing key of a spec before them. A
reference by key to one of the latter would not say which spec is meant. A build
from nothing would write such a file again, so this reason must be reported, or
every build would be cold without a word.
-}
type Refusal
    = Unreadable
    | OtherEntry
    | DuplicateKeys Int


{-| How many records of a file were checked (`bodies`), and how many of those do
not hold. The latter are counted under the first reason found: a fact of the
definition, a fact the translation logged, or something named that cannot be
read.
-}
type alias Counts =
    { bodies : Int
    , badStatic : Int
    , badLogged : Int
    , badNames : Int
    }


{-| Reads a file into the run `s0`, whose signatures are all inferred, and finds
which records hold.

Each spec of the file whose type and global can be read is filed in the
registry, so that a demand for it finds it under its number. Filing schedules
nothing.

`facts` are facts of this program known before (`ReadSet.reader`).

-}
load : Maybe ReadSet.Table -> File -> S -> Result Refusal ( Warm, S )
load facts file s0 =
    if file.entry /= entryOf s0 then
        Err OtherEntry

    else
        let
            rawOf : Dict String Int
            rawOf =
                Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

            fileNext : ( String, Bytes ) -> Maybe Filing -> Maybe Filing
            fileNext ( home, bytes ) =
                Maybe.andThen (\acc -> Maybe.map (\section -> fileSection rawOf home bytes section acc) (parseSection bytes))
        in
        case List.foldl fileNext (Just { sections = [], count = 0, filed = Dict.empty, idOf = Dict.empty, duplicates = 0, s = s0 }) file.sections of
            Nothing ->
                Err Unreadable

            Just filing ->
                if filing.duplicates > 0 then
                    Err (DuplicateKeys filing.duplicates)

                else
                    Ok (loadFiled facts rawOf filing)


{-| Finishes `load` once the specs of all sections are filed: finds the specs that
the sections name by key, and checks the records.
-}
loadFiled : Maybe ReadSet.Table -> Dict String Int -> Filing -> ( Warm, S )
loadFiled facts rawOf filing =
    let
        resolved : WarmSection -> WarmSection
        resolved section =
            { section | specOf = List.foldl (\key acc -> Array.push (Maybe.withDefault -1 (Dict.get key filing.idOf)) acc) section.specOf section.outside }

        sections : List WarmSection
        sections =
            List.foldl (\section acc -> resolved section :: acc) [] filing.sections

        s : S
        s =
            MonoKeys.drainLogs filing.s

        ( reader, table0 ) =
            ReadSet.reader facts s

        checkSection : WarmSection -> Checked -> Checked
        checkSection section acc =
            case Array.foldl (checkRecord section reader) { acc | index = 0 } section.specs of
                done ->
                    { done | section = done.section + 1 }

        checked : Checked
        checked =
            List.foldl checkSection { section = 0, index = 0, usable = Dict.empty, table = table0, counts = { bodies = 0, badStatic = 0, badLogged = 0, badNames = 0 } } sections
    in
    ( { sections = Array.fromList sections
      , sectionOf = List.foldl (\section ( i, acc ) -> ( i + 1, Dict.insert section.home i acc )) ( 0, Dict.empty ) sections |> Tuple.second
      , rawOf = rawOf
      , filed = filing.filed
      , usable = checked.usable
      , reader = reader
      , table = checked.table
      , counts = checked.counts
      }
    , { s | monoKeys = checked.table.keys }
    )


{-| The progress of `load` through the sections, of which `sections` has those
done, newest first, and `count` their number. Their `specOf` does not cover the
outside specs yet. `idOf` leads from the filing key of a spec to its `SpecId`,
and `duplicates` counts the specs whose key was there already.
-}
type alias Filing =
    { sections : List WarmSection
    , count : Int
    , filed : Dict Int ( Int, Int )
    , idOf : Dict ( Int, Int ) Int
    , duplicates : Int
    , s : S
    }


{-| Reads the rows of a section into the run and files its specs.
-}
fileSection : Dict String Int -> String -> Bytes -> Section -> Filing -> Filing
fileSection rawOf home bytes section acc =
    let
        strings : Array String
        strings =
            Array.fromList section.strings

        rows : Array Row
        rows =
            Array.fromList section.rows

        ( vals, s1 ) =
            importRows rawOf strings section.rows acc.s

        ( warm, filing ) =
            List.foldl (fileSpec rawOf)
                ( { home = home
                  , bytes = bytes
                  , strings = strings
                  , rows = rows
                  , vals = vals
                  , outside = section.outside
                  , specs = Array.fromList section.specs
                  , specOf = Array.empty
                  , bodies = 0
                  , bodyless = []
                  }
                , { acc | s = s1 }
                )
                section.specs
    in
    { filing | sections = warm :: filing.sections, count = filing.count + 1 }


{-| Reads the rows of a section into the run, in order, and returns what each is.
-}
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


{-| Files the next spec of a section in the registry and records its stored key.
A spec whose global or type cannot be read gets the id -1.
-}
fileSpec : Dict String Int -> Stored -> ( WarmSection, Filing ) -> ( WarmSection, Filing )
fileSpec rawOf spec ( section, acc ) =
    let
        ( filing, s ) =
            Codec.importRowsFor rawOf section.strings section.rows section.vals [ spec.filing ] acc.s

        ( specId, s2 ) =
            case ( globalOf section.strings spec.names, filing ) of
                ( Just global, [ VType t ] ) ->
                    case Engine.enqueueSpec global t s of
                        ( sid, s1 ) ->
                            let
                                mk : Engine.MonoKeys
                                mk =
                                    s1.monoKeys
                            in
                            ( sid, { s1 | monoKeys = { mk | specKeys = Dict.insert sid spec.key mk.specKeys } } )

                _ ->
                    ( -1, s )

        hasBody : Bool
        hasBody =
            spec.body /= Nothing
    in
    ( { section
        | specOf = Array.push specId section.specOf
        , bodies =
            if hasBody then
                section.bodies + 1

            else
                section.bodies
        , bodyless =
            if hasBody then
                section.bodyless

            else
                specId :: section.bodyless
      }
    , { acc
        | filed =
            if hasBody && specId >= 0 then
                Dict.insert specId ( acc.count, Array.length section.specOf ) acc.filed

            else
                acc.filed
        , idOf = Dict.insert spec.key specId acc.idOf
        , duplicates =
            if Dict.member spec.key acc.idOf then
                acc.duplicates + 1

            else
                acc.duplicates
        , s = s2
      }
    )


{-| The progress of `checkRecord` through the specs of a file. `section` and
`index` are those of the next spec, and `usable` has the records that hold, by
their `SpecId`.
-}
type alias Checked =
    { section : Int
    , index : Int
    , usable : Dict Int ( Int, Int )
    , table : ReadSet.Table
    , counts : Counts
    }


{-| Decides whether the record of the next spec of a section holds, and counts it.
A spec without a record, or whose global cannot be read, is passed over.
-}
checkRecord : WarmSection -> ReadSet.Reader -> Stored -> Checked -> Checked
checkRecord section reader spec acc =
    let
        counts : Counts
        counts =
            acc.counts

        counted : Counts
        counted =
            { counts | bodies = counts.bodies + 1 }

        rowKnown : Int -> Bool
        rowKnown i =
            case Array.get i section.vals of
                Just VBad ->
                    False

                Just _ ->
                    True

                Nothing ->
                    False

        specKnown : Int -> Bool
        specKnown i =
            Maybe.withDefault -1 (Array.get i section.specOf) >= 0
    in
    case ( spec.body, globalOf section.strings spec.names ) of
        ( Just body, Just global ) ->
            case ReadSet.staticHash reader global acc.table of
                ( static, table1 ) ->
                    if static /= body.static then
                        { acc | index = acc.index + 1, table = table1, counts = { counted | badStatic = counts.badStatic + 1 } }

                    else
                        case ReadSet.loggedHash reader global (List.filterMap (\i -> Array.get i section.strings) body.reads) table1 of
                            ( logged, table2 ) ->
                                if logged /= body.logged then
                                    { acc | index = acc.index + 1, table = table2, counts = { counted | badLogged = counts.badLogged + 1 } }

                                else if specKnown acc.index && List.all rowKnown body.rows && List.all specKnown body.specs then
                                    { section = acc.section
                                    , index = acc.index + 1
                                    , table = table2
                                    , usable = Dict.insert (Maybe.withDefault -1 (Array.get acc.index section.specOf)) ( acc.section, acc.index ) acc.usable
                                    , counts = counted
                                    }

                                else
                                    { acc | index = acc.index + 1, table = table2, counts = { counted | badNames = counts.badNames + 1 } }

        _ ->
            { acc | index = acc.index + 1 }



-- ====== INSTALLING A RECORD ======


{-| Tells whether the spec has a record that holds, which is when `install` can
take its item from the file.
-}
isTaken : Warm -> Mono.SpecId -> Bool
isTaken warm specId =
    Dict.member specId warm.usable


{-| Returns the record at a place in the file (`Warm.usable`), with its section.
-}
recordAt : Warm -> ( Int, Int ) -> Maybe ( WarmSection, Body )
recordAt warm ( i, j ) =
    case Array.get i warm.sections of
        Just section ->
            Array.get j section.specs
                |> Maybe.andThen .body
                |> Maybe.map (Tuple.pair section)

        Nothing ->
            Nothing


{-| Finishes the work item of a spec from its record instead of translating it.
It sets the spec's node and the type the registry has for it, makes the writes
of the item, and schedules the specs its node references
(`Engine.scheduleReferenced`).

It returns `Nothing` when the spec has no record that holds, and an error when
the record cannot be decoded.

-}
install : Warm -> Mono.SpecId -> S -> Maybe (Result String S)
install warm specId s0 =
    case Dict.get specId warm.usable |> Maybe.andThen (recordAt warm) of
        Nothing ->
            Nothing

        Just ( section, body ) ->
            let
                base : Int
                base =
                    s0.lambdaCounter

                specs : List Int
                specs =
                    List.filterMap (\i -> Array.get i section.specOf) body.specs

                ( vals, sV ) =
                    Codec.importRowsFor warm.rawOf section.strings section.rows section.vals body.rows s0
            in
            case
                Codec.decodeItem
                    { vals = Array.fromList vals
                    , strings = Array.fromList (List.filterMap (\i -> Array.get i section.strings) body.strings)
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


{-| Makes a write of a stored item in this run.
-}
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


{-| Tells whether `write` would only make the file the run started from again:
the live specs are as many as its records, and each is taken from one.
-}
unchanged : Warm -> List Mono.SpecId -> Bool
unchanged warm live =
    List.length live == warm.counts.bodies && List.all (isTaken warm) live


{-| A file being made. `encoded` has an entry for each record that was made from
this run's node: the run's numbers of its closures and how many type variables
it has. `taken` counts the records that are those of the old file, be they
copied one by one or with their section.
-}
type alias Written =
    { file : File
    , parts : List Part
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    }


{-| A section of a file being made, with the numbers of its specs, rows and
strings. `made` is `Nothing` when its bytes were copied from the old file.
-}
type alias Part =
    { home : String
    , bytes : Bytes
    , specs : Int
    , rows : Int
    , strings : Int
    , made : Maybe Made
    }


{-| A section that was made. `tables` are its tables as they were filled, and
`specIds` has the `SpecId` of each of its specs and then of each of its outside
specs, as `WarmSection.specOf` does.
-}
type alias Made =
    { section : Section
    , tables : Codec.Tables
    , specIds : Array Int
    }


{-| The progress of `write` through the records of a section. `rowMap` and
`stringMap` give the new index of each row and string of the old section, with
-1 for one not copied yet. `t` has the tables so far, and `table` is for hashing
facts (`ReadSet`). `indexOf` gives the index of each of the section's specs and
of the outside specs named so far, of which `outside` has the ids and the filing
keys, newest first. `encoded` and `taken` are as in `Written`.

`t.keys`, `table`, `encoded` and `taken` pass from one section to the next. The
rest starts afresh in each, which makes the section a function of its own specs.

-}
type alias Filling =
    { t : Codec.Tables
    , table : ReadSet.Table
    , rowMap : Array Int
    , stringMap : Array Int
    , indexOf : Dict Int Int
    , outside : List ( Int, ( Int, Int ) )
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    }


{-| Returns the `rowMap` and the `stringMap` with nothing copied yet from the
old section, if there is one.
-}
blankMaps : Maybe WarmSection -> ( Array Int, Array Int )
blankMaps old =
    case old of
        Just section ->
            ( Array.repeat (Array.length section.rows) -1, Array.repeat (Array.length section.strings) -1 )

        Nothing ->
            ( Array.empty, Array.empty )


{-| Returns what the encoder reads of the run.
-}
ctxOf : S -> Codec.Ctx
ctxOf s =
    { reg = s.registry, sources = s.lssMemberTable.sources, classes = s.env.superStatic }


{-| Returns the names of the facts that the translation of a spec logged.
-}
readsOf : S -> Int -> List String
readsOf s specId =
    Maybe.withDefault [] (Dict.get specId s.staleLog.readsOf)


{-| Returns the writes that the translation of a spec made.
-}
writesOf : S -> Int -> List Engine.LoopWrite
writesOf s specId =
    Maybe.withDefault [] (Dict.get specId s.staleLog.writes)


{-| Returns the specs that the writes of a spec's translation name.
-}
namedByWrites : S -> Int -> List Int
namedByWrites s specId =
    List.filterMap
        (\w ->
            case w of
                Engine.WroteFlexCtor sid ->
                    Just sid

                _ ->
                    Nothing
        )
        (writesOf s specId)


{-| Returns the name of the section that a global belongs to (`File`).
-}
homeOf : Mono.Global -> String
homeOf global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) _ ->
            author ++ "/" ++ project ++ "/" ++ moduleName

        Mono.Accessor _ ->
            ""


{-| What to do for a section of the new file: copy the old section with this
index, or make it. A section to make has the live specs of the home and the
specs that are only named (`Members`).
-}
type Plan
    = Copy Int
    | Make Members


{-| The specs of one home: those that are `live`, and those that are not but that
a write of a live spec, maybe one of another home, names. The latter get no
record.
-}
type alias Members =
    { live : List Int
    , bodyless : List Int
    }


{-| Returns the plan for each home that has a spec. `named` gives the specs that
the writes of a live spec name.

An old section is copied when these all hold:

  - every live spec of the home has a record in it that holds;
  - they are as many as its records;
  - its specs without a record are exactly the ones that are only named.

The set of records and the set of specs are then the same, and a record that
holds is what the translation gives and names the same specs. So making the
section again would give the same bytes.

-}
plansOf : (Int -> List Int) -> Maybe Warm -> List Mono.SpecId -> S -> Dict String Plan
plansOf named maybeWarm live s =
    let
        liveSet : BitSet
        liveSet =
            List.foldl BitSet.insertGrowing BitSet.empty live

        -- The index and the home of the section that has a record of the spec that holds.
        placeOf : Int -> Maybe ( Int, String )
        placeOf sid =
            case maybeWarm of
                Just warm ->
                    Dict.get sid warm.usable
                        |> Maybe.andThen (\( i, _ ) -> Maybe.map (\section -> ( i, section.home )) (Array.get i warm.sections))

                Nothing ->
                    Nothing

        addTo : comparable -> Int -> Dict comparable (List Int) -> Dict comparable (List Int)
        addTo key sid =
            Dict.update key (\sids -> Just (sid :: Maybe.withDefault [] sids))

        addByHome : Int -> Dict String (List Int) -> Dict String (List Int)
        addByHome sid acc =
            case Registry.lookupSpecKey sid s.registry of
                Just ( global, _ ) ->
                    addTo (homeOf global) sid acc

                Nothing ->
                    acc

        step : Int -> Grouped -> Grouped
        step sid acc =
            let
                bodyless : Dict Int ()
                bodyless =
                    List.foldl
                        (\x names ->
                            if BitSet.member x liveSet then
                                names

                            else
                                Dict.insert x () names
                        )
                        acc.bodyless
                        (named sid)
            in
            case placeOf sid of
                Just ( i, _ ) ->
                    { acc | taken = addTo i sid acc.taken, bodyless = bodyless }

                Nothing ->
                    { acc | fresh = addByHome sid acc.fresh, bodyless = bodyless }

        grouped : Grouped
        grouped =
            List.foldl step { taken = Dict.empty, fresh = Dict.empty, bodyless = Dict.empty } live

        bodylessOf : Dict String (List Int)
        bodylessOf =
            Dict.foldl (\sid _ acc -> addByHome sid acc) Dict.empty grouped.bodyless

        takenOf : Dict String ( Int, List Int )
        takenOf =
            Dict.foldl
                (\i sids acc ->
                    case List.head sids |> Maybe.andThen placeOf of
                        Just ( _, home ) ->
                            Dict.insert home ( i, sids ) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                grouped.taken

        homes : Dict String ()
        homes =
            Dict.map (\_ _ -> ()) takenOf
                |> Dict.union (Dict.map (\_ _ -> ()) grouped.fresh)
                |> Dict.union (Dict.map (\_ _ -> ()) bodylessOf)

        plan : String -> () -> Plan
        plan home _ =
            let
                taken : List Int
                taken =
                    Maybe.withDefault [] (Maybe.map Tuple.second (Dict.get home takenOf))

                fresh : List Int
                fresh =
                    Maybe.withDefault [] (Dict.get home grouped.fresh)

                bodyless : List Int
                bodyless =
                    Maybe.withDefault [] (Dict.get home bodylessOf)

                same : WarmSection -> Bool
                same old =
                    List.isEmpty fresh
                        && (List.length taken == old.bodies)
                        && (List.sort bodyless == List.sort old.bodyless)
            in
            case oldSection maybeWarm home of
                Just ( i, old ) ->
                    if same old then
                        Copy i

                    else
                        Make { live = taken ++ fresh, bodyless = bodyless }

                Nothing ->
                    Make { live = taken ++ fresh, bodyless = bodyless }
    in
    Dict.map plan homes


{-| The live specs in the course of `plansOf`: those with a record that holds, by
the index of its section, and the others, by home. `bodyless` has the specs that
are only named.
-}
type alias Grouped =
    { taken : Dict Int (List Int)
    , fresh : Dict String (List Int)
    , bodyless : Dict Int ()
    }


{-| Returns the old section of a home and its index.
-}
oldSection : Maybe Warm -> String -> Maybe ( Int, WarmSection )
oldSection maybeWarm home =
    case maybeWarm of
        Just warm ->
            Dict.get home warm.sectionOf
                |> Maybe.andThen (\i -> Maybe.map (Tuple.pair i) (Array.get i warm.sections))

        Nothing ->
            Nothing


{-| Makes the file of a drained run `s`, whose signatures are all inferred and
whose reachable specs are `live`. A section in which nothing changed is copied
from the old file (`plansOf`), and in the others the records of specs that were
installed from it are. `facts` are as in `load`.
-}
write : Maybe ReadSet.Table -> Maybe Warm -> List Mono.SpecId -> S -> Written
write facts maybeWarm live s =
    let
        ( reader, table0 ) =
            case maybeWarm of
                Just warm ->
                    ( warm.reader, warm.table )

                Nothing ->
                    ReadSet.reader facts s

        takenBody : Int -> Maybe ( WarmSection, Body )
        takenBody specId =
            maybeWarm
                |> Maybe.andThen (\warm -> Dict.get specId warm.usable |> Maybe.andThen (recordAt warm))

        named : Int -> List Int
        named specId =
            case takenBody specId of
                Just ( old, body ) ->
                    List.filterMap (\i -> Array.get i old.specOf) (List.drop body.edges body.specs)

                Nothing ->
                    namedByWrites s specId

        copied : Int -> Passed -> Maybe ( Part, Passed )
        copied i passed =
            maybeWarm
                |> Maybe.andThen (\warm -> Array.get i warm.sections)
                |> Maybe.map
                    (\old ->
                        ( { home = old.home
                          , bytes = old.bytes
                          , specs = Array.length old.specs
                          , rows = Array.length old.rows
                          , strings = Array.length old.strings
                          , made = Nothing
                          }
                        , { passed | taken = passed.taken + old.bodies }
                        )
                    )

        step : String -> Plan -> ( List Part, Passed ) -> ( List Part, Passed )
        step home plan ( acc, passed ) =
            case plan of
                Copy i ->
                    case copied i passed of
                        Just ( part, passed1 ) ->
                            ( part :: acc, passed1 )

                        Nothing ->
                            ( acc, passed )

                Make members ->
                    case writeSection reader takenBody (Maybe.map Tuple.second (oldSection maybeWarm home)) home members s passed of
                        ( part, passed1 ) ->
                            ( part :: acc, passed1 )

        ( partsRev, done ) =
            Dict.foldl step ( [], { keys = s.monoKeys, table = table0, encoded = Dict.empty, taken = 0 } ) (plansOf named maybeWarm live s)

        parts : List Part
        parts =
            List.reverse partsRev
    in
    { file = { entry = entryOf s, sections = List.map (\part -> ( part.home, part.bytes )) parts }
    , parts = parts
    , encoded = done.encoded
    , taken = done.taken
    }


{-| What `write` passes from one section to the next: the memos of the stable
keys, the table for hashing facts, and the counts of `Written`.
-}
type alias Passed =
    { keys : Engine.MonoKeys
    , table : ReadSet.Table
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    }


{-| Makes the section of a home from its specs. `takenBody` gives the record of a
spec that was installed, which is in `old`, the section of the old file.
-}
writeSection : ReadSet.Reader -> (Int -> Maybe ( WarmSection, Body )) -> Maybe WarmSection -> String -> Members -> S -> Passed -> ( Part, Passed )
writeSection reader takenBody old home members s passed =
    let
        keyed : Bool -> Int -> ( List ( String, ( Int, Int ), ( Int, Bool ) ), Engine.MonoKeys ) -> ( List ( String, ( Int, Int ), ( Int, Bool ) ), Engine.MonoKeys )
        keyed isLive sid ( acc, keys ) =
            case ( Registry.lookupSpecKey sid s.registry, MonoKeys.specKey s.registry sid keys ) of
                ( Just ( global, _ ), ( key, keysNext ) ) ->
                    ( ( MonoKeys.monoGlobalName global, key, ( sid, isLive ) ) :: acc, keysNext )

                ( Nothing, _ ) ->
                    ( acc, keys )

        ( unordered, keys1 ) =
            List.foldl (keyed False) (List.foldl (keyed True) ( [], passed.keys ) members.live) members.bodyless

        ordered : List ( Int, ( Int, Int ), Bool )
        ordered =
            List.sortBy (\( name, key, ( sid, _ ) ) -> ( name, key, sid )) unordered
                |> List.map (\( _, key, ( sid, isLive ) ) -> ( sid, key, isLive ))

        ctx : Codec.Ctx
        ctx =
            ctxOf s

        ( headsRev, t1 ) =
            List.foldl (headOf ctx s) ( [], Codec.emptyTables keys1 ) ordered

        ( rowMap, stringMap ) =
            blankMaps old

        filling0 : Filling
        filling0 =
            { t = t1
            , table = passed.table
            , rowMap = rowMap
            , stringMap = stringMap
            , indexOf = List.foldl (\( sid, _, _ ) ( i, acc ) -> ( i + 1, Dict.insert sid i acc )) ( 0, Dict.empty ) ordered |> Tuple.second
            , outside = []
            , encoded = passed.encoded
            , taken = passed.taken
            }

        body_ : ( Int, Bool, Stored ) -> ( List Stored, Filling ) -> ( List Stored, Filling )
        body_ ( sid, isLive, head ) ( acc, f ) =
            if not isLive then
                ( head :: acc, f )

            else
                case takenBody sid of
                    Just ( from, body ) ->
                        case copyBody from s.registry body f of
                            ( copied, f1 ) ->
                                ( { head | body = Just copied } :: acc, { f1 | taken = f1.taken + 1 } )

                    Nothing ->
                        case newBody ctx reader s sid f of
                            ( made, f1 ) ->
                                ( { head | body = made } :: acc, f1 )

        ( specsRev, filled ) =
            List.foldl body_ ( [], filling0 ) (List.reverse headsRev)

        outside : List ( Int, ( Int, Int ) )
        outside =
            List.reverse filled.outside

        section : Section
        section =
            { strings = List.reverse filled.t.strings
            , rows = List.reverse filled.t.rows
            , outside = List.map Tuple.second outside
            , specs = List.reverse specsRev
            }
    in
    ( { home = home
      , bytes = encodeSection section
      , specs = List.length section.specs
      , rows = filled.t.rowCount
      , strings = filled.t.stringCount
      , made =
            Just
                { section = section
                , tables = filled.t
                , specIds = Array.fromList (List.map (\( sid, _, _ ) -> sid) ordered ++ List.map Tuple.first outside)
                }
      }
    , { keys = filled.t.keys, table = filled.table, encoded = filled.encoded, taken = filled.taken }
    )


{-| Adds a spec, without its record, to the list.
-}
headOf : Codec.Ctx -> S -> ( Int, ( Int, Int ), Bool ) -> ( List ( Int, Bool, Stored ), Codec.Tables ) -> ( List ( Int, Bool, Stored ), Codec.Tables )
headOf ctx s ( sid, key, isLive ) ( acc, t ) =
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
                            -- As `Engine.enqueueSpec` files a demand; a root was filed under its own type.
                            Mono.widenSets filing
                        )
                        t1
            in
            ( ( sid, isLive, { names = is, filing = row, key = key, body = Nothing } ) :: acc, t2 )

        _ ->
            -- Every spec has a filing type while facts are kept.
            case Codec.addRow Codec.badRow t of
                ( row, t1 ) ->
                    ( ( sid, isLive, { names = [], filing = row, key = key, body = Nothing } ) :: acc, t1 )


{-| Returns the indexes of the strings, adding those that are new to the tables.
-}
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


{-| Returns the indexes of specs in a record's `specs`. One that is not of the
section gets the next index after those in use, and its filing key joins the
section's outside keys.
-}
specIndexes : Mono.SpecializationRegistry -> List Int -> Filling -> ( List Int, Filling )
specIndexes reg sids f0 =
    List.foldl
        (\sid ( acc, f ) ->
            case Dict.get sid f.indexOf of
                Just i ->
                    ( i :: acc, f )

                Nothing ->
                    if sid < 0 then
                        ( -1 :: acc, f )

                    else
                        let
                            t : Codec.Tables
                            t =
                                f.t

                            ( key, keys ) =
                                MonoKeys.specKey reg sid t.keys

                            next : Int
                            next =
                                Dict.size f.indexOf
                        in
                        ( next :: acc, { f | t = { t | keys = keys }, indexOf = Dict.insert sid next f.indexOf, outside = ( sid, key ) :: f.outside } )
        )
        ( [], f0 )
        sids
        |> Tuple.mapFirst List.reverse


{-| Makes the record of a spec that this run translated. There is none when the
spec has no node.
-}
newBody : Codec.Ctx -> ReadSet.Reader -> S -> Int -> Filling -> ( Maybe Body, Filling )
newBody ctx reader s sid f =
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

                ( specs, f1 ) =
                    specIndexes s.registry item.specs { f | t = t2, table = table2, encoded = Dict.insert sid ( item.uids, item.vars ) f.encoded }
            in
            ( Just
                { static = static
                , reads = readNames
                , logged = logged
                , rows = item.rows
                , strings = item.strings
                , specs = specs
                , edges = item.edges
                , lambdas = item.lambdas
                , blob = item.blob
                }
            , f1
            )

        _ ->
            ( Nothing, f )


{-| Copies a record of the old section, with its lists renumbered for the new one.
The blob stays as it is.
-}
copyBody : WarmSection -> Mono.SpecializationRegistry -> Body -> Filling -> ( Body, Filling )
copyBody old reg body f0 =
    let
        ( rows, f1 ) =
            copyRows old body.rows f0

        ( strings, f2 ) =
            copyStrings old body.strings f1

        ( reads, f3 ) =
            copyStrings old body.reads f2

        ( specs, f4 ) =
            specIndexes reg (List.map (\i -> Maybe.withDefault -1 (Array.get i old.specOf)) body.specs) f3
    in
    ( { body | rows = rows, strings = strings, reads = reads, specs = specs }, f4 )


{-| Copies rows of the old section and returns their new indexes.
-}
copyRows : WarmSection -> List Int -> Filling -> ( List Int, Filling )
copyRows old is f0 =
    List.foldl
        (\i ( acc, f ) ->
            case copyRow old i f of
                ( j, f1 ) ->
                    ( j :: acc, f1 )
        )
        ( [], f0 )
        is
        |> Tuple.mapFirst List.reverse


{-| Copies strings of the old section and returns their new indexes.
-}
copyStrings : WarmSection -> List Int -> Filling -> ( List Int, Filling )
copyStrings old is f0 =
    List.foldl
        (\i ( acc, f ) ->
            case copyString old i f of
                ( j, f1 ) ->
                    ( j :: acc, f1 )
        )
        ( [], f0 )
        is
        |> Tuple.mapFirst List.reverse


{-| Copies a string of the old section, unless that is done, and returns its new
index.
-}
copyString : WarmSection -> Int -> Filling -> ( Int, Filling )
copyString old i f =
    let
        known : Int
        known =
            Maybe.withDefault -1 (Array.get i f.stringMap)
    in
    if known >= 0 then
        ( known, f )

    else
        case Codec.addString (Maybe.withDefault "" (Array.get i old.strings)) f.t of
            ( j, t1 ) ->
                ( j, { f | t = t1, stringMap = Array.set i j f.stringMap } )


{-| Copies a row of the old section, unless that is done, and returns its new
index. The rows it is made of come first and then its strings, which is the
order in which encoding a type or a member adds them.
-}
copyRow : WarmSection -> Int -> Filling -> ( Int, Filling )
copyRow old i f0 =
    let
        known : Int
        known =
            Maybe.withDefault -1 (Array.get i f0.rowMap)
    in
    if known >= 0 then
        ( known, f0 )

    else
        case Array.get i old.rows of
            Nothing ->
                ( -1, f0 )

            Just (Row tag nums ss kids) ->
                let
                    ( kids1, f1 ) =
                        copyRows old kids f0

                    ( ss1, f2 ) =
                        copyStrings old ss f1

                    ( j, t1 ) =
                        Codec.addRow (Row tag nums ss1 kids1) f2.t
                in
                ( j, { f2 | t = t1, rowMap = Array.set i j f2.rowMap } )



-- ====== CHECKS ======


{-| How the records of an old file stand against those that a build from nothing
made.

`kept` hold and are what was made. `wrong` hold and are not, which is an error.
`changed` do not hold and differ. `idle` do not hold and are the same. `fresh`
counts the records that were made and have none in the old file, and `gone` the
rest of the old records, such as those of specs that are no longer live.

`sameSections` counts the old sections that `write` would copy and that are the
ones made, and `staleSections` those that it would copy and are not, which is an
error.

`examples` describes up to ten of the wrong records, and after them up to ten of
the stale sections.

-}
type alias Verdict =
    { kept : Int
    , wrong : Int
    , changed : Int
    , idle : Int
    , fresh : Int
    , gone : Int
    , sameSections : Int
    , staleSections : Int
    , examples : List String
    }


{-| Compares the records of `warm`, an old file loaded into `s`, a copy of the
drained run, with those of `written`, the file the run made without an old one.
The old records are renumbered for the new sections first. It then compares the
bytes of each old section that `write` would copy with those of the one made.
`live` are the run's reachable specs, as in `write`.
-}
verify : Warm -> S -> List Mono.SpecId -> Written -> Verdict
verify warm s live written =
    let
        records : Verdict
        records =
            List.foldl
                (\part v ->
                    case part.made of
                        Just made ->
                            verifySection warm s (Maybe.map Tuple.second (oldSection (Just warm) part.home)) made v

                        Nothing ->
                            v
                )
                { kept = 0, wrong = 0, changed = 0, idle = 0, fresh = 0, gone = 0, sameSections = 0, staleSections = 0, examples = [] }
                written.parts

        plans : Dict String Plan
        plans =
            plansOf (namedByWrites s) (Just warm) live s

        copyOf : String -> Maybe WarmSection
        copyOf home =
            case Dict.get home plans of
                Just (Copy i) ->
                    Array.get i warm.sections

                _ ->
                    Nothing

        ( same, stale ) =
            List.foldl
                (\part ( n, homes ) ->
                    case copyOf part.home of
                        Just old ->
                            -- Compared by hash: `==` on `Bytes` is always true on JavaScript.
                            if Eco.Hash.bytes128 old.bytes == Eco.Hash.bytes128 part.bytes then
                                ( n + 1, homes )

                            else
                                ( n, part.home :: homes )

                        Nothing ->
                            ( n, homes )
                )
                ( 0, [] )
                written.parts
    in
    { records
        | gone = warm.counts.bodies - records.kept - records.wrong - records.changed - records.idle
        , sameSections = same
        , staleSections = List.length stale
        , examples = records.examples ++ List.map (\home -> "the section of " ++ showHome home ++ ": a build would copy it, but one from nothing writes other bytes") (List.take 10 (List.reverse stale))
    }


{-| Returns a home for a message.
-}
showHome : String -> String
showHome home =
    if String.isEmpty home then
        "the accessors"

    else
        home


{-| Compares the records of one section that was made with the old ones, which are
in `old`, and adds the result to the verdict.
-}
verifySection : Warm -> S -> Maybe WarmSection -> Made -> Verdict -> Verdict
verifySection warm s old made v0 =
    let
        same : Body -> Body -> Bool
        same a b =
            List.isEmpty (differences a b)

        step : Stored -> { i : Int, f : Filling, v : Verdict } -> { i : Int, f : Filling, v : Verdict }
        step spec acc =
            let
                sid : Int
                sid =
                    Maybe.withDefault -1 (Array.get acc.i made.specIds)

                v : Verdict
                v =
                    acc.v
            in
            case ( spec.body, Dict.get sid warm.filed |> Maybe.andThen (recordAt warm) ) of
                ( Nothing, _ ) ->
                    { acc | i = acc.i + 1 }

                ( Just _, Nothing ) ->
                    { acc | i = acc.i + 1, v = { v | fresh = v.fresh + 1 } }

                ( Just body, Just ( from, oldBody ) ) ->
                    case copyBody from s.registry oldBody acc.f of
                        ( copied, f1 ) ->
                            { i = acc.i + 1
                            , f = f1
                            , v =
                                case ( isTaken warm sid, same copied body ) of
                                    ( True, True ) ->
                                        { v | kept = v.kept + 1 }

                                    ( True, False ) ->
                                        { v | wrong = v.wrong + 1, examples = List.take 10 (v.examples ++ [ nameOf made spec ++ ": " ++ String.join ", " (differences copied body) ]) }

                                    ( False, True ) ->
                                        { v | idle = v.idle + 1 }

                                    ( False, False ) ->
                                        { v | changed = v.changed + 1 }
                            }

        ( rowMap, stringMap ) =
            blankMaps old

        tables : Codec.Tables
        tables =
            made.tables
    in
    (List.foldl step
        { i = 0
        , f =
            { t = { tables | keys = s.monoKeys }
            , table = warm.table
            , rowMap = rowMap
            , stringMap = stringMap
            , indexOf = Array.foldl (\sid ( i, acc ) -> ( i + 1, Dict.insert sid i acc )) ( 0, Dict.empty ) made.specIds |> Tuple.second
            , outside = []
            , encoded = Dict.empty
            , taken = 0
            }
        , v = v0
        }
        made.section.specs
    ).v


{-| Returns the names of the parts in which two records differ, both numbered
for one section.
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


{-| Returns the global and the key of a spec, for a message.
-}
nameOf : Made -> Stored -> String
nameOf made spec =
    Maybe.withDefault "?" (Maybe.map MonoKeys.monoGlobalName (globalOf (Array.fromList made.section.strings) spec.names)) ++ " " ++ MonoKeys.showKey spec.key


{-| The result of reading a written file back into the run that made it.

`exact` counts the nodes that are `==` to the run's, source positions aside.
`withVars` counts those that hold type variables: these get new ids, so such a
node is only encoded again and the result compared. `differ` counts the nodes
that failed a comparison and `unread` the records and whole sections that could
not be decoded, with the records that name a spec by an index that is not there;
both are errors. `nodeBytes` is the size of the blobs, and `examples` describes
up to ten of the failures.

-}
type alias ReadBack =
    { exact : Int
    , withVars : Int
    , differ : Int
    , unread : Int
    , nodeBytes : Int
    , examples : List String
    }


{-| Checks that the records this run encoded can be read back from `file`, the
parsed bytes of `written`. For each section it reads the rows into the run again
and decodes each blob. It compares the item with the run's node and type, unless
the item has type variables, and encodes it again, which must give the same
lists and the same blob.

Sections and records that were copied from an old file are skipped.

-}
readBack : Written -> File -> S -> ReadBack
readBack written file s0 =
    let
        rawOf : Dict String Int
        rawOf =
            Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

        step : ( Part, ( String, Bytes ) ) -> ReadBack -> ReadBack
        step ( part, ( _, bytes ) ) r =
            case ( part.made, parseSection bytes ) of
                ( Nothing, _ ) ->
                    r

                ( Just made, Just section ) ->
                    readBackSection rawOf written.encoded made section s0 r

                ( Just _, Nothing ) ->
                    { r | unread = r.unread + 1, examples = List.take 10 (r.examples ++ [ "the section of " ++ showHome part.home ++ ": unread" ]) }
    in
    List.foldl step
        { exact = 0, withVars = 0, differ = 0, unread = 0, nodeBytes = 0, examples = [] }
        (List.map2 Tuple.pair written.parts file.sections)


{-| Does what `readBack` does for one section, `made` as it was made and `section`
as it was read, and adds the result to `r0`.
-}
readBackSection : Dict String Int -> Dict Int ( List Int, Int ) -> Made -> Section -> S -> ReadBack -> ReadBack
readBackSection rawOf encoded made section s0 r0 =
    let
        strings : Array String
        strings =
            Array.fromList section.strings

        ( vals, s1 ) =
            importRows rawOf strings section.rows s0

        s : S
        s =
            MonoKeys.drainLogs s1

        tables0 : Codec.Tables
        tables0 =
            made.tables

        rows : Array Row
        rows =
            Array.fromList section.rows

        step : Stored -> { i : Int, t : Codec.Tables, r : ReadBack } -> { i : Int, t : Codec.Tables, r : ReadBack }
        step spec acc =
            let
                sid : Int
                sid =
                    Maybe.withDefault -1 (Array.get acc.i made.specIds)

                r : ReadBack
                r =
                    acc.r
            in
            case ( spec.body, Dict.get sid encoded, ( Array.get sid s.nodes, Registry.lookupSpecKey sid s.registry ) ) of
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
                            List.filterMap (\i -> Array.get i made.specIds) body.specs

                        -- New variables of each item may share ids with those of another here: nothing keeps the items.
                        ( itemVals, sItem ) =
                            Codec.importRowsFor rawOf strings rows vals body.rows s

                        ctx : Codec.Ctx
                        ctx =
                            ctxOf sItem
                    in
                    case
                        if List.length specs /= List.length body.specs then
                            Nothing

                        else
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
                            { acc | i = acc.i + 1, r = { r1 | unread = r1.unread + 1, examples = List.take 10 (r1.examples ++ [ nameOf made spec ++ ": unread" ]) } }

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
                                            { r1
                                                | differ = r1.differ + 1
                                                , examples =
                                                    List.take 10
                                                        (r1.examples
                                                            ++ [ nameOf made spec
                                                                    ++ (if sameBytes then
                                                                            ": read back as another node"

                                                                        else
                                                                            ": encoded again differently"
                                                                       )
                                                               ]
                                                        )
                                            }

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
        , r = r0
        }
        section.specs
    ).r


{-| Returns the node with its source positions set to `A.zero`.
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


{-| Returns the expression with the source positions in it set to `A.zero`.
-}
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
