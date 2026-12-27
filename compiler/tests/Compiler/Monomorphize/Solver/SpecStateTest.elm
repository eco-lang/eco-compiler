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
  - "a section is copied": after the edit, which leaves the section of the
    accessors alone, some sections are copied as bytes, and the file is still
    that of a run from nothing.
  - "a section with a spec that no write names": a section that lists a spec
    without a record, which nothing names any more, is not copied, although all
    its records hold.
  - "verify: sections that would be copied" and "verify: a section that would be
    copied and is not the one made": verify compares the sections that a build
    would copy with those made from nothing, and fails when one differs.
  - "file: round trip": the file and each of its sections parse and are written
    again as the same bytes.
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

Among what is not tested: the configurations in which a build leaves the file off
(`SpecState.modeFor`), since the tests give the mode directly.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (TypedDef, accessorExpr, binopsExpr, callExpr, intExpr, lambdaExpr, listExpr, makeModuleWithTypedDefs, pVar, qualVarExpr, recordExpr, tLambda, tType, varExpr)
import Compiler.Config as Config
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Solver.SpecState as SpecState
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
                    |> Result.andThen (forge "eco/example/TestMod" unusedString)
                    |> Result.map (\file -> failure (run Config.CacheVerify (Just file) before))
                    |> Expect.equal (Ok True)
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
                    |> Result.andThen (forge "" unusedString)
                    |> Result.map (\file -> failure (run Config.CacheVerify (Just file) after))
                    |> Expect.equal (Ok True)
        , test "file: round trip" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            ( Maybe.map (SpecState.encode >> ints) (SpecState.parse file) == Just (ints file)
                            , sectionsOf file
                                |> List.map (\( _, bytes ) -> Maybe.map (SpecState.encodeSection >> ints) (SpecState.parseSection bytes) == Just (ints bytes))
                                |> List.all identity
                            )
                        )
                    |> Expect.equal (Ok ( True, True ))
        , test "file: sections" <|
            \_ ->
                fileOf before
                    |> Result.map
                        (\file ->
                            ( List.map Tuple.first (sectionsOf file) |> List.filter (\home -> List.member home [ "", "eco/example/TestMod" ])
                            , sectionsOf file
                                |> List.filterMap (\( home, bytes ) -> Maybe.map (\section -> ( home, section.outside /= [] )) (SpecState.parseSection bytes))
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
sectionsOf : Bytes -> List ( String, Bytes )
sectionsOf file =
    Maybe.withDefault [] (Maybe.map .sections (SpecState.parse file))


{-| Returns the file with the section of `home` changed by `change`. It is an
error when the file has no such section.
-}
forge : String -> (SpecState.Section -> SpecState.Section) -> Bytes -> Result String Bytes
forge home change file =
    let
        changedSection : ( String, Bytes ) -> ( String, Bytes )
        changedSection ( name, bytes ) =
            if name == home then
                ( name, Maybe.withDefault bytes (Maybe.map (change >> SpecState.encodeSection) (SpecState.parseSection bytes)) )

            else
                ( name, bytes )
    in
    case SpecState.parse file of
        Just f ->
            if List.member home (List.map Tuple.first f.sections) then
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
unnamedSpec : SpecState.Section -> SpecState.Section
unnamedSpec section =
    { section
        | strings = section.strings ++ [ "forgotten" ]
        , specs = section.specs ++ List.map (\spec -> { spec | names = [ List.length section.strings ], key = ( 1, 2 ), body = Nothing }) (List.take 1 section.specs)
    }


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
