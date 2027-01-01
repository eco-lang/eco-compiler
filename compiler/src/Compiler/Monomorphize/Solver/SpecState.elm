module Compiler.Monomorphize.Solver.SpecState exposing
    ( Input, noInput, Output, noOutput, Work, noWork, outputLine, computedLine, modeFor, loopChecks, withoutForced, checksRecursion, hiddenThird
    , keepFacts
    , File, FileSection, parse, encode, Section, Stored, Body, parseSection, encodeSection, globalOf
    , RowFacts, Named, rowFacts, SectionIndex, parseIndex, rowsOf
    , saidsOf, parseSaids, fileSectionOf, fileSectionWith
    , Warm, Refusal(..), load, installReached, install, isTaken
    , Demand, demandCounts, withRecursion, complete, membersInto, endLoop, Plans, plansOf, readForWriting, fileUnnamed, fileThese, readRowsOf
    , nodeOf, readNode, refsInFile, Left, noneLeft, leftBy, leftCount, isLeft, nodeIn, readInto, withAll, mapAll, leaveTypes, fileInto, typesLeft
    , KnownSpec, knownSpecs, KnownMembers, noMembers, knownMembers, specsNaming
    , Written, Part, write, unchanged, asRead, namedIn, targetsNamed, basisOf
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

**Nodes that stay in the file.** Most of the nodes that are installed are never looked at again in a
build that makes only the parts of the program that an edit concerns. So `installReached` can leave
the node of a record as bytes (`Input.leave`): the run then has the spec, its type and its references,
and reads the node when a step asks for it (`nodeOf`, `readNode`). What is left at the end of the run
goes to the steps after the monomorphizer as a `Left`, beside a graph that has the other nodes and says
so (`Compiler.IR.Mono.Loaded`). A record whose node the run needs in any case is read at once: one whose
item wrote to a table of the run, one with a type variable, which every item gets anew, and one whose
node a check of every build concerns (`Body.concern`).

**Specs that are filed when they are asked for.** A spec of the file is three things in the run: a
number (its `SpecId`), a row of the registry (its global and its type) and a node. Where nodes may stay
in the file, the row may too (`Demand`): `load` gives every spec its number and files only the specs
that something is known to ask for, and a section whose specs are all left so keeps its rows as bytes.
The run knows of the other specs their global and their filing key (`Engine.Indexed`). A translation
that demands one finds it by that key and files it under its number, with the type of the demand; the
loop takes its record, counts and schedules it without its type (`LeftUntyped`). When the loop has ended,
the types that were taken on trust are compared (`endLoop`), and each of the steps after it has the specs
filed that it looks at one by one: those of a section that is made again (`readForWriting`), those that the
file has no name for (`fileUnnamed`), and those that a merge compares (`fileThese`). For every other spec the
answer of the step is the one in the file. In the end the types of the rest stay in the file with their nodes
(`membersInto`), and the graph says which these are (`Mono.SpecializationRegistry.unfiled`). A build that needs every type
files the rest with `complete`, before the graph is assembled. A spec that is not filed is never a spec that is not there: `Engine.entryOf` says which, and a step that would need
the type fails rather than go on without it.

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

@docs Input, noInput, Output, noOutput, Work, noWork, outputLine, computedLine, modeFor, loopChecks, withoutForced, checksRecursion, hiddenThird
@docs keepFacts


# The file

@docs File, FileSection, parse, encode, Section, Stored, Body, parseSection, encodeSection, globalOf
@docs RowFacts, Named, rowFacts, SectionIndex, parseIndex, rowsOf
@docs saidsOf, parseSaids, fileSectionOf, fileSectionWith


# The warm loop

@docs Warm, Refusal, load, installReached, install, isTaken


# Specs that are filed when they are asked for

@docs Demand, demandCounts, withRecursion, complete, membersInto, endLoop, Plans, plansOf, readForWriting, fileUnnamed, fileThese, readRowsOf


# Nodes that stay in the file

@docs nodeOf, readNode, refsInFile, Left, noneLeft, leftBy, leftCount, isLeft, nodeIn, readInto, withAll, mapAll, leaveTypes, fileInto, typesLeft


# What the steps after the loop need not find out again

@docs KnownSpec, knownSpecs, KnownMembers, noMembers, knownMembers, specsNaming


# Writing

@docs Written, Part, write, unchanged, asRead, namedIn, targetsNamed, basisOf
@docs Group, groups, Decided, finish


# Checks

@docs Verdict, verify, ReadBack, readBack, verifyNames

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.NodeChecks as NodeChecks
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SettleInputs as SettleInputs
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..), Val(..))
import Compiler.Monomorphize.Solver.SpecDecode as Decode
import Compiler.Monomorphize.Solver.StoredNames as StoredNames exposing (Basis, Fate(..))
import Compiler.Monomorphize.Solver.Translate as Translate
import Compiler.Monomorphize.State as State
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Eco.Hash
import Fast as BD
import Kv exposing (Kv)
import System.Crash
import Utils.Bytes.Encode as UE



-- ====== IN AND OUT ======


{-| What a build gives the monomorphizer: what to do with the state file
(`Config.NamesConfig.specState`), the file of the last build, if there is one,
and what the definitions file needs (`DefFacts`); without it every signature is
inferred and every definition hashed. `identify` asks for `Output.program`.

`leave` says that the nodes of the records that the loop takes may stay in the file until a step asks for
them (`Left`). The build says so when the steps after the monomorphizer can work on a part of the nodes
(`Builder.Generate.leavesNodes`). Without it every node that is taken is read at once and nothing is left.

`without` is what the program has of the modules whose bodies are not decoded.

-}
type alias Input =
    { mode : Config.UnitCache
    , bytes : Maybe Bytes
    , definitions : Maybe DefFacts.Source
    , identify : Bool
    , leave : Bool
    , without : Engine.Without
    }


{-| The input of a build that uses no state file.
-}
noInput : Input
noInput =
    { mode = Config.CacheOff, bytes = Nothing, definitions = Nothing, identify = False, leave = False, without = Engine.nothingWithout }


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
    , fellBack : Maybe String -- why the last build's state file was not used, or not to the end: `from=` a step, `reason=` a text
    }


{-| The output with nothing to write or report.
-}
noOutput : Output
noOutput =
    { bytes = Nothing, definitions = Nothing, computed = [], counts = [], program = Nothing, work = noWork, fellBack = Nothing }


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
    shuffle the work, since no record depends on its order, and for the bits of
    `test.loopCheck` that say which specs of the file are filed by force (`forcedOf`) or check the check for
    polymorphic recursion (`checksRecursion`);
  - with `lss.report`, `names.monoKeys` or `names.dump`, whose counts and rows
    come from translating.

-}
modeFor : Config.EcoConfig -> Config.UnitCache
modeFor ecoConfig =
    let
        unforced : Config.TestConfig
        unforced =
            withoutForced ecoConfig.test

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
            && ({ unforced | shuffle = plain.shuffle, shuffleSolver = plain.shuffleSolver } == plain)
            && not ecoConfig.mono.lss.report
            && not ecoConfig.names.monoKeys
            && String.isEmpty ecoConfig.names.dump
    then
        ecoConfig.names.specState

    else
        Config.CacheOff


{-| Returns the checks of the work loop that `test.loopCheck` turns on: its value without the bits 1024
and 2048, which turn on no check of the loop and say how the state file is read (`forcedOf`), and without 4096 (`checksRecursion`).
-}
loopChecks : Config.TestConfig -> Int
loopChecks test =
    modBy 1024 test.loopCheck


{-| Tells whether the check for polymorphic recursion is answered a second time with every spec of the state file filed, and the
answers compared. It is the value 4096 of `test.loopCheck`. It only means something in a build with a state file, so it does
not turn the file off.
-}
checksRecursion : Config.TestConfig -> Bool
checksRecursion test =
    modBy 2 (test.loopCheck // 4096) == 1


{-| Returns which types the graph of the monomorphizer leaves out though they are filed (`leaveTypes`): none for 0, and for 1, 2 or 3 every third
one of those that the loop did not need, from that number less one. It is the value of the bits 8192 and 16384 of `test.loopCheck`. The steps after it then have to
ask for them (`fileInto`), and a build must come out the same under all four. With 1 and 2 a step that misses such a type ends its round, with 3 the
types are filed within the round (`Compiler.Facts.PartialRun`).
-}
hiddenThird : Config.TestConfig -> Int
hiddenThird test =
    modBy 4 (test.loopCheck // 8192)


{-| Returns the settings of `test` without the bits of `loopCheck` that say which specs of the state file
are filed by force (`forcedOf`), that answer the check for polymorphic recursion twice (`checksRecursion`) or that
leave types out of the graph (`hiddenThird`), and with the defaults of `closureRoom` and `stubCheck`. These change when a spec is
filed, how many rounds the partial run takes and what is compared with the bodies, and nothing that a build writes, so a build with them is no build
that checks or reports something: it reads and writes the state file, the stored facts and the kept output as a
build without them does (`modeFor`, `Compiler.Pipeline.KeptOutput.refusalOf`). With `stubCheck` that is the point: what an earlier build stored
of the bodies is compared with them. Only such a build never ends early, or it would compare nothing.
-}
withoutForced : Config.TestConfig -> Config.TestConfig
withoutForced test =
    { test | loopCheck = loopChecks test, closureRoom = Config.default.test.closureRoom, stubCheck = Config.default.test.stubCheck }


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

`typeLimit` is the limit on the size of a spec's type that the build that wrote the file ran with
(`mono.limits.specTypeNodes`), with 0 for none. The type of every spec with a record in the file was
within it in that build. So a build whose limit is not lower need not measure these types again.

-}
type alias File =
    { entry : String
    , basis : Basis
    , typeLimit : Int
    , sections : List FileSection
    }


{-| The bytes of a section. The home is `author/project/Module`, or empty for the accessors.
`records` are the bytes of a `Section`, and `names` those of `StoredNames.Names`.

`said` has a digest for each specialization of the section, in their order (`saidsOf`, `parseSaids`), and
`recordsHash` and `namesHash` are the hashes of the two runs of bytes (`Eco.Hash.bytes128`). They are stored so
that two files can be compared without reading what is the same in both, and without digesting what is not
(`Compiler.Monomorphize.Solver.StateChanges`). Whoever makes a section makes them with `fileSectionOf`, or copies
all five from a file.

-}
type alias FileSection =
    { home : String
    , records : Bytes
    , names : Bytes
    , said : Bytes
    , recordsHash : String
    , namesHash : String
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


{-| What the bytes of a section say of its rows, for a build that leaves the rows as bytes. All of it
follows from the rows (`rowFacts`), and `encodeSection` writes it from them.

`members` is the number of rows that can be members with a key (`SpecCodec.isMember`): the names of the
section have a token for each. `named` has the ways in which the rows name a global, each once, in the
order of the rows.

The flag `Body.open` of each record is a fact of the same kind.

-}
type alias RowFacts =
    { members : Int
    , named : List Named
    }


{-| A way in which rows of a section name a global: the strings and whether they are the holder of a
source lambda, as `SpecCodec.namesIn` returns them. `rests` says that a name of the section rests on the
definition of the global, which it does when one of the rows is a ground member or a family (`staleRows`).
-}
type alias Named =
    { holder : Bool
    , rests : Bool
    , names : List Int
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

`writes` says that the item has writes, and `concern` that a check of every build concerns the node
(`Compiler.Monomorphize.NodeChecks.concern`). Both follow from the blob, and are stored so that a
build can tell without reading it whether the node may stay in the file.

`open` says that one of `rows` is a type with a type variable that is numbered in the item
(`SpecCodec.isOpenRow`), which is when the item numbers a type variable (`SpecCodec.Item.vars`).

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
    , writes : Bool
    , concern : Bool
    , open : Bool
    , blob : Bytes
    }


{-| The version of the file's layout, which includes the layout of `SpecCodec`.
`parse` takes no other.
-}
formatVersion : Int
formatVersion =
    12


{-| Returns the bytes of a file: its version, entry, basis and type limit, then for each section its home, the
lengths of its records, of its names and of its digests, and the hashes of its records and of its names,
and then the bytes of the sections one after the other.
-}
encode : File -> Bytes
encode file =
    BE.encode
        (BE.sequence
            [ UE.uintV formatVersion
            , Codec.stringE file.entry
            , StoredNames.encodeBasis file.basis
            , UE.uintV (max 0 file.typeLimit)
            , Codec.listE
                (\section ->
                    BE.sequence
                        [ Codec.stringE section.home
                        , UE.uintV (Bytes.width section.records)
                        , UE.uintV (Bytes.width section.names)
                        , UE.uintV (Bytes.width section.said)
                        , Codec.stringE section.recordsHash
                        , Codec.stringE section.namesHash
                        ]
                )
                file.sections
            , BE.sequence (List.map (\section -> BE.sequence [ BE.bytes section.records, BE.bytes section.names, BE.bytes section.said ]) file.sections)
            ]
        )


{-| Cuts the bytes of a file into its sections. It returns `Nothing` for another
format version and for bytes that are cut short. It does not look into the
sections (`parseSection`), nor check that nothing follows the file.
-}
parse : Bytes -> Maybe File
parse bytes =
    BD.decode fileD bytes


{-| A decoder for a file: its version, which must be `formatVersion`, its entry, basis and type limit, what
the file says of each section before the bytes, and then the bytes of the sections.
-}
fileD : BD.Decoder File
fileD b off =
    let
        ( o1, version ) =
            Decode.tok b off

        ( o2, entry ) =
            BD.failIf (version /= formatVersion) Decode.stringD b o1

        ( o3, basis ) =
            StoredNames.basisD b o2

        ( o3a, typeLimit ) =
            Decode.tok b o3

        ( o4, index ) =
            Decode.listD sectionPlaceD b o3a

        ( o5, sections ) =
            fileSectionsD index [] b o4
    in
    ( o5, { entry = entry, basis = basis, typeLimit = typeLimit, sections = sections } )


{-| What the file says of a section before the bytes of the sections: its home, the lengths of its records, of its
names and of its digests, and the hashes of its records and of its names.
-}
type alias SectionPlace =
    { home : String
    , records : Int
    , names : Int
    , said : Int
    , recordsHash : String
    , namesHash : String
    }


{-| A decoder for what the file says of a section before the bytes of the sections.
-}
sectionPlaceD : BD.Decoder SectionPlace
sectionPlaceD b off =
    let
        ( o1, home ) =
            Decode.stringD b off

        ( o2, records ) =
            Decode.tok b o1

        ( o3, names ) =
            Decode.tok b o2

        ( o4, said ) =
            Decode.tok b o3

        ( o5, recordsHash ) =
            Decode.stringD b o4

        ( o6, namesHash ) =
            Decode.stringD b o5
    in
    ( o6, { home = home, records = records, names = names, said = said, recordsHash = recordsHash, namesHash = namesHash } )


{-| Cuts out the bytes of the sections that are left, given those cut out so far, newest first.
-}
fileSectionsD : List SectionPlace -> List FileSection -> BD.Decoder (List FileSection)
fileSectionsD left acc b off =
    case left of
        [] ->
            ( off, List.reverse acc )

        place :: rest ->
            let
                ( o1, r ) =
                    BD.bytes place.records b off

                ( o2, n ) =
                    BD.bytes place.names b o1

                ( o3, d ) =
                    BD.bytes place.said b o2
            in
            if o3 >= BD.bad then
                ( BD.bad, [] )

            else
                fileSectionsD rest
                    ({ home = place.home, records = r, names = n, said = d, recordsHash = place.recordsHash, namesHash = place.namesHash } :: acc)
                    b
                    o3


{-| Returns the bytes of a section.

The strings come first and then the rows, each with the number of their bytes in front, so that a reader
can pass over them (`parseIndex`). What the rows say for such a reader follows (`RowFacts`), then the
outside keys and the specs.

Each spec starts with a number that adds up six flags: 1 when its names are
those of the spec before it, 2 when it has a record, 4 when it has no static
hash other than that of the last record before it, 8 when the item of its record has writes
(`Body.writes`), 16 when a check of every build concerns its node (`Body.concern`) and 32 when a row of
its record has a type variable (`Body.open`). The names and
the static hash are left out where their flag is set. The logged hash is left out when the
record has no logged facts.

-}
encodeSection : Section -> Bytes
encodeSection section =
    encodeSectionWith (rowFacts section.rows) section


{-| Returns the bytes of a section that says `facts` of its rows. They are a section's bytes only with
the facts that `rowFacts` returns (`fileSectionWith`).
-}
encodeSectionWith : RowFacts -> Section -> Bytes
encodeSectionWith facts section =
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

                bodyFlag : (Body -> Bool) -> Int -> Int
                bodyFlag has n =
                    flag (Maybe.withDefault False (Maybe.map has spec.body)) n
            in
            ( BE.sequence
                [ UE.uintV
                    (flag sameNames 1
                        + flag (spec.body /= Nothing) 2
                        + flag (newStatic == static) 4
                        + bodyFlag .writes 8
                        + bodyFlag .concern 16
                        + bodyFlag .open 32
                    )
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

        strings : Bytes
        strings =
            BE.encode (Codec.listE Codec.stringE section.strings)

        rows : Bytes
        rows =
            BE.encode (Codec.listE Codec.rowEncoder section.rows)

        namedE : Named -> BE.Encoder
        namedE named =
            BE.sequence
                [ UE.uintV
                    ((if named.holder then
                        1

                      else
                        0
                     )
                        + (if named.rests then
                            2

                           else
                            0
                          )
                    )
                , Codec.listE UE.uintV named.names
                ]
    in
    BE.encode
        (BE.sequence
            [ UE.uintV (Bytes.width strings)
            , BE.bytes strings
            , UE.uintV (Bytes.width rows)
            , BE.bytes rows
            , UE.uintV facts.members
            , Codec.listE namedE facts.named
            , Codec.listE Codec.wideE section.outside
            , UE.uintV (List.length specsRev)
            , BE.sequence (List.reverse specsRev)
            ]
        )


{-| Returns what the rows of a section say for a reader that passes over them (`RowFacts`).
-}
rowFacts : List Row -> RowFacts
rowFacts rows =
    let
        step : Row -> { members : Int, seen : Dict ( Int, List Int ) ( Int, Bool ), count : Int } -> { members : Int, seen : Dict ( Int, List Int ) ( Int, Bool ), count : Int }
        step ((Row tag _ _ _) as row) acc0 =
            let
                acc : { members : Int, seen : Dict ( Int, List Int ) ( Int, Bool ), count : Int }
                acc =
                    if Codec.isMember row then
                        { acc0 | members = acc0.members + 1 }

                    else
                        acc0

                rests : Bool
                rests =
                    tag == 22 || tag == 30
            in
            case Codec.namesIn row of
                Just ( holder, names ) ->
                    let
                        key : ( Int, List Int )
                        key =
                            ( if holder then
                                1

                              else
                                0
                            , names
                            )
                    in
                    case Dict.get key acc.seen of
                        Just ( at, was ) ->
                            if rests && not was then
                                { acc | seen = Dict.insert key ( at, True ) acc.seen }

                            else
                                acc

                        Nothing ->
                            { acc | seen = Dict.insert key ( acc.count, rests ) acc.seen, count = acc.count + 1 }

                Nothing ->
                    acc

        done : { members : Int, seen : Dict ( Int, List Int ) ( Int, Bool ), count : Int }
        done =
            List.foldl step { members = 0, seen = Dict.empty, count = 0 } rows
    in
    { members = done.members
    , named =
        Dict.foldl (\( holder, names ) ( at, rests ) acc -> ( at, { holder = holder == 1, rests = rests, names = names } ) :: acc) [] done.seen
            |> List.sortBy Tuple.first
            |> List.map Tuple.second
    }


{-| Reads the bytes of a section. It returns `Nothing` for bytes that are cut
short or cannot be decoded. It does not check that the indexes are in range, nor
that nothing follows the section.
-}
parseSection : Bytes -> Maybe Section
parseSection bytes =
    BD.decode sectionD bytes


{-| A decoder for a section, as `encodeSection` writes it. It fails when the strings or the rows do not have
the number of bytes that the section says, so that it reads what `parseIndex` reads or nothing. What the
section says of its rows is passed over, since it follows from them.
-}
sectionD : BD.Decoder Section
sectionD b off =
    let
        ( o0, stringsWidth ) =
            Decode.tok b off

        ( o1, strings ) =
            Decode.listD Decode.stringD b o0

        ( o1a, rowsWidth ) =
            BD.failIf (o1 /= o0 + stringsWidth) Decode.tok b o1

        ( o2, rows ) =
            Decode.listD Decode.rowDecoder b o1a

        ( o2a, _ ) =
            BD.failIf (o2 /= o1a + rowsWidth) rowFactsD b o2

        ( o3, outside ) =
            Decode.listD Decode.wideD b o2a

        ( o4, count ) =
            Decode.tok b o3

        ( o5, specs ) =
            storedsD count [] ( 0, 0 ) [] b o4
    in
    ( o5, { strings = strings, rows = rows, outside = outside, specs = specs } )


{-| A decoder for what a section says of its rows.
-}
rowFactsD : BD.Decoder RowFacts
rowFactsD b off =
    let
        ( o1, members ) =
            Decode.tok b off

        ( o2, named ) =
            Decode.listD namedD b o1
    in
    ( o2, { members = members, named = named } )


{-| A decoder for a way in which rows name a global.
-}
namedD : BD.Decoder Named
namedD b off =
    let
        ( o1, flags ) =
            Decode.tok b off

        ( o2, names ) =
            Decode.toks b o1
    in
    ( o2, { holder = modBy 2 flags == 1, rests = modBy 2 (flags // 2) == 1, names = names } )


{-| A section without its rows: where they are in the bytes of the section, and what the section says of
them. The rest is as in `Section`.
-}
type alias SectionIndex =
    { strings : List String
    , rowsAt : Int
    , rowsWidth : Int
    , facts : RowFacts
    , outside : List ( Int, Int )
    , specs : List Stored
    }


{-| Reads the bytes of a section and passes over its rows. It returns `Nothing` where `parseSection`
does, except that damage inside the rows is found by whoever reads them (`rowsOf`).
-}
parseIndex : Bytes -> Maybe SectionIndex
parseIndex bytes =
    BD.decode indexD bytes


{-| A decoder for a section without its rows.
-}
indexD : BD.Decoder SectionIndex
indexD b off =
    let
        ( o0, stringsWidth ) =
            Decode.tok b off

        ( o1, strings ) =
            Decode.listD Decode.stringD b o0

        ( o1a, rowsWidth ) =
            BD.failIf (o1 /= o0 + stringsWidth) Decode.tok b o1

        ( o2a, facts ) =
            rowFactsD b (o1a + rowsWidth)

        ( o3, outside ) =
            Decode.listD Decode.wideD b o2a

        ( o4, count ) =
            Decode.tok b o3

        ( o5, specs ) =
            storedsD count [] ( 0, 0 ) [] b o4
    in
    ( o5, { strings = strings, rowsAt = o1a, rowsWidth = rowsWidth, facts = facts, outside = outside, specs = specs } )


{-| Reads the rows of a section, given its bytes and where its rows are (`SectionIndex`). It returns
`Nothing` when they cannot be read or are not the bytes that the section says.
-}
rowsOf : Bytes -> Int -> Int -> Maybe (List Row)
rowsOf bytes at width =
    case Decode.listD Decode.rowDecoder bytes at of
        ( o, rows ) ->
            if o == at + width then
                Just rows

            else
                Nothing


{-| Reads the specs that are left of a section, given the names of the spec before, the static hash of the last
record before, and the specs read so far, newest first. It stops at the first spec that cannot be read, so a count
that damaged bytes made large costs no more than the bytes that are there.
-}
storedsD : Int -> List Int -> ( Int, Int ) -> List Stored -> BD.Decoder (List Stored)
storedsD left names static acc b off =
    if left <= 0 then
        ( off, List.reverse acc )

    else
        let
            ( o, spec ) =
                storedD names static b off
        in
        if o >= BD.bad then
            ( BD.bad, [] )

        else
            storedsD (left - 1)
                spec.names
                (case spec.body of
                    Just body ->
                        body.static

                    Nothing ->
                        static
                )
                (spec :: acc)
                b
                o


{-| Produces a decoder for a spec, given the names of the spec before it and the static hash of the last record
before it, which it has when its flags say so.
-}
storedD : List Int -> ( Int, Int ) -> BD.Decoder Stored
storedD names static b off =
    let
        ( o1, flags ) =
            Decode.tok b off

        ( o2, ownNames ) =
            if modBy 2 flags == 0 then
                Decode.toks b o1

            else
                ( o1, names )

        ( o3, filing ) =
            Decode.tok b o2

        ( o4, key ) =
            Decode.wideD b o3
    in
    if modBy 2 (flags // 2) == 1 then
        let
            ( o5, body ) =
                bodyD flags static b o4
        in
        ( o5, { names = ownNames, filing = filing, key = key, body = Just body } )

    else
        ( o4, { names = ownNames, filing = filing, key = key, body = Nothing } )


{-| Produces a decoder for a record, given the flags of its spec (`encodeSection`). With the flag 4 its static
hash is `static` and is not in the bytes.
-}
bodyD : Int -> ( Int, Int ) -> BD.Decoder Body
bodyD flags static b off =
    let
        ( o1, ownStatic ) =
            if modBy 2 (flags // 4) == 1 then
                ( off, static )

            else
                Decode.wideD b off

        ( o2, reads ) =
            Decode.toks b o1

        ( o3, logged ) =
            if List.isEmpty reads then
                ( o2, ( 0, 0 ) )

            else
                Decode.wideD b o2

        ( o4, rows ) =
            Decode.toks b o3

        ( o5, strings ) =
            Decode.toks b o4

        ( o6, specs ) =
            Decode.toks b o5

        ( o7, refs ) =
            Decode.toks b o6

        ( o8, completed ) =
            Decode.tok b o7

        ( o9, lambdas ) =
            Decode.tok b o8

        ( o10, width ) =
            Decode.tok b o9

        ( o11, blob ) =
            BD.bytes width b o10
    in
    ( o11
    , { static = ownStatic
      , reads = reads
      , logged = logged
      , rows = rows
      , strings = strings
      , specs = specs
      , refs = refs
      , completed = completed
      , lambdas = lambdas
      , writes = modBy 2 (flags // 8) == 1
      , concern = modBy 2 (flags // 16) == 1
      , open = modBy 2 (flags // 32) == 1
      , blob = blob
      }
    )



-- ====== THE DIGESTS OF A SECTION ======


{-| Returns a digest for each specialization of a section, in their order.

The digest of a specialization says what the monomorphizer made of it, and not where its rows and strings are
in the section. A row is digested by what it is made of, a string by its text, and another specialization by
its filing key. A row that is a member of a lambda set is digested by the hash that names it after the
monomorphizer (`StoredNames.Token`) if it has one, since that hash depends on the definitions of other
modules. The module that its code belongs to is in the digest, and the number of its lambdas and of the
specializations it refers to. A specialization without a record has the digest of having none.

So two specializations with one filing key in two files have the same digest exactly when their records say
the same, whatever else changed in their sections.

-}
saidsOf : Section -> StoredNames.Names -> List ( Int, Int )
saidsOf section names =
    let
        at : Array ( Int, Int ) -> Int -> ( Int, Int )
        at digests i =
            Maybe.withDefault ( 0, 0 ) (Array.get i digests)

        texts : Array ( Int, Int )
        texts =
            Array.fromList (List.map (\text -> StableHash.finishW (StableHash.stringW text StableHash.initW)) section.strings)

        rowDigest : Array ( Int, Int ) -> Row -> ( Int, Int )
        rowDigest before (Row tag nums ss kids) =
            StableHash.initW
                |> StableHash.intW tag
                |> StableHash.intW (List.length nums)
                |> (\h -> List.foldl StableHash.intW h nums)
                |> StableHash.intW (List.length ss)
                |> (\h -> List.foldl (\i -> StableHash.pairW (at texts i)) h ss)
                |> (\h -> List.foldl (\i -> StableHash.pairW (at before i)) h kids)
                |> StableHash.finishW

        -- The tokens are those of the rows that are members, in order.
        rows : Array ( Int, Int )
        rows =
            List.foldl
                (\row ( acc, tokens ) ->
                    case ( Codec.isMember row, tokens ) of
                        ( True, (Just token) :: rest ) ->
                            ( Array.push (StableHash.finishW (StableHash.initW |> StableHash.stringW "member" |> StableHash.intW token.hash)) acc, rest )

                        ( True, Nothing :: rest ) ->
                            ( Array.push (rowDigest acc row) acc, rest )

                        _ ->
                            ( Array.push (rowDigest acc row) acc, tokens )
                )
                ( Array.empty, names.members )
                section.rows
                |> Tuple.first

        keys : Array ( Int, Int )
        keys =
            Array.fromList (List.map .key section.specs ++ section.outside)

        unitStrings : Array String
        unitStrings =
            Array.fromList (section.strings ++ names.strings)

        said : Stored -> StoredNames.Name -> ( Int, Int )
        said spec name =
            StableHash.initW
                |> StableHash.stringW (Maybe.withDefault "" (Maybe.andThen (\i -> Array.get i unitStrings) name.unit))
                |> (case spec.body of
                        Just body ->
                            StableHash.intW body.lambdas
                                >> StableHash.intW (List.length body.refs)
                                >> StableHash.stringW (Eco.Hash.bytes128 body.blob)
                                >> (\h -> List.foldl (\i -> StableHash.pairW (at rows i)) h (body.completed :: body.rows))
                                >> (\h -> List.foldl (\i -> StableHash.pairW (at texts i)) h body.strings)
                                >> (\h -> List.foldl (\i -> StableHash.pairW (at keys i)) h (body.refs ++ body.specs))

                        Nothing ->
                            StableHash.intW -1
                   )
                |> StableHash.finishW
    in
    List.map2 said section.specs names.specs


{-| Returns the bytes of the digests of a section's specializations.
-}
encodeSaids : List ( Int, Int ) -> Bytes
encodeSaids saids =
    BE.encode (Codec.listE Codec.wideE saids)


{-| Reads the digests of a section's specializations (`FileSection.said`). It returns `Nothing` for bytes that
are cut short.
-}
parseSaids : Bytes -> Maybe (List ( Int, Int ))
parseSaids bytes =
    BD.decode (Decode.listD Decode.wideD) bytes


{-| Returns the section of a file with these records and names: their bytes, the digests of its
specializations and the two hashes.
-}
fileSectionOf : String -> Section -> StoredNames.Names -> FileSection
fileSectionOf home section names =
    sealed home (encodeSection section) (StoredNames.encodeNames names) section names


{-| Returns the section of a file whose records say `facts` of their rows, whatever the rows are. It is
for a test of what a build does with a section that says something else than `rowFacts` returns. The
hashes are those of the bytes, as in any section.
-}
fileSectionWith : RowFacts -> String -> Section -> StoredNames.Names -> FileSection
fileSectionWith facts home section names =
    sealed home (encodeSectionWith facts section) (StoredNames.encodeNames names) section names


{-| Returns the section of a file, given the bytes of its records and of its names beside what they are.
-}
sealed : String -> Bytes -> Bytes -> Section -> StoredNames.Names -> FileSection
sealed home records namesBytes section names =
    { home = home
    , records = records
    , names = namesBytes
    , said = encodeSaids (saidsOf section names)
    , recordsHash = Eco.Hash.bytes128 records
    , namesHash = Eco.Hash.bytes128 namesBytes
    }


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
facts (`ReadSet`). `leave` says that the node of a record that is taken may stay in the file
(`Input.leave`). `typeLimit` is that of the file (`File.typeLimit`). `changed` has the definitions of the
basis that are not what they were when the names were made (`BodyHash.globalName`), and `demand` says how
much of the file the run has read (`Demand`).

-}
type alias Warm =
    { leave : Bool
    , typeLimit : Int
    , sections : Array WarmSection
    , sectionOf : Dict String Int
    , rawOf : Dict String Int
    , usable : Dict Int ( Int, Int )
    , sameBasis : Bool
    , sameImports : Bool
    , changed : Dict String ()
    , reader : ReadSet.Reader
    , table : ReadSet.Table
    , counts : Counts
    , demand : Demand
    }


{-| How much of a file the run has read into its tables.

A file is read `whole` when every spec that can be is filed in the registry and every row of every
section is in the run. So it is from `load` on, unless `load` could leave specs unfiled (`lazy`): then a
spec is filed when a rule of `load`, a demand of a translation or a step after the loop asks for it, and
`complete` files the rest and reads the remaining rows. `typed` says that the loop has ended (`endLoop`): from
then on the registry has the type of the item for every spec that is filed. `members` says that every member of a lambda set that
the file names is in the run (`membersInto`): from then on reading a row adds nothing to the run.

The numbers are for the `STATE` line. `opened` counts the sections whose rows were decoded, and `imported`
the rows put into the run, before `complete`. The specs filed are counted by what asked for them: `atLoad`
those that `load` filed, `byKey` those that a demand filed by their filing key (`Engine.Indexed.hits`), of
which `equal` have in the file the type of the demand, `forWriting` those of the sections that are made
again, `unnamed` those that the file has no name for, `forMerge` those that a merge compared, and `late`
those that `complete` or `membersInto` filed. `stay` counts the live specs whose types stay in the file (`membersInto`), and `unreached` the specs that are never filed, because no root reaches them. `forCheck` is whether `complete` ran before the loop had ended, because the check
for polymorphic recursion could not say anything. It is at most once in a build, since all is filed then. `decided` counts the globals that this check decided and `walked` the definitions that it translated.

-}
type alias Demand =
    { lazy : Bool
    , whole : Bool
    , typed : Bool
    , members : Bool
    , opened : Int
    , imported : Int
    , atLoad : Int
    , byKey : Int
    , equal : Int
    , forWriting : Int
    , unnamed : Int
    , forMerge : Int
    , late : Int
    , stay : Int
    , unreached : Int
    , forCheck : Bool
    , decided : Int
    , walked : Int
    }


{-| The `Demand` of a file that `load` read whole.
-}
wholeDemand : Demand
wholeDemand =
    { lazy = False, whole = True, typed = True, members = True, opened = 0, imported = 0, atLoad = 0, byKey = 0, equal = 0, forWriting = 0, unnamed = 0, forMerge = 0, late = 0, stay = 0, unreached = 0, forCheck = False, decided = 0, walked = 0 }


{-| Returns the numbers of a `Demand` for the `STATE` line.
-}
demandCounts : Demand -> List ( String, Int )
demandCounts demand =
    if demand.lazy then
        [ ( "onDemand", 1 )
        , ( "rowsOpened", demand.opened )
        , ( "rowsImported", demand.imported )
        , ( "filedAtLoad", demand.atLoad )
        , ( "filedByKey", demand.byKey )
        , ( "keyEqual", demand.equal )
        , ( "filedForWriting", demand.forWriting )
        , ( "filedUnnamed", demand.unnamed )
        , ( "filedForMerge", demand.forMerge )
        , ( "filedLate", demand.late )
        , ( "typesStay", demand.stay )
        , ( "neverFiled", demand.unreached )
        , ( "wholeForCheck"
          , if demand.forCheck then
                1

            else
                0
          )
        , ( "recursionAsked", demand.decided )
        , ( "recursionWalked", demand.walked )
        ]

    else
        [ ( "onDemand", 0 ) ]


{-| Returns the file with the numbers of globals that the check for polymorphic recursion decided and of definitions that it translated, for the counts.
-}
withRecursion : Engine.Growth -> Warm -> Warm
withRecursion growth warm =
    let
        demand : Demand
        demand =
            warm.demand
    in
    { warm | demand = { demand | decided = growth.decided, walked = growth.walked } }


{-| A section as this run can use it.

`vals` and `specOf` say what each row and each spec of the section is here, with
-1 for a spec that cannot be read or found. `specOf` has the section's own specs
and then its `outside` ones, so that it covers every index in a record's
`specs`. `bodies` is the number of records.

`bytes` are those of the records, and `said`, `recordsHash` and `namesHash` are as in the file
(`FileSection`). `names` are those of the names, of which `specNames`,
`tokens` and `customs` are what is in them, and `nameStrings` has the strings of the section
and those of its names. `stale` has the rows that rest on a definition that is not what it was
when the names were made (`StoredNames.Basis`). `facts` is what the section says of its rows.

`rows` and `vals` are as far as the rows have been read (`Vals`). While they are not all read, `rows` is
empty or `vals` has a part, and `customs` and `stale` are not made: only `load`, the installing of
records and `complete` may look at such a section, and every other reader goes through `wholeRows` and
`wholeVals`. `nameRows` and `customRows` are the rows of the names and those of them that are the custom
types, from which `customs` is made.

-}
type alias WarmSection =
    { home : String
    , bytes : Bytes
    , names : Bytes
    , said : Bytes
    , recordsHash : String
    , namesHash : String
    , specNames : Array StoredNames.Name
    , tokens : List (Maybe StoredNames.Token)
    , customs : List Mono.MonoType
    , nameStrings : Array String
    , stale : Dict Int ()
    , strings : Array String
    , facts : RowFacts
    , rows : Array Row
    , vals : Vals
    , nameRows : List Row
    , customRows : List Int
    , outside : List ( Int, Int )
    , specs : Array Stored
    , specOf : Array Int
    , bodies : Int
    }


{-| How far the rows of a section are read.

`Unread` has where the rows start in the bytes of the records and how wide they are: they are bytes
still. `Some` has what the rows that were asked for are in the run, by their index, the rows being
decoded. `All` has what each row is.

-}
type Vals
    = Unread Int Int
    | Some (Dict Int Val)
    | All (Array Val)


{-| Returns what a row of a section is in the run, and `Nothing` for a row that is not read into the run
or is not there. So `Nothing` does not say that the section has no such row.
-}
valAt : WarmSection -> Int -> Maybe Val
valAt section i =
    case section.vals of
        All vals ->
            Array.get i vals

        Some vals ->
            Dict.get i vals

        Unread _ _ ->
            Nothing


{-| Returns what each row of a section is in the run. It is for the steps that run once the file is
read whole (`Demand.whole`), and stops the compiler for a section whose rows are not all read: an array
without them would say that they are not there.
-}
wholeVals : WarmSection -> Array Val
wholeVals section =
    case section.vals of
        All vals ->
            vals

        _ ->
            System.Crash.crash ("Compiler.Monomorphize.Solver.SpecState.wholeVals: the rows of " ++ showHome section.home ++ " were asked for before all of them were read")


{-| Returns the rows of a section whose rows are decoded. It stops the compiler for one whose rows are bytes still.
-}
openedRows : WarmSection -> Array Row
openedRows section =
    if isUnread section then
        System.Crash.crash ("Compiler.Monomorphize.Solver.SpecState.openedRows: the rows of " ++ showHome section.home ++ " were asked for before they were decoded")

    else
        section.rows


{-| Returns the rows of a section, as `wholeVals` returns what they are.
-}
wholeRows : WarmSection -> Array Row
wholeRows section =
    case section.vals of
        All _ ->
            section.rows

        _ ->
            System.Crash.crash ("Compiler.Monomorphize.Solver.SpecState.wholeRows: the rows of " ++ showHome section.home ++ " were asked for before all of them were read")


{-| Why a file is not used: a section cannot be decoded or says of its rows what they do not say,
the file is for another entry, or that many of its specs have the filing key of a spec before them. A
reference by key to one of the latter would not say which spec is meant. A build
from nothing would write such a file again, so this reason must be reported, or
every build would be cold without a word.

A file in which two specs with two keys are one spec of the run, the same global at the same type, is
`Unreadable`: no build writes such a file, and its two records would be those of one spec.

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

Each spec of the file whose type and global can be read gets its `SpecId`, in the order of the file.
Filing schedules nothing.

Where the run allows it (`onDemand`), a spec is filed in the registry only when something asks for it,
and the rows of a section stay bytes until one of its specs is filed (`Demand`). Filed at once are:

  - a spec of a global that the registry has a spec of before the file is read, which is a root;
  - a spec whose record must be read when it is taken: it has writes, a check of every build concerns it,
    or one of its rows has a type variable (`typeIfLeft`);
  - a spec without a record that holds, which the loop translates if it meets it;
  - every spec of a section that names a source lambda the program does not have, since a row of such
    a section can be without meaning (`SpecCodec.VBad`);
  - the specs that `test.loopCheck` names (`forcedOf`).

Everywhere else every spec is filed here, so that a demand for it finds it under its number.

`facts` are facts of this program known before (`ReadSet.reader`). `leave` is `Input.leave`.

-}
load : Bool -> Maybe ReadSet.Table -> File -> S -> Result Refusal ( Warm, S )
load leave facts file s0 =
    if file.entry /= entryOf s0 then
        Err OtherEntry

    else
        let
            rawOf : Dict String Int
            rawOf =
                Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s0.monoKeys.holders

            lazy : Maybe Lazy
            lazy =
                if onDemand leave file s0 then
                    Just
                        { rawOf = rawOf
                        , roots = Array.foldl (\entry acc -> Maybe.withDefault acc (Maybe.map (\( global, _ ) -> global :: acc) entry)) [] s0.registry.reverseMapping
                        , forced = forcedOf s0
                        }

                else
                    Nothing

            fileNext : FileSection -> Maybe Filing -> Maybe Filing
            fileNext stored =
                Maybe.andThen
                    (\acc ->
                        Maybe.map2
                            (\index names ->
                                case lazy of
                                    Just how ->
                                        fileIndexed how stored index names acc

                                    Nothing ->
                                        fileSection rawOf stored index names acc
                            )
                            (parseIndex stored.records)
                            (StoredNames.parseNames stored.names)
                            |> Maybe.andThen identity
                    )
        in
        case List.foldl fileNext (Just { sections = [], idOf = Dict.empty, duplicates = 0, twice = 0, place = 0, atLoad = 0, s = s0 }) file.sections of
            Nothing ->
                Err Unreadable

            Just filing ->
                if filing.duplicates > 0 then
                    Err (DuplicateKeys filing.duplicates)

                else if filing.twice > 0 then
                    Err Unreadable

                else
                    case loadFiled leave facts rawOf file filing of
                        ( warm, s ) ->
                            if lazy == Nothing then
                                Ok ( warm, s )

                            else
                                Result.fromMaybe Unreadable (fileUnusable filing.idOf filing.atLoad warm s)


{-| Tells whether `load` may leave specs of a file unfiled (`Demand`). That is so when:

  - nodes may stay in the file (`Input.leave`), so that a record can be taken without its rows;
  - the loop takes the records that the roots lead to in one go (`installReached`), which it does not
    under `test.shuffleSolver`;
  - lambda sets are on, so that a spec is filed under its key and a demand finds it by that key
    (`Engine.enqueueSpec`);
  - the limit on the size of a spec's type is not lower than that of the build that wrote the file
    (`File.typeLimit`), so that no type of the file need be measured;
  - the imports of the program are those of the file's basis.

-}
onDemand : Bool -> File -> S -> Bool
onDemand leave file s =
    let
        limit : Int
        limit =
            max 0 s.env.limits.specTypeNodes
    in
    leave
        && (s.env.shuffleSeed == 0)
        && not s.staleLog.on
        && s.env.lss.enabled
        && (limit == 0 || (file.typeLimit > 0 && file.typeLimit <= limit))
        && (file.basis.imports == StoredNames.importsHash s.env.globalTypeEnv)


{-| Returns which specs of a file `load` files by force, of those that it could leave unfiled: none for
0, and for 1, 2 or 3 every third one, counted through the file from that number less one. It is the
value of the bits 1024 and 2048 of `test.loopCheck`. A build must come out the same under all four,
which shows that no step takes a spec that is not filed for one that is not there.
-}
forcedOf : S -> Int
forcedOf s =
    modBy 4 (s.env.test.loopCheck // 1024)


{-| What `load` needs to file a section by demand: `rawOf` as for `SpecCodec.importRow`, the globals of
the specs that the registry had before the file (`roots`), and `forcedOf`.
-}
type alias Lazy =
    { rawOf : Dict String Int
    , roots : List Mono.Global
    , forced : Int
    }


{-| Finishes `load` once the specs of all sections are filed: finds the specs that
the sections name by key, and checks the records and what the names rest on.
-}
loadFiled : Bool -> Maybe ReadSet.Table -> Dict String Int -> File -> Filing -> ( Warm, S )
loadFiled leave facts rawOf file filing =
    let
        basis : Basis
        basis =
            file.basis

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
    ( { leave = leave
      , typeLimit = file.typeLimit
      , sections = Array.fromList (List.map (withStale changed) sections)
      , sectionOf = List.foldl (\section ( i, acc ) -> ( i + 1, Dict.insert section.home i acc )) ( 0, Dict.empty ) sections |> Tuple.second
      , rawOf = rawOf
      , usable = checked.usable
      , sameBasis = sameImports && Dict.isEmpty changed
      , sameImports = sameImports
      , changed = changed
      , reader = reader
      , table = table
      , counts = checked.counts
      , demand = wholeDemand
      }
    , { s | monoKeys = table.keys }
    )


{-| Returns a section with its stale rows found (`staleRows`), if its rows are all read. They are found
for any other section when they are (`complete`).
-}
withStale : Dict String () -> WarmSection -> WarmSection
withStale changed section =
    case section.vals of
        All _ ->
            { section | stale = staleRows changed section }

        _ ->
            section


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
    if not (restsOnAny changed section.strings section.facts) then
        Dict.empty

    else
        Tuple.second (Array.foldl step ( 0, Dict.empty ) (wholeRows section))


{-| Tells whether a name of a section rests on one of the definitions `changed`, from what the section
says of its rows. It is so exactly when `staleRows` has a row.
-}
restsOnAny : Dict String () -> Array String -> RowFacts -> Bool
restsOnAny changed strings facts =
    not (Dict.isEmpty changed)
        && List.any
            (\named ->
                named.rests
                    && (case Codec.globalNamed strings named.holder named.names of
                            Just name ->
                                Dict.member name changed

                            Nothing ->
                                True
                       )
            )
            facts.named


{-| The progress of `load` through the sections, of which `sections` has those
done, newest first. Their `specOf` does not cover the
outside specs yet. `idOf` leads from the filing key of a spec to its `SpecId`,
and `duplicates` counts the specs whose key was there already. `place` is the place of the next spec in
the file, and `atLoad` counts the specs that `fileIndexed` filed.
-}
type alias Filing =
    { sections : List WarmSection
    , idOf : Dict ( Int, Int ) Int
    , duplicates : Int
    , twice : Int
    , place : Int
    , atLoad : Int
    , s : S
    }


{-| Reads the rows of a section into the run and files its specs. It returns `Nothing` when the rows
cannot be read or are not what the section and its records say of them (`saysItsRows`), and when the
names are not those of such a section.
-}
fileSection : Dict String Int -> FileSection -> SectionIndex -> StoredNames.Names -> Filing -> Maybe Filing
fileSection rawOf stored index names acc =
    case rowsOf stored.records index.rowsAt index.rowsWidth of
        Just rows ->
            if saysItsRows index.facts index.specs rows then
                fileRead rawOf stored index rows names acc

            else
                Nothing

        Nothing ->
            Nothing


{-| Tells whether a section and its records say of the rows what the rows say: the facts of the section
are those that `rowFacts` returns, and a record has the flag `Body.open` exactly when one of its rows has
a type variable that is numbered in the item (`SpecCodec.isOpenRow`). The bytes that `encodeSection`
makes are so. A reader that passed over the rows went by what they are said to be, so this is asked
whenever the rows of a section are read.
-}
saysItsRows : RowFacts -> List Stored -> List Row -> Bool
saysItsRows facts specs rows =
    let
        opens : Array Bool
        opens =
            List.foldl
                (\row acc ->
                    Array.push
                        (Codec.isOpenRow
                            (\i ->
                                if Array.get i acc == Just True then
                                    Just VOpen

                                else
                                    Nothing
                            )
                            row
                        )
                        acc
                )
                Array.empty
                rows

        flagHolds : Stored -> Bool
        flagHolds spec =
            case spec.body of
                Just body ->
                    body.open == List.any (\i -> Array.get i opens == Just True) body.rows

                Nothing ->
                    True
    in
    rowFacts rows == facts && List.all flagHolds specs


{-| Does what `fileSection` does, given the rows of the section.
-}
fileRead : Dict String Int -> FileSection -> SectionIndex -> List Row -> StoredNames.Names -> Filing -> Maybe Filing
fileRead rawOf stored index rowList names acc =
    let
        section : Section
        section =
            { strings = index.strings, rows = rowList, outside = index.outside, specs = index.specs }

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
                && (List.length names.members == index.facts.members)

        ( warm, filing ) =
            List.foldl (fileSpec rawOf)
                ( { home = stored.home
                  , bytes = stored.records
                  , names = stored.names
                  , said = stored.said
                  , recordsHash = stored.recordsHash
                  , namesHash = stored.namesHash
                  , specNames = Array.fromList names.specs
                  , tokens = names.members
                  , customs = customs
                  , nameStrings = nameStrings
                  , stale = Dict.empty
                  , strings = strings
                  , facts = index.facts
                  , rows = rows
                  , vals = All vals
                  , nameRows = names.rows
                  , customRows = names.customs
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


{-| Does for a section what `fileSection` does, leaving unfiled the specs that `load` may leave so, and
the rows as bytes until one of the specs is filed. The specs get the `SpecId`s that `fileSection` would
give them. It returns `Nothing` when the section is not as it says, and when a spec that is filed here
has a type without meaning, which no section has whose source lambdas the program all has.
-}
fileIndexed : Lazy -> FileSection -> SectionIndex -> StoredNames.Names -> Filing -> Maybe Filing
fileIndexed lazy stored index names acc =
    let
        strings : Array String
        strings =
            Array.fromList index.strings

        holderKnown : Named -> Bool
        holderKnown named =
            not named.holder
                || (case named.names of
                        [ i ] ->
                            Maybe.withDefault False (Maybe.map (\holder -> Dict.member holder lazy.rawOf) (Array.get i strings))

                        _ ->
                            False
                   )

        fits : Bool
        fits =
            (List.length names.specs == List.length index.specs)
                && (List.length names.members == index.facts.members)

        start : WarmSection
        start =
            { home = stored.home
            , bytes = stored.records
            , names = stored.names
            , said = stored.said
            , recordsHash = stored.recordsHash
            , namesHash = stored.namesHash
            , specNames = Array.fromList names.specs
            , tokens = names.members
            , customs = []
            , nameStrings = List.foldl Array.push strings names.strings
            , stale = Dict.empty
            , strings = strings
            , facts = index.facts
            , rows = Array.empty
            , vals = Unread index.rowsAt index.rowsWidth
            , nameRows = names.rows
            , customRows = names.customs
            , outside = index.outside
            , specs = Array.fromList index.specs
            , specOf = Array.empty
            , bodies = 0
            }
    in
    if not (List.all holderKnown index.facts.named) then
        fileSection lazy.rawOf stored index names { acc | place = acc.place + List.length index.specs }
            |> Maybe.map
                (\filing ->
                    case filing.sections of
                        section :: _ ->
                            { filing
                                | atLoad =
                                    filing.atLoad
                                        + Array.foldl
                                            (\specId n ->
                                                if specId >= 0 then
                                                    n + 1

                                                else
                                                    n
                                            )
                                            0
                                            section.specOf
                            }

                        [] ->
                            filing
                )

    else if not fits then
        Nothing

    else
        List.foldl (\spec -> Maybe.andThen (fileOrReserve lazy spec)) (Just ( start, acc )) index.specs
            |> Maybe.map (\( section, filing ) -> { filing | sections = section :: filing.sections })


{-| Gives the next spec of a section its `SpecId`: files it if `load` must (`mustFile`), with the rows
of its record read into the run, and only reserves the number otherwise (`Engine.reserveSpec`).
-}
fileOrReserve : Lazy -> Stored -> ( WarmSection, Filing ) -> Maybe ( WarmSection, Filing )
fileOrReserve lazy spec ( section, acc ) =
    let
        noted : WarmSection -> Mono.SpecId -> Int -> S -> ( WarmSection, Filing )
        noted section1 specId filed s =
            let
                mk : Engine.MonoKeys
                mk =
                    s.monoKeys
            in
            ( { section1
                | specOf = Array.push specId section1.specOf
                , bodies =
                    if spec.body /= Nothing then
                        section1.bodies + 1

                    else
                        section1.bodies
              }
            , { acc
                | idOf = Dict.insert spec.key specId acc.idOf
                , duplicates =
                    if Dict.member spec.key acc.idOf then
                        acc.duplicates + 1

                    else
                        acc.duplicates
                , twice = acc.twice + filedBefore specId spec.key s
                , place = acc.place + 1
                , atLoad = acc.atLoad + filed
                , s =
                    if specId >= 0 then
                        { s | monoKeys = { mk | specKeys = Dict.insert specId spec.key mk.specKeys } }

                    else
                        s
              }
            )
    in
    case globalOf section.strings spec.names of
        Nothing ->
            Just (noted section -1 0 acc.s)

        Just global ->
            if mustFile lazy global acc.place spec then
                opened section
                    |> Maybe.andThen
                        (\section1 ->
                            case importFor lazy.rawOf (spec.filing :: Maybe.withDefault [] (Maybe.map (\body -> body.completed :: body.rows) spec.body)) section1 acc.s of
                                ( section2, s1 ) ->
                                    case valAt section2 spec.filing of
                                        Just (VType t) ->
                                            case Engine.enqueueSpec Engine.noneReserved global t s1 of
                                                ( specId, s2 ) ->
                                                    Just (noted section2 specId 1 s2)

                                        _ ->
                                            Nothing
                        )

            else
                case Engine.reserveSpec global acc.s of
                    ( specId, s1 ) ->
                        Just (noted section specId 0 s1)


{-| Tells whether `load` files a spec at once though it may leave specs unfiled: a spec of a root's
global, one whose record must be read when it is taken, and one that is filed by force (`forcedOf`).
`place` is the place of the spec in the file. A spec without a record that holds is filed once the
records are checked (`fileUnusable`).
-}
mustFile : Lazy -> Mono.Global -> Int -> Stored -> Bool
mustFile lazy global place spec =
    List.member global lazy.roots
        || (lazy.forced > 0 && modBy 3 place == lazy.forced - 1)
        || (case spec.body of
                Just body ->
                    body.writes || body.concern || body.open

                Nothing ->
                    False
           )


{-| Returns a section with its rows decoded, as far as they were bytes still. It returns `Nothing` when
they cannot be decoded or are not what the section and its records say of them (`saysItsRows`).
-}
opened : WarmSection -> Maybe WarmSection
opened section =
    case section.vals of
        Unread at width ->
            rowsOf section.bytes at width
                |> Maybe.andThen
                    (\rows ->
                        if saysItsRows section.facts (Array.toList section.specs) rows then
                            Just { section | rows = Array.fromList rows, vals = Some Dict.empty }

                        else
                            Nothing
                    )

        _ ->
            Just section


{-| Reads into the run the rows `wanted` of a section whose rows are decoded, with the rows that they
are made of, as far as they are not read yet. A row comes after those it is made of, so they are read
in the order of the section.
-}
importFor : Dict String Int -> List Int -> WarmSection -> S -> ( WarmSection, S )
importFor rawOf wanted section s0 =
    case section.vals of
        Some known ->
            let
                needed : List Int -> Dict Int () -> Dict Int ()
                needed pending acc =
                    case pending of
                        [] ->
                            acc

                        i :: rest ->
                            if Dict.member i known || Dict.member i acc then
                                needed rest acc

                            else
                                case Array.get i section.rows of
                                    Just (Row _ _ _ kids) ->
                                        needed (kids ++ rest) (Dict.insert i () acc)

                                    Nothing ->
                                        needed rest acc

                ( vals, s1 ) =
                    Dict.foldl
                        (\i _ ( acc, s ) ->
                            case Array.get i section.rows of
                                Just row ->
                                    case Codec.importRowWith rawOf section.strings (\kid -> Dict.get kid acc) row s of
                                        ( val, s2 ) ->
                                            ( Dict.insert i val acc, s2 )

                                Nothing ->
                                    ( acc, s )
                        )
                        ( known, s0 )
                        (needed wanted Dict.empty)
            in
            ( { section | vals = Some vals }, s1 )

        _ ->
            ( section, s0 )


{-| Finishes a `load` that left specs unfiled, once the records are checked: files every spec without a
record that holds, tells the run the keys of the file's specs (`Engine.indexAll`), and counts
(`Demand`). `idOf` has those keys and `atLoad` the number of specs filed before. It returns `Nothing`
when a section or the type of a spec cannot be read.
-}
fileUnusable : Dict ( Int, Int ) Int -> Int -> Warm -> S -> Maybe ( Warm, S )
fileUnusable idOf atLoad warm s0 =
    let
        ofSpec : Int -> Stored -> Maybe ( WarmSection, Int, S ) -> Maybe ( WarmSection, Int, S )
        ofSpec specId spec =
            Maybe.andThen
                (\( section, filed, s ) ->
                    if specId < 0 || isTaken warm specId || Engine.notFiled specId s == Nothing then
                        Just ( section, filed, s )

                    else
                        fileOne warm.rawOf specId spec section s |> Maybe.map (\( section1, s1 ) -> ( section1, filed + 1, s1 ))
                )

        ofSection : WarmSection -> Maybe ( List WarmSection, Int, S ) -> Maybe ( List WarmSection, Int, S )
        ofSection section =
            Maybe.andThen
                (\( done, filed, s ) ->
                    List.foldl (\( specId, spec ) -> ofSpec specId spec) (Just ( section, filed, s )) (List.map2 Tuple.pair (Array.toList section.specOf) (Array.toList section.specs))
                        |> Maybe.map (\( section1, filed1, s1 ) -> ( section1 :: done, filed1, s1 ))
                )
    in
    Array.foldl ofSection (Just ( [], atLoad, s0 )) warm.sections
        |> Maybe.map
            (\( sections, filed, s ) ->
                let
                    read : List WarmSection
                    read =
                        List.reverse sections
                in
                ( { warm
                    | sections = Array.fromList (List.map (withStale warm.changed) read)
                    , demand =
                        { wholeDemand | lazy = True, whole = False, typed = False, members = False, atLoad = filed }
                  }
                , Engine.indexAll (Dict.filter (\_ specId -> specId >= 0) idOf) s
                )
            )


{-| Files a spec of a section that has its `SpecId` and no row in the registry, at the type that the file
has for it, reading the rows of that type into the run. It returns `Nothing` when the rows cannot be read,
the type is none, or the registry has the global at that type already (`Engine.fileReserved`).
-}
fileOne : Dict String Int -> Mono.SpecId -> Stored -> WarmSection -> S -> Maybe ( WarmSection, S )
fileOne rawOf specId spec section s0 =
    opened section
        |> Maybe.andThen
            (\section1 ->
                case importFor rawOf [ spec.filing ] section1 s0 of
                    ( section2, s1 ) ->
                        case valAt section2 spec.filing of
                            Just (VType t) ->
                                Result.toMaybe (Engine.fileReserved specId t s1) |> Maybe.map (Tuple.pair section2)

                            _ ->
                                Nothing
            )


{-| Tells whether the rows of a section are bytes still.
-}
isUnread : WarmSection -> Bool
isUnread section =
    case section.vals of
        Unread _ _ ->
            True

        _ ->
            False


{-| Returns how many rows of a section are read into the run.
-}
importedOf : WarmSection -> Int
importedOf section =
    case section.vals of
        Unread _ _ ->
            0

        Some vals ->
            Dict.size vals

        All vals ->
            Array.length vals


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
            Codec.importRowsWith rawOf section.strings section.rows (valAt section) [ spec.filing ] acc.s

        ( specId, s2 ) =
            case ( globalOf section.strings spec.names, filing ) of
                ( Just global, [ VType t ] ) ->
                    case Engine.enqueueSpec Engine.noneReserved global t s of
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
        , twice = acc.twice + filedBefore specId spec.key s
        , s = s2
      }
    )


{-| Returns 1 when a spec of the file that was filed with this `SpecId` has another key, and 0 otherwise.
`s` is the run before the spec is noted. Two specs of the file with two keys are then one spec of the run
(`Refusal`).
-}
filedBefore : Mono.SpecId -> ( Int, Int ) -> S -> Int
filedBefore specId key s =
    case Dict.get specId s.monoKeys.specKeys of
        Just before ->
            if specId >= 0 && before /= key then
                1

            else
                0

        Nothing ->
            0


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

        -- A section whose rows are not all read has no row without meaning (`fileIndexed`), and
        -- `complete` asks again of every record once they are.
        rowKnown : Int -> Bool
        rowKnown i =
            case valAt section i of
                Just VBad ->
                    False

                Just _ ->
                    True

                Nothing ->
                    case section.vals of
                        All _ ->
                            False

                        _ ->
                            True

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



-- ====== READING THE REST OF A FILE ======


{-| Reads a file whole, if `load` left specs of it unfiled (`Demand`): decodes the rows that are bytes
still, reads every row into the run, files every spec that is not filed under the `SpecId` it has, and
gives the registry the type of every spec that has none of its item yet. The state is then what it would be
had `load` read the file whole, up to the numbers that the run hands out as it meets things.

It also finds out what the run took on trust until now, and returns an error when one of them is not
so. The loop then runs again without the file, from the state before it was read:

  - a spec that a demand filed by its filing key has in the file the type of that demand, unless `endLoop`
    has asked that before;
  - no two specs of the file are one spec in this run (`Engine.fileReserved`);
  - every row of a record that was taken has a meaning, and its item's type is a type;
  - the names of a section fit its rows.

-}
complete : { forCheck : Bool } -> Warm -> S -> Result String ( Warm, S )
complete { forCheck } warm s0 =
    if warm.demand.whole then
        Ok ( warm, s0 )

    else
        let
            hits : Dict Int ()
            hits =
                hitsOf s0

            late : Demand -> Int -> Demand
            late demand n =
                { demand | whole = True, late = n, forCheck = forCheck, byKey = demand.byKey + Dict.size hits, opened = openedOf warm, imported = importedIn warm }
        in
        completeSections (\_ _ -> True) hits warm s0
            |> Result.map (\( whole, filed, s ) -> ( { whole | demand = late whole.demand filed }, Engine.allFiled s ))


{-| Goes on from the loop without the types that it did not need: they stay in the file. It reads into the run every member of a lambda set
that the file names, with what the member is made of, and the custom types that each section adds to the table of constructor shapes, since the
graph has all of these. A section whose rows are all read already is gone through as `complete` does it, and the specs of it are filed. Every section in
which a name rests on a definition that has changed is one of them (`readForWriting`). It is an error when one is not: its names would be taken from the file.

A row can be without meaning because the program no longer has the lambda that it names, or because the thing had no stable form when the
file was written (`SpecCodec.badRow`). All rows that name a lambda and all of the second kind are read here, and a section with
such a row is read whole too, so that `complete` can say whether a record that was taken needs it. That a row of a type is not as `SpecCodec` writes it is
found when something needs the type or the node (`fileInto`, `readLeft`), and is an error then: the file was checked against its hash, so only a
compiler that wrote it wrongly can be the cause.
The run must have ended its loop (`endLoop`), so the types that a demand filed by its key are compared.

-}
membersInto : Warm -> S -> Result String ( Warm, S )
membersInto warm s0 =
    let
        stayIn : S -> Int
        stayIn s =
            Array.foldl
                (\global n ->
                    if global == Nothing then
                        n

                    else
                        n + 1
                )
                0
                s.indexed.globals

        ofSection : WarmSection -> Result String Completing -> Result String Completing
        ofSection section0 =
            Result.andThen
                (\acc ->
                    if isWhole section0 then
                        completeSection warm Dict.empty section0 acc

                    else if restsOnAny warm.changed section0.strings section0.facts then
                        Err ("the section of " ++ showHome section0.home ++ " rests on a changed definition and is not read whole")

                    else
                        case opened section0 |> Maybe.map (membersRead warm acc.s) of
                            Just (Just ( section, s )) ->
                                Ok { acc | sections = section :: acc.sections, s = s }

                            Just Nothing ->
                                completeSection warm Dict.empty section0 acc

                            Nothing ->
                                Err unreadable
                )
    in
    Array.foldl ofSection (Ok { sections = [], late = 0, equal = 0, s = s0 }) warm.sections
        |> Result.map
            (\done ->
                let
                    demand : Demand
                    demand =
                        warm.demand
                in
                ( { warm
                    | sections = Array.fromList (List.reverse done.sections)
                    , demand = { demand | members = True, late = done.late, stay = stayIn done.s, opened = openedOf warm, imported = importedIn warm }
                  }
                , MonoKeys.drainLogs done.s
                )
            )


{-| Does for one section what `membersInto` does. Its rows are decoded and not all read. It returns `Nothing` when one of the rows read has no meaning.
-}
membersRead : Warm -> S -> WarmSection -> Maybe ( WarmSection, S )
membersRead warm s0 section =
    let
        count : Int
        count =
            Array.length section.rows

        ofSection : List Int -> List Int
        ofSection =
            List.filter (\i -> i < count)

        wanted : List Int
        wanted =
            Array.foldl
                (\(Row tag _ _ _) ( i, acc ) ->
                    ( i + 1
                    , if tag >= 20 then
                        i :: acc

                      else
                        acc
                    )
                )
                ( 0, ofSection (section.customRows ++ List.concatMap (\(Row _ _ _ kids) -> kids) section.nameRows) )
                section.rows
                |> Tuple.second

        ( section1, s1 ) =
            importFor warm.rawOf wanted section s0

        -- The rows of the names go on from those of the section. The custom types have no lambda-set members, so this interns nothing.
        ( nameVals, s2 ) =
            List.foldl
                (\row ( ( i, acc ), s ) ->
                    case Codec.importRowWith warm.rawOf section.nameStrings (\kid -> valOr section1 acc kid) row s of
                        ( val, sRow ) ->
                            ( ( i + 1, Dict.insert i val acc ), sRow )
                )
                ( ( count, Dict.empty ), s1 )
                section.nameRows
                |> Tuple.mapFirst Tuple.second

        customs : List Mono.MonoType
        customs =
            List.filterMap
                (\i ->
                    case valOr section1 nameVals i of
                        Just (VType t) ->
                            Just t

                        _ ->
                            Nothing
                )
                section.customRows

        anyBad : Bool
        anyBad =
            case section1.vals of
                Some vals ->
                    Dict.foldl (\_ val found -> found || val == VBad) False vals

                _ ->
                    False
    in
    if anyBad || List.length customs /= List.length section.customRows then
        Nothing

    else
        Just ( { section1 | customs = customs }, s2 )


{-| Returns what a row is, from `more`, which has the rows of the names, or from the section.
-}
valOr : WarmSection -> Dict Int Val -> Int -> Maybe Val
valOr section more i =
    case Dict.get i more of
        Just val ->
            Just val

        Nothing ->
            valAt section i


{-| Tells whether every row of a section is read into the run.
-}
isWhole : WarmSection -> Bool
isWhole section =
    case section.vals of
        All _ ->
            True

        _ ->
            False


{-| Returns the specs that a demand filed by their filing key and whose types are still to be compared.
-}
hitsOf : S -> Dict Int ()
hitsOf s =
    List.foldl (\specId acc -> Dict.insert specId () acc) Dict.empty s.indexed.hits


{-| Returns how many sections have their rows decoded.
-}
openedOf : Warm -> Int
openedOf warm =
    Array.foldl
        (\section n ->
            if isUnread section then
                n

            else
                n + 1
        )
        0
        warm.sections


{-| Returns how many rows are read into the run.
-}
importedIn : Warm -> Int
importedIn warm =
    Array.foldl (\section n -> n + importedOf section) 0 warm.sections


{-| Reads whole each section of a file for which `wanted` holds, given its index, as `complete` does, and returns
how many specs were filed. `hits` are those of `hitsOf`, and the number of them whose types were found equal is
added to `Demand.equal`.
-}
completeSections : (Int -> WarmSection -> Bool) -> Dict Int () -> Warm -> S -> Result String ( Warm, Int, S )
completeSections wanted hits warm s0 =
    let
        ofSection : WarmSection -> ( Int, Result String Completing ) -> ( Int, Result String Completing )
        ofSection section ( i, result ) =
            ( i + 1
            , if wanted i section then
                Result.andThen (completeSection warm hits section) result

              else
                Result.map (\at -> { at | sections = section :: at.sections }) result
            )
    in
    Array.foldl ofSection ( 0, Ok { sections = [], late = 0, equal = 0, s = s0 } ) warm.sections
        |> Tuple.second
        |> Result.map
            (\done ->
                let
                    demand : Demand
                    demand =
                        warm.demand
                in
                ( { warm | sections = Array.fromList (List.reverse done.sections), demand = { demand | equal = demand.equal + done.equal } }
                , done.late
                , MonoKeys.drainLogs done.s
                )
            )


{-| The progress of `completeSections` through the sections, of which `sections` has those done, newest first.
`late` counts the specs filed, and `equal` the specs filed by a demand whose type is that of the file.
-}
type alias Completing =
    { sections : List WarmSection
    , late : Int
    , equal : Int
    , s : S
    }


{-| Does for one section what `complete` does. `hits` has the specs that a demand filed by key.
-}
completeSection : Warm -> Dict Int () -> WarmSection -> Completing -> Result String Completing
completeSection warm hits section0 acc =
    case Maybe.andThen (allRead warm.rawOf acc.s) (opened section0) of
        Nothing ->
            Err unreadable

        Just ( section, s1 ) ->
            let
                vals : Array Val
                vals =
                    wholeVals section

                known : Int -> Bool
                known row =
                    case Array.get row vals of
                        Just VBad ->
                            False

                        Just _ ->
                            True

                        Nothing ->
                            False

                -- A record that was taken: its rows have a meaning, and the registry gets the type of its item if its node was left and
                -- the registry does not have that type yet. A type that a step after the loop has changed stays as it is.
                taken : Bool -> Mono.SpecId -> Body -> S -> Result String S
                taken untyped specId body s =
                    if not (List.all known body.rows) then
                        Err unreadable

                    else if untyped && Engine.isInFile specId s then
                        typeFromFile warm specId (Array.get body.completed vals) s

                    else
                        Ok s

                ofSpec : ( Mono.SpecId, Stored ) -> Result String Completing -> Result String Completing
                ofSpec ( specId, spec ) =
                    Result.andThen
                        (\at ->
                            if specId < 0 then
                                Ok at

                            else
                                let
                                    unfiled : Bool
                                    unfiled =
                                        Engine.notFiled specId at.s /= Nothing
                                in
                                (case ( Array.get spec.filing vals, unfiled ) of
                                    ( Just (VType t), True ) ->
                                        Engine.fileReserved specId t at.s |> Result.map (\s -> { at | late = at.late + 1, s = s })

                                    ( _, True ) ->
                                        Err unreadable

                                    ( filing, False ) ->
                                        if Dict.member specId hits then
                                            sameAsDemanded specId filing at.s |> Result.map (\() -> { at | equal = at.equal + 1 })

                                        else
                                            Ok at
                                )
                                    |> Result.andThen
                                        (\at1 ->
                                            case ( spec.body, isTaken warm specId ) of
                                                ( Just body, True ) ->
                                                    taken (unfiled || not warm.demand.typed) specId body at1.s |> Result.map (\s -> { at1 | s = s })

                                                _ ->
                                                    Ok at1
                                        )
                        )
            in
            List.foldl ofSpec (Ok { acc | s = s1 }) (List.map2 Tuple.pair (Array.toList section.specOf) (Array.toList section.specs))
                |> Result.map (\done -> { done | sections = withStale warm.changed section :: done.sections })


{-| Compares the type that the file has for a spec with the type of the demand that filed the spec by its filing
key (`Engine.Indexed.hits`). The key is a hash, so two types with one key would be two specs taken for one.
-}
sameAsDemanded : Mono.SpecId -> Maybe Val -> S -> Result String ()
sameAsDemanded specId filing s =
    case filing of
        Just (VType t) ->
            if (Array.get specId s.monoKeys.filing |> Maybe.andThen identity) == Just (Mono.specKeyType (Mono.resolveNumberType (\_ -> False) t)) then
                Ok ()

            else
                Err "a demand has the filing key of a spec of the state file and another type"

        _ ->
            Err unreadable


{-| Gives the registry the type of a record's item, given what its row is, for a spec that has a row in the registry.
Once the loop has ended the row of a constructor gets its type without lambda sets, as the first settle pass
gives it to all others.
-}
typeFromFile : Warm -> Mono.SpecId -> Maybe Val -> S -> Result String S
typeFromFile warm specId completed s =
    case ( completed, Registry.lookupSpecKey specId s.registry ) of
        ( Just (VType t), Just ( global, _ ) ) ->
            Ok
                { s
                    | registry =
                        Registry.updateRegistryType specId
                            (if warm.demand.typed && SettleInputs.isCtorRow s global then
                                Mono.widenSets t

                             else
                                t
                            )
                            s.registry
                }

        ( Just (VType _), Nothing ) ->
            -- A spec that the roots do not reach.
            Ok s

        _ ->
            Err unreadable


{-| Files these specs of a file, with their types, as far as they are not filed. Each must have a record that
holds, as every spec has that is not filed (`fileUnusable`). Only the rows of these types are read. It also
returns how many specs were filed.
-}
fileSome : List Mono.SpecId -> Warm -> S -> Result String ( Warm, Int, S )
fileSome wanted warm s0 =
    let
        step : Mono.SpecId -> Result String ( Warm, Int, S ) -> Result String ( Warm, Int, S )
        step specId =
            Result.andThen
                (\( at, n, s ) ->
                    if Engine.notFiled specId s == Nothing then
                        Ok ( at, n, s )

                    else
                        case Dict.get specId at.usable |> Maybe.andThen (\( i, j ) -> Maybe.andThen (fileAt at specId i j s) (Array.get i at.sections)) of
                            Just ( at1, s1 ) ->
                                Ok ( at1, n + 1, s1 )

                            Nothing ->
                                Err unreadable
                )

        fileAt : Warm -> Mono.SpecId -> Int -> Int -> S -> WarmSection -> Maybe ( Warm, S )
        fileAt at specId i j s section =
            case Array.get j section.specs |> Maybe.andThen (\spec -> Maybe.map (Tuple.pair spec) spec.body) of
                Just ( spec, body ) ->
                    fileOne at.rawOf specId spec section s
                        |> Maybe.andThen
                            (\( section1, s1 ) ->
                                case importFor at.rawOf [ body.completed ] section1 s1 of
                                    ( section2, s2 ) ->
                                        Result.toMaybe (typeFromFile at specId (valAt section2 body.completed) s2)
                                            |> Maybe.map (Tuple.pair { at | sections = Array.set i section2 at.sections })
                            )

                Nothing ->
                    Nothing
    in
    List.foldl step (Ok ( warm, 0, s0 )) wanted
        |> Result.map (\( at, n, s ) -> ( at, n, MonoKeys.drainLogs s ))


{-| Finishes the loop of a run that did not read its file whole. `live` tells which specs the roots reach. The others
are not in the program, and from here on a spec that is not filed and not live counts as no spec.

It compares the type that each spec which a demand filed by its filing key has in the file with the type of the
demand (`sameAsDemanded`), and gives the registry the type of its item for every spec that was taken without it
(`LeftUntyped`) and is filed. It returns an error where a type is not so or cannot be read.

-}
endLoop : BitSet -> Warm -> S -> Result String ( Warm, S )
endLoop live warm s0 =
    if warm.demand.whole then
        Ok ( warm, s0 )

    else
        let
            hits : List Mono.SpecId
            hits =
                s0.indexed.hits

            demand : Demand
            demand =
                warm.demand

            unreached : Int
            unreached =
                Array.foldl
                    (\global ( specId, n ) ->
                        ( specId + 1
                        , if global == Nothing || BitSet.member specId live then
                            n

                          else
                            n + 1
                        )
                    )
                    ( 0, 0 )
                    s0.indexed.globals
                    |> Tuple.second

            -- The specs that are filed and have no type of their item yet.
            untyped : List Mono.SpecId
            untyped =
                Array.foldr
                    (\base ( specId, acc ) ->
                        ( specId - 1
                        , if base >= 0 && BitSet.member specId live && Registry.lookupSpecKey specId s0.registry /= Nothing then
                            specId :: acc

                          else
                            acc
                        )
                    )
                    ( Array.length s0.inFile - 1, [] )
                    s0.inFile
                    |> Tuple.second

            compare_ : Mono.SpecId -> Result String ( Warm, S ) -> Result String ( Warm, S )
            compare_ specId =
                Result.andThen (withRow .filing (\filing s -> Result.map (\() -> s) (sameAsDemanded specId filing s)) specId)

            type_ : Mono.SpecId -> Result String ( Warm, S ) -> Result String ( Warm, S )
            type_ specId =
                Result.andThen (withRow (\spec -> Maybe.withDefault -1 (Maybe.map .completed spec.body)) (typeFromFile warm specId) specId)
        in
        List.foldl compare_ (Ok ( warm, s0 )) hits
            |> (\compared -> List.foldl type_ compared untyped)
            |> Result.map
                (\( at, s ) ->
                    ( { at | demand = { demand | typed = True, byKey = List.length hits, equal = List.length hits, unreached = unreached } }
                    , Engine.loopEnded live (MonoKeys.drainLogs s)
                    )
                )


{-| Reads one row of a spec's section into the run, the one that `rowOf` gives for the spec, and goes on with what
it is. The spec has a record that holds.
-}
withRow : (Stored -> Int) -> (Maybe Val -> S -> Result String S) -> Mono.SpecId -> ( Warm, S ) -> Result String ( Warm, S )
withRow rowOf next specId ( warm, s0 ) =
    let
        found : Maybe ( Int, Stored, WarmSection )
        found =
            Dict.get specId warm.usable
                |> Maybe.andThen
                    (\( i, j ) ->
                        Array.get i warm.sections
                            |> Maybe.andThen opened
                            |> Maybe.andThen (\section -> Maybe.map (\spec -> ( i, spec, section )) (Array.get j section.specs))
                    )
    in
    case found of
        Just ( i, spec, section ) ->
            case importFor warm.rawOf [ rowOf spec ] section s0 of
                ( section1, s1 ) ->
                    next (valAt section1 (rowOf spec)) s1
                        |> Result.map (Tuple.pair { warm | sections = Array.set i section1 warm.sections })

        Nothing ->
            Err unreadable


{-| Reads whole the sections of the file that the records and the names of the new file are not copied from, before
`write`: those that `plans` makes again, whose specs and rows are written anew, and those with a stale row, whose
names are made again. A section with a stale row is one whose names rest on a definition that has changed.
-}
readForWriting : Plans -> Warm -> S -> Result String ( Warm, S )
readForWriting plans warm s0 =
    if warm.demand.whole then
        Ok ( warm, s0 )

    else
        let
            demand : Demand
            demand =
                warm.demand

            isMade : WarmSection -> Bool
            isMade section =
                case Dict.get section.home plans of
                    Just (Copy _) ->
                        False

                    Just (Make _) ->
                        True

                    Nothing ->
                        False
        in
        completeSections (\_ section -> isMade section || restsOnAny warm.changed section.strings section.facts) Dict.empty warm s0
            |> Result.map (\( at, n, s ) -> ( { at | demand = { demand | forWriting = n } }, s ))


{-| Files the live specs that the file has no hash of a name for. Such a spec was merged into another in the build
that made the file, or its type has a set variable, which the settle passes fill in: each of these steps
decides anew, and goes by the registry.
-}
fileUnnamed : Warm -> S -> Result String ( Warm, S )
fileUnnamed warm s0 =
    if warm.demand.whole then
        Ok ( warm, s0 )

    else
        let
            demand : Demand
            demand =
                warm.demand

            unnamed : WarmSection -> List Mono.SpecId -> List Mono.SpecId
            unnamed section acc =
                List.foldl
                    (\( specId, name ) found ->
                        if name.hash == Nothing && Engine.notFiled specId s0 /= Nothing then
                            specId :: found

                        else
                            found
                    )
                    acc
                    (List.map2 Tuple.pair (Array.toList section.specOf) (Array.toList section.specNames))
        in
        fileSome (List.sort (Array.foldl unnamed [] warm.sections)) warm s0
            |> Result.map (\( at, n, s ) -> ( { at | demand = { demand | unnamed = n } }, s ))


{-| Files these specs, which a merge has to compare.
-}
fileThese : List Mono.SpecId -> Warm -> S -> Result String ( Warm, S )
fileThese wanted warm s0 =
    let
        demand : Demand
        demand =
            warm.demand
    in
    fileSome wanted warm s0
        |> Result.map (\( at, n, s ) -> ( { at | demand = { demand | forMerge = demand.forMerge + n } }, s ))


{-| Reads into the run the rows of the records of these specs, as far as their nodes are in the file, so that the
nodes can be read (`nodeOf`, `readNode`). It files none of them.
-}
readRowsOf : List Mono.SpecId -> Warm -> S -> Result String ( Warm, S )
readRowsOf wanted warm s0 =
    let
        step : Mono.SpecId -> Result String ( Warm, S ) -> Result String ( Warm, S )
        step specId =
            Result.andThen
                (\( at, s ) ->
                    if not (Engine.isInFile specId s) then
                        Ok ( at, s )

                    else
                        case Dict.get specId at.usable |> Maybe.andThen (\( i, j ) -> Maybe.andThen (rowsRead at i j s) (Array.get i at.sections)) of
                            Just done ->
                                Ok done

                            Nothing ->
                                Err unreadable
                )

        rowsRead : Warm -> Int -> Int -> S -> WarmSection -> Maybe ( Warm, S )
        rowsRead at i j s section0 =
            Maybe.map2
                (\section body ->
                    case importFor at.rawOf body.rows section s of
                        ( section1, s1 ) ->
                            ( { at | sections = Array.set i section1 at.sections }, s1 )
                )
                (opened section0)
                (Array.get j section0.specs |> Maybe.andThen .body)
    in
    if warm.demand.whole then
        Ok ( warm, s0 )

    else
        List.foldl step (Ok ( warm, s0 )) wanted
            |> Result.map (Tuple.mapSecond MonoKeys.drainLogs)


{-| Returns how many rows a section has.
-}
rowCount : WarmSection -> Int
rowCount section =
    case section.vals of
        Unread at _ ->
            -- The rows start with their number. It is there: the section was cut out by its width (`parseIndex`), and `load` read what follows.
            Tuple.second (Decode.tok section.bytes at)

        _ ->
            Array.length section.rows


{-| Reads every row of a section whose rows are decoded into the run, those of its names too, and makes
its custom types. A section that was read so is returned as it is. It returns `Nothing` when the names do
not fit the rows.
-}
allRead : Dict String Int -> S -> WarmSection -> Maybe ( WarmSection, S )
allRead rawOf s0 section =
    case section.vals of
        All _ ->
            Just ( section, s0 )

        Unread _ _ ->
            Nothing

        Some known ->
            let
                ( vals, s1 ) =
                    Array.foldl
                        (\row ( done, s ) ->
                            case Dict.get (Array.length done) known of
                                Just val ->
                                    ( Array.push val done, s )

                                Nothing ->
                                    case Codec.importRowWith rawOf section.strings (\kid -> Array.get kid done) row s of
                                        ( val, sRow ) ->
                                            ( Array.push val done, sRow )
                        )
                        ( Array.empty, s0 )
                        section.rows

                -- The custom types have no lambda-set members, so this interns nothing.
                ( nameVals, s2 ) =
                    importRows rawOf section.nameStrings vals section.nameRows s1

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
                        section.customRows
            in
            if List.length customs == List.length section.customRows then
                Just ( { section | vals = All vals, customs = customs }, s2 )

            else
                Nothing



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
    case valAt section row of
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

With `warm.leave` the node of a record stays in the file where it can (`typeIfLeft`): the spec is scheduled, counted
and typed as any other, its closures get their numbers, and `S.inFile` has the first of them, so that the node
read later (`nodeOf`) is the node that would have been read here.

A spec that is not filed, or whose rows are not read, is taken in the same way without its type (`LeftUntyped`):
it is counted by its global, and the registry gets its type when the spec is filed and the file is read whole
(`complete`).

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
                            , registry = { registry | reverseMapping = overlay items typed registry.reverseMapping }
                            , nodes = overlay items (\_ item -> item.node) (Array.initialize count (\sid -> Maybe.andThen identity (Array.get sid s1.nodes)))
                            , inFile = overlay items (\_ item -> item.base) (Array.repeat count -1)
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


{-| Returns the row of the registry for a spec that `installReached` installs: the row that was there with
the type of the item, if the item has its type.
-}
typed : Maybe ( Mono.Global, Mono.MonoType ) -> Installed -> Maybe ( Mono.Global, Mono.MonoType )
typed old item =
    case item.completed of
        Just completed ->
            Maybe.map (\( global, _ ) -> ( global, completed )) old

        Nothing ->
            old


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


{-| A spec that `installReached` installs: its node and its type in the registry. A spec whose node stays in
the file has no node here, and `base` is the number of its first closure. `base` is -1 for every other.
`completed` is `Nothing` for a spec that is taken without its type (`LeftUntyped`).
-}
type alias Installed =
    { specId : Mono.SpecId
    , node : Maybe Mono.MonoNode
    , base : Int
    , completed : Maybe Mono.MonoType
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
(`Engine.withinSpecLimits`). A spec that is not filed has no type here, and is checked against the limit on
the number of a global's specs alone (`Engine.withinBreadth`): the file says that its type is within the
other limit (`onDemand`).
-}
countSpec : Mono.Global -> Maybe Mono.MonoType -> Counting -> Result String Counting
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
    if Maybe.withDefault (Engine.withinBreadth here.ofGlobal acc.s) (Maybe.map (\t -> Engine.withinSpecLimits global t here.ofGlobal acc.s) filing) then
        Ok here

    else
        Err "a spec is over a limit of monomorphization"


{-| Reads the record of the next spec that has one, if the spec is among `installed`. A
spec in `before` was scheduled as a root, and roots are not counted. With `warm.leave` the node stays in the
file where it can.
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
                let
                    entry : Maybe ( Mono.Global, Maybe Mono.MonoType )
                    entry =
                        case Engine.entryOf specId acc.s of
                            Engine.Filed global filing ->
                                Just ( global, Just filing )

                            Engine.NotFiled global ->
                                Just ( global, Nothing )

                            Engine.NoSpec ->
                                Nothing
                in
                case ( recordAt warm place, entry ) of
                    ( Just ( section, body ), Just ( global, filing ) ) ->
                        (if BitSet.member specId before then
                            Ok acc

                         else
                            countSpec global filing acc
                        )
                            |> Result.andThen
                                (\acc1 ->
                                    let
                                        left : Maybe Mono.MonoType -> Result String Counting
                                        left completed =
                                            Ok
                                                { acc1
                                                    | items = { specId = specId, node = Nothing, base = acc1.lambdas, completed = completed } :: acc1.items
                                                    , lambdas = acc1.lambdas + body.lambdas
                                                }
                                    in
                                    case takeOf warm section body of
                                        LeftTyped completed ->
                                            left (Just completed)

                                        LeftUntyped ->
                                            left Nothing

                                        ReadAtOnce ->
                                            case readItem warm section body acc1.lambdas acc1.s of
                                                ( Just item, s1 ) ->
                                                    Ok
                                                        { acc1
                                                            | items = { specId = specId, node = Just item.node, base = -1, completed = Just item.completed } :: acc1.items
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
overlay : List Installed -> (a -> Installed -> a) -> Array a -> Array a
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


{-| Returns the type that the registry gets for the spec of a record whose node can stay in the file, and
`Nothing` for a record that must be read at once: the build did not say that nodes may stay (`Warm.leave`); its
item has writes, which are made when it is installed; a check of every build concerns its node; or one of its
rows is open, so that the item gets type variables of its own, which are numbered as the items are installed,
and its node is one that the steps after the loop close.

A record is also read at once when one of its rows or of the specs that it names has no meaning in this run.
Reading it fails then, and a build that finds that out at once has done little that it must do again
(`installReached`). One that finds it out later (`readLeft`) starts again too, with more lost.

The type is the row `completed`. The blob names the same row for it (`SpecCodec.encodeItem`).

-}
typeIfLeft : Warm -> WarmSection -> Body -> Maybe Mono.MonoType
typeIfLeft warm section body =
    let
        closed : Int -> Bool
        closed row =
            case valAt section row of
                Just (VType _) ->
                    True

                Just (VMember _) ->
                    True

                Just (VFamily _) ->
                    True

                Just VOpen ->
                    False

                Just VBad ->
                    False

                Nothing ->
                    False

        known : Int -> Bool
        known spec =
            case Array.get spec section.specOf of
                Just specId ->
                    specId >= 0

                Nothing ->
                    False
    in
    if not warm.leave || body.writes || body.concern || not (List.all closed body.rows) || not (List.all known body.specs) then
        Nothing

    else
        case valAt section body.completed of
            Just (VType completed) ->
                Just completed

            _ ->
                Nothing


{-| What is done with a record that the loop takes.

`LeftTyped` leaves its node in the file and gives the registry the type of the item (`typeIfLeft`).

`LeftUntyped` leaves the node too, and leaves the registry as it is, in a run that has not read the file whole
(`Demand.whole`): the spec may not be filed, and the rows of the record may not be read. `complete` gives the
registry the type, and finds out then whether the record could be left at all.

`ReadAtOnce` reads the item into the run.

-}
type Take
    = LeftTyped Mono.MonoType
    | LeftUntyped
    | ReadAtOnce


{-| Decides what is done with a record that the loop takes.

A record that must be read when it is taken says so by its flags, and `load` has filed the spec and read the
rows of every such record (`mustFile`). So a record of a file that is not read whole is read at once exactly
when `typeIfLeft` would have it so with every row read: when it has a flag. Any other is left without its type,
also when its spec is filed and its rows are read, so that there is one way and not two.

-}
takeOf : Warm -> WarmSection -> Body -> Take
takeOf warm section body =
    if warm.demand.whole then
        case typeIfLeft warm section body of
            Just completed ->
                LeftTyped completed

            Nothing ->
                ReadAtOnce

    else if body.writes || body.concern || body.open then
        ReadAtOnce

    else
        LeftUntyped


{-| Reads the item of a record into the run. `base` is the number of its first closure.
Gives `Nothing` when it cannot be decoded, or names a row, a string or a spec that is not there.
-}
readItem : Warm -> WarmSection -> Body -> Int -> S -> ( Maybe Codec.Decoded, S )
readItem warm section body base s0 =
    let
        ( vals, s1 ) =
            if List.any (isOpen section) body.rows then
                Codec.importRowsWith warm.rawOf section.strings section.rows (valAt section) body.rows s0

            else
                ( Maybe.withDefault [] (rowsAt section body.rows), s0 )
    in
    ( if List.length vals == List.length body.rows then
        Maybe.map2
            (\strings specs -> { vals = Array.fromList vals, strings = Array.fromList strings, specs = Array.fromList specs, uidOf = \k -> base + k, rawOf = warm.rawOf })
            (allOf (\i -> Array.get i section.strings) body.strings)
            (allOf (\i -> Array.get i section.specOf) body.specs)
            |> Maybe.andThen (\tables -> Decode.decodeItem tables body.blob)

      else
        Nothing
    , s1
    )


{-| Finishes the work item of a spec from its record instead of translating it.
It sets the spec's node and the type the registry has for it, makes the writes
of the item, and schedules the specs its node references
(`Engine.scheduleReferenced`).

It returns `Nothing` when the spec has no record that holds, and an error when
the record cannot be decoded.

With `warm.leave` the node stays in the file where it can (`takeOf`), as in `installReached`.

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

                -- What the item leaves in the run, given the state once its rows are read. It has no node when the node stays in the file.
                put : S -> Maybe Mono.MonoType -> Maybe Mono.MonoNode -> List Engine.LoopWrite -> S
                put sV completed node writes =
                    let
                        s1 : S
                        s1 =
                            Engine.resetItem sV

                        aux : Engine.ItemAux
                        aux =
                            s1.itemAux

                        -- The array has a place for each spec that is taken, with a node or without: the steps after the loop go by its length.
                        nodes : Array (Maybe Mono.MonoNode)
                        nodes =
                            Engine.arraySetGrowing specId node s1.nodes

                        inFile : Array Int
                        inFile =
                            if node /= Nothing then
                                s1.inFile

                            else if specId < Array.length s1.inFile then
                                Array.set specId base s1.inFile

                            else
                                Array.push base (Array.append s1.inFile (Array.repeat (specId - Array.length s1.inFile) -1))

                        s2 : S
                        s2 =
                            List.foldl applyWrite
                                { s1
                                    | itemAux = { aux | currentSpecId = Just specId }
                                    , lambdaCounter = base + body.lambdas
                                    , registry = Maybe.withDefault s1.registry (Maybe.map (\t -> Registry.updateRegistryType specId t s1.registry) completed)
                                    , nodes = nodes
                                    , inFile = inFile
                                }
                                writes

                        s3 : S
                        s3 =
                            Engine.scheduleReferenced specs s2

                        aux3 : Engine.ItemAux
                        aux3 =
                            s3.itemAux
                    in
                    { s3 | itemAux = { aux3 | currentSpecId = Nothing } }
            in
            case takeOf warm section body of
                LeftTyped completed ->
                    Just (Ok (put s0 (Just completed) Nothing []))

                LeftUntyped ->
                    Just (Ok (put s0 Nothing Nothing []))

                ReadAtOnce ->
                    case readItem warm section body base s0 of
                        ( Nothing, _ ) ->
                            Just (Err unreadable)

                        ( Just item, sV ) ->
                            Just (Ok (put sV (Just item.completed) (Just item.node) item.writes))


{-| Returns what these rows of a section are in the run, or `Nothing` when one of them is not read (`readRowsOf`): a
node decoded without it would be another node.
-}
rowsAt : WarmSection -> List Int -> Maybe (List Val)
rowsAt section =
    allOf (valAt section)


{-| Returns what `at` gives for each item, or `Nothing` when it gives nothing for one of them.
-}
allOf : (a -> Maybe b) -> List a -> Maybe (List b)
allOf at items =
    List.foldl (\item found -> Maybe.andThen (\acc -> Maybe.map (\b -> b :: acc) (at item)) found) (Just []) items
        |> Maybe.map List.reverse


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



-- ====== NODES THAT STAY IN THE FILE ======


{-| Reads the node of a record whose node stayed in the file (`typeIfLeft`), given the number of its first
closure. No row of such a record is open, so the same node comes out each time.

The rows of the record must be in the run (`readRowsOf`), or every member of the file (`Demand.members`): a row that is read here is not
kept, and that does no harm when it can add nothing to the run.

It is an error when the record names a row, a string or a spec that is not there, or when the blob cannot be decoded. The
file was checked against its hash before it was read, so only a compiler that wrote it wrongly can be the cause. The run
has gone on from what the record says by then, so the caller has to start again without the file.

-}
readLeft : Warm -> S -> Mono.SpecId -> Int -> Result String Mono.MonoNode
readLeft warm s specId base =
    case Dict.get specId warm.usable |> Maybe.andThen (recordAt warm) of
        Just ( section, body ) ->
            case
                Maybe.map3
                    (\vals strings specs ->
                        { vals = Array.fromList vals
                        , strings = Array.fromList strings
                        , specs = Array.fromList specs
                        , uidOf = \k -> base + k
                        , rawOf = warm.rawOf
                        }
                    )
                    (rowsAt
                        (if warm.demand.members then
                            Tuple.first (importFor warm.rawOf body.rows section s)

                         else
                            section
                        )
                        body.rows
                    )
                    (allOf (\i -> Array.get i section.strings) body.strings)
                    (allOf (\i -> Array.get i section.specOf) body.specs)
                    |> Maybe.andThen (\tables -> Decode.decodeItem tables body.blob)
            of
                Just item ->
                    Ok item.node

                Nothing ->
                    Err ("state file: the record of spec " ++ String.fromInt specId ++ " (" ++ showHome section.home ++ ") was left in the file and cannot be read")

        Nothing ->
            Err ("state file: spec " ++ String.fromInt specId ++ " was left in the file and has no record there")


{-| Returns the node of a spec: the one that the run has, or the one that stayed in the file, read.
`Nothing` means that the spec has no node. It is an error when the node cannot be read (`readLeft`).
-}
nodeOf : Warm -> S -> Mono.SpecId -> Result String (Maybe Mono.MonoNode)
nodeOf warm s specId =
    case Array.get specId s.nodes of
        Just (Just node) ->
            Ok (Just node)

        _ ->
            case Array.get specId s.inFile of
                Just base ->
                    if base >= 0 then
                        Result.map Just (readLeft warm s specId base)

                    else
                        Ok Nothing

                Nothing ->
                    Ok Nothing


{-| Reads the node of a spec into the run, if it stayed in the file. A step that changes a node does this
first. It is an error when the node cannot be read (`readLeft`).
-}
readNode : Warm -> Mono.SpecId -> S -> Result String S
readNode warm specId s =
    case Array.get specId s.inFile of
        Just base ->
            if base >= 0 then
                Result.map
                    (\node ->
                        { s
                            | nodes = Engine.arraySetGrowing specId (Just node) s.nodes
                            , inFile = Array.set specId -1 s.inFile
                        }
                    )
                    (readLeft warm s specId base)

            else
                Ok s

        Nothing ->
            Ok s


{-| Returns the specs that the node of a spec refers to, in the order in which it does, when the node stayed
in the file. They are those of its record.
-}
refsInFile : Warm -> S -> Mono.SpecId -> Maybe (List Mono.SpecId)
refsInFile warm s specId =
    if Engine.isInFile specId s then
        Dict.get specId warm.usable
            |> Maybe.andThen (recordAt warm)
            |> Maybe.map (\( section, body ) -> refsOfBody section body)

    else
        Nothing


{-| The nodes that a run of the monomorphizer left in the state file, for the steps after it. The graph
that comes with it has every other node, and says which (`Compiler.IR.Mono.Loaded.nodesOnly`).

The types of these specs may be left as well (`Mono.SpecializationRegistry.unfiled`). `s` is the state of the run at its end, and rows are read into it. `expected`
has the types that were filed and taken out again to test this (`leaveTypes`): what is read must be the same.
-}
type Left
    = NoneLeft
    | LeftIn Warm (Array Int) { s : S, expected : Dict Int Mono.MonoType }


{-| Nothing was left: the graph has every node.
-}
noneLeft : Left
noneLeft =
    NoneLeft


{-| Returns what the run left in the file, with the graph that says so. `graph` is the final graph of the
run `s`, in which a spec that the steps after the loop dropped or merged has no entry in the registry. Such a
spec is not left. When nothing is left the graph is returned as it is.

It is an error when a node that is left refers to a spec that the graph no longer has. The step that merges specs
reads every node that it has to change, so this cannot be, and a node that still names such a spec would be
wrong code without a word. It is an error too when the type of a spec is left whose node is not.

-}
leftBy : Maybe Warm -> S -> Mono.MonoGraph -> Result String ( Left, Mono.MonoGraph )
leftBy maybeWarm s ((Mono.MonoGraph g) as graph) =
    let
        has : Mono.SpecId -> Bool
        has specId =
            Registry.has specId g.registry

        checked : Warm -> Mono.SpecId -> Int -> Result String Int
        checked warm specId base =
            case Dict.get specId warm.usable |> Maybe.andThen (recordAt warm) of
                Just ( section, body ) ->
                    if List.all has (refsOfBody section body) then
                        Ok base

                    else
                        Err ("state file: the node of spec " ++ String.fromInt specId ++ " (" ++ showHome section.home ++ ") was left in the file and refers to a spec that the program no longer has")

                Nothing ->
                    Err ("state file: spec " ++ String.fromInt specId ++ " was left in the file and has no record there")

        checkedBases : Result String (Array Int)
        checkedBases =
            mapAll
                (\specId base ->
                    if base >= 0 && has specId then
                        case maybeWarm of
                            Just warm ->
                                checked warm specId base

                            Nothing ->
                                Ok -1

                    else
                        Ok -1
                )
                s.inFile

        -- A step that has the node of a spec has its type too.
        typesWithoutNode : Array Int -> List Mono.SpecId
        typesWithoutNode bases =
            Array.foldl
                (\entry ( specId, acc ) ->
                    ( specId + 1
                    , if entry /= Nothing && Maybe.withDefault -1 (Array.get specId bases) < 0 then
                        specId :: acc

                      else
                        acc
                    )
                )
                ( 0, [] )
                g.registry.unfiled
                |> Tuple.second

        some : Array Int -> Bool
        some bases =
            Array.foldl (\base found -> found || base >= 0) False bases
    in
    Result.andThen
        (\bases ->
            case typesWithoutNode bases of
                specId :: _ ->
                    Err ("state file: the type of spec " ++ String.fromInt specId ++ " was left in the file and its node was not")

                [] ->
                    Ok (withLeft maybeWarm s (some bases) bases graph)
        )
        checkedBases


{-| Returns `Array.indexedMap` of a function that can fail, or its first error.
-}
mapAll : (Int -> a -> Result String b) -> Array a -> Result String (Array b)
mapAll f items =
    Array.foldl
        (\item ( i, done ) ->
            ( i + 1
            , case done of
                Ok acc ->
                    Result.map (\b -> Array.push b acc) (f i item)

                Err _ ->
                    done
            )
        )
        ( 0, Ok Array.empty )
        items
        |> Tuple.second


{-| Returns the nodes that are left, whose first closures `bases` has, with the graph that says which nodes it has. `some`
says whether any is left.
-}
withLeft : Maybe Warm -> S -> Bool -> Array Int -> Mono.MonoGraph -> ( Left, Mono.MonoGraph )
withLeft maybeWarm s some bases ((Mono.MonoGraph g) as graph) =
    case ( maybeWarm, some ) of
        ( Just warm, True ) ->
            ( LeftIn warm bases { s = s, expected = Dict.empty }
            , Mono.MonoGraph
                { g
                    | loaded =
                        Loaded.nodesOnly
                            (Array.foldl
                                (\node ( specId, there ) ->
                                    ( specId + 1
                                    , case node of
                                        Just _ ->
                                            BitSet.insertGrowing specId there

                                        Nothing ->
                                            there
                                    )
                                )
                                ( 0, BitSet.fromSize (Array.length g.nodes) )
                                g.nodes
                                |> Tuple.second
                            )
                }
            )

        _ ->
            ( NoneLeft, graph )


{-| Returns how many nodes are left.
-}
leftCount : Left -> Int
leftCount left =
    case left of
        NoneLeft ->
            0

        LeftIn _ bases _ ->
            Array.foldl
                (\base n ->
                    if base >= 0 then
                        n + 1

                    else
                        n
                )
                0
                bases


{-| Tells whether the node of a spec is left in the file.
-}
isLeft : Left -> Mono.SpecId -> Bool
isLeft left specId =
    case left of
        NoneLeft ->
            False

        LeftIn _ bases _ ->
            case Array.get specId bases of
                Just base ->
                    base >= 0

                Nothing ->
                    False


{-| Returns the node of a spec of the program: the one in the graph, or the one that is left in the file,
read. `Nothing` means that the program has no such node. It is an error when the node cannot be read (`readLeft`).
-}
nodeIn : Left -> Mono.MonoGraph -> Mono.SpecId -> Result String (Maybe Mono.MonoNode)
nodeIn left (Mono.MonoGraph g) specId =
    case Array.get specId g.nodes of
        Just (Just node) ->
            Ok (Just node)

        _ ->
            case left of
                NoneLeft ->
                    Ok Nothing

                LeftIn warm bases types ->
                    case Array.get specId bases of
                        Just base ->
                            if base >= 0 then
                                Result.map Just (readLeft warm types.s specId base)

                            else
                                Ok Nothing

                        Nothing ->
                            Ok Nothing


{-| Returns the graph with the nodes of the specs `wanted` that are left in the file read into it, and
marked as loaded, and with their types (`fileInto`). A spec that has its node in the graph, or none in the program, stays as it is. It is an error when one
of the nodes or types cannot be read (`readLeft`).
-}
readInto : List Mono.SpecId -> ( Left, Mono.MonoGraph ) -> Result String ( Left, Mono.MonoGraph )
readInto wanted ( left, (Mono.MonoGraph g) as graph ) =
    case left of
        NoneLeft ->
            Ok ( left, graph )

        LeftIn warm0 bases types ->
            let
                add : Warm -> S -> Mono.SpecId -> ( Array (Maybe Mono.MonoNode), Loaded.Loaded ) -> Result String ( Array (Maybe Mono.MonoNode), Loaded.Loaded )
                add warm s specId ( nodes, loaded ) =
                    case ( Array.get specId nodes, Array.get specId bases ) of
                        ( Just Nothing, Just base ) ->
                            if base >= 0 then
                                Result.map (\node -> ( Array.set specId (Just node) nodes, Loaded.with specId loaded )) (readLeft warm s specId base)

                            else
                                Ok ( nodes, loaded )

                        _ ->
                            Ok ( nodes, loaded )
            in
            readRowsOf wanted warm0 types.s
                |> Result.andThen
                    (\( warm, s ) ->
                        List.foldl (\specId -> Result.andThen (add warm s specId)) (Ok ( g.nodes, g.loaded )) wanted
                            |> Result.andThen
                                (\( nodes, loaded ) ->
                                    fileInto wanted ( LeftIn warm bases { types | s = s }, Mono.MonoGraph { g | nodes = nodes, loaded = loaded } )
                                )
                    )


{-| Returns the graph with every node and every type that is left in the file read into it: the graph of the whole program,
which says that it has everything. It is an error when one of them cannot be read (`readLeft`).
-}
withAll : Left -> Mono.MonoGraph -> Result String Mono.MonoGraph
withAll left ((Mono.MonoGraph g) as graph) =
    case left of
        NoneLeft ->
            Ok graph

        LeftIn warm0 bases types ->
            readRowsOf (List.filter (isLeft left) (List.range 0 (Array.length bases - 1))) warm0 types.s
                |> Result.andThen
                    (\( warm, s ) ->
                        mapAll
                            (\specId node ->
                                case ( node, Array.get specId bases ) of
                                    ( Nothing, Just base ) ->
                                        if base >= 0 then
                                            Result.map Just (readLeft warm s specId base)

                                        else
                                            Ok Nothing

                                    _ ->
                                        Ok node
                            )
                            g.nodes
                            |> Result.andThen
                                (\nodes ->
                                    fileInto (List.range 0 (Array.length g.registry.unfiled - 1))
                                        ( LeftIn warm bases { types | s = s }, Mono.MonoGraph { g | nodes = nodes, loaded = Loaded.everything } )
                                )
                    )
                |> Result.map Tuple.second


{-| Takes the types of the specs `wanted` out of a graph, as far as their nodes are left in the file. The graph then says of each that it has no
type (`Mono.SpecializationRegistry.unfiled`), and `fileInto` gives it back what the file says. `s` is the state at the end of the run.
-}
leaveTypes : List Mono.SpecId -> S -> ( Left, Mono.MonoGraph ) -> ( Left, Mono.MonoGraph )
leaveTypes wanted s ( left, (Mono.MonoGraph g) as graph ) =
    case left of
        NoneLeft ->
            ( left, graph )

        LeftIn warm bases _ ->
            let
                registry : Mono.SpecializationRegistry
                registry =
                    g.registry

                take : Mono.SpecId -> ( Mono.SpecializationRegistry, Dict Int Mono.MonoType ) -> ( Mono.SpecializationRegistry, Dict Int Mono.MonoType )
                take specId ( acc, out ) =
                    case ( Registry.lookupSpecKey specId acc, isLeft left specId ) of
                        ( Just ( global, tipe ), True ) ->
                            ( { acc | reverseMapping = Array.set specId Nothing acc.reverseMapping, unfiled = Array.set specId (Just global) acc.unfiled }, Dict.insert specId tipe out )

                        _ ->
                            ( acc, out )

                ( without, expected ) =
                    List.foldl take ( { registry | unfiled = Array.repeat (Array.length registry.reverseMapping) Nothing }, Dict.empty ) wanted
            in
            if Dict.isEmpty expected then
                ( left, graph )

            else
                ( LeftIn warm bases { s = s, expected = expected }, Mono.MonoGraph { g | registry = without } )


{-| Gives the graph the types of these specs, as far as it has left them in the file: the type that the record of the spec has for its item, closed
as the graph's own types are (`Prune.closedType`). A spec that has its type stays as it is. It is an error when a type cannot be read.
-}
fileInto : List Mono.SpecId -> ( Left, Mono.MonoGraph ) -> Result String ( Left, Mono.MonoGraph )
fileInto wanted ( left, (Mono.MonoGraph g) as graph ) =
    case left of
        LeftIn warm0 bases types ->
            let
                close : Mono.MonoType -> Mono.MonoType
                close =
                    Prune.closedType (State.initMVarEnv types.s.nextMVarId types.s.env.superStatic)

                file : Mono.SpecId -> Result String ( Warm, S, Mono.SpecializationRegistry ) -> Result String ( Warm, S, Mono.SpecializationRegistry )
                file specId =
                    Result.andThen
                        (\( warm, s, registry ) ->
                            case Registry.entryAt specId registry of
                                Registry.Unfiled global ->
                                    storedType specId global warm s
                                        |> Result.andThen
                                            (\( warm1, s1, stored ) ->
                                                let
                                                    tipe : Mono.MonoType
                                                    tipe =
                                                        close stored
                                                in
                                                if Maybe.withDefault tipe (Dict.get specId types.expected) == tipe then
                                                    Ok
                                                        ( warm1
                                                        , s1
                                                        , { registry
                                                            | reverseMapping = Array.set specId (Just ( global, tipe )) registry.reverseMapping
                                                            , unfiled = Array.set specId Nothing registry.unfiled
                                                          }
                                                        )

                                                else
                                                    Err ("state file: the type of spec " ++ String.fromInt specId ++ " is another one in the file than in the run")
                                            )

                                _ ->
                                    Ok ( warm, s, registry )
                        )
            in
            List.foldl file (Ok ( warm0, types.s, g.registry )) wanted
                |> Result.map
                    (\( warm, s, registry ) ->
                        ( LeftIn warm bases { types | s = MonoKeys.drainLogs s }
                        , Mono.MonoGraph { g | registry = noneUnfiled registry }
                        )
                    )

        NoneLeft ->
            Ok ( left, graph )


{-| Returns the registry with an empty table of what is not filed if that is nothing (`Mono.SpecializationRegistry.unfiled`).
-}
noneUnfiled : Mono.SpecializationRegistry -> Mono.SpecializationRegistry
noneUnfiled registry =
    if Array.foldl (\entry found -> found || entry /= Nothing) False registry.unfiled then
        registry

    else
        { registry | unfiled = Array.empty }


{-| Returns how many types are left.
-}
typesLeft : Mono.MonoGraph -> Int
typesLeft (Mono.MonoGraph g) =
    Array.foldl
        (\entry n ->
            if entry == Nothing then
                n

            else
                n + 1
        )
        0
        g.registry.unfiled


{-| Returns the type that the file has for the item of a spec, as the registry has it at the end of a run that filed it (`typeFromFile`), with the
file and the state in which its rows are read.
-}
storedType : Mono.SpecId -> Mono.Global -> Warm -> S -> Result String ( Warm, S, Mono.MonoType )
storedType specId global warm s =
    case Dict.get specId warm.usable |> Maybe.andThen (\at -> Maybe.map (Tuple.pair (Tuple.first at)) (recordAt warm at)) of
        Just ( i, ( section, body ) ) ->
            case opened section of
                Just readable ->
                    let
                        ( section1, s1 ) =
                            importFor warm.rawOf [ body.completed ] readable s
                    in
                    case valAt section1 body.completed of
                        Just (VType t) ->
                            Ok
                                ( { warm | sections = Array.set i section1 warm.sections }
                                , s1
                                , if SettleInputs.isCtorRow s1 global then
                                    Mono.widenSets t

                                  else
                                    t
                                )

                        _ ->
                            Err unreadable

                Nothing ->
                    Err unreadable

        Nothing ->
            Err unreadable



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
not the module of its global. `home` is the home type that the file has for the spec, if it has one. Only for a spec
whose type stays in the file is it asked for, and every spec without a hash is filed before (`Monomorphize.stageMembers`, which checks it with
`homeNotHeld`).

-}
type alias KnownSpec =
    { refs : List Mono.SpecId
    , effects : Bool
    , mayHaveVariables : Bool
    , fate : Fate
    , hash : Maybe Int
    , unit : Maybe (Maybe ModuleName.Canonical)
    , home : Maybe Mono.HomeType
    }


{-| Returns what is known of each spec with a record that holds, by `SpecId`.

The rows of a section need not be read for it, once every section with a stale row is (`readForWriting`).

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
    , mayHaveVariables =
        case section.vals of
            All _ ->
                List.any (isOpen section) body.rows

            _ ->
                body.open
    , fate = name.fate
    , hash = hash
    , unit =
        if warm.sameImports && hash /= Nothing && name.fate == Kept then
            Just (unitAt section name.unit)

        else
            Nothing
    , home = name.home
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

A row that is not read into the run is no member of the run, and is passed over. So a member that the run has from
another section, or made itself, can be missing here, and its name is then made.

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
                            case ( maybeToken, valAt section st.index ) of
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


{-| Returns the specs with a record that holds and names one of the members `wanted`, with the rows of these records
read into the run, so that their nodes can be read (`nodeOf`).

Where the rows of a section are not all read, the member rows are found by their tokens: `hashOf` gives the hash
in the token of each member wanted, and the names of the section have the token of each member row. Equal hashes do not
say that two members are one, so a row that is found so is read and then compared. A row without a token can be any
member. The tokens hold, because every section with a stale row is read whole (`readForWriting`).

It returns an error when the rows of a section cannot be read.

-}
specsNaming : Dict Int Int -> Warm -> S -> Result String ( List Mono.SpecId, Warm, S )
specsNaming hashOf warm s0 =
    let
        wantedHashes : Dict Int ()
        wantedHashes =
            Dict.foldl (\_ hash acc -> Dict.insert hash () acc) Dict.empty hashOf

        maybeWanted : Maybe StoredNames.Token -> Bool
        maybeWanted token =
            case token of
                Just { hash } ->
                    Dict.member hash wantedHashes

                Nothing ->
                    True

        -- The rows of a section whose tokens are those of members wanted.
        candidates : WarmSection -> List Int
        candidates section =
            Array.foldl
                (\row ( i, tokens, acc ) ->
                    if Codec.isMember row then
                        ( i + 1
                        , List.drop 1 tokens
                        , if maybeWanted (Maybe.andThen identity (List.head tokens)) then
                            i :: acc

                          else
                            acc
                        )

                    else
                        ( i + 1, tokens, acc )
                )
                ( 0, section.tokens, [] )
                section.rows
                |> (\( _, _, acc ) -> acc)

        isWanted : Val -> Bool
        isWanted val =
            case val of
                VMember mid ->
                    Dict.member mid hashOf

                _ ->
                    False

        naming : WarmSection -> Dict Int ()
        naming section =
            case section.vals of
                All vals ->
                    Array.foldl
                        (\val ( i, acc ) ->
                            ( i + 1
                            , if isWanted val then
                                Dict.insert i () acc

                              else
                                acc
                            )
                        )
                        ( 0, Dict.empty )
                        vals
                        |> Tuple.second

                Some vals ->
                    List.foldl
                        (\i acc ->
                            if Maybe.withDefault False (Maybe.map isWanted (Dict.get i vals)) then
                                Dict.insert i () acc

                            else
                                acc
                        )
                        Dict.empty
                        (candidates section)

                Unread _ _ ->
                    Dict.empty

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

        -- The section with the candidates read, if its rows are not all read and it has one.
        looked : WarmSection -> S -> Result String ( WarmSection, S )
        looked section s =
            case section.vals of
                All _ ->
                    Ok ( section, s )

                _ ->
                    if List.any maybeWanted section.tokens then
                        case opened section of
                            Just decoded ->
                                Ok (importFor warm.rawOf (candidates decoded) decoded s)

                            Nothing ->
                                Err unreadable

                    else
                        Ok ( section, s )

        ofSection : WarmSection -> Result String ( List Mono.SpecId, List WarmSection, S ) -> Result String ( List Mono.SpecId, List WarmSection, S )
        ofSection section0 =
            Result.andThen
                (\( acc, done, s ) ->
                    looked section0 s
                        |> Result.map
                            (\( section, s1 ) ->
                                case naming section of
                                    rows ->
                                        ( if Dict.isEmpty rows then
                                            acc

                                          else
                                            Tuple.second (Array.foldl (ofSpec section rows) ( 0, acc ) section.specs)
                                        , section :: done
                                        , s1
                                        )
                            )
                )
    in
    if Dict.isEmpty hashOf then
        Ok ( [], warm, s0 )

    else
        Array.foldl ofSection (Ok ( [], [], s0 )) warm.sections
            |> Result.andThen
                (\( specs, sections, s ) ->
                    readRowsOf specs { warm | sections = Array.fromList (List.reverse sections) } s
                        |> Result.map (\( at, s1 ) -> ( specs, at, s1 ))
                )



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
    , table = warm.table
    }


{-| Returns the definition and the globals of the `target` facts of each record of the file that `written` is made into, for
the records that have such facts.
-}
targetsNamed : Maybe Warm -> Written -> S -> List ( TOpt.Global, List TOpt.Global )
targetsNamed maybeWarm written s =
    let
        byName : Dict String TOpt.Global
        byName =
            ReadSet.globalsByName s

        from : Array String -> List Stored -> List ( TOpt.Global, List TOpt.Global ) -> List ( TOpt.Global, List TOpt.Global )
        from strings specs acc0 =
            let
                facts : Dict Int String
                facts =
                    Array.foldl
                        (\text ( i, acc ) ->
                            ( i + 1
                            , if String.startsWith "target " text then
                                Dict.insert i text acc

                              else
                                acc
                            )
                        )
                        ( 0, Dict.empty )
                        strings
                        |> Tuple.second

                fromSpec : Stored -> List ( TOpt.Global, List TOpt.Global ) -> List ( TOpt.Global, List TOpt.Global )
                fromSpec spec acc =
                    case spec.body of
                        Just body ->
                            case List.filterMap (\i -> Dict.get i facts) body.reads of
                                [] ->
                                    acc

                                named ->
                                    case globalOf strings spec.names of
                                        Just (Mono.Global home name) ->
                                            ( TOpt.Global home name, ReadSet.targetsIn byName named ) :: acc

                                        _ ->
                                            acc

                        Nothing ->
                            acc
            in
            if Dict.isEmpty facts then
                acc0

            else
                List.foldl fromSpec acc0 specs

        ofPart : Part -> List ( TOpt.Global, List TOpt.Global ) -> List ( TOpt.Global, List TOpt.Global )
        ofPart part acc =
            case part.made of
                Just made ->
                    from (Array.fromList made.section.strings) made.section.specs acc

                Nothing ->
                    case oldSection maybeWarm part.home of
                        Just ( _, old ) ->
                            from old.strings (Array.toList old.specs) acc

                        Nothing ->
                            acc
    in
    List.foldl ofPart [] written.parts


{-| A section whose records are copied from the old file.
-}
copiedPart : WarmSection -> Part
copiedPart old =
    { home = old.home
    , bytes = old.bytes
    , specs = Array.length old.specs
    , rows = rowCount old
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
        -- What the section says of its rows is what they say (`saysItsRows`).
        fromSection : WarmSection -> Dict String () -> Dict String ()
        fromSection section acc =
            List.foldl
                (\named names ->
                    case Codec.globalNamed section.strings named.holder named.names of
                        Just name ->
                            Dict.insert name () names

                        Nothing ->
                            names
                )
                acc
                section.facts.named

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
            ( ReadSet.withBodiesOf s warm.reader, warm.table )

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
it has. `table` is what the run knows of the facts then. `taken` counts the records that are those of the old file, be they
copied one by one or with their section.
-}
type alias Written =
    { parts : List Part
    , encoded : Dict Int ( List Int, Int )
    , taken : Int
    , table : ReadSet.Table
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
            ( Array.repeat (Array.length (wholeRows section)) -1, Array.repeat (Array.length section.strings) -1 )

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


{-| What to do for each home that has a spec.
-}
type alias Plans =
    Dict String Plan


{-| Returns the plan for each home that has a live spec. It asks the registry only for specs without a
record that holds, which are filed.

The records of an old section are copied when these all hold:

  - every live spec of the home has a record in it that holds;
  - they are as many as its specs.

The set of specs is then the same, and a record that holds is what the
translation gives and names the same specs. So making the
section again would give the same bytes.

-}
plansOf : Maybe Warm -> List Mono.SpecId -> S -> Plans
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


{-| Makes the records of the file of a drained run `s`, whose signatures are all inferred. A section in which nothing changed is copied
from the old file (`plansOf`), and in the others the records of specs that were
installed from it are. `facts` are as in `load`, and `plans` are those that `plansOf` gives for the live
specs. Every section that they make again must be read (`readForWriting`).
-}
write : Maybe ReadSet.Table -> Maybe Warm -> Plans -> S -> Written
write facts maybeWarm plans s =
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
            Dict.foldl step ( [], { keys = s.monoKeys, table = table0, encoded = Dict.empty, taken = 0 } ) plans
    in
    { parts = List.reverse partsRev
    , encoded = done.encoded
    , taken = done.taken
    , table = done.table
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
                case Array.get i (wholeVals old) of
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

                writes : List Engine.LoopWrite
                writes =
                    writesOf s sid

                ( item, t1 ) =
                    Codec.encodeItem ctx node completed writes f.t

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
                , writes = not (List.isEmpty writes)
                , concern = NodeChecks.concern node
                , open = item.vars > 0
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
        case Array.get i (wholeRows old) of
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
    , home : Mono.SpecId -> Maybe Mono.HomeType
    , memberHash : Int -> Maybe Int
    , memberUnit : Int -> Maybe ModuleName.Canonical
    , customs : Dict String (List Mono.MonoType)
    }


{-| Returns the file made of the records in `written` and of the names, or `Nothing` when it is
the file the run started from. It also returns in how many sections the names were made.

The names of a section are copied as bytes when its records are, all its specs have the
fate they had, and nothing its names rest on has changed. They are then what this run would
store, whether or not it made them again. The digests and the hashes of the section are copied
with them (`FileSection`).

-}
finish : Maybe Warm -> Written -> Basis -> Decided -> S -> ( Maybe File, Int )
finish maybeWarm written basis decided s =
    let
        section : Part -> ( List FileSection, Int ) -> ( List FileSection, Int )
        section part ( acc, made ) =
            case Maybe.andThen (\warm -> namesToCopy warm decided part) maybeWarm of
                Just old ->
                    ( { home = part.home, records = part.bytes, names = old.names, said = old.said, recordsHash = old.recordsHash, namesHash = old.namesHash } :: acc, made )

                Nothing ->
                    ( namedSection maybeWarm part (namesOf maybeWarm decided s part) :: acc, made + 1 )

        ( sections, madeCount ) =
            List.foldl section ( [], 0 ) written.parts

        same : Bool
        same =
            case maybeWarm of
                Just warm ->
                    warm.sameBasis
                        && (madeCount == 0)
                        && (List.length written.parts == Array.length warm.sections)
                        && (warm.typeLimit == typeLimit)

                Nothing ->
                    False

        typeLimit : Int
        typeLimit =
            max 0 s.env.limits.specTypeNodes
    in
    ( if same then
        Nothing

      else
        Just { entry = entryOf s, basis = basis, typeLimit = typeLimit, sections = List.reverse sections }
    , madeCount
    )


{-| Returns the section of a file for a part whose names were made. The digests of its specializations are
those of the old file when its records are copied and its names come out as the bytes they were. Otherwise
they are made from the records and the names.
-}
namedSection : Maybe Warm -> Part -> StoredNames.Names -> FileSection
namedSection maybeWarm part names =
    let
        namesBytes : Bytes
        namesBytes =
            StoredNames.encodeNames names
    in
    case sourceOf maybeWarm part of
        FromMade made ->
            sealed part.home part.bytes namesBytes made.section names

        FromOld old ->
            let
                namesHash : String
                namesHash =
                    Eco.Hash.bytes128 namesBytes
            in
            { home = part.home
            , records = part.bytes
            , names = namesBytes
            , said =
                if namesHash == old.namesHash then
                    old.said

                else
                    encodeSaids (saidsOf { strings = Array.toList old.strings, rows = Array.toList (openedRows old), outside = old.outside, specs = Array.toList old.specs } names)
            , recordsHash = old.recordsHash
            , namesHash = namesHash
            }

        NoSource ->
            sealed part.home part.bytes namesBytes { strings = [], rows = [], outside = [], specs = [] } names


{-| Returns the old section of a part if the bytes of its names can be copied (`finish`).
-}
namesToCopy : Warm -> Decided -> Part -> Maybe WarmSection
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
                Just old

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
                            Array.toList (openedRows old)
                    in
                    ( Codec.tablesOf (Array.toList old.strings) rows s.monoKeys
                    , old.specOf
                    , memberRows rows
                        (\i ->
                            case valAt old i of
                                Just (VMember mid) ->
                                    Just mid

                                Just _ ->
                                    Nothing

                                Nothing ->
                                    System.Crash.crash ("Compiler.Monomorphize.Solver.SpecState.namesOf: a member of " ++ showHome old.home ++ " was asked for and is not read")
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
                    let
                        hash : Maybe Int
                        hash =
                            decided.hash sid
                    in
                    ( { fate = fate
                      , effects = decided.effects sid
                      , hash = hash
                      , unit = unit
                      , home =
                            if hash == Nothing then
                                Nothing

                            else
                                decided.home sid
                      }
                    , t1
                    )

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


{-| Returns a home type with its variables numbered as the file has them.
-}
settledHome : Mono.HomeType -> List { arrow : Bool, declaredArrow : Bool, vars : List Int }
settledHome home =
    case home of
        Mono.Unfixed ->
            []

        Mono.Parts parts ->
            LambdaFacts.renumbered parts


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

                    else if k.hash /= Nothing && decided.hash sid /= Nothing && Maybe.map settledHome k.home /= Maybe.map settledHome (decided.home sid) then
                        Just ("the stored home type of spec " ++ String.fromInt sid ++ " is not the one found")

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

        sectionOfHome : Dict String FileSection
        sectionOfHome =
            List.foldl (\section -> Dict.insert section.home section) Dict.empty made.sections

        wrongSections : List String
        wrongSections =
            List.filterMap
                (\part ->
                    case ( namesToCopy warm decided part, Dict.get part.home sectionOfHome ) of
                        ( Just old, Just new ) ->
                            if Eco.Hash.bytes128 old.names /= Eco.Hash.bytes128 new.names then
                                Just ("the names of " ++ showHome part.home ++ ": a build would copy them, but one from nothing writes other bytes")

                            else if Eco.Hash.bytes128 old.said /= Eco.Hash.bytes128 new.said || old.recordsHash /= new.recordsHash || old.namesHash /= new.namesHash then
                                Just ("the digests of " ++ showHome part.home ++ ": a build would copy them, but one from nothing writes other bytes")

                            else
                                Nothing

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
                            Decode.decodeItem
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
