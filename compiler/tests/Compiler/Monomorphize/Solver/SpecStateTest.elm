module Compiler.Monomorphize.Solver.SpecStateTest exposing (suite)

{-| Tests of the solver's state file (`names.specState`,
`Compiler.Monomorphize.Solver.SpecState`), which lets a build take over the
specializations of an earlier one, on small programs. Without them, a run that
took a stale record, or one that took none and translated everything, could go
unnoticed. The whole pipeline with the file on disk is tested by
`test/scripts/check-state-file.py`.

What the tests establish:

  - "second run": a run given the file of a run of the same program takes a record
    for every live specialization and has nothing to write.

  - "after an edit": given the file of the program before an edit, a run takes
    some records but not one for every live specialization, and writes the bytes
    that a run from nothing writes.

  - "verify": with the same edit, translating everything finds no record that
    holds and differs, and every stored node can be read back and does not differ
    from the one translated, source positions aside.

  - "verify: a file that a clean build would not write": verify fails on a file
    whose records all hold, and which a build would therefore leave in place, when
    its bytes are not those of a run from nothing.

  - "a limit that stored records are over": a run whose `mono.limits` are lower than those of
    the run that wrote the file fails with the message of a run from nothing, although all
    records hold. That is so for the limit of a type's size and for that of a global's specs.

  - "format 12: the index of a section": the bytes of a section read without its rows (`SpecState.parseIndex`), with the rows read apart
    (`SpecState.rowsOf`), are the section. What the section says of its rows is what `SpecState.rowFacts` makes of them. Some records of
    the test programs say that they have a row with a type variable, and some that they have none.

  - "format 12: what the rows of a section say": the count of the rows that are members with a key, and each way of naming a global once,
    in the order of the rows, with what rests on its definition.

  - "format 12: a section that says of its rows what they do not say": a file whose sections have another count of members, lack a named
    global, have another answer to what rests on one, another order, or whose records have the other flag for a type variable, is not used:
    the run takes no record and writes the file of a run from nothing. The same file made without a lie is used.

  - "names that are not those of the section": a file in which the names of a section have a member less or more than its rows, or a spec
    less than its records, is not used.

  - "format 12: the limit on the size of a type": a file says which limit the run that wrote it had. A run with a higher limit, with a
    lower one that no type of the program exceeds, or with none takes every record and writes the file again, as a run from
    nothing with that limit would.

  - "a section is copied": after the edit, which leaves the section of the
    accessors alone, some sections are copied as bytes, and the file is still
    that of a run from nothing.

  - "a section with a spec that no write names": a section that lists a spec
    without a record, which nothing names any more, is not copied, although all
    its records hold.

  - "verify: sections that would be copied" and "verify: a section that would be
    copied and is not the one made": verify compares the sections that a build
    would copy with those made from nothing, and fails when one differs.

  - "verify: a stored name that is wrong": verify fails on a file in which the hash of a spec's
    name, or of a member's, is not the one that a run from nothing makes, and one in which the
    names of a section that a build would copy have another custom type. It fails also when the mark for effects or
    the home type of a spec is another one.

  - "names: made again": without an edit a run makes just the names that the file has no hash for,
    those of types that settling can change. After the edit it makes more, but fewer than one from
    nothing.

  - "file: round trip": the file and each of its sections parse and are written
    again as the same bytes, the records and the names.

  - "digests: stored with the file": every section of a file has a digest for each of its specializations, which is the one
    `SpecState.saidsOf` makes of its records and names and the one that `StateChanges` computed before the files stored them, and
    the two hashes of its bytes.

  - "digests: what they depend on": a change of the module that a specialization's code belongs to, of the hash that names a member, of a string,
    a row, a filing key, the number of lambdas, the bytes of the node, the references, or the loss of the record gives other digests, and
    the ones that `StateChanges` computed before.

  - "changes: from the stored digests": between each two of ten programs' files, `StateChanges.between` finds what the comparison
    of the bytes and of digests computed from the records finds; a file has no changes against itself, and two programs have some.

  - "changes: after a run with the file": the same for the file that a run writes which started from the file of the program
    before the edit, and so copied sections and their digests.

  - "changes: a section without its digests": a file whose sections have no digests cannot be compared.

  - "changes: sections with the same hashes are not read": two files whose sections cannot be read are the same when the
    hashes of the sections are, and cannot be compared when a hash differs.

  - "file: sections": the accessors have a section of their own, and the section
    of the module names a spec of another.

  - "file: two specs under one key": a file in which two specs have one filing
    key is not used, and the run says so.

  - "file: cut short": no proper prefix of the file parses.

  - "file: one byte changed": the file with one byte changed, at each of some hundreds of places, is read to an
    end: some of these files are refused whole, and in some a section or its names are.

  - "unreadable file": given bytes that are no state file, a run takes no record
    and writes what a run from nothing writes.

  - "definitions": the definitions file (`Compiler.Monomorphize.Solver.DefFacts`)
    is used for a module with the same artefact, and then not written again. With
    another artefact the module is computed, and the file is that of a run from
    nothing. Verify reports a file that is wrong.

  - "program hash": the hash that says whether the later steps read the same program
    (`SpecState.Output.program`) stays, with no state file to write, when a function that nothing uses
    is added or changed. It changes when a definition that holds a lambda of a lambda set gets another
    lambda, and when a custom type is added. A run from nothing gives the hash of a run with the files.

  - "nodes left in the file: a second run": a run that may leave nodes in the file leaves some, says how many
    (`nodesLeft`), and takes every record as before.

  - "nodes left in the file: in a loop that takes its work in another order, or with a check on": there every record
    is taken by the loop itself, and not by the walk before it. Runs of one program with the file of another then
    also give what a run that reads every node gives, under four orders and with the check for stale specs on.

  - "nodes left in the file: how many": the numbers of four runs, each as live specializations, records taken,
    nodes in the file after the loop, nodes read for the custom types of a section, and nodes left at the end.
    The node of every record taken is left but that of `main`, whose record has a row with a variable. A
    change that leaves fewer is found here.

  - "nodes left in the file: the graph and the file of a run that reads every node": for each two of nine
    programs, a run of the second with the file of the first that leaves nodes writes the file of a run that
    reads them at once, and has its graph once the nodes are read: all at once, one by one, or each alone. Its
    own graph has no node for a specialization that was left, says that it lacks it, and has every other.

  - "nodes left in the file: some are, and some are not": in most of these runs some nodes are left and
    some are read, and in none is nothing left.

  - "nodes left in the file: without the word of the build none is": a run that was not told that nodes may
    stay leaves none.

  - "nodes left in the file: a record with writes, or that a check concerns, is read at once": with a file in
    which every record says that its item has writes, or that a check of every build concerns its node, a run
    takes every record and leaves no node.

  - "nodes left in the file: a node with a type variable is read at once": a run that leaves nodes has
    a node with a type variable to close, which it therefore read.

  - "file: the flags of a record": no record of the test program says that a check concerns its node, and the
    two flags are read as they were written, each alone.

  - "on demand: only where nodes may stay": a run that may leave nodes in the file says that it filed
    specializations by demand, and a run that may not says that it did not.

  - "on demand: when a file is read whole": a run files on demand under the limit on the size of a type that the
    file was written under, a higher one or none. It reads the file whole under a lower limit, with a file
    written under no limit when it has one, when a check of the work loop is on, when the order of the loop is
    shuffled, without lambda sets, and when the imports of the modules are not those of the file. In each case
    it writes the file that a run from nothing writes under the same configuration.

  - "on demand: what is filed, and when": in each of the 100 runs of one program with the file of another
    the loop ends with the file (it does not run again without it), a specialization that a demand filed by its
    key has in the file the type of the demand, in some runs a demand files one so and in most some are filed
    only when the loop has ended. Filing a third by force files each specialization that could be left in exactly
    one of the three thirds.

  - "on demand: a key that is another type's refuses the file": with a file in which a specialization has the
    filing key of another type of its global, which the new program demands, the run writes the file of a run
    from nothing and says that its loop ran again without the file, whether the spec with that key is filed
    when the demand comes (one of the thirds filed by force) or not. With the file as it was written, the loop
    ends with the file.

  - "on demand: a demand whose key has no stable parts, or a member on a cycle, names no spec": the key of a
    demand is that of a spec filed under its type. It is not there for a type with a member that has no key,
    one that captures itself, or one whose captures cannot be read or have a family that has no key, and the
    state of the keys is then as it was.

  - "on demand: the check for polymorphic recursion, accepted" and "refused": programs in which an edit makes the check
    look at functions that call each other, some of them edited and some only in the file. A run that leaves specializations unfiled accepts
    those that a run from nothing accepts and writes the same file, without having filed the rest for the check. It rejects the others with the same message. So does a run that
    answers the check a second time with everything filed (`SpecState.checksRecursion`), which stops when the answers differ. The functions of
    each program that is accepted are looked at.

  - "on demand: the check for polymorphic recursion, under each limit": for each limit on the number of specializations of a
    function and on the size of a type, from one that stops the program to one that does not, both kinds of runs give the
    outcome of a run from nothing.

  - "on demand: names that do not fit the rows refuse the file": with a file in which the names of a section
    have a custom type that is no type, no run uses the file to the end, and all write the file of a run from
    nothing.

  - "on demand: a root whose record has no flag": a program whose `main` has no type variable has no record
    with a flag. Its `main` is filed at the start for being a root, alone when nothing was edited, the loop ends
    with the file, and the runs give what a run that reads every node gives.

  - "on demand: the registry gets the type of a record that was taken before its spec was filed": with a file
    in which a record says another type for its item than the one its spec is filed with, the runs that file on
    demand give the registry that a run gives which reads the file whole and leaves nodes too.

  - "on demand: a record with a row without meaning refuses the file when the loop has ended": such a record is
    not taken by a run that reads every row at the start. A run that files on demand has taken it, finds the
    row when the loop has ended, and runs the loop again without the file. Both write the file of a run from
    nothing.

  - "on demand: two specs of the file that are one spec of the run refuse the file": with a file in which two
    specs with two keys have one global and one type, no run uses the file to the end, and all write the file
    of a run from nothing.

  - "types left in the file: what the file does not say of a spec is made": a file whose specs were in no graph, and one of a build in which the
    modules had other imports, do not say which module the code of a spec belongs to. A run files the types of these specs, and its
    graph has the modules that a run from nothing finds. From a file that says it the types stay.

  - "on demand: specs that merge, in a section that stays as it is": two specs of a constructor merge in every build. In a
    run that has their records and files on demand, one of the two has the hash of its name in the file and no row in the
    registry until the merge asks for it. The graph is that of a run that reads the whole file, also without stable names,
    when the merge compares all rows.

  - "on demand: a set that is filled in from a closure whose record is in the file": with a file in which a type
    has a set variable where the loop had found a set, both kinds of runs fill it in from the closure of a spec whose
    record was taken and not read. The spec is found by the token of a member, and where a member has no token
    all rows of members are read.

  - "on demand: the limit on the specializations of a global counts those that are not filed": under a limit
    of one specialization for a global, a run that leaves specializations unfiled fails with the message of a
    run from nothing, for a program in which the two that are over the limit are met through a record.

The runs of "nodes left in the file: the graph and the file of a run that reads every node" are also made with
each third of the specializations filed by force, and must all give the same. Two runs that file in another
order number the members of lambda sets differently, so their nodes and types are compared as the codec writes
them from the finished graph, with a member written by the hash of its key (`stableNode`).

Among what is not tested: the configurations in which a build leaves the file off
(`SpecState.modeFor`), since the tests give the mode directly.

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (TypedDef, accessorExpr, binopsExpr, callExpr, caseExpr, ctorExpr, define, intExpr, lambdaExpr, letExpr, listExpr, makeModuleWithTypedDefs, makeModuleWithTypedDefsUnionsAliases, pAnything, pCons, pCtor, pInt, pList, pVar, qualVarExpr, recordExpr, tExtRecord, tLambda, tType, tVar, varExpr)
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Facts.Hashes as Hashes
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Source as Src
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.SpecCodec as Codec
import Compiler.Monomorphize.Solver.SpecDecode as Decode
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Solver.StateChanges as StateChanges
import Compiler.Monomorphize.Solver.StoredNames as StoredNames
import Dict exposing (Dict)
import Eco.Hash
import Expect
import Hash
import Kv
import Set exposing (Set)
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.Solver.SpecState"
        [ test "second run" <|
            \_ ->
                fileOf before
                    |> Result.andThen (\file -> run Config.CacheOn (Just file) before)
                    |> Result.map (\out -> ( out.bytes == Nothing, count "taken" out == count "live" out, count "taken" out > 0 ))
                    |> Expect.equal (Ok ( True, True, True ))
        , test "after an edit" <|
            \_ ->
                Result.map2
                    (\file clean ->
                        run Config.CacheOn (Just file) after
                            |> Result.map
                                (\out ->
                                    ( Maybe.map ints out.bytes == Just (ints clean)
                                    , count "taken" out > 0
                                    , count "taken" out < count "live" out
                                    )
                                )
                    )
                    (fileOf before)
                    (fileOf after)
                    |> Result.andThen identity
                    |> Expect.equal (Ok ( True, True, True ))
        , test "verify" <|
            \_ ->
                fileOf before
                    |> Result.andThen (\file -> run Config.CacheVerify (Just file) after)
                    |> Result.map (\out -> ( count "wrong" out, count "differ" out, count "unread" out ))
                    |> Expect.equal (Ok ( 0, 0, 0 ))
        , test "verify: a file that a clean build would not write" <|
            \_ ->
                fileOf before
                    |> Result.andThen (forge "eco/example/TestMod" (Tuple.mapFirst unusedString))
                    |> Result.map (\file -> failure (run Config.CacheVerify (Just file) before))
                    |> Expect.equal (Ok True)
        , test "a limit that stored records are over" <|
            \_ ->
                let
                    limits : Config.SpecLimits
                    limits =
                        Config.default.mono.limits

                    messages : Config.SpecLimits -> Result String ( Maybe String, Maybe String )
                    messages lower =
                        fileOf twoSpecs
                            |> Result.map
                                (\file ->
                                    ( messageOf (runLimited lower Nothing twoSpecs)
                                    , messageOf (runLimited lower (Just file) twoSpecs)
                                    )
                                )

                    sameFailure : Result String ( Maybe String, Maybe String ) -> Bool
                    sameFailure result =
                        case result of
                            Ok ( Just clean, Just warm ) ->
                                clean == warm

                            _ ->
                                False
                in
                [ messages { limits | specTypeNodes = 1 }, messages { limits | specBreadth = 1 } ]
                    |> List.map sameFailure
                    |> Expect.equal [ True, True ]
        , test "format 12: the index of a section" <|
            \_ ->
                let
                    asIndexed : SpecState.FileSection -> ( Bool, Bool, List Int )
                    asIndexed stored =
                        case ( SpecState.parseSection stored.records, SpecState.parseIndex stored.records ) of
                            ( Just section, Just index ) ->
                                case SpecState.rowsOf stored.records index.rowsAt index.rowsWidth of
                                    Just rows ->
                                        ( ints (SpecState.encodeSection { strings = index.strings, rows = rows, outside = index.outside, specs = index.specs }) == ints stored.records
                                        , index.facts == SpecState.rowFacts section.rows && rows == section.rows
                                        , List.filterMap
                                            (.body
                                                >> Maybe.map
                                                    (\body ->
                                                        if body.open then
                                                            1

                                                        else
                                                            0
                                                    )
                                            )
                                            index.specs
                                        )

                                    Nothing ->
                                        ( False, False, [] )

                            _ ->
                                ( False, False, [] )
                in
                List.map
                    (\program ->
                        fileOf program
                            |> Result.map
                                (\file ->
                                    List.map asIndexed (sectionsOf file)
                                        |> (\results ->
                                                ( List.length results > 1
                                                , List.all (\( bytes, facts, _ ) -> bytes && facts) results
                                                , List.concatMap (\( _, _, opens ) -> opens) results
                                                )
                                           )
                                )
                    )
                    programs
                    |> (\results ->
                            ( List.map (Result.map (\( many, same, _ ) -> ( many, same ))) results
                            , Set.toList (Set.fromList (List.concatMap (Result.map (\( _, _, opens ) -> opens) >> Result.withDefault []) results))
                            )
                       )
                    |> Expect.equal ( List.map (\_ -> Ok ( True, True )) programs, [ 0, 1 ] )
        , test "format 12: what the rows of a section say" <|
            \_ ->
                SpecState.rowFacts
                    [ Codec.Row 22 [] [ 0, 1, 2, 3 ] [ 9 ]
                    , Codec.Row 0 [] [] []
                    , Codec.Row 25 [ 1 ] [ 4, 5, 6, 7 ] []
                    , Codec.Row 27 [] [ 8 ] []
                    , Codec.Row 22 [] [ 4, 5, 6, 7 ] [ 9 ]
                    , Codec.Row 30 [ 2 ] [ 8 ] [ 1 ]
                    , Codec.Row 20 [] [ 0, 1, 2, 3 ] []
                    , Codec.Row 26 [ 1 ] [ 3 ] []
                    , Codec.Row 30 [ 4 ] [ 9, 8 ] [ 1 ]
                    , Codec.Row 22 [] [ 1 ] []
                    , Codec.Row 21 [] [ 10, 11, 12, 13 ] []
                    , Codec.Row 27 [] [ 14 ] []
                    ]
                    |> Expect.equal
                        { members = 7
                        , named =
                            [ { holder = False, rests = True, names = [ 0, 1, 2, 3 ] }
                            , { holder = False, rests = True, names = [ 4, 5, 6, 7 ] }
                            , { holder = True, rests = True, names = [ 8 ] }
                            , { holder = True, rests = True, names = [ 9 ] }
                            , { holder = False, rests = True, names = [ 1 ] }
                            , { holder = False, rests = False, names = [ 10, 11, 12, 13 ] }
                            , { holder = True, rests = False, names = [ 14 ] }
                            ]
                        }
        , test "format 12: a section that says of its rows what they do not say" <|
            \_ ->
                let
                    lies : List (( SpecState.RowFacts, SpecState.Section ) -> ( SpecState.RowFacts, SpecState.Section ))
                    lies =
                        [ \( facts, section ) -> ( { facts | members = facts.members + 1 }, section )
                        , \( facts, section ) -> ( { facts | named = List.drop 1 facts.named }, section )
                        , \( facts, section ) -> ( { facts | named = List.map (\named -> { named | rests = not named.rests }) facts.named }, section )
                        , \( facts, section ) -> ( { facts | named = List.reverse facts.named }, section )
                        , \( facts, section ) -> ( facts, { section | specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | open = not body.open }) spec.body }) section.specs } )
                        , identity
                        ]

                    told : (( SpecState.RowFacts, SpecState.Section ) -> ( SpecState.RowFacts, SpecState.Section )) -> Bytes -> Result String Bytes
                    told lie file =
                        case SpecState.parse file of
                            Just f ->
                                Ok
                                    (SpecState.encode
                                        { f
                                            | sections =
                                                List.map
                                                    (\stored ->
                                                        case ( SpecState.parseSection stored.records, StoredNames.parseNames stored.names ) of
                                                            ( Just section, Just names ) ->
                                                                case lie ( SpecState.rowFacts section.rows, section ) of
                                                                    ( facts, section1 ) ->
                                                                        SpecState.fileSectionWith facts stored.home section1 names

                                                            _ ->
                                                                stored
                                                    )
                                                    f.sections
                                        }
                                    )

                            Nothing ->
                                Err "the file cannot be parsed"
                in
                List.map
                    (\lie ->
                        fileOf before
                            |> Result.andThen
                                (\file ->
                                    told lie file
                                        |> Result.andThen (\forged -> run Config.CacheOn (Just forged) before)
                                        |> Result.map (\out -> ( Maybe.map ints out.bytes == Just (ints file), out.bytes == Nothing, count "taken" out > 0 ))
                                )
                    )
                    lies
                    |> Expect.equal (List.map (\_ -> Ok ( True, False, False )) (List.drop 1 lies) ++ [ Ok ( False, True, True ) ])
        , test "names that are not those of the section" <|
            \_ ->
                [ \names -> { names | members = List.drop 1 names.members }
                , \names -> { names | members = Nothing :: names.members }
                , \names -> { names | specs = List.drop 1 names.specs }
                , identity
                ]
                    |> List.map
                        (\change ->
                            fileOf before
                                |> Result.andThen
                                    (\file ->
                                        forge "eco/example/TestMod" (Tuple.mapSecond change) file
                                            |> Result.andThen (\forged -> run Config.CacheOn (Just forged) before)
                                            |> Result.map (\out -> ( Maybe.map ints out.bytes == Just (ints file), count "taken" out > 0 ))
                                    )
                        )
                    |> Expect.equal [ Ok ( True, False ), Ok ( True, False ), Ok ( True, False ), Ok ( False, True ) ]
        , test "format 12: the limit on the size of a type" <|
            \_ ->
                let
                    limits : Config.SpecLimits
                    limits =
                        Config.default.mono.limits

                    limitOf : Bytes -> Maybe Int
                    limitOf file =
                        Maybe.map .typeLimit (SpecState.parse file)

                    -- Of a run of the same program under another limit, with the file and from nothing: the limit in the file that it writes,
                    -- whether every spec was taken from the old file, and whether the new one is that of the run from nothing.
                    under : Int -> Result String ( Maybe Int, Bool, Bool )
                    under n =
                        Result.map2
                            (\warm clean -> ( Maybe.andThen limitOf warm.bytes, count "taken" warm == count "live" warm && count "taken" warm > 0, Maybe.map ints warm.bytes == Maybe.map ints clean.bytes ))
                            (fileOf twoSpecs |> Result.andThen (\file -> runLimited { limits | specTypeNodes = n } (Just file) twoSpecs))
                            (runLimited { limits | specTypeNodes = n } Nothing twoSpecs)
                in
                ( Result.map2 (\file same -> ( limitOf file, same.bytes == Nothing )) (fileOf twoSpecs) (fileOf twoSpecs |> Result.andThen (\file -> runLimited limits (Just file) twoSpecs))
                , -- A higher limit, two lower ones that no type of the program exceeds, and none.
                  List.map under [ limits.specTypeNodes + 1, limits.specTypeNodes - 1, 40, 0 ]
                )
                    |> Expect.equal
                        ( Ok ( Just limits.specTypeNodes, True )
                        , List.map (\n -> Ok ( Just n, True, True )) [ limits.specTypeNodes + 1, limits.specTypeNodes - 1, 40, 0 ]
                        )
        , test "a section is copied" <|
            \_ ->
                Result.map2
                    (\file clean ->
                        run Config.CacheOn (Just file) after
                            |> Result.map (\out -> ( Maybe.map ints out.bytes == Just (ints clean), count "copied" out > 0, count "copied" out < count "sections" out ))
                    )
                    (fileOf before)
                    (fileOf after)
                    |> Result.andThen identity
                    |> Expect.equal (Ok ( True, True, True ))
        , test "a section with a spec that no write names" <|
            \_ ->
                Result.map3
                    (\file forged clean ->
                        Result.map2
                            (\out outForged -> ( Maybe.map ints outForged.bytes == Just (ints clean), count "copied" out - count "copied" outForged ))
                            (run Config.CacheOn (Just file) after)
                            (run Config.CacheOn (Just forged) after)
                    )
                    (fileOf before)
                    (fileOf before |> Result.andThen (forge "" unnamedSpec))
                    (fileOf after)
                    |> Result.andThen identity
                    |> Expect.equal (Ok ( True, 1 ))
        , test "verify: sections that would be copied" <|
            \_ ->
                fileOf before
                    |> Result.andThen (\file -> run Config.CacheVerify (Just file) after)
                    |> Result.map (\out -> ( count "sameSections" out > 0, count "staleSections" out ))
                    |> Expect.equal (Ok ( True, 0 ))
        , test "verify: a section that would be copied and is not the one made" <|
            \_ ->
                fileOf before
                    |> Result.andThen (forge "" (Tuple.mapFirst unusedString))
                    |> Result.map (\file -> failure (run Config.CacheVerify (Just file) after))
                    |> Expect.equal (Ok True)
        , test "verify: a stored name that is wrong" <|
            \_ ->
                [ \names -> { names | specs = List.map (\name -> { name | hash = Maybe.map ((+) 1) name.hash }) names.specs }
                , \names -> { names | members = List.map (Maybe.map (\token -> { token | hash = token.hash + 1 })) names.members }
                , \names -> { names | specs = List.map (\name -> { name | effects = not name.effects }) names.specs }
                , \names -> { names | specs = List.map (\name -> { name | home = Maybe.map (\_ -> otherHome name.home) name.hash }) names.specs }
                ]
                    |> List.map
                        (\change ->
                            fileOf before
                                |> Result.andThen (forge "eco/example/TestMod" (Tuple.mapSecond change))
                                |> Result.map (\file -> failure (run Config.CacheVerify (Just file) before))
                        )
                    |> Expect.equal [ Ok True, Ok True, Ok True, Ok True ]
        , test "names: made again" <|
            \_ ->
                Result.map4
                    (\file clean same edited ->
                        ( same.work.namesMade - unnamedIn file
                        , edited.work.namesMade > same.work.namesMade
                        , edited.work.namesMade < clean.work.namesMade
                        )
                    )
                    (fileOf before)
                    (run Config.CacheOn Nothing after)
                    (fileOf before |> Result.andThen (\file -> run Config.CacheOn (Just file) before))
                    (fileOf before |> Result.andThen (\file -> run Config.CacheOn (Just file) after))
                    |> Expect.equal (Ok ( 0, True, True ))
        , test "file: round trip" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            ( Maybe.map (SpecState.encode >> ints) (SpecState.parse file) == Just (ints file)
                            , sectionsOf file
                                |> List.map
                                    (\section ->
                                        (Maybe.map (SpecState.encodeSection >> ints) (SpecState.parseSection section.records) == Just (ints section.records))
                                            && (Maybe.map (StoredNames.encodeNames >> ints) (StoredNames.parseNames section.names) == Just (ints section.names))
                                    )
                                |> List.all identity
                            )
                        )
                    |> Expect.equal (Ok ( True, True ))
        , test "digests: stored with the file" <|
            \_ ->
                List.map
                    (\program ->
                        fileOf program
                            |> Result.map
                                (\file ->
                                    sectionsOf file
                                        |> List.map
                                            (\section ->
                                                case ( SpecState.parseSection section.records, StoredNames.parseNames section.names, SpecState.parseSaids section.said ) of
                                                    ( Just records, Just names, Just saids ) ->
                                                        ( ( saids == SpecState.saidsOf records names, List.length saids == List.length records.specs )
                                                        , ( saids == saidsBefore records names, section.recordsHash == Eco.Hash.bytes128 section.records, section.namesHash == Eco.Hash.bytes128 section.names )
                                                        )

                                                    _ ->
                                                        ( ( False, False ), ( False, False, False ) )
                                            )
                                        |> (\results -> ( List.length results > 1, List.all ((==) ( ( True, True ), ( True, True, True ) )) results ))
                                )
                    )
                    programs
                    |> Expect.equal (List.map (\_ -> Ok ( True, True )) programs)
        , test "digests: records copied and names made again" <|
            \_ ->
                let
                    -- The old file with other hashes in the tokens of the members of the section of `List`. From `before` to `changed` that
                    -- section keeps its records, and its row for the lambda in `testValue` rests on a definition that changed, so its names are
                    -- made again and are not the bytes that the old file has. Its digests must then be made again too.
                    otherTokens : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    otherTokens ( section, names ) =
                        ( section, { names | members = List.map (Maybe.map (\token -> { token | hash = token.hash + 1 })) names.members } )

                    hashesOf : Bytes -> Maybe ( String, String )
                    hashesOf file =
                        sectionsOf file
                            |> List.filter (\section -> section.home == "elm/core/List")
                            |> List.map (\section -> ( section.recordsHash, section.namesHash ))
                            |> List.head

                    forged : Result String Bytes
                    forged =
                        fileOf before |> Result.andThen (forge "elm/core/List" otherTokens)
                in
                Result.map3
                    (\old out clean ->
                        ( Maybe.map ints out.bytes == Just (ints clean)
                        , Maybe.map2 (\( r1, n1 ) ( r2, n2 ) -> ( r1 == r2, n1 /= n2 )) (hashesOf old) (hashesOf clean)
                        , count "copied" out > 0
                        )
                    )
                    forged
                    (forged |> Result.andThen (\file -> run Config.CacheOn (Just file) changed))
                    (fileOf changed)
                    |> Expect.equal (Ok ( True, Just ( True, True ), True ))
        , test "digests: what they depend on" <|
            \_ ->
                let
                    -- Each change must give other digests, and the same ones as before the files stored them.
                    variants : List ( String, ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names ) )
                    variants =
                        [ ( "unit", \( section, names ) -> ( section, { names | specs = List.map (\name -> { name | unit = Just 0 }) names.specs } ) )
                        , ( "token", \( section, names ) -> ( section, { names | members = List.map (\_ -> Just { hash = 77, unit = Nothing }) names.members } ) )
                        , ( "string", \( section, names ) -> ( { section | strings = List.map (\text -> text ++ "'") section.strings }, names ) )
                        , ( "row", \( section, names ) -> ( { section | rows = List.map (\(Codec.Row tag nums ss kids) -> Codec.Row tag (5 :: nums) ss kids) section.rows }, names ) )
                        , ( "key", \( section, names ) -> ( { section | specs = List.map (\spec -> { spec | key = ( 3, 4 ) }) section.specs, outside = List.map (\_ -> ( 5, 6 )) section.outside }, names ) )
                        , ( "lambdas", \( section, names ) -> ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | lambdas = body.lambdas + 1 }) spec.body }) section.specs }, names ) )
                        , ( "blob", \( section, names ) -> ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | blob = BE.encode (BE.sequence [ BE.bytes body.blob, BE.unsignedInt8 1 ]) }) spec.body }) section.specs }, names ) )
                        , ( "no record", \( section, names ) -> ( { section | specs = List.map (\spec -> { spec | body = Nothing }) section.specs }, names ) )
                        , ( "refs", \( section, names ) -> ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | refs = 0 :: body.refs }) spec.body }) section.specs }, names ) )
                        ]

                    sections : Bytes -> List ( SpecState.Section, StoredNames.Names )
                    sections file =
                        List.filterMap (\section -> Maybe.map2 Tuple.pair (SpecState.parseSection section.records) (StoredNames.parseNames section.names)) (sectionsOf file)

                    wrong : List ( SpecState.Section, StoredNames.Names ) -> List String
                    wrong parts =
                        List.filterMap
                            (\( what, change ) ->
                                let
                                    changed_ : List ( SpecState.Section, StoredNames.Names )
                                    changed_ =
                                        List.map change parts

                                    now : List (List ( Int, Int ))
                                    now =
                                        List.map (\( section, names ) -> SpecState.saidsOf section names) changed_
                                in
                                if now /= List.map (\( section, names ) -> saidsBefore section names) changed_ then
                                    Just (what ++ ": not the digests of before")

                                else if now == List.map (\( section, names ) -> SpecState.saidsOf section names) parts then
                                    Just (what ++ ": the digests stay")

                                else
                                    Nothing
                            )
                            variants
                in
                Result.map (sections >> wrong) (fileOf withType)
                    |> Expect.equal (Ok [])
        , test "changes: from the stored digests" <|
            \_ ->
                let
                    pairs : List ( Src.Module, Src.Module )
                    pairs =
                        List.concatMap (\a -> List.map (Tuple.pair a) programs) programs

                    compared : ( Src.Module, Src.Module ) -> Result String ( Bool, Bool )
                    compared ( a, b ) =
                        Result.map2
                            (\old new ->
                                case ( StateChanges.between old new, changesBefore old new ) of
                                    ( Just now, Just was ) ->
                                        ( shown now == shown was, now == StateChanges.noChanges )

                                    _ ->
                                        ( False, False )
                            )
                            (fileOf a)
                            (fileOf b)

                    results : List (Result String ( Bool, Bool ))
                    results =
                        List.map compared pairs
                in
                ( List.all (\r -> Result.map Tuple.first r == Ok True) results
                , List.length (List.filter (\r -> Result.map Tuple.second r == Ok False) results) >= List.length programs
                , List.map (\a -> Result.map Tuple.second (compared ( a, a ))) programs == List.map (\_ -> Ok True) programs
                )
                    |> Expect.equal ( True, True, True )
        , test "changes: after a run with the file" <|
            \_ ->
                Result.map3
                    (\old out clean ->
                        case out.bytes of
                            Just new ->
                                ( Maybe.map shown (StateChanges.between old new) == Maybe.map shown (changesBefore old clean)
                                , Maybe.map shown (StateChanges.between old new) /= Just (shown StateChanges.noChanges)
                                )

                            Nothing ->
                                ( False, False )
                    )
                    (fileOf before)
                    (fileOf before |> Result.andThen (\file -> run Config.CacheOn (Just file) after))
                    (fileOf after)
                    |> Expect.equal (Ok ( True, True ))
        , test "changes: a section without its digests" <|
            \_ ->
                let
                    without : Bytes -> Maybe Bytes
                    without file =
                        SpecState.parse file
                            |> Maybe.map
                                (\f ->
                                    SpecState.encode
                                        { f
                                            | sections =
                                                List.map (\section -> { section | said = BE.encode (BE.sequence []), recordsHash = "another" }) f.sections
                                        }
                                )
                in
                Result.map2
                    (\old new ->
                        ( StateChanges.between old new /= Nothing
                        , Maybe.andThen (\cut -> StateChanges.between old cut) (without new)
                        , Maybe.andThen (\cut -> StateChanges.between cut new) (without old)
                        )
                    )
                    (fileOf before)
                    (fileOf after)
                    |> Expect.equal (Ok ( True, Nothing, Nothing ))
        , test "changes: sections with the same hashes are not read" <|
            \_ ->
                let
                    -- The file with bytes in place of every section's records that are no records.
                    unreadable : (SpecState.FileSection -> String) -> Bytes -> Maybe Bytes
                    unreadable hashOf file =
                        SpecState.parse file
                            |> Maybe.map
                                (\f ->
                                    SpecState.encode
                                        { f
                                            | sections =
                                                List.map (\section -> { section | records = BE.encode (BE.unsignedInt8 255), recordsHash = hashOf section }) f.sections
                                        }
                                )
                in
                fileOf before
                    |> Result.map
                        (\file ->
                            ( Maybe.map2 StateChanges.between (unreadable .recordsHash file) (unreadable .recordsHash file)
                                |> Maybe.map (Maybe.map shown)
                            , Maybe.map2 StateChanges.between (unreadable .recordsHash file) (unreadable (\_ -> "another") file)
                            )
                        )
                    |> Expect.equal (Ok ( Just (Just (shown StateChanges.noChanges)), Just Nothing ))
        , test "file: sections" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            ( List.map .home (sectionsOf file) |> List.filter (\home -> List.member home [ "", "eco/example/TestMod" ])
                            , sectionsOf file
                                |> List.filterMap (\stored -> Maybe.map (\section -> ( stored.home, section.outside /= [] )) (SpecState.parseSection stored.records))
                                |> List.filter (\( home, _ ) -> home == "eco/example/TestMod")
                            )
                        )
                    |> Expect.equal (Ok ( [ "", "eco/example/TestMod" ], [ ( "eco/example/TestMod", True ) ] ))
        , test "file: two specs under one key" <|
            \_ ->
                fileOf before
                    |> Result.andThen
                        (\file ->
                            SpecState.parse file
                                |> Maybe.map (\f -> SpecState.encode { f | sections = f.sections ++ f.sections })
                                |> Result.fromMaybe "the file cannot be parsed"
                        )
                    |> Result.andThen (\file -> run Config.CacheOn (Just file) before)
                    |> Result.map (\out -> ( count "taken" out, count "duplicateKeys" out > 0 ))
                    |> Expect.equal (Ok ( 0, True ))
        , test "file: cut short" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            List.range 0 (Bytes.width file - 1)
                                |> List.filterMap (\n -> BD.decode (BD.bytes n) file)
                                -- A copy: on JavaScript a slice is a view on the whole file, which `BD.bytes` can read past.
                                |> List.map (\part -> BE.encode (BE.bytes part))
                                |> List.filterMap SpecState.parse
                                |> List.length
                        )
                    |> Expect.equal (Ok 0)
        , test "file: one byte changed" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            let
                                bytes : List Int
                                bytes =
                                    List.reverse (ints file)

                                places : List Int
                                places =
                                    List.filter (\at -> modBy (max 1 (Bytes.width file // 400)) at == 0) (List.range 0 (Bytes.width file - 1))

                                damaged : Int -> Bytes
                                damaged at =
                                    BE.encode
                                        (BE.sequence
                                            (List.indexedMap
                                                (\i byte ->
                                                    BE.unsignedInt8
                                                        (if i == at then
                                                            modBy 256 (byte + 129)

                                                         else
                                                            byte
                                                        )
                                                )
                                                bytes
                                            )
                                        )

                                -- Whether the file is read, and how many of its sections and names are.
                                read : Bytes -> ( Bool, Int )
                                read candidate =
                                    case SpecState.parse candidate of
                                        Nothing ->
                                            ( False, 0 )

                                        Just f ->
                                            ( True
                                            , List.length (List.filterMap (\section -> SpecState.parseSection section.records) f.sections)
                                                + List.length (List.filterMap (\section -> StoredNames.parseNames section.names) f.sections)
                                            )

                                results : List ( Bool, Int )
                                results =
                                    List.map (\at -> read (damaged at)) places
                            in
                            ( List.length results == List.length places && List.length places >= 100
                            , List.any (\( parsed, _ ) -> not parsed) results
                            , List.any (\( parsed, sections ) -> parsed && sections < Tuple.second (read file)) results
                            )
                        )
                    |> Expect.equal (Ok ( True, True, True ))
        , test "unreadable file" <|
            \_ ->
                Result.map2 (\out clean -> ( Maybe.map ints out.bytes == Just (ints clean), count "taken" out ))
                    (run Config.CacheOn (Just (BE.encode (BE.string "not a state file"))) before)
                    (fileOf before)
                    |> Expect.equal (Ok ( True, 0 ))
        , test "definitions: same artefact" <|
            \_ ->
                twice Config.CacheOn "one" before "one" before
                    |> Result.map (\( one, two ) -> ( ( count "computed" one > 0, one.definitions /= Nothing ), ( two.definitions == Nothing, count "computed" two ), count "taken" two == count "live" two ))
                    |> Expect.equal (Ok ( ( True, True ), ( True, 0 ), True ))
        , test "definitions: another artefact" <|
            \_ ->
                Result.map2
                    (\( _, two ) clean -> ( Maybe.map ints two.definitions == Maybe.map ints clean.definitions, count "computed" two > 0, Maybe.map ints two.bytes == Maybe.map ints clean.bytes ))
                    (twice Config.CacheOn "one" before "two" after)
                    (runWith { mode = Config.CacheOn, bytes = Nothing, artefact = "two", definitions = Nothing } after)
                    |> Expect.equal (Ok ( True, True, True ))
        , test "definitions: verify finds a hash that does not cover an edit" <|
            \_ ->
                -- `changed` under the artefact of `before`: what the file says of it is wrong.
                case twice Config.CacheVerify "one" before "one" changed of
                    Ok _ ->
                        Expect.fail "verify accepted the definitions of another program"

                    Err message ->
                        String.contains "MONO_044" message
                            |> Expect.equal True
        , test "program hash: an unused function" <|
            \_ ->
                twice Config.CacheOn "one" before "two" unused
                    |> Result.map (\( one, two ) -> ( one.program /= Nothing, two.program == one.program, two.bytes == Nothing ))
                    |> Expect.equal (Ok ( True, True, True ))
        , test "program hash: other programs" <|
            \_ ->
                Result.map3 (\one two three -> ( one.program == two.program, one.program == three.program ))
                    (run Config.CacheOn Nothing before)
                    (run Config.CacheOn Nothing (withFs [ lambdaExpr [ pVar "x" ] (intExpr 1) ]))
                    (run Config.CacheOn Nothing withType)
                    |> Expect.equal (Ok ( False, False ))
        , test "program hash: from nothing and with the files" <|
            \_ ->
                Result.map2 (\( _, two ) clean -> two.program == clean.program)
                    (twice Config.CacheOn "one" before "two" after)
                    (runWith { mode = Config.CacheOn, bytes = Nothing, artefact = "two", definitions = Nothing } after)
                    |> Expect.equal (Ok True)
        , test "nodes left in the file: a second run" <|
            \_ ->
                fileOf before
                    |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } before)
                    |> Result.map
                        (\ran ->
                            ( ( ran.output.bytes == Nothing, count "taken" ran.output == count "live" ran.output )
                            , ( count "nodesLeft" ran.output > 0, count "nodesLeft" ran.output == SpecState.leftCount ran.left, count "nodesInFile" ran.output >= count "nodesLeft" ran.output )
                            , List.length (List.filter (\specId -> SpecState.isLeft ran.left specId) (List.range 0 (specCount ran.graph - 1))) == SpecState.leftCount ran.left
                            )
                        )
                    |> Expect.equal (Ok ( ( True, True ), ( True, True, True ), True ))
        , test "nodes left in the file: in a loop that takes its work in another order, or with a check on" <|
            \_ ->
                let
                    config : Config.EcoConfig
                    config =
                        Pipeline.productionConfig

                    plain : Config.TestConfig
                    plain =
                        config.test

                    configs : List Config.EcoConfig
                    configs =
                        { config | test = { plain | staleCheck = True } }
                            :: List.map (\seed -> { config | test = { plain | shuffleSolver = True, shuffle = seed } }) [ 7, 1001, 1002, 1003 ]

                    pairs : List ( Src.Module, Src.Module )
                    pairs =
                        List.concatMap (\old -> List.map (Tuple.pair old) [ before, changed, twoSpecs, withNumber ]) [ before, changed, twoSpecs, withNumber ]
                in
                List.concatMap (\under -> List.filterMap (\( old, new ) -> leftDiffersUnder under old new) pairs) configs
                    |> Expect.equal []
        , test "nodes left in the file: how many" <|
            \_ ->
                let
                    counted : Src.Module -> Src.Module -> Result String (List Int)
                    counted old new =
                        fileOf old
                            |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } new)
                            |> Result.map (\ran -> List.map (\name -> count name ran.output) [ "live", "taken", "nodesInFile", "nodesReadForTypes", "nodesLeft" ])
                in
                [ counted before before, counted (withInner 1) (withInner 1), counted (withInner 1) (withInner 2), counted before changed ]
                    |> Expect.equal [ Ok [ 11, 11, 10, 0, 10 ], Ok [ 13, 13, 12, 0, 12 ], Ok [ 13, 12, 11, 4, 11 ], Ok [ 11, 10, 9, 2, 9 ] ]
        , test "nodes left in the file: the graph and the file of a run that reads every node" <|
            \_ ->
                List.concatMap (\old -> List.map (\new -> leftDiffers old new) programs) programs
                    |> List.filterMap identity
                    |> Expect.equal []
        , test "nodes left in the file: some are, and some are not" <|
            \_ ->
                List.concatMap (\old -> List.map (\new -> leftAndLive old new) programs) programs
                    |> List.foldl
                        (\found ( all, some, none ) ->
                            case found of
                                Ok ( left, live ) ->
                                    ( all + 1
                                    , if left > 0 && left < live then
                                        some + 1

                                      else
                                        some
                                    , if left == 0 then
                                        none + 1

                                      else
                                        none
                                    )

                                Err _ ->
                                    ( all, some, none )
                        )
                        ( 0, 0, 0 )
                    |> (\( all, some, none ) -> ( all, some > 20, none == 0 ))
                    |> Expect.equal ( 100, True, True )
        , test "nodes left in the file: without the word of the build none is" <|
            \_ ->
                fileOf before
                    |> Result.andThen (\file -> run Config.CacheOn (Just file) before)
                    |> Result.map (\out -> ( count "nodesLeft" out, count "nodesInFile" out, count "taken" out > 0 ))
                    |> Expect.equal (Ok ( 0, 0, True ))
        , test "nodes left in the file: a record with writes, or that a check concerns, is read at once" <|
            \_ ->
                let
                    leftWith : (SpecState.Body -> SpecState.Body) -> Result String ( Int, Bool )
                    leftWith change =
                        fileOf before
                            |> Result.andThen (flagged change)
                            |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } before)
                            |> Result.map (\ran -> ( SpecState.leftCount ran.left, count "taken" ran.output == count "live" ran.output ))
                in
                ( Result.map (\( left, taken ) -> ( left > 0, taken )) (leftWith identity)
                , leftWith (\body -> { body | concern = True })
                , leftWith (\body -> { body | writes = True })
                )
                    |> Expect.equal ( Ok ( True, True ), Ok ( 0, True ), Ok ( 0, True ) )
        , test "nodes left in the file: a node with a type variable is read at once" <|
            \_ ->
                -- The file has such a record, and a run that leaves nodes still reads it.
                fileOf withNumber
                    |> Result.andThen
                        (\file ->
                            Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } withNumber
                                |> Result.map
                                    (\ran ->
                                        ( ran.output.work.nodesClosed > 0
                                        , SpecState.leftCount ran.left > 0
                                        , SpecState.leftCount ran.left < count "live" ran.output
                                        )
                                    )
                        )
                    |> Expect.equal (Ok ( True, True, True ))
        , test "nodes left in the file: a node without meaning is found when its record is taken, or not until it is read" <|
            \_ ->
                let
                    -- The old file with a node that no decoder reads in every record of one section, whose nodes a run can leave. The
                    -- section is made again, so every hash of the file is right, and so are the hashes that say whether a record holds.
                    noNode : Bytes
                    noNode =
                        BE.encode (BE.unsignedInt8 255)

                    damage : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    damage ( section, names ) =
                        ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | blob = noNode }) spec.body }) section.specs }, names )

                    damaged : Result String Bytes
                    damaged =
                        fileOf before |> Result.andThen (forge "elm/core/Basics" damage)

                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    counts : SpecState.Output -> List Int
                    counts out =
                        List.map (\name -> count name out) [ "live", "taken", "nodesInFile", "nodesReadForTypes", "nodesLeft" ]
                in
                ( -- Whoever reads one of the nodes that were left gets an error: the reader of all, of some, and of one.
                  damaged
                    |> Result.andThen (\file -> Pipeline.runSolverLeaving (input file) before)
                    |> Result.map
                        (\ran ->
                            let
                                ids : List Int
                                ids =
                                    List.filter (SpecState.isLeft ran.left) (List.range 0 (specCount ran.graph - 1))
                            in
                            ( failed (SpecState.withAll ran.left ran.graph)
                            , failed (SpecState.readInto ids ( ran.left, ran.graph ))
                            , List.any (\specId -> failed (SpecState.nodeIn ran.left ran.graph specId)) ids
                            )
                        )
                , -- A run that reads each node when it takes the record finds this and writes the file of a build from nothing.
                  Result.map2 (\out clean -> ( Maybe.map ints out.bytes == Just (ints clean), count "taken" out ))
                    (damaged |> Result.andThen (\file -> run Config.CacheOn (Just file) before))
                    (fileOf before)
                , -- A run that leaves nodes takes every record, as it does with the file as it was, and has read none of the nodes without
                  -- meaning.
                  Result.map2 (\ran good -> ( counts ran.output == counts good.output, counts ran.output ))
                    (damaged |> Result.andThen (\file -> Pipeline.runSolverLeaving (input file) before))
                    (fileOf before |> Result.andThen (\file -> Pipeline.runSolverLeaving (input file) before))
                )
                    |> Expect.equal ( Ok ( True, True, True ), Ok ( True, 0 ), Ok ( True, [ 11, 11, 10, 0, 10 ] ) )
        , test "nodes left in the file: a run that comes upon a node without meaning after the loop starts again without the file" <|
            \_ ->
                let
                    -- In the first program a merge reads the nodes. In the second the section is made again, for a definition that is
                    -- not taken from the file, and the custom types of its other specs are read from their nodes. The nodes that are
                    -- read when their record is taken are as they were, so the loop itself finds nothing.
                    checked : String -> Src.Module -> Src.Module -> Result String ( Bool, Int )
                    checked home old new =
                        Result.map2
                            (\ran clean -> ( Maybe.map ints ran.output.bytes == Just (ints clean) && not (failed (SpecState.withAll ran.left ran.graph)), count "loopFailed" ran.output ))
                            (fileOf old
                                |> Result.andThen (forge home damage)
                                |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } new)
                            )
                            (fileOf new)

                    damage : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    damage ( section, names ) =
                        ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (whereLeft (\body -> { body | blob = BE.encode (BE.unsignedInt8 255) })) spec.body }) section.specs }, names )
                in
                [ checked "eco/example/TestMod" wraps wraps
                , checked "eco/example/TestMod" (withInner 1) (withInner 2)
                ]
                    |> Expect.equal (List.repeat 2 (Ok ( True, 1 )))
        , test "nodes left in the file: a record that names a string that its section does not have is not read as one with fewer" <|
            \_ ->
                let
                    damage : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    damage ( section, names ) =
                        ( { section | specs = List.map (\spec -> { spec | body = Maybe.map (whereLeft (\body -> { body | strings = 1000000 :: body.strings })) spec.body }) section.specs }, names )
                in
                fileOf before
                    |> Result.andThen (forge "eco/example/TestMod" damage)
                    |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } before)
                    |> Result.map2 (\clean ran -> ( Maybe.map ints ran.output.bytes == Just (ints clean), count "loopFailed" ran.output )) (fileOf before)
                    |> Expect.equal (Ok ( True, 1 ))
        , test "file: the flags of a record" <|
            \_ ->
                let
                    flags : Bytes -> List ( Bool, Bool )
                    flags file =
                        sectionsOf file
                            |> List.filterMap (.records >> SpecState.parseSection)
                            |> List.concatMap .specs
                            |> List.filterMap .body
                            |> List.map (\body -> ( body.writes, body.concern ))
                in
                fileOf before
                    |> Result.andThen
                        (\file ->
                            Result.map2
                                (\concerned written ->
                                    ( List.all (\( _, concern ) -> not concern) (flags file) && not (List.isEmpty (flags file))
                                    , ( List.all Tuple.second (flags concerned), List.map Tuple.first (flags concerned) == List.map Tuple.first (flags file) )
                                    , ( List.all Tuple.first (flags written), List.map Tuple.second (flags written) == List.map Tuple.second (flags file) )
                                    )
                                )
                                (flagged (\body -> { body | concern = True }) file)
                                (flagged (\body -> { body | writes = True }) file)
                        )
                    |> Expect.equal (Ok ( True, ( True, True ), ( True, True ) ))
        , test "on demand: only where nodes may stay" <|
            \_ ->
                fileOf before
                    |> Result.andThen
                        (\file ->
                            Result.map2 (\leaving reading -> ( count "onDemand" leaving.output, count "onDemand" reading ))
                                (Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } changed)
                                (run Config.CacheOn (Just file) changed)
                        )
                    |> Expect.equal (Ok ( 1, 0 ))
        , test "on demand: when a file is read whole" <|
            \_ ->
                let
                    config : Config.EcoConfig
                    config =
                        Pipeline.productionConfig

                    plain : Config.TestConfig
                    plain =
                        config.test

                    limit : Int
                    limit =
                        config.mono.limits.specTypeNodes

                    lss : Config.LssConfig
                    lss =
                        config.mono.lss

                    limited : Int -> Config.EcoConfig
                    limited n =
                        let
                            mono : Config.MonoConfig
                            mono =
                                config.mono

                            limits : Config.SpecLimits
                            limits =
                                mono.limits
                        in
                        { config | mono = { mono | limits = { limits | specTypeNodes = n } } }

                    withLss : Config.LssConfig -> Config.EcoConfig
                    withLss changedLss =
                        let
                            mono : Config.MonoConfig
                            mono =
                                config.mono
                        in
                        { config | mono = { mono | lss = changedLss } }

                    otherImports : Bytes -> Result String Bytes
                    otherImports file =
                        case SpecState.parse file of
                            Just f ->
                                let
                                    basis : StoredNames.Basis
                                    basis =
                                        f.basis
                                in
                                Ok (SpecState.encode { f | basis = { basis | imports = ( 1, 2 ) } })

                            Nothing ->
                                Err "the file cannot be parsed"

                    -- Of a run of `changed` under `second` with the file that a run of `before` under `first` writes: whether it filed on demand,
                    -- whether its loop ran again, and whether its file is that of a run from nothing.
                    ofRun : ( Config.EcoConfig, Bytes -> Result String Bytes, Config.EcoConfig ) -> Result String ( Int, Int, Bool )
                    ofRun ( first, change, second ) =
                        Result.map2
                            (\ran clean -> ( count "onDemand" ran.output, count "loopFailed" ran.output, Maybe.map ints ran.output.bytes == Maybe.map ints (Tuple.second clean).bytes ))
                            (Pipeline.runSolverWithStateIn first { mode = Config.CacheOn, bytes = Nothing, artefact = "", definitions = Nothing } before
                                |> Result.andThen (\( _, out ) -> Result.fromMaybe "no file" out.bytes)
                                |> Result.andThen change
                                |> Result.andThen (\file -> Pipeline.runSolverLeavingIn second { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } changed)
                            )
                            (Pipeline.runSolverWithStateIn second { mode = Config.CacheOn, bytes = Nothing, artefact = "", definitions = Nothing } changed)
                in
                ( List.map ofRun
                    [ ( config, Ok, config )
                    , ( config, Ok, limited (limit + 1) )
                    , ( config, Ok, limited 0 )
                    , ( limited 0, Ok, limited 0 )
                    ]
                , List.map ofRun
                    [ ( config, Ok, limited (limit - 1) )
                    , ( limited 0, Ok, config )
                    , ( config, Ok, { config | test = { plain | staleCheck = True } } )
                    , ( config, Ok, { config | test = { plain | shuffleSolver = True, shuffle = 7 } } )
                    , ( withLss { lss | enabled = False }, Ok, withLss { lss | enabled = False } )
                    , ( config, otherImports, config )
                    ]
                )
                    |> Expect.equal ( List.repeat 4 (Ok ( 1, -1, True )), List.repeat 6 (Ok ( 0, -1, True )) )
        , test "on demand: what is filed, and when" <|
            \_ ->
                let
                    -- Of a run: whether its loop ended with the file, whether each spec filed by key had the type of the demand, whether a demand
                    -- filed one, whether the types of some stayed in the file, and whether each spec that could be left is in exactly one third.
                    ofPair : Src.Module -> Src.Module -> Result String { withFile : Bool, equal : Bool, byKey : Bool, writing : Bool, unnamed : Bool, stay : Bool, thirds : Bool }
                    ofPair old new =
                        fileOf old
                            |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } new) [ 0, 1, 2, 3 ])
                            |> Result.map
                                (\runs ->
                                    case List.map .output runs of
                                        none :: thirds ->
                                            { withFile = List.all (\out -> count "onDemand" out == 1 && count "loopFailed" out == -1) (none :: thirds)
                                            , equal = List.all (\out -> count "keyEqual" out == count "filedByKey" out) (none :: thirds)
                                            , byKey = count "filedByKey" none > 0
                                            , writing = count "filedForWriting" none > 0
                                            , unnamed = count "filedUnnamed" none > 0
                                            , stay = count "typesStay" none > 0
                                            , thirds = List.sum (List.map (\out -> count "filedAtLoad" out - count "filedAtLoad" none) thirds) == List.sum (List.map (\name -> count name none) [ "filedByKey", "filedForWriting", "filedUnnamed", "filedForMerge", "filedLate", "typesStay", "neverFiled" ])
                                            }

                                        [] ->
                                            { withFile = False, equal = False, byKey = False, writing = False, unnamed = False, stay = False, thirds = False }
                                )

                    howMany : (a -> Bool) -> List a -> Int
                    howMany holds items =
                        List.length (List.filter holds items)
                in
                mapAll (\( old, new ) -> ofPair old new) (List.concatMap (\old -> List.map (Tuple.pair old) programs) programs)
                    |> Result.map (\found -> ( ( List.length found, howMany .withFile found, howMany .equal found ), ( howMany .thirds found, ( howMany .byKey found > 10, howMany .stay found > 40 ), ( howMany .writing found > 40, howMany .unnamed found > 40 ) ) ))
                    |> Expect.equal (Ok ( ( 100, 100, 100 ), ( 100, ( True, True ), ( True, True ) ) ))
        , test "on demand: a key that is another type's refuses the file" <|
            \_ ->
                let
                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    -- The filing keys of the specs of `same` in a file.
                    keysOfSame : Bytes -> List ( Int, Int )
                    keysOfSame file =
                        sectionsOf file
                            |> List.filterMap (.records >> SpecState.parseSection)
                            |> List.concatMap
                                (\section ->
                                    List.filter (\spec -> Maybe.map Mono.toComparableGlobal (SpecState.globalOf (Array.fromList section.strings) spec.names) == Just (Mono.toComparableGlobal (Mono.Global (ModuleName.Canonical ( "eco", "example" ) "TestMod") "same"))) section.specs
                                )
                            |> List.map .key

                    -- The file of `sameOfList`, in which the spec of `same` says the key that `same` has at the type of `sameOfInt`.
                    clashing : Result String Bytes
                    clashing =
                        Result.map2 Tuple.pair (fileOf sameOfList) (fileOf sameOfInt)
                            |> Result.andThen
                                (\( old, new ) ->
                                    case ( keysOfSame old, keysOfSame new ) of
                                        ( [ there ], [ demanded ] ) ->
                                            if there == demanded then
                                                Err "the two specs of same have one key"

                                            else
                                                forge "eco/example/TestMod"
                                                    (\( section, names ) ->
                                                        ( { section
                                                            | specs =
                                                                List.map
                                                                    (\spec ->
                                                                        if spec.key == there then
                                                                            { spec | key = demanded }

                                                                        else
                                                                            spec
                                                                    )
                                                                    section.specs
                                                          }
                                                        , names
                                                        )
                                                    )
                                                    old

                                        found ->
                                            Err ("the specs of same: " ++ Debug.toString found)
                                )
                in
                -- With a third filed by force the spec with the forged key is filed when the demand comes, in one of the three runs.
                Result.map3
                    (\clean honest clashed ->
                        ( List.map (\ran -> ( count "onDemand" ran.output, count "loopFailed" ran.output )) honest
                        , List.map (\ran -> ( count "onDemand" ran.output, count "loopFailed" ran.output )) clashed
                        , List.map (\ran -> Maybe.map ints ran.output.bytes == Just (ints clean)) clashed
                        )
                    )
                    (fileOf sameOfInt)
                    (fileOf sameOfList |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced (input file) sameOfInt) [ 0, 1, 2, 3 ]))
                    (clashing |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced (input file) sameOfInt) [ 0, 1, 2, 3 ]))
                    |> Expect.equal (Ok ( List.repeat 4 ( 1, -1 ), List.repeat 4 ( -1, 1 ), List.repeat 4 True ))
        , test "on demand: a demand whose key has no stable parts, or a member on a cycle, names no spec" <|
            \_ ->
                let
                    holder : Mono.Global
                    holder =
                        Mono.Global (ModuleName.Canonical ( "eco", "example" ) "TestMod") "same"

                    -- Member 5 is an accessor function, 6 a lambda that captures itself, and 7 is not known. 8 and 9 are lambdas that have
                    -- in the signatures of what they capture one that cannot be read and one with a family that is not known.
                    keys : Engine.MonoKeys
                    keys =
                        let
                            off : Engine.MonoKeys
                            off =
                                Engine.disabledMonoKeys

                            lambda : String -> Engine.MemberKey
                            lambda signature =
                                Engine.KeyLambda (Engine.FamilyKey 1 (Engine.QualType (Mono.hashChild Mono.MInt)) 0) signature
                        in
                        { off
                            | enabled = True
                            , holders = Dict.fromList [ ( 1, "a lambda" ) ]
                            , keyOf = Dict.fromList [ ( 5, Engine.KeyAccessor "v" ), ( 6, lambda "f=[6]" ), ( 8, lambda "f" ), ( 9, lambda "f=[f77]" ), ( 10, lambda "f=[5]" ) ]
                        }

                    demanded : List Int -> ( Maybe ( Int, Int ), Engine.MonoKeys )
                    demanded members =
                        MonoKeys.demandKey Registry.emptyRegistry holder (Mono.mFunction (Mono.LSet members) [ Mono.MInt ] Mono.MInt) keys

                    -- The key that a spec filed under the same type gets.
                    filedKey : List Int -> ( Int, Int )
                    filedKey members =
                        case Registry.getOrCreateSpecIdExact holder (Mono.mFunction (Mono.LSet members) [ Mono.MInt ] Mono.MInt) Registry.emptyRegistry of
                            ( specId, registry, _ ) ->
                                Tuple.first (MonoKeys.specKey registry specId { keys | filing = Array.fromList [ Just (Mono.mFunction (Mono.LSet members) [ Mono.MInt ] Mono.MInt) ] })
                in
                ( List.map (\members -> Tuple.first (demanded members) == Just (filedKey members)) [ [], [ 5 ], [ 10 ], [ 5, 10 ] ]
                , List.map (\members -> Tuple.first (demanded members)) [ [ 6 ], [ 7 ], [ 8 ], [ 9 ], [ 5, 7 ] ]
                , List.map (\members -> Tuple.second (demanded members) == keys) [ [ 6 ], [ 7 ], [ 8 ], [ 9 ], [ 5, 7 ] ]
                )
                    |> Expect.equal ( List.repeat 4 True, List.repeat 5 Nothing, List.repeat 5 True )
        , describe "on demand: the check for polymorphic recursion, accepted" <|
            List.map
                (\( name, old, new ) ->
                    test name <|
                        \_ ->
                            Expect.equal
                                (Ok { sameMessage = True, message = False, sameFile = True, loopFailed = -1, wholeForCheck = 0, walked = True })
                                (Result.andThen (recursionRun 0 few new) (fileOf old))
                )
                finiteEdits
        , describe "on demand: the check for polymorphic recursion, accepted, answered twice" <|
            List.map
                (\( name, old, new ) ->
                    test name <|
                        \_ ->
                            Expect.equal
                                (Ok { sameMessage = True, message = False, sameFile = True, loopFailed = -1, wholeForCheck = 0, walked = True })
                                (Result.andThen (recursionRun 4096 few new) (fileOf old))
                )
                finiteEdits
        , describe "on demand: the check for polymorphic recursion, refused" <|
            List.map
                (\( name, old, new ) ->
                    test name <|
                        \_ ->
                            Expect.equal
                                (Ok [ ( True, True ), ( True, True ) ])
                                (fileOf old
                                    |> Result.andThen
                                        (\file ->
                                            Result.map2 (\a b -> [ a, b ])
                                                (Result.map (\r -> ( r.sameMessage, r.message )) (recursionRun 0 few new file))
                                                (Result.map (\r -> ( r.sameMessage, r.message )) (recursionRun 4096 few new file))
                                        )
                                )
                )
                endlessEdits
        , test "on demand: the check for polymorphic recursion, under each limit" <|
            \_ ->
                let
                    limits : Config.SpecLimits
                    limits =
                        Config.default.mono.limits

                    -- Whether both runs give what a run from nothing gives, and whether that is a message.
                    ofLimits : Config.SpecLimits -> Result String ( Bool, Bool )
                    ofLimits given =
                        Pipeline.runSolverWithStateAndLimits given { mode = Config.CacheOn, bytes = Nothing, artefact = "", definitions = Nothing } (countsOf "count" (List.take 1 fiveTypes))
                            |> Result.andThen (\( _, out ) -> Result.fromMaybe "no file" out.bytes)
                            |> Result.andThen
                                (\file ->
                                    Result.map2 (\a b -> ( a.sameMessage && a.sameFile && b.sameMessage && b.sameFile, a.message ))
                                        (recursionRun 0 given (countsOf "count" fiveTypes) file)
                                        (recursionRun 4096 given (countsOf "count" fiveTypes) file)
                                )

                    outcomes : (Int -> Config.SpecLimits) -> List Int -> ( Bool, List Bool )
                    outcomes with ns =
                        List.filterMap (\n -> Result.toMaybe (ofLimits (with n))) ns
                            |> List.unzip
                            |> Tuple.mapBoth (List.all identity) distinct

                    -- The outcomes in order, without repeats.
                    distinct : List Bool -> List Bool
                    distinct found =
                        List.foldl
                            (\b acc ->
                                if List.head acc == Just b then
                                    acc

                                else
                                    b :: acc
                            )
                            []
                            found
                            |> List.reverse
                in
                ( outcomes (\n -> { limits | specBreadth = n }) (List.range 1 8), outcomes (\n -> { limits | specTypeNodes = n }) (List.range 3 14) )
                    |> Expect.equal ( ( True, [ True, False ] ), ( True, [ True, False ] ) )
        , test "on demand: names that do not fit the rows refuse the file" <|
            \_ ->
                let
                    -- The old file in which the names of a section have among its custom types a row that is none.
                    wrong : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    wrong ( section, names ) =
                        ( section, { names | rows = names.rows ++ [ Codec.badRow ], customs = names.customs ++ [ List.length section.rows + List.length names.rows ] } )
                in
                Result.map3
                    (\clean whole lazy ->
                        ( ( Maybe.map ints whole.bytes == Just (ints clean), count "taken" whole )
                        , List.map (\ran -> ( Maybe.map ints ran.output.bytes == Just (ints clean), count "loopFailed" ran.output )) lazy
                        )
                    )
                    (fileOf changed)
                    (fileOf before |> Result.andThen (forge "elm/core/List" wrong) |> Result.andThen (\file -> run Config.CacheOn (Just file) changed))
                    (fileOf before |> Result.andThen (forge "elm/core/List" wrong) |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } changed) [ 0, 1, 2, 3 ]))
                    |> Expect.equal (Ok ( ( True, 0 ), List.repeat 4 ( True, 1 ) ))
        , test "on demand: a root whose record has no flag" <|
            \_ ->
                let
                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    flags : Bytes -> List Bool
                    flags file =
                        sectionsOf file
                            |> List.filterMap (.records >> SpecState.parseSection)
                            |> List.concatMap .specs
                            |> List.filterMap .body
                            |> List.map (\body -> body.writes || body.concern || body.open)
                in
                ( -- No record of the file has a flag, so no spec is filed at once for one, and the spec of `main` is filed for being a root.
                  Result.map (flags >> List.any identity) (fileOf (closedMain before))
                , -- After an edit of `testValue` its record does not hold, and it is filed for that.
                  List.map
                    (\new ->
                        fileOf (closedMain before)
                            |> Result.andThen (\file -> Pipeline.runSolverLeaving (input file) (closedMain new))
                            |> Result.map (\ran -> ( count "onDemand" ran.output, count "loopFailed" ran.output, count "filedAtLoad" ran.output ))
                    )
                    [ before, changed ]
                , List.map (\( old, new ) -> leftDiffers (closedMain old) (closedMain new)) [ ( before, before ), ( before, changed ), ( changed, before ), ( twoSpecs, after ) ]
                )
                    |> Expect.equal ( Ok False, [ Ok ( 1, -1, 1 ), Ok ( 1, -1, 2 ) ], List.repeat 4 Nothing )
        , test "on demand: the registry gets the type of a record that was taken before its spec was filed" <|
            \_ ->
                let
                    -- The old file in which the record of `List.length` says the type of the item of a spec of `List.map`. The whole of it
                    -- is no file of a build: the node says another type. Two runs that leave the node in the file go by the record, and
                    -- must make the same of it, whether they read the file whole or file on demand.
                    retyped : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    retyped ( section, names ) =
                        let
                            named : String -> SpecState.Stored -> Bool
                            named name spec =
                                Maybe.map Mono.toComparableGlobal (SpecState.globalOf (Array.fromList section.strings) spec.names)
                                    == Just (Mono.toComparableGlobal (Mono.Global (ModuleName.Canonical ( "elm", "core" ) "List") name))

                            other : Maybe Int
                            other =
                                List.filter (named "map") section.specs |> List.filterMap .body |> List.map .completed |> List.head
                        in
                        ( { section
                            | specs =
                                List.map
                                    (\spec ->
                                        case ( named "length" spec, other ) of
                                            ( True, Just completed ) ->
                                                { spec | body = Maybe.map (\body -> { body | completed = completed }) spec.body }

                                            _ ->
                                                spec
                                    )
                                    section.specs
                          }
                        , names
                        )

                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    limits : Config.SpecLimits
                    limits =
                        Pipeline.productionConfig.mono.limits

                    registry : Mono.MonoGraph -> List (Maybe ( Mono.Global, StableNode ))
                    registry (Mono.MonoGraph g) =
                        List.map (Maybe.map (Tuple.mapSecond (stableType g.lssMemberHashes g.registry))) (Array.toList g.registry.reverseMapping)

                    forged : Result String Bytes
                    forged =
                        fileOf before |> Result.andThen (forge "elm/core/List" retyped)
                in
                Result.map3
                    (\file whole lazy ->
                        ( Result.map (\made -> ints made /= ints file) forged
                        , ( count "onDemand" whole.output, count "nodesLeft" whole.output > 0 )
                        , List.map (\ran -> ( count "onDemand" ran.output, Result.map registry (SpecState.withAll ran.left ran.graph) == Ok (registry whole.graph) )) lazy
                        )
                    )
                    (fileOf before)
                    -- Under a lower limit on the size of a type than the file's, a run reads the file whole. It leaves nodes all the same.
                    (forged |> Result.andThen (\file -> Pipeline.runSolverLeavingWith 0 { limits | specTypeNodes = limits.specTypeNodes - 1 } (input file) before))
                    (forged |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced (input file) before) [ 0, 1, 2, 3 ]))
                    |> Expect.equal (Ok ( Ok True, ( 0, True ), List.repeat 4 ( 1, True ) ))
        , test "on demand: a record with a row without meaning refuses the file when the loop has ended" <|
            \_ ->
                let
                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    -- The old file with one more row in a section, which has no meaning in any run, and which every record of the section names.
                    damage : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    damage ( section, names ) =
                        ( { section
                            | rows = section.rows ++ [ Codec.badRow ]
                            , specs = List.map (\spec -> { spec | body = Maybe.map (\body -> { body | rows = body.rows ++ [ List.length section.rows ] }) spec.body }) section.specs
                          }
                        , names
                        )

                    damaged : Result String Bytes
                    damaged =
                        fileOf before |> Result.andThen (forge "elm/core/List" damage)
                in
                Result.map3
                    (\clean whole lazy ->
                        ( -- A run that reads every row at the start finds that the records do not hold, and translates their specs.
                          ( Maybe.map ints whole.bytes == Just (ints clean), count "taken" whole < count "records" whole )
                        , -- A run that files on demand has taken the records by then. It runs its loop again without the file.
                          List.map (\ran -> ( Maybe.map ints ran.output.bytes == Just (ints clean), count "loopFailed" ran.output )) lazy
                        )
                    )
                    (fileOf before)
                    (damaged |> Result.andThen (\file -> run Config.CacheOn (Just file) before))
                    (damaged |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced (input file) before) [ 0, 1, 2, 3 ]))
                    -- With a third filed by force the row is read at the start for one record, and then no record of the section holds.
                    |> Expect.equal (Ok ( ( True, True ), [ ( True, 1 ), ( True, -1 ), ( True, -1 ), ( True, -1 ) ] ))
        , test "on demand: two specs of the file that are one spec of the run refuse the file" <|
            \_ ->
                let
                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    -- The old file in which the second spec of `List.map` is filed with the type of the first. Their keys are two still.
                    asOne : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    asOne ( section, names ) =
                        let
                            isMap : SpecState.Stored -> Bool
                            isMap spec =
                                Maybe.map Mono.toComparableGlobal (SpecState.globalOf (Array.fromList section.strings) spec.names)
                                    == Just (Mono.toComparableGlobal (Mono.Global (ModuleName.Canonical ( "elm", "core" ) "List") "map"))
                        in
                        case List.map .filing (List.filter isMap section.specs) of
                            [ first, second ] ->
                                ( { section
                                    | specs =
                                        List.map
                                            (\spec ->
                                                if isMap spec && spec.filing == second then
                                                    { spec | filing = first }

                                                else
                                                    spec
                                            )
                                            section.specs
                                  }
                                , names
                                )

                            _ ->
                                ( section, names )

                    forged : Result String Bytes
                    forged =
                        fileOf before |> Result.andThen (forge "elm/core/List" asOne)
                in
                Result.map4
                    (\clean file whole lazy ->
                        ( ints file /= ints clean
                        , -- A run that files every spec at the start finds it there, and does not use the file.
                          ( Maybe.map ints whole.bytes == Just (ints clean), count "taken" whole )
                        , -- A run that files on demand finds it when the loop has ended, or at the start when a third is filed by force.
                          ( List.map (\ran -> Maybe.map ints ran.output.bytes == Just (ints clean)) lazy, List.map (\ran -> count "loopFailed" ran.output) lazy |> List.member 1 )
                        )
                    )
                    (fileOf before)
                    forged
                    (forged |> Result.andThen (\file -> run Config.CacheOn (Just file) before))
                    (forged |> Result.andThen (\file -> mapAll (\forced -> Pipeline.runSolverForcing forced (input file) before) [ 0, 1, 2, 3 ]))
                    |> Expect.equal (Ok ( True, ( True, 0 ), ( List.repeat 4 True, True ) ))
        , test "types left in the file: what the file does not say of a spec is made" <|
            \_ ->
                let
                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    -- The file as if no spec had been in the graph of the build that made it: it does not say which module their code belongs to.
                    dropped : Bytes -> Result String Bytes
                    dropped file =
                        List.foldl
                            (\home -> Result.andThen (forge home (Tuple.mapSecond (\names -> { names | specs = List.map (\name -> { name | fate = StoredNames.Dropped, unit = Nothing }) names.specs }))))
                            (Ok file)
                            (List.map .home (sectionsOf file))

                    -- The file of a build in which the modules had other imports.
                    otherImports : Bytes -> Result String Bytes
                    otherImports file =
                        case SpecState.parse file of
                            Just ({ basis } as f) ->
                                Ok (SpecState.encode { f | basis = { basis | imports = ( 1, 2 ) } })

                            Nothing ->
                                Err "the file cannot be parsed"

                    of_ : (Bytes -> Result String Bytes) -> Src.Module -> Result String ( Maybe String, ( Int, Int ) )
                    of_ change program =
                        fileOf program
                            |> Result.andThen change
                            |> Result.andThen
                                (\file ->
                                    Result.map (\ran -> ( leftDiffersWith Pipeline.productionConfig file program, ( count "typesStay" ran.output, unitsIn ran.graph ) ))
                                        (Pipeline.runSolverLeaving (input file) program)
                                )

                    unitsIn : Mono.MonoGraph -> Int
                    unitsIn (Mono.MonoGraph g) =
                        Dict.size g.registry.unitModules

                    seen : List ( Maybe String, ( Int, Int ) ) -> { differ : List String, stay : Bool, units : Bool }
                    seen found =
                        { differ = List.filterMap Tuple.first found
                        , stay = List.any (\( _, ( stay, _ ) ) -> stay > 0) found
                        , units = List.any (\( _, ( _, units ) ) -> units > 0) found
                        }
                in
                List.map (\change -> Result.map seen (mapAll (of_ change) programs)) [ Ok, dropped, otherImports ]
                    |> Expect.equal
                        [ Ok { differ = [], stay = True, units = True }
                        , Ok { differ = [], stay = False, units = True }
                        , Ok { differ = [], stay = False, units = True }
                        ]
        , test "on demand: specs that merge, in a section that stays as it is" <|
            \_ ->
                let
                    -- How many specs of a file were merged into another.
                    merged : Bytes -> Int
                    merged file =
                        sectionsOf file
                            |> List.filterMap (.names >> StoredNames.parseNames)
                            |> List.concatMap .specs
                            |> List.filter (\name -> name.fate == StoredNames.Merged)
                            |> List.length

                    input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
                    input file =
                        { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

                    production : Config.EcoConfig
                    production =
                        Pipeline.productionConfig

                    -- Without stable names there are no hashes, and the merge compares every row.
                    unnamed : Config.EcoConfig
                    unnamed =
                        let
                            names : Config.NamesConfig
                            names =
                                production.names
                        in
                        { production | names = { names | stable = False } }
                in
                fileOf wraps
                    |> Result.andThen
                        (\file ->
                            Pipeline.runSolverForcing 0 (input file) wraps
                                |> Result.map (\ran -> ( merged file, count "filedForMerge" ran.output > 0, count "loopFailed" ran.output ))
                        )
                    |> Result.map (\found -> ( found, leftDiffers wraps wraps, leftDiffersUnder unnamed wraps wraps ))
                    |> Expect.equal (Ok ( ( 1, True, -1 ), Nothing, Nothing ))
        , test "on demand: a set that is filled in from a closure whose record is in the file" <|
            \_ ->
                let
                    home : String
                    home =
                        "eco/example/TestMod"

                    called : String -> SpecState.Section -> SpecState.Stored -> Bool
                    called name section spec =
                        Maybe.map Mono.toComparableGlobal (SpecState.globalOf (Array.fromList section.strings) spec.names)
                            == Just (Mono.toComparableGlobal (Mono.Global (ModuleName.Canonical ( "eco", "example" ) "TestMod") name))

                    -- The old file in which the arrow that the parameter of `applyTwice` returns has a set variable where the loop had found a
                    -- set, and in which the spec has no hash of a name, as after a loop that did not find it. The section gets three rows.
                    opened : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    opened ( section, names ) =
                        let
                            rowAt : Int -> Maybe Codec.Row
                            rowAt i =
                                List.head (List.drop i section.rows)

                            next : Int
                            next =
                                List.length section.rows

                            -- The type of `applyTwice`, its first parameter and what that returns, with the rows in front of the types.
                            arrows : Maybe ( List Int, List Int, List Int )
                            arrows =
                                List.filter (called "applyTwice" section) section.specs
                                    |> List.filterMap .body
                                    |> List.head
                                    |> Maybe.andThen (\body -> arrowAt body.completed)
                                    |> Maybe.andThen
                                        (\whole ->
                                            List.head (List.drop 1 whole)
                                                |> Maybe.andThen arrowAt
                                                |> Maybe.andThen
                                                    (\param ->
                                                        List.head (List.drop 2 param)
                                                            |> Maybe.andThen typesOf
                                                            |> Maybe.map (\inner -> ( whole, param, inner ))
                                                    )
                                        )

                            -- The kids of an arrow with a set of one member.
                            arrowAt : Int -> Maybe (List Int)
                            arrowAt i =
                                case rowAt i of
                                    Just (Codec.Row 12 [ 2, 1 ] [] kids) ->
                                        Just kids

                                    _ ->
                                        Nothing

                            -- The argument and the result of an arrow with a set.
                            typesOf : Int -> Maybe (List Int)
                            typesOf i =
                                case rowAt i of
                                    Just (Codec.Row 12 [ 2, members ] [] kids) ->
                                        Just (List.drop members kids)

                                    _ ->
                                        Nothing
                        in
                        case ( arrows, names.rows ) of
                            ( Just ( member :: _ :: rest, paramMember :: paramArg :: _, innerTypes ), [] ) ->
                                ( { section
                                    | rows =
                                        section.rows
                                            ++ [ Codec.Row 12 [ 1, 1 ] [] innerTypes
                                               , Codec.Row 12 [ 2, 1 ] [] [ paramMember, paramArg, next ]
                                               , Codec.Row 12 [ 2, 1 ] [] (member :: (next + 1) :: rest)
                                               ]
                                    , specs =
                                        List.map
                                            (\spec ->
                                                if called "applyTwice" section spec then
                                                    { spec | body = Maybe.map (\body -> { body | completed = next + 2 }) spec.body }

                                                else
                                                    spec
                                            )
                                            section.specs
                                  }
                                , { names
                                    | specs =
                                        List.map2
                                            (\spec name ->
                                                if called "applyTwice" section spec then
                                                    { name | hash = Nothing }

                                                else
                                                    name
                                            )
                                            section.specs
                                            names.specs
                                  }
                                )

                            _ ->
                                ( section, names )

                    withoutTokens : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
                    withoutTokens ( section, names ) =
                        ( section, { names | members = List.map (\_ -> Nothing) names.members } )

                    -- For the types of `applyTwice` in a graph, whether the arrow that its parameter returns has a set with a member.
                    filled : Mono.MonoGraph -> List Bool
                    filled (Mono.MonoGraph g) =
                        Array.toList g.registry.reverseMapping
                            |> List.filterMap
                                (\entry ->
                                    case entry of
                                        Just ( Mono.Global _ "applyTwice", Mono.MFunction _ (param :: _) _ ) ->
                                            case Hash.value param of
                                                Mono.MFunction _ _ result ->
                                                    case Hash.value result of
                                                        Mono.MFunction (Mono.LSet (_ :: _)) _ _ ->
                                                            Just True

                                                        _ ->
                                                            Just False

                                                _ ->
                                                    Just False

                                        _ ->
                                            Nothing
                                )

                    checked : (( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )) -> Result String ( List Bool, Bool, Maybe String )
                    checked change =
                        fileOf adders
                            |> Result.andThen (forge home (opened >> change))
                            |> Result.andThen
                                (\file ->
                                    Pipeline.runSolverForcing 0 { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } adders
                                        |> Result.map
                                            (\ran ->
                                                ( filled ran.graph
                                                , Maybe.map ints (Just file) /= Maybe.map ints (Result.toMaybe (fileOf adders)) && count "filedUnnamed" ran.output > 0 && count "loopFailed" ran.output == -1
                                                , leftDiffersWith Pipeline.productionConfig file adders
                                                )
                                            )
                                )
                in
                -- With the hashes in the tokens the rows are found by them, and without a token every row of a member is read.
                [ checked identity, checked withoutTokens ]
                    |> Expect.equal (List.repeat 2 (Ok ( [ True ], True, Nothing )))
        , test "on demand: the limit on the specializations of a global counts those that are not filed" <|
            \_ ->
                let
                    limits : Config.SpecLimits
                    limits =
                        Pipeline.productionConfig.mono.limits

                    one : Config.SpecLimits
                    one =
                        { limits | specBreadth = 1 }
                in
                fileOf (throughMid 0)
                    |> Result.map
                        (\file ->
                            ( messageOf (runLimited one Nothing (throughMid 1))
                            , messageOf (Pipeline.runSolverLeavingWith 0 one { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } (throughMid 1))
                            )
                        )
                    |> Result.map (\( clean, warm ) -> ( clean == warm, Maybe.map (String.contains "same") clean ))
                    |> Expect.equal (Ok ( True, Just True ))
        ]


{-| Monomorphizes `program` with the state file in the given mode and the bytes of
an earlier file, if any, and returns what the run gives back about the file.
-}
run : Config.UnitCache -> Maybe Bytes -> Src.Module -> Result String SpecState.Output
run mode bytes program =
    runWith { mode = mode, bytes = bytes, artefact = "", definitions = Nothing } program


runWith : { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes } -> Src.Module -> Result String SpecState.Output
runWith input program =
    Pipeline.runSolverWithState input program
        |> Result.map Tuple.second


{-| `run` with the file used, under the watchdog limits given.
-}
runLimited : Config.SpecLimits -> Maybe Bytes -> Src.Module -> Result String SpecState.Output
runLimited limits bytes program =
    Pipeline.runSolverWithStateAndLimits limits { mode = Config.CacheOn, bytes = bytes, artefact = "", definitions = Nothing } program
        |> Result.map Tuple.second


messageOf : Result String a -> Maybe String
messageOf result =
    case result of
        Ok _ ->
            Nothing

        Err message ->
            Just message


{-| Tells whether a run failed because of its state file.
-}
failure : Result String a -> Bool
failure result =
    case result of
        Ok _ ->
            False

        Err message ->
            String.contains "MONO_043" message


{-| Returns the sections of a file, or none if it cannot be parsed.
-}
sectionsOf : Bytes -> List SpecState.FileSection
sectionsOf file =
    Maybe.withDefault [] (Maybe.map .sections (SpecState.parse file))


{-| Returns the file with the section of `home` and its names changed by `change`. It is an
error when the file has no such section.
-}
forge : String -> (( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )) -> Bytes -> Result String Bytes
forge home change file =
    let
        changedSection : SpecState.FileSection -> SpecState.FileSection
        changedSection stored =
            case ( stored.home == home, SpecState.parseSection stored.records, StoredNames.parseNames stored.names ) of
                ( True, Just section, Just names ) ->
                    case change ( section, names ) of
                        ( section1, names1 ) ->
                            SpecState.fileSectionOf stored.home section1 names1

                _ ->
                    stored
    in
    case SpecState.parse file of
        Just f ->
            if List.member home (List.map .home f.sections) then
                Ok (SpecState.encode { f | sections = List.map changedSection f.sections })

            else
                Err ("the file has no section of " ++ home)

        Nothing ->
            Err "the file cannot be parsed"


{-| Returns the file with every record changed by `change`.
-}
flagged : (SpecState.Body -> SpecState.Body) -> Bytes -> Result String Bytes
flagged change file =
    List.foldl
        (\home -> Result.andThen (forge home (\( section, names ) -> ( { section | specs = List.map (\spec -> { spec | body = Maybe.map change spec.body }) section.specs }, names ))))
        (Ok file)
        (List.map .home (sectionsOf file))


{-| The number of specializations that a graph has places for.
-}
specCount : Mono.MonoGraph -> Int
specCount (Mono.MonoGraph g) =
    Array.length g.nodes


{-| Changes a record only if its node can stay in the file: no flag of it has the node read when the record is taken.
-}
whereLeft : (SpecState.Body -> SpecState.Body) -> SpecState.Body -> SpecState.Body
whereLeft change body =
    if body.writes || body.concern || body.open then
        body

    else
        change body


failed : Result x a -> Bool
failed result =
    case result of
        Ok _ ->
            False

        Err _ ->
            True


{-| Runs `new` twice with the file of `old`: once so that every node that is taken is read at once, and once
so that nodes stay in the file. Returns what differs between the two, if anything does: the file written, the
nodes once those that were left are read, each alone (`SpecState.nodeIn`), one by one into the graph
(`SpecState.readInto`) or all at once (`SpecState.withAll`), and the rest of the graph. It also says when
the graph with nodes left does not say rightly which nodes it has.
-}
leftDiffers : Src.Module -> Src.Module -> Maybe String
leftDiffers =
    leftDiffersUnder Pipeline.productionConfig


{-| `leftDiffers` with the runs of `new` under the given configuration.
-}
leftDiffersUnder : Config.EcoConfig -> Src.Module -> Src.Module -> Maybe String
leftDiffersUnder config old new =
    case fileOf old of
        Ok file ->
            leftDiffersWith config file new

        Err message ->
            Just message


{-| `leftDiffersUnder` for the runs of a program with the given file.
-}
leftDiffersWith : Config.EcoConfig -> Bytes -> Src.Module -> Maybe String
leftDiffersWith config oldFile new =
    let
        input : Bytes -> { mode : Config.UnitCache, bytes : Maybe Bytes, artefact : String, definitions : Maybe Bytes }
        input file =
            { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing }

        differs : ( Mono.MonoGraph, SpecState.Output ) -> { graph : Mono.MonoGraph, left : SpecState.Left, output : SpecState.Output } -> Maybe String
        differs whole ran =
            case
                Result.map2 (differsIn whole ran)
                    (SpecState.withAll ran.left ran.graph)
                    (List.foldl (\specId -> Result.andThen (SpecState.readInto [ specId ])) (Ok ( ran.left, ran.graph )) (List.range 0 (specCount ran.graph - 1)) |> Result.map Tuple.second)
            of
                Ok found ->
                    found

                Err message ->
                    Just message

        differsIn : ( Mono.MonoGraph, SpecState.Output ) -> { graph : Mono.MonoGraph, left : SpecState.Left, output : SpecState.Output } -> Mono.MonoGraph -> Mono.MonoGraph -> Maybe String
        differsIn ( Mono.MonoGraph whole, wholeOut ) ran (Mono.MonoGraph all) (Mono.MonoGraph oneByOne) =
            let
                (Mono.MonoGraph partial) =
                    ran.graph

                -- A node of the run that reads everything, and one of the run that leaves nodes, as the codec writes them.
                wn : Maybe Mono.MonoNode -> Maybe StableNode
                wn =
                    Maybe.map (stableNode whole.lssMemberHashes whole.registry)

                pn : Maybe Mono.MonoNode -> Maybe StableNode
                pn =
                    Maybe.map (stableNode partial.lssMemberHashes partial.registry)

                plain : List ( String, Int ) -> List ( String, Int )
                plain =
                    List.filter (\( name, _ ) -> not (String.startsWith "nodes" name || List.member name demandCounts))

                ids : List Int
                ids =
                    List.range 0 (Array.length whole.nodes - 1)

                at : Int -> Array (Maybe a) -> Maybe a
                at specId items =
                    Array.get specId items |> Maybe.andThen identity

                typesOf g =
                    List.map (Maybe.map (Tuple.mapSecond (stableType g.lssMemberHashes g.registry))) (Array.toList g.registry.reverseMapping)

                sameShapes a b =
                    (Mono.layoutMapSize a == Mono.layoutMapSize b)
                        && Mono.layoutMapFoldl (\tipe shapes same -> same && (Maybe.map List.length (Mono.layoutMapGet tipe b) == Just (List.length shapes))) True a

                -- Two runs give a member other numbers, so each is known by the hash of its key.
                namesOfMembers g =
                    Set.fromList (Dict.values g.lssMemberHashes)

                byName g table =
                    Dict.foldl (\member item acc -> Dict.insert (Maybe.withDefault -1 (Dict.get member g.lssMemberHashes)) item acc) Dict.empty table

                -- A type that the graph does not have is that of a spec whose node it does not have either.
                registrySaysRightly : Int -> Bool
                registrySaysRightly specId =
                    case ( Registry.entryAt specId partial.registry, at specId whole.registry.reverseMapping ) of
                        ( Registry.Filed global tipe, Just ( wholeGlobal, wholeType ) ) ->
                            (global == wholeGlobal) && (stableType partial.lssMemberHashes partial.registry tipe == stableType whole.lssMemberHashes whole.registry wholeType)

                        ( Registry.Unfiled global, Just ( wholeGlobal, _ ) ) ->
                            (global == wholeGlobal) && SpecState.isLeft ran.left specId

                        ( Registry.NoSpec, Nothing ) ->
                            True

                        _ ->
                            False

                settled : Mono.HomeType -> Mono.HomeType
                settled home =
                    case home of
                        Mono.Unfixed ->
                            Mono.Unfixed

                        Mono.Parts parts ->
                            Mono.Parts (List.map (\part -> { arrow = part.arrow, declaredArrow = part.declaredArrow, vars = Set.fromList part.vars }) (LambdaFacts.renumbered parts))

                saysRightly : Int -> Bool
                saysRightly specId =
                    if SpecState.isLeft ran.left specId then
                        at specId partial.nodes == Nothing && not (Loaded.isLoaded specId partial.loaded) && at specId whole.nodes /= Nothing

                    else
                        pn (at specId partial.nodes) == wn (at specId whole.nodes) && (Loaded.isLoaded specId partial.loaded == (at specId partial.nodes /= Nothing) || SpecState.leftCount ran.left == 0)
            in
            firstOf
                [ ( "the file written", Maybe.map ints ran.output.bytes /= Maybe.map ints wholeOut.bytes )
                , ( "the program hash", ran.output.program /= wholeOut.program )
                , ( "the nodes, all read", List.map pn (Array.toList all.nodes) /= List.map wn (Array.toList whole.nodes) )
                , ( "the nodes, each read alone", List.any (\specId -> Result.map pn (SpecState.nodeIn ran.left ran.graph specId) /= Ok (wn (at specId whole.nodes))) ids )
                , ( "the nodes, read one by one", List.map pn (Array.toList oneByOne.nodes) /= List.map wn (Array.toList whole.nodes) )
                , ( "what is loaded once all are read", Loaded.loadedSpecs all.loaded /= Nothing )
                , ( "what is loaded once each is read", List.any (\specId -> Loaded.isLoaded specId oneByOne.loaded /= (at specId whole.nodes /= Nothing)) ids && SpecState.leftCount ran.left > 0 )
                , ( "which nodes the graph has", not (List.all saysRightly ids) )
                , ( "the registry"
                  , not (List.all registrySaysRightly ids)
                        || (List.length ids /= Registry.size partial.registry)
                        || (partial.registry.symbols /= whole.registry.symbols)
                  )
                , ( "the registry, once all is read", typesOf all /= typesOf whole )
                , ( "the registry, once each is read", typesOf oneByOne /= typesOf whole )
                , ( "the home types", Dict.map (\_ -> settled) partial.lambdaFacts.homeTypes /= Dict.map (\_ -> settled) whole.lambdaFacts.homeTypes )
                , ( "the constructor shapes", not (sameShapes partial.ctorShapes whole.ctorShapes) )
                , ( "the names of the members", namesOfMembers partial /= namesOfMembers whole )
                , ( "the origins of the members", byName partial partial.lssMemberOrigins /= byName whole whole.lssMemberOrigins )
                , ( "the modules of the specs", partial.registry.unitModules /= whole.registry.unitModules )
                , ( "the modules of the lambdas", byName partial partial.lambdaFacts.unitModules /= byName whole whole.lambdaFacts.unitModules )
                , ( "the call edges", partial.callEdges /= whole.callEdges )
                , ( "the number of closures", partial.nextLambdaIndex /= whole.nextLambdaIndex )
                , ( "the counts", plain ran.output.counts /= plain wholeOut.counts )
                ]

        forcing : Bytes -> ( Mono.MonoGraph, SpecState.Output ) -> Int -> Result String (Maybe String)
        forcing file whole forced =
            let
                test : Config.TestConfig
                test =
                    config.test
            in
            Pipeline.runSolverLeavingIn { config | test = { test | loopCheck = test.loopCheck + 1024 * forced } } (input file) new
                |> Result.map (differs whole >> Maybe.map (\what -> what ++ ", with the third " ++ String.fromInt forced ++ " filed by force"))
    in
    case Result.andThen (\whole -> mapAll (forcing oldFile whole) [ 0, 1, 2, 3 ]) (Pipeline.runSolverWithStateIn config (input oldFile) new) of
        Ok found ->
            List.head (List.filterMap identity found)

        Err message ->
            Just message


{-| The names of the counts that say how much of a file a run filed by demand (`SpecState.demandCounts`).
-}
demandCounts : List String
demandCounts =
    [ "onDemand", "rowsOpened", "rowsImported", "filedAtLoad", "filedByKey", "keyEqual", "filedForWriting", "filedUnnamed", "filedForMerge", "filedLate", "typesStay", "typesLeft", "neverFiled", "wholeForCheck", "recursionAsked", "recursionWalked" ]


{-| Returns the results of `f` for each item, or the first error.
-}
mapAll : (a -> Result e b) -> List a -> Result e (List b)
mapAll f items =
    List.foldr (\item -> Result.map2 (::) (f item)) (Ok []) items


{-| A node or a type as the codec writes it from a finished graph: what it names, its bytes, and the rows and
strings that those index. A member of a lambda set is written by the hash of its key and a type variable as
the one that stands for all, so two graphs that differ only in the numbers of members and variables give the
same.
-}
type alias StableNode =
    ( ( List Int, List Int, List Int ), ( List Int, List Int, List Int ), ( List Codec.Row, List String ) )


{-| Writes a node of a graph, given the hashes of the graph's members and its registry.
-}
stableNode : Dict Int Int -> Mono.SpecializationRegistry -> Mono.MonoNode -> StableNode
stableNode memberHashes registry node =
    stable registry (Codec.nodeE { reg = registry, sources = Kv.empty, classes = Dict.empty, memberHashes = Just memberHashes } node)


{-| Writes a type of a graph, as `stableNode` writes a node.
-}
stableType : Dict Int Int -> Mono.SpecializationRegistry -> Mono.MonoType -> StableNode
stableType memberHashes registry tipe =
    stable registry (Codec.typeE { reg = registry, sources = Kv.empty, classes = Dict.empty, memberHashes = Just memberHashes } tipe)


stable : Mono.SpecializationRegistry -> (Codec.Acc -> Codec.Acc) -> StableNode
stable registry write =
    let
        disabled : Engine.MonoKeys
        disabled =
            Engine.disabledMonoKeys
    in
    case Codec.encodeWith write (Codec.emptyTables { disabled | holders = registry.lambdaPlaces }) of
        ( item, tables ) ->
            ( ( item.rows, item.strings, item.specs ), ( item.refs, item.uids, ints item.blob ), ( tables.rows, tables.strings ) )


{-| Returns the first name whose flag is set.
-}
firstOf : List ( String, Bool ) -> Maybe String
firstOf found =
    List.head
        (List.filterMap
            (\( what, is ) ->
                if is then
                    Just what

                else
                    Nothing
            )
            found
        )


{-| Runs `new` with the file of `old` so that nodes stay in the file, and returns how many did, with the
number of live specializations.
-}
leftAndLive : Src.Module -> Src.Module -> Result String ( Int, Int )
leftAndLive old new =
    fileOf old
        |> Result.andThen (\file -> Pipeline.runSolverLeaving { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } new)
        |> Result.map (\ran -> ( SpecState.leftCount ran.left, count "live" ran.output ))


{-| Adds a string that nothing uses to a section.
-}
unusedString : SpecState.Section -> SpecState.Section
unusedString section =
    { section | strings = section.strings ++ [ "a string that nothing uses" ] }


{-| Adds a spec without a record to the section of the accessors: the accessor of
another field, with the filing type of a spec that is there.
-}
unnamedSpec : ( SpecState.Section, StoredNames.Names ) -> ( SpecState.Section, StoredNames.Names )
unnamedSpec ( section, names ) =
    ( { section
        | strings = section.strings ++ [ "forgotten" ]
        , specs = section.specs ++ List.map (\spec -> { spec | names = [ List.length section.strings ], key = ( 1, 2 ), body = Nothing }) (List.take 1 section.specs)
      }
    , { names | specs = names.specs ++ List.take 1 names.specs }
    )


{-| Runs `program` from nothing and then again with the definitions file of the
first run, each with the hash of its artefact; returns both.
-}
twice : Config.UnitCache -> String -> Src.Module -> String -> Src.Module -> Result String ( SpecState.Output, SpecState.Output )
twice mode artefact1 program1 artefact2 program2 =
    runWith { mode = Config.CacheOn, bytes = Nothing, artefact = artefact1, definitions = Nothing } program1
        |> Result.andThen
            (\one ->
                runWith { mode = mode, bytes = one.bytes, artefact = artefact2, definitions = one.definitions } program2
                    |> Result.map (Tuple.pair one)
            )


{-| Returns the file that a run from nothing writes for `program`.
-}
fileOf : Src.Module -> Result String Bytes
fileOf program =
    run Config.CacheOn Nothing program
        |> Result.andThen (\out -> Result.fromMaybe "no file" out.bytes)


{-| Returns the count called `name` in a run's output, or -1 when the run did not
report it, so that a missing count is not read as 0.
-}
count : String -> SpecState.Output -> Int
count name out =
    let
        counts : Dict String Int
        counts =
            Dict.fromList out.counts
    in
    Maybe.withDefault -1 (Dict.get name counts)


{-| Returns the bytes as a list, for comparing two files. The list is in reverse
order.
-}
ints : Bytes -> List Int
ints bytes =
    let
        step : ( Int, List Int ) -> BD.Decoder (BD.Step ( Int, List Int ) (List Int))
        step ( n, acc ) =
            if n == 0 then
                BD.succeed (BD.Done acc)

            else
                BD.map (\b -> BD.Loop ( n - 1, b :: acc )) BD.unsignedInt8
    in
    Maybe.withDefault [] (BD.decode (BD.loop ( Bytes.width bytes, [] ) step) bytes)



-- ====== PROGRAMS ======


{-| The source type `Int`.
-}
int : Src.Type
int =
    tType "Int" []


{-| `fs k = [ \x -> x + k, \x -> x * k ]`.
-}
fs : TypedDef
fs =
    { name = "fs"
    , args = [ pVar "k" ]
    , tipe = tLambda int (tType "List" [ tLambda int int ])
    , body =
        listExpr
            [ lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "k"))
            , lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "*" ) ] (varExpr "k"))
            ]
    }


{-| `hs m = [ \z -> z - m ]`.
-}
hs : TypedDef
hs =
    { name = "hs"
    , args = [ pVar "m" ]
    , tipe = tLambda int (tType "List" [ tLambda int int ])
    , body = listExpr [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "-" ) ] (varExpr "m")) ]
    }


{-| `vs n = List.length (List.map .v [ { v = n } ])`. The accessor function `.v`
is in a section of the file of its own.
-}
vs : TypedDef
vs =
    { name = "vs"
    , args = [ pVar "n" ]
    , tipe = tLambda int int
    , body =
        callExpr (qualVarExpr "List" "length")
            [ callExpr (qualVarExpr "List" "map") [ accessorExpr "v", listExpr [ recordExpr [ ( "v", varExpr "n" ) ] ] ] ]
    }


{-| Builds `List.length (List.map (\h -> h 1) (name y))`.
-}
applied : String -> Src.Expr
applied name =
    callExpr (qualVarExpr "List" "length")
        [ callExpr (qualVarExpr "List" "map") [ lambdaExpr [ pVar "h" ] (callExpr (varExpr "h") [ intExpr 1 ]), callExpr (varExpr name) [ varExpr "y" ] ] ]


{-| Builds `vs y + e`.
-}
plusVs : Src.Expr -> Src.Expr
plusVs e =
    binopsExpr [ ( callExpr (varExpr "vs") [ varExpr "y" ], "+" ) ] e


{-| The program before the edit: `fs`, `vs`, and a `testValue` that uses them.
-}
before : Src.Module
before =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (applied "fs") }
        ]


{-| A program with two specs of one global: an identity function at two types.
-}
twoSpecs : Src.Module
twoSpecs =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "same", args = [ pVar "x" ], tipe = tLambda (tVar "a") (tVar "a"), body = varExpr "x" }
        , fs
        , vs
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = plusVs (callExpr (varExpr "same") [ callExpr (callExpr (varExpr "same") [ lambdaExpr [ pVar "z" ] (varExpr "z") ]) [ varExpr "y" ] ])
          }
        ]


{-| Another home type than this one.
-}
otherHome : Maybe Mono.HomeType -> Mono.HomeType
otherHome home =
    if home == Just Mono.Unfixed then
        Mono.Parts [ { arrow = True, declaredArrow = True, vars = Set.empty } ]

    else
        Mono.Unfixed


{-| `before` with another body of `testValue`.
-}
changed : Src.Module
changed =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (binopsExpr [ ( applied "fs", "+" ) ] (intExpr 1)) }
        ]


{-| `before` with `hs` before `fs`, so `fs`'s lambdas get other run-wide ids, and
used by `testValue`.
-}
after : Src.Module
after =
    makeModuleWithTypedDefs "TestMod"
        [ hs
        , fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (binopsExpr [ ( applied "fs", "+" ) ] (applied "hs")) }
        ]


{-| `before` with `hs`, which nothing uses.
-}
unused : Src.Module
unused =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (applied "fs") }
        , hs
        ]


{-| `before` with other lambdas in the list that `fs` returns.
-}
withFs : List Src.Expr -> Src.Module
withFs lambdas =
    makeModuleWithTypedDefs "TestMod"
        [ { fs | body = listExpr lambdas }
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (applied "fs") }
        ]


{-| A program in which a function gets a lambda that returns a lambda: `applyTwice f seed = f seed 2`, with
`\a -> let c = down a in \b -> c + b` for `f`. The `let` calls the recursive `down`, so the two lambdas do not become one of two
arguments. Which lambda the parameter of `applyTwice` returns is known from the body of the outer lambda alone.
-}
adders : Src.Module
adders =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "down"
          , args = [ pVar "n" ]
          , tipe = tLambda int int
          , body = caseExpr (varExpr "n") [ ( pInt 0, intExpr 0 ), ( pAnything, callExpr (varExpr "down") [ binopsExpr [ ( varExpr "n", "-" ) ] (intExpr 1) ] ) ]
          }
        , { name = "applyTwice"
          , args = [ pVar "f", pVar "seed" ]
          , tipe = tLambda (tLambda (tVar "x") (tLambda int int)) (tLambda (tVar "x") int)
          , body = callExpr (callExpr (varExpr "f") [ varExpr "seed" ]) [ intExpr 2 ]
          }
        , { name = "testValue", args = [], tipe = int, body = callExpr (varExpr "applyTwice") [ lambdaExpr [ pVar "a" ] (letExpr [ define "c" [] (callExpr (varExpr "down") [ varExpr "a" ]) ] (lambdaExpr [ pVar "b" ] (binopsExpr [ ( varExpr "c", "+" ) ] (varExpr "b")))), intExpr 5 ] }
        ]


{-| A program that builds a custom type around two different lambdas. The two specs of the constructor differ in the
lambda set of the argument alone. The rows of a constructor lose their sets after the loop, so the two merge.
-}
wraps : Src.Module
wraps =
    let
        opened : Int -> Src.Expr
        opened n =
            caseExpr (callExpr (ctorExpr "Wrap") [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "+" ) ] (intExpr n)) ])
                [ ( pCtor "Wrap" [ pVar "f" ], callExpr (varExpr "f") [ intExpr 3 ] ) ]
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ { name = "testValue", args = [], tipe = int, body = binopsExpr [ ( opened 1, "+" ) ] (opened 2) } ]
        [ { name = "Wrap", args = [], ctors = [ { name = "Wrap", args = [ tLambda int int ] }, { name = "NoWrap", args = [] } ] } ]
        []


{-| `before` with a custom type that nothing uses.
-}
withType : Src.Module
withType =
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (applied "fs") }
        ]
        [ { name = "Unused", args = [], ctors = [ { name = "Unused", args = [ int ] } ] } ]
        []


{-| `before` with a function whose node has a type variable until the steps after the loop close it: the
parameter of the lambda is used at a number of no known type.
-}
withNumber : Src.Module
withNumber =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , vs
        , { name = "seven", args = [ pVar "y" ], tipe = tLambda int int, body = binopsExpr [ ( varExpr "y", "+" ) ] (callExpr (lambdaExpr [ pVar "n" ] (intExpr 3)) [ intExpr 7 ]) }
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (binopsExpr [ ( applied "fs", "+" ), ( callExpr (varExpr "seven") [ varExpr "y" ], "+" ) ] (callExpr (varExpr "none") [ listExpr [] ])) }
        , { name = "none", args = [ pVar "xs" ], tipe = tLambda (tType "List" [ tVar "number" ]) int, body = intExpr 0 }
        ]


{-| `before` with a function `boxed` that is a constructor and takes a function. The type that the file has for it is not the one that it
was demanded at: the lambda set of its parameter was filled in. Its record has no writes, so it need not be read at once.
-}
withBox : Src.Module
withBox =
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ fs
        , vs
        , { name = "boxed", args = [], tipe = tLambda (tLambda int int) (tType "Box" []), body = ctorExpr "Box" }
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = plusVs (binopsExpr [ ( applied "fs", "+" ) ] (caseExpr (callExpr (varExpr "boxed") [ lambdaExpr [ pVar "n" ] (varExpr "n") ]) [ ( pCtor "Box" [ pVar "k" ], callExpr (varExpr "k") [ varExpr "y" ] ) ]))
          }
        ]
        [ { name = "Box", args = [], ctors = [ { name = "Box", args = [ tLambda int int ] } ] } ]
        []


{-| `before` with a function `inner` that alone names a custom type, used by a `testValue` that adds
`more` to it.
-}
withInner : Int -> Src.Module
withInner more =
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ fs
        , vs
        , { name = "inner"
          , args = [ pVar "n" ]
          , tipe = tLambda int int
          , body = caseExpr (callExpr (ctorExpr "Inner") [ varExpr "n" ]) [ ( pCtor "Inner" [ pVar "k" ], varExpr "k" ) ]
          }
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = plusVs (binopsExpr [ ( applied "fs", "+" ), ( callExpr (varExpr "inner") [ varExpr "y" ], "+" ) ] (intExpr more))
          }
        ]
        [ { name = "Inner", args = [], ctors = [ { name = "Inner", args = [ int ] } ] } ]
        []


{-| Returns a program with a `main` of its own: `main : Html.Html Int` and
`main = Html.text (Elm.Kernel.Debug.toString testValue)`. The `main` that the test pipeline gives a program
without one is this one without the annotation. It has a type variable, so its record is one that is read when
it is taken. This one has none.
-}
closedMain : Src.Module -> Src.Module
closedMain (Src.Module data) =
    Src.Module
        { data
            | imports = data.imports ++ [ Src.Import ( [], A.At A.zero "Html" ) Nothing ( ( [], [] ), Src.Explicit (A.At A.zero [ ( ( [], [] ), Src.Lower (A.At A.zero "text") ) ]) ) ]
            , values =
                data.values
                    ++ [ A.At A.zero
                            (Src.Value
                                { comments = []
                                , name = ( [], A.At A.zero "main" )
                                , args = []
                                , body = ( [], callExpr (qualVarExpr "Html" "text") [ callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ varExpr "testValue" ] ] )
                                , tipe = Just ( [], ( ( [], [] ), A.At A.zero (Src.TTypeQual A.zero "Html" "Html" [ ( [], int ) ]) ) )
                                }
                            )
                       ]
        }


{-| A program that uses `same` at the type of a list alone. Its `testValue` has no lambda, so that an edit of
it takes no source lambda away.
-}
sameOfList : Src.Module
sameOfList =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "same", args = [ pVar "x" ], tipe = tLambda (tVar "a") (tVar "a"), body = varExpr "x" }
        , fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (callExpr (qualVarExpr "List" "length") [ callExpr (varExpr "same") [ listExpr [ varExpr "y" ] ] ]) }
        ]


{-| `sameOfList` with a `testValue` that uses `same` at `Int` alone.
-}
sameOfInt : Src.Module
sameOfInt =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "same", args = [ pVar "x" ], tipe = tLambda (tVar "a") (tVar "a"), body = varExpr "x" }
        , fs
        , vs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = plusVs (callExpr (varExpr "same") [ varExpr "y" ]) }
        ]


{-| A program in which `testValue` reaches the two specs of `same` only through `mid`, and adds `more`. So in a
run of it with the file of another `more`, `testValue` is translated and the record of `mid` is taken, which
names the two.
-}
throughMid : Int -> Src.Module
throughMid more =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "same", args = [ pVar "x" ], tipe = tLambda (tVar "a") (tVar "a"), body = varExpr "x" }
        , { name = "mid", args = [ pVar "y" ], tipe = tLambda int int, body = callExpr (varExpr "same") [ callExpr (callExpr (varExpr "same") [ lambdaExpr [ pVar "z" ] (varExpr "z") ]) [ varExpr "y" ] ] }
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = binopsExpr [ ( callExpr (varExpr "mid") [ varExpr "y" ], "+" ) ] (intExpr more) }
        ]


{-| A program that applies `count`, which calls itself, or `one`, which does not, to a list of each value.
-}
countsOf : String -> List Src.Expr -> Src.Module
countsOf name values =
    makeModuleWithTypedDefs "TestMod"
        [ { name = "count"
          , args = [ pVar "xs" ]
          , tipe = tLambda (tType "List" [ tVar "a" ]) int
          , body =
                caseExpr (varExpr "xs")
                    [ ( pList [], intExpr 0 )
                    , ( pCons pAnything (pVar "rest"), binopsExpr [ ( intExpr 1, "+" ) ] (callExpr (varExpr "count") [ varExpr "rest" ]) )
                    ]
          }
        , { name = "one", args = [ pVar "xs" ], tipe = tLambda (tType "List" [ tVar "a" ]) int, body = intExpr 1 }
        , { name = "testValue"
          , args = [ pVar "y" ]
          , tipe = tLambda int int
          , body = binopsExpr (List.map (\value -> ( callExpr (varExpr name) [ listExpr [ value ] ], "+" )) values) (varExpr "y")
          }
        ]


{-| Expressions of five types.
-}
fiveTypes : List Src.Expr
fiveTypes =
    [ intExpr 1, listExpr [ intExpr 1 ], listExpr [ listExpr [ intExpr 1 ] ], recordExpr [ ( "v", intExpr 1 ) ], recordExpr [ ( "w", intExpr 1 ) ] ]


{-| Limits under which a loop that never asks the check for polymorphic recursion ends too, for a program without an end.
-}
few : Config.SpecLimits
few =
    let
        limits : Config.SpecLimits
        limits =
            Config.default.mono.limits
    in
    { limits | specBreadth = 50 }


{-| Runs a program with a file, on demand, under the given value of `test.loopCheck` and limits. Says whether the message and the file are those of a run
from nothing, whether there is a message, and what the run counted: whether the loop ran again, whether everything was filed for the check for polymorphic recursion,
and whether that check translated anything.
-}
recursionRun : Int -> Config.SpecLimits -> Src.Module -> Bytes -> Result String { sameMessage : Bool, message : Bool, sameFile : Bool, loopFailed : Int, wholeForCheck : Int, walked : Bool }
recursionRun mask limits program file =
    let
        production : Config.EcoConfig
        production =
            Pipeline.productionConfig

        mono : Config.MonoConfig
        mono =
            production.mono

        checks : Config.TestConfig
        checks =
            production.test

        warm : Result String SpecState.Output
        warm =
            Pipeline.runSolverLeavingIn { production | mono = { mono | limits = limits }, test = { checks | loopCheck = mask } } { mode = Config.CacheOn, bytes = Just file, artefact = "", definitions = Nothing } program
                |> Result.map .output

        clean : Result String SpecState.Output
        clean =
            runLimited limits Nothing program

        bytesOf : Result String SpecState.Output -> Maybe (List Int)
        bytesOf ran =
            Result.toMaybe ran |> Maybe.andThen .bytes |> Maybe.map ints

        counted : String -> Int
        counted name =
            Result.withDefault -1 (Result.map (count name) warm)
    in
    Ok
        { sameMessage = messageOf warm == messageOf clean
        , message = messageOf clean /= Nothing
        , sameFile = bytesOf warm == bytesOf clean
        , loopFailed = counted "loopFailed"
        , wholeForCheck = counted "wholeForCheck"
        , walked = counted "recursionWalked" > 0
        }


{-| A program of some functions and a `testValue` that adds up `uses`.
-}
withUses : List TypedDef -> List Src.Expr -> Src.Module
withUses defs uses =
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        (defs ++ [ { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = binopsExpr (List.map (\use -> ( use, "+" )) uses) (varExpr "y") } ])
        [ { name = "Wrap", args = [], ctors = [ { name = "Wrap", args = [ tLambda int int ] }, { name = "NoWrap", args = [] } ] } ]
        []


{-| A function of one argument `x` to `Int`.
-}
toInt : String -> Src.Type -> Src.Expr -> TypedDef
toInt name from body =
    { name = name, args = [ pVar "x" ], tipe = tLambda from int, body = body }


{-| A call of a function of the program.
-}
usesOf : String -> Src.Expr -> Src.Expr
usesOf name value =
    callExpr (varExpr name) [ value ]


{-| Edits after which a program has functions that call each other, at more types than before, and still ends: a name, the program before and the program after.
-}
finiteEdits : List ( String, Src.Module, Src.Module )
finiteEdits =
    let
        a : Src.Type
        a =
            tVar "a"

        x : Src.Expr
        x =
            varExpr "x"

        listOf : Src.Type -> Src.Type
        listOf t =
            tType "List" [ t ]

        fewer : List Src.Expr
        fewer =
            List.take 1 fiveTypes

        -- `down` and `pass` call each other at the type that they have.
        circle : Src.Expr -> List TypedDef
        circle more =
            [ toInt "down" a (binopsExpr [ ( usesOf "pass" x, "+" ) ] more), toInt "pass" a (usesOf "down" x) ]

        -- `enter` leads to `middle` and `last`, which have no type variable, and `last` back to it.
        through : Src.Expr -> List TypedDef
        through inLast =
            [ toInt "enter" a (usesOf "middle" (intExpr 1)), toInt "middle" int (usesOf "last" x), toInt "last" int (usesOf "enter" inLast) ]

        -- `through`, and a function that uses `enter` as `inMore` says. The loop takes `enter` and what it leads to from the file at the type that it had, before
        -- it comes to `more`, in one of the two orders of the uses.
        later : Src.Expr -> Src.Expr -> List TypedDef
        later inLast inMore =
            through inLast ++ [ toInt "more" int inMore ]

        laterUses : List Src.Expr
        laterUses =
            [ usesOf "more" (varExpr "y"), usesOf "enter" (intExpr 1) ]

        sum : String -> List Src.Expr -> Src.Expr
        sum name items =
            binopsExpr (List.map (\item -> ( usesOf name item, "+" )) items) (intExpr 0)

        -- Two lambdas in one constructor, whose specializations merge.
        opened : Int -> Src.Expr
        opened n =
            caseExpr (callExpr (ctorExpr "Wrap") [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "+" ) ] (intExpr n)) ]) [ ( pCtor "Wrap" [ pVar "f" ], callExpr (varExpr "f") [ intExpr 3 ] ) ]

        merged : List TypedDef
        merged =
            [ toInt "down" a (binopsExpr [ ( opened 1, "+" ), ( opened 2, "+" ) ] (usesOf "both" (intExpr 1))), toInt "both" int (usesOf "down" x) ]

        -- The node of `seven` has a type variable until the steps after the loop.
        seven : List TypedDef
        seven =
            [ toInt "down" a (usesOf "seven" (intExpr 1)), toInt "seven" int (binopsExpr [ ( usesOf "down" x, "+" ) ] (callExpr (lambdaExpr [ pVar "n" ] (intExpr 3)) [ intExpr 7 ])) ]

        fields : List TypedDef
        fields =
            [ { name = "down", args = [ pVar "x" ], tipe = tLambda (tExtRecord "r" [ ( "n", int ) ]) int, body = usesOf "pass" x }
            , { name = "pass", args = [ pVar "x" ], tipe = tLambda (tExtRecord "r" [ ( "n", int ) ]) int, body = usesOf "down" x }
            ]

        records : List Src.Expr
        records =
            List.map (\field -> recordExpr [ ( "n", intExpr 1 ), ( field, intExpr 2 ) ]) [ "b", "c", "d", "e", "f" ]
    in
    [ ( "one function that calls itself, used by an edited one", countsOf "count" fewer, countsOf "count" fiveTypes )
    , ( "two functions that are only in the file", withUses (circle (intExpr 1)) (List.map (usesOf "down") fewer), withUses (circle (intExpr 1)) (List.map (usesOf "down") fiveTypes) )
    , ( "one of the two is edited", withUses (circle (intExpr 1)) (List.map (usesOf "down") fewer), withUses (circle (intExpr 2)) (List.map (usesOf "down") fiveTypes) )
    , ( "both come to be reachable", withUses (circle (intExpr 1)) [], withUses (circle (intExpr 1)) (List.map (usesOf "down") fiveTypes) )
    , ( "through functions without a type variable that are only in the file", withUses (through x) (List.map (usesOf "enter") fewer), withUses (through x) (List.map (usesOf "enter") fiveTypes) )
    , ( "through one that is only in the file to one that is edited", withUses (through x) (List.map (usesOf "enter") fewer), withUses (through (listExpr [ x ])) (List.map (usesOf "enter") fiveTypes) )
    , ( "through functions that were taken from the file before it is asked", withUses (later x (intExpr 1)) laterUses, withUses (later x (sum "enter" fiveTypes)) laterUses )
    , ( "the same, with the uses in the other order", withUses (later x (intExpr 1)) (List.reverse laterUses), withUses (later x (sum "enter" fiveTypes)) (List.reverse laterUses) )
    , ( "past specializations that merge", withUses merged (List.map (usesOf "down") fewer), withUses merged (List.map (usesOf "down") fiveTypes) )
    , ( "through a node with a type variable", withUses seven (List.map (usesOf "down") fewer), withUses seven (List.map (usesOf "down") fiveTypes) )
    , ( "with the other fields of a record", withUses fields (List.map (usesOf "down") (List.take 1 records)), withUses fields (List.map (usesOf "down") records) )
    , ( "a type that grows on the way into the circle"
      , withUses (toInt "first" a (usesOf "down" (listExpr [ x ])) :: circle (intExpr 1)) (List.map (usesOf "first") fewer)
      , withUses (toInt "first" a (usesOf "down" (listExpr [ x ])) :: circle (intExpr 1)) (List.map (usesOf "first") fiveTypes)
      )
    , ( "a list argument", withUses [ toInt "down" (listOf a) (usesOf "pass" x), toInt "pass" (listOf a) (usesOf "down" x) ] [ usesOf "down" (listExpr [ intExpr 1 ]) ], withUses [ toInt "down" (listOf a) (usesOf "pass" x), toInt "pass" (listOf a) (usesOf "down" x) ] (List.map (\v -> usesOf "down" (listExpr [ v ])) fiveTypes) )
    ]


{-| Edits after which a program has no end: a name, the program before and the program after.
-}
endlessEdits : List ( String, Src.Module, Src.Module )
endlessEdits =
    let
        a : Src.Type
        a =
            tVar "a"

        x : Src.Expr
        x =
            varExpr "x"

        listOf : Src.Type -> Src.Type
        listOf t =
            tType "List" [ t ]

        -- `grow` gives `back` what `inGrow` says, and `back` calls `grow`.
        growing : Src.Expr -> List TypedDef
        growing inGrow =
            [ toInt "grow" a inGrow, toInt "back" (listOf a) (usesOf "grow" x) ]

        wrapped : Src.Expr
        wrapped =
            usesOf "back" (listExpr [ x ])

        -- As `growing`, by way of a function that has no type variable and comes back to the circle.
        aside : Src.Expr -> List TypedDef
        aside inGrow =
            [ toInt "grow" a (binopsExpr [ ( usesOf "plain" (intExpr 1), "+" ) ] inGrow), toInt "plain" int (usesOf "last" x), toInt "last" int (usesOf "grow" x), toInt "back" (listOf a) (usesOf "grow" x) ]

        inField : List TypedDef
        inField =
            [ toInt "grow" a (usesOf "back" (recordExpr [ ( "n", x ) ])), toInt "back" a (usesOf "grow" x) ]
    in
    [ ( "it closes through a function that is only in the file", withUses (growing (intExpr 1)) [ usesOf "back" (listExpr [ varExpr "y" ]) ], withUses (growing wrapped) [ usesOf "back" (listExpr [ varExpr "y" ]) ] )
    , ( "the edited function is where it starts", withUses (growing (intExpr 1)) [ usesOf "back" (listExpr [ varExpr "y" ]) ], withUses (growing wrapped) [ usesOf "grow" (varExpr "y") ] )
    , ( "all of it comes to be reachable", withUses (growing wrapped) [], withUses (growing wrapped) [ usesOf "grow" (varExpr "y") ] )
    , ( "with functions without a type variable on the side", withUses (aside (intExpr 1)) [ usesOf "back" (listExpr [ varExpr "y" ]) ], withUses (aside wrapped) [ usesOf "back" (listExpr [ varExpr "y" ]) ] )
    , ( "it grows inside a record", withUses (growing (intExpr 1)) [ usesOf "back" (listExpr [ varExpr "y" ]) ], withUses inField [ usesOf "grow" (varExpr "y") ] )
    ]


{-| The number of specs that the names of a file have no hash for.
-}
unnamedIn : Bytes -> Int
unnamedIn file =
    sectionsOf file
        |> List.filterMap (.names >> StoredNames.parseNames)
        |> List.concatMap .specs
        |> List.filter (\name -> name.hash == Nothing)
        |> List.length


{-| The programs whose files the tests of the digests compare, each with each.
-}
programs : List Src.Module
programs =
    [ before, twoSpecs, changed, after, unused, withType, withNumber, withBox, withInner 1, withInner 2 ]


{-| Writes changes as a text that does not depend on the order in which they were found.
-}
shown : StateChanges.Changes -> String
shown changes =
    Debug.toString ( Set.toList changes.homes, Dict.toList (Dict.map (\_ places -> Set.toList places) changes.symbols), List.sort (List.map Debug.toString changes.globals) )


{-| The digests of a section's specializations as `StateChanges` computed them before the files stored them, with the functions of
`Compiler.Facts.Hashes`. `SpecState.saidsOf` must give these, so that the changes between two files are what they were.
-}
saidsBefore : SpecState.Section -> StoredNames.Names -> List ( Int, Int )
saidsBefore section names =
    let
        texts : Array ( Int, Int )
        texts =
            (Hashes.tableOf section.strings []).strings

        digests : Array ( Int, Int )
        digests =
            List.foldl
                (\row ( acc, tokens ) ->
                    case ( Codec.isMember row, tokens ) of
                        ( True, (Just token) :: rest ) ->
                            ( Array.push (StableHash.finishW (StableHash.initW |> StableHash.stringW "member" |> StableHash.intW token.hash)) acc, rest )

                        ( True, Nothing :: rest ) ->
                            ( Array.push (Hashes.digestOf texts acc row) acc, rest )

                        _ ->
                            ( Array.push (Hashes.digestOf texts acc row) acc, tokens )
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

        links : Hashes.Links
        links =
            { stringOf = Hashes.digestIn texts
            , rowOf = Hashes.digestIn digests
            , nameOf = Hashes.digestIn keys
            , closureOf = String.fromInt
            }

        said : SpecState.Stored -> StoredNames.Name -> ( Int, Int )
        said spec name =
            StableHash.initW
                |> StableHash.stringW (Maybe.withDefault "" (Maybe.andThen (\i -> Array.get i unitStrings) name.unit))
                |> (case spec.body of
                        Just body ->
                            StableHash.intW body.lambdas
                                >> StableHash.intW (List.length body.refs)
                                >> Hashes.itemHash links { rows = body.completed :: body.rows, strings = body.strings, specs = body.refs ++ body.specs, blob = body.blob } []

                        Nothing ->
                            StableHash.intW -1
                   )
                |> StableHash.finishW
    in
    List.map2 said section.specs names.specs


{-| The changes between two files as `StateChanges.between` found them before the files stored hashes and digests: two sections are the
same when their bytes are, and the digests are computed from the records and the names.
-}
changesBefore : Bytes -> Bytes -> Maybe StateChanges.Changes
changesBefore old new =
    let
        entriesOf : Maybe SpecState.FileSection -> Maybe (Dict ( Int, Int ) { global : Mono.Global, hash : Maybe Int, place : String, said : ( Int, Int ) })
        entriesOf maybeSection =
            case maybeSection of
                Nothing ->
                    Just Dict.empty

                Just stored ->
                    Maybe.map2
                        (\section names ->
                            let
                                strings : Array String
                                strings =
                                    Array.fromList section.strings

                                unitStrings : Array String
                                unitStrings =
                                    Array.fromList (section.strings ++ names.strings)
                            in
                            List.foldl
                                (\( spec, name, said ) acc ->
                                    case ( name.fate, SpecState.globalOf strings spec.names ) of
                                        ( StoredNames.Kept, Just global ) ->
                                            Dict.insert spec.key { global = global, hash = name.hash, place = placeBefore unitStrings name.unit global, said = said } acc

                                        _ ->
                                            acc
                                )
                                Dict.empty
                                (List.map3 (\spec name said -> ( spec, name, said )) section.specs names.specs (saidsBefore section names))
                        )
                        (SpecState.parseSection stored.records)
                        (StoredNames.parseNames stored.names)

        add : { global : Mono.Global, hash : Maybe Int, place : String, said : ( Int, Int ) } -> StateChanges.Changes -> StateChanges.Changes
        add entry acc =
            case entry.hash of
                Just hash ->
                    { acc | symbols = Dict.update (StableNames.specSymbol entry.global hash) (\places -> Just (Set.insert entry.place (Maybe.withDefault Set.empty places))) acc.symbols }

                Nothing ->
                    { acc | globals = entry.global :: acc.globals }

        compare_ : String -> Maybe SpecState.FileSection -> Maybe SpecState.FileSection -> Maybe StateChanges.Changes -> Maybe StateChanges.Changes
        compare_ home a b acc =
            if Maybe.map (.records >> ints) a == Maybe.map (.records >> ints) b && Maybe.map (.names >> ints) a == Maybe.map (.names >> ints) b then
                acc

            else
                Maybe.map3
                    (\olds news changes ->
                        Dict.merge
                            (\_ x -> add x)
                            (\_ x y c ->
                                if x.said == y.said && x.hash == y.hash then
                                    c

                                else
                                    add x (add y c)
                            )
                            (\_ y -> add y)
                            olds
                            news
                            { changes | homes = Set.insert home changes.homes }
                    )
                    (entriesOf a)
                    (entriesOf b)
                    acc

        sections : SpecState.File -> Dict String SpecState.FileSection
        sections file =
            Dict.fromList (List.map (\section -> ( section.home, section )) file.sections)
    in
    Maybe.map2
        (\a b ->
            Dict.merge
                (\home x -> compare_ home (Just x) Nothing)
                (\home x y -> compare_ home (Just x) (Just y))
                (\home y -> compare_ home Nothing (Just y))
                (sections a)
                (sections b)
                (Just StateChanges.noChanges)
        )
        (SpecState.parse old)
        (SpecState.parse new)
        |> Maybe.andThen identity


{-| The module that the code of a specialization belongs to, as `StateChanges` names it.
-}
placeBefore : Array String -> Maybe Int -> Mono.Global -> String
placeBefore strings unit global =
    case Maybe.andThen (\i -> Array.get i strings) unit |> Maybe.map (String.split "/") of
        Just [ author, project, moduleName ] ->
            author ++ "/" ++ project ++ ":" ++ moduleName

        _ ->
            case global of
                Mono.Global (ModuleName.Canonical pkg moduleName) _ ->
                    if pkg == Pkg.kernel then
                        ""

                    else
                        Pkg.toChars pkg ++ ":" ++ moduleName

                Mono.Accessor _ ->
                    ""
