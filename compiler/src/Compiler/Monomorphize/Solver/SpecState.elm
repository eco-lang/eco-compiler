module Compiler.Monomorphize.Solver.SpecState exposing
    ( Input, noInput, Output, noOutput, Work, noWork, outputLine, computedLine, modeFor
    , keepFacts
    , File, FileSection, parse, encode, Section, Stored, Body, parseSection, encodeSection, globalOf
    , Warm, Refusal(..), load, installReached, install, isTaken
    , KnownSpec, knownSpecs, KnownMembers, noMembers, knownMembers, specsNaming
    , Written, Part, write, unchanged, asRead, namedIn, basisOf
    , Group, groups, Decided, finish
    , Verdict, verify, ReadBack, readBack, verifyNames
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

Nearly all records hold in most builds, so before the loop starts `installReached`
does at once what the loop would do for each spec that the roots lead to through
records alone. The loop is left with the specs that must be translated, and with what
only those lead to.

**The sections of the file.** The specs of one module, the _home_ of their
globals, make a _section_ of the file. A section has its own tables of strings
and rows, and names a spec of another section by its filing key. So its bytes
depend on nothing but the module's own specs, their records and those keys, and
`write` copies the bytes of a section in which nothing changed (`plansOf`). The
accessor functions of records have no module and share one section.

**The names.** A section has a second part, which keeps what the steps after the loop found
of its specs (`Compiler.Monomorphize.Solver.StoredNames`): their names and those of their
lambda-set members, whether each was merged or dropped, and the custom types they bring in. These
rest on more than the module, so this part is made last, once a build has named its specs
(`finish`), and each value in it is used only where nothing it rests on changed (`knownSpecs`,
`knownMembers`, `groups`).

**The order of the file.** Sections are written by home. The specs of one are
written by the name of their global and then by the hash of their filing key,
and the tables are filled in that order. So a build that installed records can
write the bytes that a build from nothing would. To do that, `write` copies the
node of an installed record without decoding it, and renumbers only the lists
that lead from it to the tables.

@docs Input, noInput, Output, noOutput, Work, noWork, outputLine, computedLine, modeFor
@docs keepFacts


# The file

@docs File, FileSection, parse, encode, Section, Stored, Body, parseSection, encodeSection, globalOf


# The warm loop

@docs Warm, Refusal, load, installReached, install, isTaken


# What the steps after the loop need not find out again

@docs KnownSpec, knownSpecs, KnownMembers, noMembers, knownMembers, specsNaming


# Writing

@docs Written, Part, write, unchanged, asRead, namedIn, basisOf
@docs Group, groups, Decided, finish


# Checks

@docs Verdict, verify, ReadBack, readBack, verifyNames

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
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..), Val(..))
import Compiler.Monomorphize.Solver.StoredNames as StoredNames exposing (Basis, Fate(..))
import Compiler.Monomorphize.Solver.Translate as Translate
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Eco.Hash
import Kv exposing (Kv)
import Utils.Bytes.Encode as UE



-- ====== IN AND OUT ======


{-| What a build gives the monomorphizer: what to do with the state file
(`Config.NamesConfig.specState`), the file of the last build, if there is one,
and what the definitions file needs (`DefFacts`); without it every signature is
inferred and every definition hashed. `identify` asks for `Output.program`.
-}
type alias Input =
    { mode : Config.UnitCache
    , bytes : Maybe Bytes
    , definitions : Maybe DefFacts.Source
    , identify : Bool
    }


{-| The input of a build that uses no state file.
-}
noInput : Input
noInput =
    { mode = Config.CacheOff, bytes = Nothing, definitions = Nothing, identify = False }


{-| What the monomorphizer gives back: the state file and the
definitions file to write, each if it changed, and counts for the `STATE` line of `--stats`.

`program` is a hash of what the steps after the work loop read of the program beside
the records of the state file (`Compiler.Monomorphize.Solver.ProgramHash`). So two builds with one state file and
one such hash have the same program from there on. It is there only when `Input.identify`
asked for it and the build has a definitions file.

`work` is how much the steps after the loop had to do.

-}
type alias Output =
    { bytes : Maybe Bytes
    , definitions : Maybe Bytes
    , computed : List String -- the modules whose definitions were computed anew
    , counts : List ( String, Int )
    , program : Maybe String
    , work : Work
    }


{-| The output with nothing to write or report.
-}
noOutput : Output
noOutput =
    { bytes = Nothing, definitions = Nothing, computed = [], counts = [], program = Nothing, work = noWork }


{-| What the steps after the work loop did for single specs: the specs whose types the settle
passes had to look at, because a set variable was in them (`rowsSettled`), those whose names were
made (`namesMade`), and those whose nodes were searched for open numbers (`nodesClosed`). A
build that takes a spec from the state file adds nothing for it, unless it is of the first kind
or was merged into another one.
-}
type alias Work =
    { rowsSettled : Int, namesMade : Int, nodesClosed : Int }


{-| Nothing was done.
-}
noWork : Work
noWork =
    { rowsSettled = 0, namesMade = 0, nodesClosed = 0 }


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

  - in a build that keeps nothing for a later one (`incremental` off);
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
    -- The first two come first so that a build without the file does not ask for `executableHash`,
    -- which can hash the whole executable.
    if
        ecoConfig.incremental
            && (ecoConfig.names.specState /= Config.CacheOff)
            && (ecoConfig.mono.engine == Config.EngineSolver)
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
name of the entry module it is for, and `basis` says what the names in the file rest on
beside its records.
-}
type alias File =
    { entry : String
    , basis : Basis
    , sections : List FileSection
    }


{-| The bytes of a section. The home is `author/project/Module`, or empty for the accessors.
`records` are the bytes of a `Section`, and `names` those of `StoredNames.Names`.
-}
type alias FileSection =
    { home : String
    , records : Bytes
    , names : Bytes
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
other fields are its item (`SpecCodec.Item`), with `completed` as a row of the section and
`refs` as indexes in `specs`. An index in its `specs` that is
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
    , refs : List Int
    , completed : Int
    , lambdas : Int
    , blob : Bytes
    }


{-| The version of the file's layout, which includes the layout of `SpecCodec`.
`parse` takes no other.
-}
formatVersion : Int
formatVersion =
    8


{-| Returns the bytes of a file: its version, entry and basis, the home and the two
lengths of each section, and the sections one after the other.
-}
encode : File -> Bytes
encode file =
    BE.encode
        (BE.sequence
            [ UE.uintV formatVersion
            , Codec.stringE file.entry
            , StoredNames.encodeBasis file.basis
            , Codec.listE (\section -> BE.sequence [ Codec.stringE section.home, UE.uintV (Bytes.width section.records), UE.uintV (Bytes.width section.names) ]) file.sections
            , BE.sequence (List.map (\section -> BE.sequence [ BE.bytes section.records, BE.bytes section.names ]) file.sections)
            ]
        )


{-| Cuts the bytes of a file into its sections. It returns `Nothing` for another
format version and for bytes that are cut short. It does not look into the
sections (`parseSection`), nor check that nothing follows the file.
-}
parse : Bytes -> Maybe File
parse bytes =
    let
        sectionsD : List ( String, Int, Int ) -> BD.Decoder (List FileSection)
        sectionsD index =
            BD.loop ( index, [] )
                (\( left, acc ) ->
                    case left of
                        [] ->
                            BD.succeed (BD.Done (List.reverse acc))

                        ( home, records, names ) :: rest ->
                            BD.map2 (\r n -> BD.Loop ( rest, { home = home, records = r, names = n } :: acc )) (BD.bytes records) (BD.bytes names)
                )
    in
    BD.decode
        (Codec.tok
            |> BD.andThen
                (\version ->
                    if version == formatVersion then
                        BD.map3 File Codec.stringD StoredNames.basisD (Codec.listD (BD.map3 (\home records names -> ( home, records, names )) Codec.stringD Codec.tok Codec.tok) |> BD.andThen sectionsD)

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
                , Codec.wideE spec.key
                , case spec.body of
                    Nothing ->
                        BE.sequence []

                    Just body ->
                        BE.sequence
                            [ if newStatic == static then
                                BE.sequence []

                              else
                                Codec.wideE body.static
                            , Codec.listE UE.uintV body.reads
                            , if List.isEmpty body.reads then
                                BE.sequence []

                              else
                                Codec.wideE body.logged
                            , Codec.listE UE.uintV body.rows
                            , Codec.listE UE.uintV body.strings
                            , Codec.listE UE.uintV body.specs
                            , Codec.listE UE.uintV body.refs
                            , UE.uintV body.completed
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
            [ Codec.listE Codec.stringE section.strings
            , Codec.listE Codec.rowEncoder section.rows
            , Codec.listE Codec.wideE section.outside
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
            BD.map2 Tuple.pair (when (not sameStatic) static Codec.wideD) (Codec.listD Codec.tok)
                |> BD.andThen
                    (\( static1, reads ) ->
                        BD.map2 (\f ( refs, ( completed, lambdas, blob ) ) -> f refs completed lambdas blob)
                            (BD.map4 (Body static1 reads)
                                (when (not (List.isEmpty reads)) ( 0, 0 ) Codec.wideD)
                                (Codec.listD Codec.tok)
                                (Codec.listD Codec.tok)
                                (Codec.listD Codec.tok)
                            )
                            (BD.map2 Tuple.pair
                                (Codec.listD Codec.tok)
                                (BD.map3 (\completed lambdas blob -> ( completed, lambdas, blob )) Codec.tok Codec.tok (Codec.tok |> BD.andThen BD.bytes))
                            )
                    )

        specD : List Int -> ( Int, Int ) -> BD.Decoder Stored
        specD names static =
            Codec.tok
                |> BD.andThen
                    (\flags ->
                        BD.map4 Stored
                            (when (modBy 2 flags == 0) names (Codec.listD Codec.tok))
                            Codec.tok
                            Codec.wideD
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
        (BD.map4 Section (Codec.listD Codec.stringD) (Codec.listD Codec.rowDecoder) (Codec.listD Codec.wideD) (Codec.tok |> BD.andThen specsD))
        bytes


{-| Returns the text that a file must have as its `entry` to be used. It names the
entry module.
-}
entryOf : S -> String
entryOf s =
    MonoKeys.monoGlobalName (Mono.Global s.env.currentModule "")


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

`usable` leads from the `SpecId` of a spec whose record holds to the index of its
section in `sections` and its index there. `sameBasis` tells whether the basis of the file is
that of this program, and `sameImports` whether its imports are. `sectionOf` gives the index of a section by its home. `rawOf` gives a
source lambda's id by its holder name. `reader` and `table` are for hashing
facts (`ReadSet`).

-}
type alias Warm =
    { sections : Array WarmSection
    , sectionOf : Dict String Int
    , rawOf : Dict String Int
    , usable : Dict Int ( Int, Int )
    , sameBasis : Bool
    , sameImports : Bool
    , reader : ReadSet.Reader
    , table : ReadSet.Table
    , counts : Counts
    }


{-| A section as this run can use it.

`vals` and `specOf` say what each row and each spec of the section is here, with
-1 for a spec that cannot be read or found. `specOf` has the section's own specs
and then its `outside` ones, so that it covers every index in a record's
`specs`. `bodies` is the number of records.

`bytes` are those of the records. `names` are those of the names, of which `specNames`,
`tokens` and `customs` are what is in them, and `nameStrings` has the strings of the section
and those of its names. `stale` has the rows that rest on a definition that is not what it was
when the names were made (`StoredNames.Basis`).

-}
type alias WarmSection =
    { home : String
    , bytes : Bytes
    , names : Bytes
    , specNames : Array StoredNames.Name
    , tokens : List (Maybe StoredNames.Token)
    , customs : List Mono.MonoType
    , nameStrings : Array String
    , stale : Dict Int ()
    , strings : Array String
    , rows : Array Row
    , vals : Array Val
    , outside : List ( Int, Int )
    , specs : Array Stored
    , specOf : Array Int
    , bodies : Int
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

            fileNext : FileSection -> Maybe Filing -> Maybe Filing
            fileNext stored =
                Maybe.andThen
                    (\acc ->
                        Maybe.map2 (\section names -> fileSection rawOf stored section names acc) (parseSection stored.records) (StoredNames.parseNames stored.names)
                            |> Maybe.andThen identity
                    )
        in
        case List.foldl fileNext (Just { sections = [], idOf = Dict.empty, duplicates = 0, s = s0 }) file.sections of
            Nothing ->
                Err Unreadable

            Just filing ->
                if filing.duplicates > 0 then
                    Err (DuplicateKeys filing.duplicates)

                else
                    Ok (loadFiled facts rawOf file.basis filing)


{-| Finishes `load` once the specs of all sections are filed: finds the specs that
the sections name by key, and checks the records and what the names rest on.
-}
loadFiled : Maybe ReadSet.Table -> Dict String Int -> Basis -> Filing -> ( Warm, S )
loadFiled facts rawOf basis filing =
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

        ( changed, table ) =
            List.foldl
                (\( name, hash ) ( acc, t ) ->
                    case definitionHash reader name t of
                        ( now, t1 ) ->
                            ( if now == Just hash then
                                acc

                              else
                                Dict.insert name () acc
                            , t1
                            )
                )
                ( Dict.empty, checked.table )
                basis.definitions

        sameImports : Bool
        sameImports =
            basis.imports == StoredNames.importsHash s.env.globalTypeEnv
    in
    ( { sections = Array.fromList (List.map (\section -> { section | stale = staleRows changed section }) sections)
      , sectionOf = List.foldl (\section ( i, acc ) -> ( i + 1, Dict.insert section.home i acc )) ( 0, Dict.empty ) sections |> Tuple.second
      , rawOf = rawOf
      , usable = checked.usable
      , sameBasis = sameImports && Dict.isEmpty changed
      , sameImports = sameImports
      , reader = reader
      , table = table
      , counts = checked.counts
      }
    , { s | monoKeys = table.keys }
    )


{-| Returns the hash of the definition of a global, given by its name (`ReadSet.staticHash`).
It is `Nothing` only for a text that names no global. A global that has no node has a hash too.
-}
definitionHash : ReadSet.Reader -> String -> ReadSet.Table -> ( Maybe ( Int, Int ), ReadSet.Table )
definitionHash reader name table =
    case Dict.get name table.defs of
        Just ( _, hash ) ->
            ( Just hash, table )

        Nothing ->
            case BodyHash.globalNamed name of
                Just (TOpt.Global home n) ->
                    Tuple.mapFirst Just (ReadSet.staticHash reader (Mono.Global home n) table)

                Nothing ->
                    ( Nothing, table )


{-| Returns the rows of a section whose names rest on one of the definitions `changed`
(`BodyHash.globalName`): a ground member of one, a family of a lambda in one, and every row
made of such a row. The names of the other members are made of the text in their rows alone.
-}
staleRows : Dict String () -> WarmSection -> Dict Int ()
staleRows changed section =
    let
        rests : Row -> Bool
        rests ((Row tag _ _ _) as row) =
            (tag == 22 || tag == 30)
                && (case Codec.globalIn section.strings row of
                        Just name ->
                            Dict.member name changed

                        Nothing ->
                            True
                   )

        step : Row -> ( Int, Dict Int () ) -> ( Int, Dict Int () )
        step ((Row _ _ _ kids) as row) ( i, acc ) =
            ( i + 1
            , if rests row || (not (Dict.isEmpty acc) && List.any (\kid -> Dict.member kid acc) kids) then
                Dict.insert i () acc

              else
                acc
            )
    in
    if Dict.isEmpty changed then
        Dict.empty

    else
        Tuple.second (Array.foldl step ( 0, Dict.empty ) section.rows)


{-| The progress of `load` through the sections, of which `sections` has those
done, newest first. Their `specOf` does not cover the
outside specs yet. `idOf` leads from the filing key of a spec to its `SpecId`,
and `duplicates` counts the specs whose key was there already.
-}
type alias Filing =
    { sections : List WarmSection
    , idOf : Dict ( Int, Int ) Int
    , duplicates : Int
    , s : S
    }


{-| Reads the rows of a section into the run and files its specs. It returns `Nothing` when
the names are not those of such a section.
-}
fileSection : Dict String Int -> FileSection -> Section -> StoredNames.Names -> Filing -> Maybe Filing
fileSection rawOf stored section names acc =
    let
        strings : Array String
        strings =
            Array.fromList section.strings

        rows : Array Row
        rows =
            Array.fromList section.rows

        ( vals, s1 ) =
            importRows rawOf strings Array.empty section.rows acc.s

        nameStrings : Array String
        nameStrings =
            List.foldl Array.push strings names.strings

        -- The custom types have no lambda-set members, so this interns nothing.
        ( nameVals, s2 ) =
            importRows rawOf nameStrings vals names.rows s1

        customs : List Mono.MonoType
        customs =
            List.filterMap
                (\i ->
                    case Array.get i nameVals of
                        Just (VType t) ->
                            Just t

                        _ ->
                            Nothing
                )
                names.customs

        fits : Bool
        fits =
            (List.length names.specs == List.length section.specs)
                && (List.length customs == List.length names.customs)
                && (List.length names.members == List.length (List.filter Codec.isMember section.rows))

        ( warm, filing ) =
            List.foldl (fileSpec rawOf)
                ( { home = stored.home
                  , bytes = stored.records
                  , names = stored.names
                  , specNames = Array.fromList names.specs
                  , tokens = names.members
                  , customs = customs
                  , nameStrings = nameStrings
                  , stale = Dict.empty
                  , strings = strings
                  , rows = rows
                  , vals = vals
                  , outside = section.outside
                  , specs = Array.fromList section.specs
                  , specOf = Array.empty
                  , bodies = 0
                  }
                , { acc | s = s2 }
                )
                section.specs
    in
    if fits then
        Just { filing | sections = warm :: filing.sections }

    else
        Nothing


{-| Reads rows into the run, in order, and returns what each is after `before`, which has the
rows in front of them.
-}
importRows : Dict String Int -> Array String -> Array Val -> List Row -> S -> ( Array Val, S )
importRows rawOf strings before rows s0 =
    List.foldl
        (\row ( vals, s ) ->
            case Codec.importRow rawOf strings vals row s of
                ( val, s1 ) ->
                    ( Array.push val vals, s1 )
        )
        ( before, s0 )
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
    in
    ( { section
        | specOf = Array.push specId section.specOf
        , bodies =
            if spec.body /= Nothing then
                section.bodies + 1

            else
                section.bodies
      }
    , { acc
        | idOf = Dict.insert spec.key specId acc.idOf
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



-- ====== INSTALLING RECORDS ======


{-| Tells whether the spec has a record that holds, which is when `install` can
take its item from the file.
-}
isTaken : Warm -> Mono.SpecId -> Bool
isTaken warm specId =
    Dict.member specId warm.usable


{-| Tells whether a row is something else in each item, or is not there.
-}
isOpen : WarmSection -> Int -> Bool
isOpen section row =
    case Array.get row section.vals of
        Just VOpen ->
            True

        Just _ ->
            False

        Nothing ->
            True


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


{-| Does the first part of the warm loop in one go: installs every spec that the
worklist leads to through records that hold, and leaves on the worklist the specs met
that have none. The state `s0` is that of a loop that has not started: nothing in it is
translated.

It does what `install` would for each of them, with these differences.

  - The specs are installed in the order of their `SpecId`s and not as the worklist
    leads to them. Only numbers of the run that no result depends on follow the order,
    such as those of closures.
  - A spec that is translated later is scheduled after all of them.
  - No check for polymorphic recursion is asked for. The specs with records are finitely many,
    so a program without end has specs that have none, and the loop asks when it schedules them.

The state is returned as it is, and the loop left to install every record, when
`test.shuffleSolver` sets another order or the checks of the work loop want the references
of each item (`Engine.StaleLog.on`).

It returns an error when a record cannot be decoded or a spec is over one of
`mono.limits`, which can be lower than in the build that made the record. The message
is not for the user, as the build then translates everything.

-}
installReached : Warm -> S -> Result String S
installReached warm s0 =
    if s0.env.shuffleSeed /= 0 || s0.staleLog.on then
        Ok s0

    else
        let
            count : Int
            count =
                Array.length s0.registry.reverseMapping

            ( stored, unstored ) =
                List.partition (\(Engine.SpecializeGlobal sid) -> isTaken warm sid) s0.worklist

            reach : Reach
            reach =
                follow warm
                    (List.map (\(Engine.SpecializeGlobal sid) -> sid) stored)
                    { seen = s0.scheduled
                    , installed = List.foldl (\(Engine.SpecializeGlobal sid) -> BitSet.insertGrowing sid) (BitSet.fromSize count) stored
                    , unstored = []
                    }

            counted : Result String Counting
            counted =
                Dict.foldl (installNext warm reach.installed s0.scheduled) (Ok (startCounting s0)) warm.usable
        in
        Result.andThen
            (\done ->
                let
                    s1 : S
                    s1 =
                        Engine.resetItem done.s

                    items : List Installed
                    items =
                        List.reverse done.items

                    registry : Mono.SpecializationRegistry
                    registry =
                        s1.registry

                    s2 : S
                    s2 =
                        { s1
                            | lambdaCounter = done.lambdas
                            , registry = { registry | reverseMapping = overlay items (\old item -> Maybe.map (\( global, _ ) -> ( global, item.completed )) old) registry.reverseMapping }
                            , nodes = overlay items (\_ item -> Just item.node) (Array.initialize count (\sid -> Maybe.andThen identity (Array.get sid s1.nodes)))
                            , scheduled = Dict.foldl (\sid _ acc -> insertIf (BitSet.member sid reach.installed) sid acc) s1.scheduled warm.usable
                            , scheduledByGlobal = (endOfGlobal done).perGlobal
                            , worklist = unstored
                        }

                    s3 : S
                    s3 =
                        Engine.scheduleReferenced (List.reverse reach.unstored) s2
                in
                if s3.itemAux.pendingFailure == Nothing then
                    Ok s3

                else
                    Err "a spec is over a limit of monomorphization"
            )
            counted


insertIf : Bool -> Int -> BitSet -> BitSet
insertIf wanted i set =
    if wanted then
        BitSet.insertGrowing i set

    else
        set


{-| What `follow` has met. `seen` has every spec met, with those scheduled before,
and `installed` those to install. `unstored`
has the specs without a record that holds, newest first.
-}
type alias Reach =
    { seen : BitSet
    , installed : BitSet
    , unstored : List Mono.SpecId
    }


{-| Follows the references of stored records from the specs of `pending`, which have
one. It takes the specs in the order of the work loop.
-}
follow : Warm -> List Mono.SpecId -> Reach -> Reach
follow warm pending reach =
    case pending of
        [] ->
            reach

        sid :: rest ->
            let
                refs : List Mono.SpecId
                refs =
                    case Dict.get sid warm.usable |> Maybe.andThen (recordAt warm) of
                        Just ( section, body ) ->
                            refsOfBody section body

                        Nothing ->
                            []

                ( next, reach1 ) =
                    List.foldl (meet warm) ( rest, reach ) refs
            in
            follow warm next reach1


{-| Notes a spec that a record names, unless it was met before.
-}
meet : Warm -> Mono.SpecId -> ( List Mono.SpecId, Reach ) -> ( List Mono.SpecId, Reach )
meet warm sid ( pending, reach ) =
    if BitSet.member sid reach.seen then
        ( pending, reach )

    else if isTaken warm sid then
        ( sid :: pending
        , { seen = BitSet.insertGrowing sid reach.seen
          , installed = BitSet.insertGrowing sid reach.installed
          , unstored = reach.unstored
          }
        )

    else
        ( pending, { reach | seen = BitSet.insertGrowing sid reach.seen, unstored = sid :: reach.unstored } )


{-| A spec that `installReached` installs: its node and its type in the registry.
-}
type alias Installed =
    { specId : Mono.SpecId
    , node : Mono.MonoNode
    , completed : Mono.MonoType
    }


{-| The progress of `installReached` through the records. `items` has the specs so far,
newest first, and `lambdas` the next number of a closure. `s` has what a record brings
beside its item.

`global` and `ofGlobal` are the global of the last spec and how many of its specs are
scheduled, and `perGlobal` is `Engine.S.scheduledByGlobal` without that last global. A section
has the specs of one global together, so few globals are looked up twice.

-}
type alias Counting =
    { items : List Installed
    , lambdas : Int
    , global : Maybe Mono.Global
    , ofGlobal : Int
    , perGlobal : Kv Mono.Global Int
    , s : S
    }


startCounting : S -> Counting
startCounting s =
    { items = [], lambdas = s.lambdaCounter, global = Nothing, ofGlobal = 0, perGlobal = s.scheduledByGlobal, s = s }


{-| Puts the count of the last global with the others.
-}
endOfGlobal : Counting -> Counting
endOfGlobal acc =
    case acc.global of
        Just global ->
            { acc | global = Nothing, ofGlobal = 0, perGlobal = Kv.insert global acc.ofGlobal acc.perGlobal }

        Nothing ->
            acc


{-| Counts a spec for its global, and gives an error when it is over a limit
(`Engine.withinSpecLimits`).
-}
countSpec : Mono.Global -> Mono.MonoType -> Counting -> Result String Counting
countSpec global filing acc =
    let
        here : Counting
        here =
            if acc.global == Just global then
                { acc | ofGlobal = acc.ofGlobal + 1 }

            else
                case endOfGlobal acc of
                    ended ->
                        { ended | global = Just global, ofGlobal = Maybe.withDefault 0 (Kv.get global ended.perGlobal) + 1 }
    in
    if Engine.withinSpecLimits global filing here.ofGlobal acc.s then
        Ok here

    else
        Err "a spec is over a limit of monomorphization"


{-| Reads the record of the next spec that has one, if the spec is among `installed`. A
spec in `before` was scheduled as a root, and roots are not counted.
-}
installNext : Warm -> BitSet -> BitSet -> Mono.SpecId -> ( Int, Int ) -> Result String Counting -> Result String Counting
installNext warm installed before specId place result =
    if not (BitSet.member specId installed) then
        result

    else
        case result of
            Err _ ->
                result

            Ok acc ->
                case ( recordAt warm place, Registry.lookupSpecKey specId acc.s.registry ) of
                    ( Just ( section, body ), Just ( global, filing ) ) ->
                        (if BitSet.member specId before then
                            Ok acc

                         else
                            countSpec global filing acc
                        )
                            |> Result.andThen
                                (\acc1 ->
                                    case readItem warm section body acc1.lambdas acc1.s of
                                        ( Just item, s1 ) ->
                                            Ok
                                                { acc1
                                                    | items = { specId = specId, node = item.node, completed = item.completed } :: acc1.items
                                                    , lambdas = acc1.lambdas + body.lambdas
                                                    , s = List.foldl applyWrite s1 item.writes
                                                }

                                        ( Nothing, _ ) ->
                                            Err unreadable
                                )

                    _ ->
                        Err unreadable


unreadable : String
unreadable =
    "a record of the state file cannot be read"


{-| Returns `array` with the elements of `items` changed by `change`. The items are in
ascending order of `SpecId`, each at most once. All elements are written once, which for many
items is much less work than setting each.
-}
overlay : List Installed -> (Maybe a -> Installed -> Maybe a) -> Array (Maybe a) -> Array (Maybe a)
overlay items change array =
    Array.foldl
        (\old ( left, acc ) ->
            case left of
                item :: rest ->
                    if item.specId == Array.length acc then
                        ( rest, Array.push (change old item) acc )

                    else
                        ( left, Array.push old acc )

                [] ->
                    ( [], Array.push old acc )
        )
        ( items, Array.empty )
        array
        |> Tuple.second


{-| Reads the item of a record into the run. `base` is the number of its first closure.
Gives `Nothing` when it cannot be decoded.
-}
readItem : Warm -> WarmSection -> Body -> Int -> S -> ( Maybe Codec.Decoded, S )
readItem warm section body base s0 =
    let
        ( vals, s1 ) =
            if List.any (isOpen section) body.rows then
                Codec.importRowsFor warm.rawOf section.strings section.rows section.vals body.rows s0

            else
                ( List.filterMap (\row -> Array.get row section.vals) body.rows, s0 )
    in
    ( Codec.decodeItem
        { vals = Array.fromList vals
        , strings = Array.fromList (List.filterMap (\i -> Array.get i section.strings) body.strings)
        , specs = Array.fromList (List.filterMap (\i -> Array.get i section.specOf) body.specs)
        , uidOf = \k -> base + k
        , rawOf = warm.rawOf
        }
        body.blob
    , s1
    )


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
                    refsOfBody section body
            in
            case readItem warm section body base s0 of
                ( Nothing, _ ) ->
                    Just (Err unreadable)

                ( Just item, sV ) ->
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
                            Engine.scheduleReferenced specs s2

                        aux3 : Engine.ItemAux
                        aux3 =
                            s3.itemAux
                    in
                    Just (Ok { s3 | itemAux = { aux3 | currentSpecId = Nothing } })


{-| Returns the specs that the node of a record refers to, in the order in which it does
(`Engine.scheduleReferenced`), without repeats.
-}
refsOfBody : WarmSection -> Body -> List Mono.SpecId
refsOfBody section body =
    let
        specs : Array Int
        specs =
            Array.fromList body.specs
    in
    List.filterMap (\i -> Array.get i specs |> Maybe.andThen (\j -> Array.get j section.specOf)) body.refs


{-| Makes a write of a stored item in this run.
-}
applyWrite : Engine.LoopWrite -> S -> S
applyWrite w s =
    case w of
        Engine.WroteMuTied mid ->
            Engine.recordMuTied mid s

        Engine.WrotePort reg ->
            Translate.recordPort reg s



-- ====== WHAT IS KNOWN AFTER THE LOOP ======


{-| What the file says of a spec whose record holds.

These follow from the record alone: `refs`, the specs its node refers to; `effects`, whether
the node refers to a kernel function of `Debug`; and `mayHaveVariables`, which is false when no
type in the node, nor the spec's own, has a type variable.

`fate` is what became of the spec in the build that made the file. This build has to decide it
again.

`hash` is the hash of the spec's name. It is there only when the type of the spec had no set
variable, so that no settle pass changes it, and no member in the type rests on a definition
that has changed. `unit` is there only when the hash is, the spec was in the final graph and all
imports are what they were. It is then the module that the spec's code belongs to, if that is
not the module of its global.

-}
type alias KnownSpec =
    { refs : List Mono.SpecId
    , effects : Bool
    , mayHaveVariables : Bool
    , fate : Fate
    , hash : Maybe Int
    , unit : Maybe (Maybe ModuleName.Canonical)
    }


{-| Returns what is known of each spec with a record that holds, by `SpecId`.
-}
knownSpecs : Warm -> Array (Maybe KnownSpec)
knownSpecs warm =
    let
        add : Mono.SpecId -> ( Int, Int ) -> Array (Maybe KnownSpec) -> Array (Maybe KnownSpec)
        add specId (( _, j ) as place) acc =
            Array.push
                (recordAt warm place
                    |> Maybe.andThen (\( section, body ) -> Maybe.map (knownSpec warm section body) (Array.get j section.specNames))
                )
                (padded specId acc)

        padded : Int -> Array (Maybe a) -> Array (Maybe a)
        padded length array =
            if Array.length array < length then
                padded length (Array.push Nothing array)

            else
                array
    in
    Dict.foldl add Array.empty warm.usable


knownSpec : Warm -> WarmSection -> Body -> StoredNames.Name -> KnownSpec
knownSpec warm section body name =
    let
        hash : Maybe Int
        hash =
            if Dict.member body.completed section.stale then
                Nothing

            else
                name.hash
    in
    { refs = List.filterMap (\i -> Array.get i section.specOf) body.specs
    , effects = name.effects
    , mayHaveVariables = List.any (isOpen section) body.rows
    , fate = name.fate
    , hash = hash
    , unit =
        if warm.sameImports && hash /= Nothing && name.fate == Kept then
            Just (unitAt section name.unit)

        else
            Nothing
    }


{-| Returns the module that a stored name gives as a unit.
-}
unitAt : WarmSection -> Maybe Int -> Maybe ModuleName.Canonical
unitAt section unit =
    unit
        |> Maybe.andThen (\i -> Array.get i section.nameStrings)
        |> Maybe.andThen
            (\text ->
                case String.split "/" text of
                    [ author, project, moduleName ] ->
                        Just (ModuleName.Canonical ( author, project ) moduleName)

                    _ ->
                        Nothing
            )


{-| What is known of the lambda-set members that the file names: the hash in the token of
each, and for a lambda `Mono.LambdaFacts.unitModules`, where a member without a module of its
own has `Nothing`. A member that rests on a definition that has changed is not in it.
-}
type alias KnownMembers =
    { hashes : Dict Int Int
    , units : Dict Int (Maybe ModuleName.Canonical)
    }


{-| Nothing is known.
-}
noMembers : KnownMembers
noMembers =
    { hashes = Dict.empty, units = Dict.empty }


{-| Returns what is known of the members. It does not matter which records hold: a member is
its key, which its row has in full.
-}
knownMembers : Warm -> KnownMembers
knownMembers warm =
    let
        ofSection : WarmSection -> KnownMembers -> KnownMembers
        ofSection section acc =
            (Array.foldl (ofRow section) { index = 0, tokens = section.tokens, known = acc } section.rows).known

        ofRow : WarmSection -> Row -> { index : Int, tokens : List (Maybe StoredNames.Token), known : KnownMembers } -> { index : Int, tokens : List (Maybe StoredNames.Token), known : KnownMembers }
        ofRow section row st =
            if Codec.isMember row then
                case st.tokens of
                    maybeToken :: rest ->
                        { index = st.index + 1
                        , tokens = rest
                        , known =
                            case ( maybeToken, Array.get st.index section.vals ) of
                                ( Just token, Just (VMember mid) ) ->
                                    if Dict.member mid st.known.hashes || Dict.member st.index section.stale then
                                        st.known

                                    else
                                        add section row mid token st.known

                                _ ->
                                    st.known
                        }

                    [] ->
                        { st | index = st.index + 1 }

            else
                { st | index = st.index + 1 }

        add : WarmSection -> Row -> Int -> StoredNames.Token -> KnownMembers -> KnownMembers
        add section (Row tag _ _ _) mid token acc =
            { hashes = Dict.insert mid token.hash acc.hashes
            , units =
                if tag == 26 && warm.sameImports then
                    Dict.insert mid (unitAt section token.unit) acc.units

                else
                    acc.units
            }
    in
    Array.foldl ofSection noMembers warm.sections


{-| Returns the specs with a record that holds and names one of the members `wanted`.
-}
specsNaming : (Int -> Bool) -> Warm -> List Mono.SpecId
specsNaming wanted warm =
    let
        naming : WarmSection -> Dict Int ()
        naming section =
            Array.foldl
                (\val ( i, acc ) ->
                    ( i + 1
                    , case val of
                        VMember mid ->
                            if wanted mid then
                                Dict.insert i () acc

                            else
                                acc

                        _ ->
                            acc
                    )
                )
                ( 0, Dict.empty )
                section.vals
                |> Tuple.second

        ofSpec : WarmSection -> Dict Int () -> Stored -> ( Int, List Mono.SpecId ) -> ( Int, List Mono.SpecId )
        ofSpec section rows spec ( j, acc ) =
            ( j + 1
            , case ( spec.body, Array.get j section.specOf ) of
                ( Just body, Just specId ) ->
                    if isTaken warm specId && List.any (\row -> Dict.member row rows) body.rows then
                        specId :: acc

                    else
                        acc

                _ ->
                    acc
            )

        ofSection : WarmSection -> List Mono.SpecId -> List Mono.SpecId
        ofSection section acc =
            case naming section of
                rows ->
                    if Dict.isEmpty rows then
                        acc

                    else
                        Tuple.second (Array.foldl (ofSpec section rows) ( 0, acc ) section.specs)
    in
    Array.foldl ofSection [] warm.sections



-- ====== WRITING ======


{-| Tells whether the run would only make the file it started from again: the live specs are
as many as its records, each is taken from one, and the names rest on the same basis. The steps
after the loop then decide what they did.

A record that was made again does not count, also when it comes out as it was but for the hash of
its definition, as after an annotation that is written with an alias of itself. That hash is what
covers the things that the steps after the loop read of the definition and that are not in the
record: its declared type, and the places and the captured locals of its lambdas
(`Compiler.Monomorphize.Solver.ProgramHash`). No smaller hash covers them. That such a build
changes nothing is found after the monomorphizer, from the two state files
(`Compiler.Monomorphize.Solver.StateChanges`) and the facts of the last build.

-}
unchanged : Warm -> List Mono.SpecId -> Bool
unchanged warm live =
    warm.sameBasis && List.length live == warm.counts.bodies && List.all (isTaken warm) live


{-| Returns what `write` would make when all records are taken (`unchanged`): every section,
as it was read.
-}
asRead : Warm -> Written
asRead warm =
    { parts = List.map copiedPart (Array.toList warm.sections)
    , encoded = Dict.empty
    , taken = warm.counts.bodies
    }


{-| A section whose records are copied from the old file.
-}
copiedPart : WarmSection -> Part
copiedPart old =
    { home = old.home
    , bytes = old.bytes
    , specs = Array.length old.specs
    , rows = Array.length old.rows
    , strings = Array.length old.strings
    , made = Nothing
    }


{-| Returns the names (`BodyHash.globalName`) of the globals that the lambda-set
members and lambda families in the tables of a file name: the global a member stands
for, and the one a lambda is in. They are those of the file that `written` is made into.
-}
namedIn : Maybe Warm -> Written -> Dict String ()
namedIn maybeWarm written =
    let
        fromSection : WarmSection -> Dict String () -> Dict String ()
        fromSection section acc =
            Array.foldl (namedInRow section.strings) acc section.rows

        fromPart : Part -> Dict String () -> Dict String ()
        fromPart part acc =
            case part.made of
                Just made ->
                    List.foldl (namedInRow (Array.fromList made.section.strings)) acc made.section.rows

                Nothing ->
                    case oldSection maybeWarm part.home of
                        Just ( _, section ) ->
                            fromSection section acc

                        Nothing ->
                            acc
    in
    List.foldl fromPart Dict.empty written.parts


{-| Returns the basis of the names of a file, given `named`, what `namedIn` returns. `facts` are
as in `load`.
-}
basisOf : Maybe ReadSet.Table -> Maybe Warm -> Dict String () -> S -> Basis
basisOf facts maybeWarm named s =
    let
        ( reader, table0 ) =
            readerFor facts maybeWarm s

        step : String -> () -> ( List ( String, ( Int, Int ) ), ReadSet.Table ) -> ( List ( String, ( Int, Int ) ), ReadSet.Table )
        step name _ ( acc, table ) =
            case definitionHash reader name table of
                ( Just hash, table1 ) ->
                    ( ( name, hash ) :: acc, table1 )

                ( Nothing, table1 ) ->
                    ( acc, table1 )
    in
    { imports = StoredNames.importsHash s.env.globalTypeEnv
    , definitions = List.reverse (Tuple.first (Dict.foldl step ( [], table0 ) named))
    }


{-| Returns the program to read facts of and what is known of them, from the file that was read
or anew.
-}
readerFor : Maybe ReadSet.Table -> Maybe Warm -> S -> ( ReadSet.Reader, ReadSet.Table )
readerFor facts maybeWarm s =
    case maybeWarm of
        Just warm ->
            ( warm.reader, warm.table )

        Nothing ->
            ReadSet.reader facts s


{-| Adds the global that a row names, if it is a member or a family that names one.
-}
namedInRow : Array String -> Row -> Dict String () -> Dict String ()
namedInRow strings row acc =
    case Codec.globalIn strings row of
        Just name ->
            Dict.insert name () acc

        Nothing ->
            acc


{-| The records of a file being made, section by section. `encoded` has an entry for each record that was made from
this run's node: the run's numbers of its closures and how many type variables
it has. `taken` counts the records that are those of the old file, be they
copied one by one or with their section.
-}
type alias Written =
    { parts : List Part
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
specs, as `WarmSection.specOf` does. `members` has the id of each member by its row.
-}
type alias Made =
    { section : Section
    , tables : Codec.Tables
    , specIds : Array Int
    , members : Dict Int Int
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
    { reg = s.registry, sources = s.lssMemberTable.sources, classes = s.env.superStatic, memberHashes = Nothing }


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
index, or make it from these live specs of the home.
-}
type Plan
    = Copy Int
    | Make (List Int)


{-| Returns the plan for each home that has a spec.

The records of an old section are copied when these all hold:

  - every live spec of the home has a record in it that holds;
  - they are as many as its specs.

The set of specs is then the same, and a record that holds is what the
translation gives and names the same specs. So making the
section again would give the same bytes.

-}
plansOf : Maybe Warm -> List Mono.SpecId -> S -> Dict String Plan
plansOf maybeWarm live s =
    let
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
            case placeOf sid of
                Just ( i, _ ) ->
                    { acc | taken = addTo i sid acc.taken }

                Nothing ->
                    { acc | fresh = addByHome sid acc.fresh }

        grouped : Grouped
        grouped =
            List.foldl step { taken = Dict.empty, fresh = Dict.empty } live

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

        plan : String -> () -> Plan
        plan home _ =
            let
                taken : List Int
                taken =
                    Maybe.withDefault [] (Maybe.map Tuple.second (Dict.get home takenOf))

                fresh : List Int
                fresh =
                    Maybe.withDefault [] (Dict.get home grouped.fresh)

                same : WarmSection -> Bool
                same old =
                    List.isEmpty fresh
                        && (List.length taken == Array.length old.specs)
            in
            case oldSection maybeWarm home of
                Just ( i, old ) ->
                    if same old then
                        Copy i

                    else
                        Make (taken ++ fresh)

                Nothing ->
                    Make (taken ++ fresh)
    in
    Dict.map plan homes


{-| The live specs in the course of `plansOf`: those with a record that holds, by
the index of its section, and the others, by home.
-}
type alias Grouped =
    { taken : Dict Int (List Int)
    , fresh : Dict String (List Int)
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


{-| Makes the records of the file of a drained run `s`, whose signatures are all inferred and
whose reachable specs are `live`. A section in which nothing changed is copied
from the old file (`plansOf`), and in the others the records of specs that were
installed from it are. `facts` are as in `load`.
-}
write : Maybe ReadSet.Table -> Maybe Warm -> List Mono.SpecId -> S -> Written
write facts maybeWarm live s =
    let
        ( reader, table0 ) =
            readerFor facts maybeWarm s

        takenBody : Int -> Maybe ( WarmSection, Body )
        takenBody specId =
            maybeWarm
                |> Maybe.andThen (\warm -> Dict.get specId warm.usable |> Maybe.andThen (recordAt warm))

        copied : Int -> Passed -> Maybe ( Part, Passed )
        copied i passed =
            maybeWarm
                |> Maybe.andThen (\warm -> Array.get i warm.sections)
                |> Maybe.map
                    (\old ->
                        ( copiedPart old, { passed | taken = passed.taken + old.bodies } )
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

                Make sids ->
                    case writeSection reader takenBody (Maybe.map Tuple.second (oldSection maybeWarm home)) home sids s passed of
                        ( part, passed1 ) ->
                            ( part :: acc, passed1 )

        ( partsRev, done ) =
            Dict.foldl step ( [], { keys = s.monoKeys, table = table0, encoded = Dict.empty, taken = 0 } ) (plansOf maybeWarm live s)
    in
    { parts = List.reverse partsRev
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
writeSection : ReadSet.Reader -> (Int -> Maybe ( WarmSection, Body )) -> Maybe WarmSection -> String -> List Int -> S -> Passed -> ( Part, Passed )
writeSection reader takenBody old home sids s passed =
    let
        keyed : Int -> ( List ( String, ( Int, Int ), Int ), Engine.MonoKeys ) -> ( List ( String, ( Int, Int ), Int ), Engine.MonoKeys )
        keyed sid ( acc, keys ) =
            case ( Registry.lookupSpecKey sid s.registry, MonoKeys.specKey s.registry sid keys ) of
                ( Just ( global, _ ), ( key, keysNext ) ) ->
                    ( ( MonoKeys.monoGlobalName global, key, sid ) :: acc, keysNext )

                ( Nothing, _ ) ->
                    ( acc, keys )

        ( unordered, keys1 ) =
            List.foldl keyed ( [], passed.keys ) sids

        ordered : List ( Int, ( Int, Int ) )
        ordered =
            List.sort unordered
                |> List.map (\( _, key, sid ) -> ( sid, key ))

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
            , indexOf = List.foldl (\( sid, _ ) ( i, acc ) -> ( i + 1, Dict.insert sid i acc )) ( 0, Dict.empty ) ordered |> Tuple.second
            , outside = []
            , encoded = passed.encoded
            , taken = passed.taken
            }

        body_ : ( Int, Stored ) -> ( List Stored, Filling ) -> ( List Stored, Filling )
        body_ ( sid, head ) ( acc, f ) =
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
                , specIds = Array.fromList (List.map Tuple.first ordered ++ List.map Tuple.first outside)
                , members = membersOf old filled
                }
      }
    , { keys = filled.t.keys, table = filled.table, encoded = filled.encoded, taken = filled.taken }
    )


{-| Returns the members of a section that was filled, by their rows. A row that was copied is
the member that the old one is.
-}
membersOf : Maybe WarmSection -> Filling -> Dict Int Int
membersOf maybeOld filled =
    let
        encoded : Dict Int Int
        encoded =
            Dict.foldl (\mid row acc -> Dict.insert row mid acc) Dict.empty filled.t.memberOf

        addCopied : WarmSection -> Int -> ( Int, Dict Int Int ) -> ( Int, Dict Int Int )
        addCopied old row ( i, acc ) =
            ( i + 1
            , if row < 0 then
                acc

              else
                case Array.get i old.vals of
                    Just (VMember mid) ->
                        Dict.insert row mid acc

                    _ ->
                        acc
            )
    in
    case maybeOld of
        Just old ->
            Tuple.second (Array.foldl (addCopied old) ( 0, encoded ) filled.rowMap)

        Nothing ->
            encoded


{-| Adds a spec, without its record, to the list.
-}
headOf : Codec.Ctx -> S -> ( Int, ( Int, Int ) ) -> ( List ( Int, Stored ), Codec.Tables ) -> ( List ( Int, Stored ), Codec.Tables )
headOf ctx s ( sid, key ) ( acc, t ) =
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
            ( ( sid, { names = is, filing = row, key = key, body = Nothing } ) :: acc, t2 )

        _ ->
            -- Every spec has a filing type while facts are kept.
            case Codec.addRow Codec.badRow t of
                ( row, t1 ) ->
                    ( ( sid, { names = [], filing = row, key = key, body = Nothing } ) :: acc, t1 )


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
                , refs = item.refs
                , completed = item.completed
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

        -- One of the rows above.
        completed : Int
        completed =
            Maybe.withDefault -1 (Array.get body.completed f1.rowMap)

        ( strings, f2 ) =
            copyStrings old body.strings f1

        ( reads, f3 ) =
            copyStrings old body.reads f2

        ( specs, f4 ) =
            specIndexes reg (List.map (\i -> Maybe.withDefault -1 (Array.get i old.specOf)) body.specs) f3
    in
    ( { body | rows = rows, strings = strings, reads = reads, specs = specs, completed = completed }, f4 )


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



-- ====== FINISHING THE FILE ======


{-| The specs of a section of the file being made, in its order. `customs` has what the old
file says that they add to the table of constructor shapes, when their records are those of the
old section. It holds while each of the specs has the fate it had (`KnownSpec.fate`): only a kept
one adds something.
-}
type alias Group =
    { home : String
    , specs : List Mono.SpecId
    , customs : Maybe (List Mono.MonoType)
    }


{-| Returns the specs by section.
-}
groups : Maybe Warm -> Written -> List Group
groups maybeWarm written =
    List.map
        (\part ->
            case sourceOf maybeWarm part of
                FromMade made ->
                    { home = part.home, specs = List.take part.specs (Array.toList made.specIds), customs = Nothing }

                FromOld old ->
                    { home = part.home, specs = List.take part.specs (Array.toList old.specOf), customs = Just old.customs }

                NoSource ->
                    { home = part.home, specs = [], customs = Nothing }
        )
        written.parts


{-| Where the records of a section come from. A section that was not made is one of the old
file, so `NoSource` does not occur.
-}
type Source
    = FromMade Made
    | FromOld WarmSection
    | NoSource


sourceOf : Maybe Warm -> Part -> Source
sourceOf maybeWarm part =
    case ( part.made, oldSection maybeWarm part.home ) of
        ( Just made, _ ) ->
            FromMade made

        ( Nothing, Just ( _, old ) ) ->
            FromOld old

        ( Nothing, Nothing ) ->
            NoSource


{-| What the steps after the loop decided, for `finish` to store. `hash` gives nothing for a
spec whose hash must not be stored (`StoredNames.Name`). `customs` has the custom types by the
home of their section, in a fixed order and with no lambda set or variable of the run in them.
-}
type alias Decided =
    { fate : Mono.SpecId -> Fate
    , effects : Mono.SpecId -> Bool
    , hash : Mono.SpecId -> Maybe Int
    , unit : Mono.SpecId -> Maybe ModuleName.Canonical
    , memberHash : Int -> Maybe Int
    , memberUnit : Int -> Maybe ModuleName.Canonical
    , customs : Dict String (List Mono.MonoType)
    }


{-| Returns the file made of the records in `written` and of the names, or `Nothing` when it is
the file the run started from. It also returns in how many sections the names were made.

The names of a section are copied as bytes when its records are, all its specs have the
fate they had, and nothing its names rest on has changed. They are then what this run would
store, whether or not it made them again.

-}
finish : Maybe Warm -> Written -> Basis -> Decided -> S -> ( Maybe File, Int )
finish maybeWarm written basis decided s =
    let
        section : Part -> ( List FileSection, Int ) -> ( List FileSection, Int )
        section part ( acc, made ) =
            case Maybe.andThen (\warm -> namesToCopy warm decided part) maybeWarm of
                Just names ->
                    ( { home = part.home, records = part.bytes, names = names } :: acc, made )

                Nothing ->
                    ( { home = part.home, records = part.bytes, names = StoredNames.encodeNames (namesOf maybeWarm decided s part) } :: acc, made + 1 )

        ( sections, madeCount ) =
            List.foldl section ( [], 0 ) written.parts

        same : Bool
        same =
            case maybeWarm of
                Just warm ->
                    warm.sameBasis
                        && (madeCount == 0)
                        && (List.length written.parts == Array.length warm.sections)

                Nothing ->
                    False
    in
    ( if same then
        Nothing

      else
        Just { entry = entryOf s, basis = basis, sections = List.reverse sections }
    , madeCount
    )


{-| Returns the bytes of the names of a section if they can be copied (`finish`).
-}
namesToCopy : Warm -> Decided -> Part -> Maybe Bytes
namesToCopy warm decided part =
    case sourceOf (Just warm) part of
        FromOld old ->
            let
                sameFates : Bool
                sameFates =
                    List.map2 (\sid name -> decided.fate sid == name.fate) (Array.toList old.specOf) (Array.toList old.specNames)
                        |> List.all identity
            in
            if warm.sameImports && Dict.isEmpty old.stale && sameFates then
                Just old.names

            else
                Nothing

        _ ->
            Nothing


{-| Makes the names of a section.
-}
namesOf : Maybe Warm -> Decided -> S -> Part -> StoredNames.Names
namesOf maybeWarm decided s part =
    let
        ( tables0, specIds, members ) =
            case sourceOf maybeWarm part of
                FromMade made ->
                    ( made.tables, made.specIds, memberRows made.section.rows (\i -> Dict.get i made.members) )

                FromOld old ->
                    let
                        rows : List Row
                        rows =
                            Array.toList old.rows
                    in
                    ( Codec.tablesOf (Array.toList old.strings) rows s.monoKeys
                    , old.specOf
                    , memberRows rows
                        (\i ->
                            case Array.get i old.vals of
                                Just (VMember mid) ->
                                    Just mid

                                _ ->
                                    Nothing
                        )
                    )

                NoSource ->
                    ( Codec.emptyTables s.monoKeys, Array.empty, [] )

        memberRows : List Row -> (Int -> Maybe Int) -> List (Maybe Int)
        memberRows rows idOf =
            List.foldl
                (\row ( i, acc ) ->
                    ( i + 1
                    , if Codec.isMember row then
                        idOf i :: acc

                      else
                        acc
                    )
                )
                ( 0, [] )
                rows
                |> Tuple.second
                |> List.reverse

        ( customs, tables1 ) =
            mapWith (Codec.filingRow (ctxOf s)) (Maybe.withDefault [] (Dict.get part.home decided.customs)) tables0

        unitRow : Maybe ModuleName.Canonical -> Codec.Tables -> ( Maybe Int, Codec.Tables )
        unitRow unit t =
            case unit of
                Just home ->
                    Tuple.mapFirst Just (Codec.addString (DefFacts.moduleKey home) t)

                Nothing ->
                    ( Nothing, t )

        nameOfSpec : Mono.SpecId -> Codec.Tables -> ( StoredNames.Name, Codec.Tables )
        nameOfSpec sid t =
            let
                fate : Fate
                fate =
                    decided.fate sid
            in
            case
                unitRow
                    (if fate == Kept then
                        decided.unit sid

                     else
                        Nothing
                    )
                    t
            of
                ( unit, t1 ) ->
                    ( { fate = fate, effects = decided.effects sid, hash = decided.hash sid, unit = unit }, t1 )

        tokenOf : Maybe Int -> Codec.Tables -> ( Maybe StoredNames.Token, Codec.Tables )
        tokenOf maybeMid t =
            case ( maybeMid, Maybe.andThen decided.memberHash maybeMid ) of
                ( Just mid, Just hash ) ->
                    case unitRow (decided.memberUnit mid) t of
                        ( unit, t1 ) ->
                            ( Just { hash = hash, unit = unit }, t1 )

                _ ->
                    ( Nothing, t )

        ( specs, tables2 ) =
            mapWith nameOfSpec (List.take part.specs (Array.toList specIds)) tables1

        ( tokens, tables3 ) =
            mapWith tokenOf members tables2
    in
    { strings = List.reverse (List.take (tables3.stringCount - tables0.stringCount) tables3.strings)
    , rows = List.reverse (List.take (tables3.rowCount - tables0.rowCount) tables3.rows)
    , customs = customs
    , specs = specs
    , members = tokens
    }


{-| Maps a list with a state that each step passes to the next.
-}
mapWith : (a -> state -> ( b, state )) -> List a -> state -> ( List b, state )
mapWith f list state0 =
    List.foldl
        (\x ( acc, state ) ->
            case f x state of
                ( y, state1 ) ->
                    ( y :: acc, state1 )
        )
        ( [], state0 )
        list
        |> Tuple.mapFirst List.reverse



-- ====== CHECKS ======


{-| Compares what the names of an old file say (`knownSpecs`, `knownMembers`, `groups`) with what
a run that used none of it decided, and describes up to ten values that are used and wrong.
`members` is the number of members of the run: `warm` was loaded into a copy of its state, in
which later numbers mean something else. `made` is the finished file.
-}
verifyNames : Warm -> Int -> Written -> Decided -> File -> List String
verifyNames warm members written decided made =
    let
        wrongSpec : Mono.SpecId -> Maybe KnownSpec -> Maybe String
        wrongSpec sid known =
            case ( known, decided.fate sid ) of
                ( Just k, fate ) ->
                    if k.hash /= Nothing && decided.hash sid /= Nothing && k.hash /= decided.hash sid then
                        Just ("the stored name of spec " ++ String.fromInt sid ++ " is not the one made")

                    else if fate == Kept && k.unit /= Nothing && k.unit /= Just (decided.unit sid) then
                        Just ("the stored unit of spec " ++ String.fromInt sid ++ " is not the one found")

                    else if fate == Kept && k.effects /= decided.effects sid then
                        Just ("the stored mark for effects of spec " ++ String.fromInt sid ++ " is not the one found")

                    else
                        Nothing

                ( Nothing, _ ) ->
                    Nothing

        stored : KnownMembers
        stored =
            knownMembers warm

        wrongMembers : List String
        wrongMembers =
            Dict.foldl
                (\mid hash acc ->
                    if mid < members && decided.memberHash mid /= Nothing && decided.memberHash mid /= Just hash then
                        ("the stored name of member " ++ String.fromInt mid ++ " is not the one made") :: acc

                    else
                        acc
                )
                []
                stored.hashes

        plansCopy : List Part
        plansCopy =
            List.filterMap
                (\part ->
                    case oldSection (Just warm) part.home of
                        Just ( _, old ) ->
                            -- Compared by hash: `==` on `Bytes` is always true on JavaScript.
                            if Eco.Hash.bytes128 old.bytes == Eco.Hash.bytes128 part.bytes then
                                Just (copiedPart old)

                            else
                                Nothing

                        Nothing ->
                            Nothing
                )
                written.parts

        namesOfHome : Dict String Bytes
        namesOfHome =
            List.foldl (\section -> Dict.insert section.home section.names) Dict.empty made.sections

        wrongSections : List String
        wrongSections =
            List.filterMap
                (\part ->
                    case ( namesToCopy warm decided part, Dict.get part.home namesOfHome ) of
                        ( Just old, Just new ) ->
                            if Eco.Hash.bytes128 old == Eco.Hash.bytes128 new then
                                Nothing

                            else
                                Just ("the names of " ++ showHome part.home ++ ": a build would copy them, but one from nothing writes other bytes")

                        _ ->
                            Nothing
                )
                plansCopy
    in
    List.take 10
        (List.filterMap identity (Array.toList (Array.indexedMap wrongSpec (knownSpecs warm)))
            ++ wrongMembers
            ++ wrongSections
        )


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
        filed : Dict Int ( Int, Int )
        filed =
            filedRecords warm

        records : Verdict
        records =
            List.foldl
                (\part v ->
                    case part.made of
                        Just made ->
                            verifySection warm filed s (Maybe.map Tuple.second (oldSection (Just warm) part.home)) made v

                        Nothing ->
                            v
                )
                { kept = 0, wrong = 0, changed = 0, idle = 0, fresh = 0, gone = 0, sameSections = 0, staleSections = 0, examples = [] }
                written.parts

        plans : Dict String Plan
        plans =
            plansOf (Just warm) live s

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


{-| Returns the place in the file of every record, whether it holds or not, by the
`SpecId` of its spec.
-}
filedRecords : Warm -> Dict Int ( Int, Int )
filedRecords warm =
    let
        addSpec : Int -> WarmSection -> Int -> Stored -> Dict Int ( Int, Int ) -> Dict Int ( Int, Int )
        addSpec i section j spec acc =
            case ( spec.body, Array.get j section.specOf ) of
                ( Just _, Just specId ) ->
                    if specId >= 0 then
                        Dict.insert specId ( i, j ) acc

                    else
                        acc

                _ ->
                    acc

        addSection : WarmSection -> ( Int, Dict Int ( Int, Int ) ) -> ( Int, Dict Int ( Int, Int ) )
        addSection section ( i, acc ) =
            ( i + 1, Array.foldl (\spec ( j, acc1 ) -> ( j + 1, addSpec i section j spec acc1 )) ( 0, acc ) section.specs |> Tuple.second )
    in
    Array.foldl addSection ( 0, Dict.empty ) warm.sections |> Tuple.second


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
verifySection : Warm -> Dict Int ( Int, Int ) -> S -> Maybe WarmSection -> Made -> Verdict -> Verdict
verifySection warm filed s old made v0 =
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
            case ( spec.body, Dict.get sid filed |> Maybe.andThen (recordAt warm) ) of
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
        , ( "specs", a.specs == b.specs && a.refs == b.refs )
        , ( "type", a.completed == b.completed )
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


{-| Checks that the records this run encoded can be read back from the bytes of
`written`. For each section it reads the rows into the run again
and decodes each blob. It compares the item with the run's node and type, unless
the item has type variables, and encodes it again, which must give the same
lists and the same blob.

Sections and records that were copied from an old file are skipped.

-}
readBack : Written -> S -> ReadBack
readBack written s0 =
    let
        rawOf : Dict String Int
        rawOf =
            Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

        step : Part -> ReadBack -> ReadBack
        step part r =
            case ( part.made, parseSection part.bytes ) of
                ( Nothing, _ ) ->
                    r

                ( Just made, Just section ) ->
                    readBackSection rawOf written.encoded made section s0 r

                ( Just _, Nothing ) ->
                    { r | unread = r.unread + 1, examples = List.take 10 (r.examples ++ [ "the section of " ++ showHome part.home ++ ": unread" ]) }
    in
    List.foldl step
        { exact = 0, withVars = 0, differ = 0, unread = 0, nodeBytes = 0, examples = [] }
        written.parts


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
            importRows rawOf strings Array.empty section.rows s0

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
                                                && (again.refs == body.refs)
                                                && (again.completed == body.completed)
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
