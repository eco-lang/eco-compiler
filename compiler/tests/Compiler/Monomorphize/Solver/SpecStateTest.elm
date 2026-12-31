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
    names of a section that a build would copy have another custom type.
  - "names: made again": without an edit a run makes just the names that the file has no hash for,
    those of types that settling can change. After the edit it makes more, but fewer than one from
    nothing.
  - "file: round trip": the file and each of its sections parse and are written
    again as the same bytes, the records and the names.
  - "file: sections": the accessors have a section of their own, and the section
    of the module names a spec of another.
  - "file: two specs under one key": a file in which two specs have one filing
    key is not used, and the run says so.
  - "file: cut short": no proper prefix of the file parses.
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

Among what is not tested: the configurations in which a build leaves the file off
(`SpecState.modeFor`), since the tests give the mode directly.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (TypedDef, accessorExpr, binopsExpr, callExpr, intExpr, lambdaExpr, listExpr, makeModuleWithTypedDefs, makeModuleWithTypedDefsUnionsAliases, pVar, qualVarExpr, recordExpr, tLambda, tType, tVar, varExpr)
import Compiler.Config as Config
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Solver.StoredNames as StoredNames
import Dict exposing (Dict)
import Expect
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
                ]
                    |> List.map
                        (\change ->
                            fileOf before
                                |> Result.andThen (forge "eco/example/TestMod" (Tuple.mapSecond change))
                                |> Result.map (\file -> failure (run Config.CacheVerify (Just file) before))
                        )
                    |> Expect.equal [ Ok True, Ok True, Ok True ]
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
                            { stored | records = SpecState.encodeSection section1, names = StoredNames.encodeNames names1 }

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


{-| The number of specs that the names of a file have no hash for.
-}
unnamedIn : Bytes -> Int
unnamedIn file =
    sectionsOf file
        |> List.filterMap (.names >> StoredNames.parseNames)
        |> List.concatMap .specs
        |> List.filter (\name -> name.hash == Nothing)
        |> List.length
