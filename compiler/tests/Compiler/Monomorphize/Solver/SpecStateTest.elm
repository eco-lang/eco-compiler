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
  - "file: round trip": the file parses and is written again as the same bytes.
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
import Compiler.AST.SourceBuilder exposing (TypedDef, binopsExpr, callExpr, intExpr, lambdaExpr, listExpr, makeModuleWithTypedDefs, pVar, qualVarExpr, tLambda, tType, varExpr)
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
        , test "file: round trip" <|
            \_ ->
                fileOf before
                    |> Result.map (\file -> Maybe.map (SpecState.encode >> ints) (SpecState.parse file) == Just (ints file))
                    |> Expect.equal (Ok True)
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


{-| Builds `List.length (List.map (\h -> h 1) (name y))`.
-}
applied : String -> Src.Expr
applied name =
    callExpr (qualVarExpr "List" "length")
        [ callExpr (qualVarExpr "List" "map") [ lambdaExpr [ pVar "h" ] (callExpr (varExpr "h") [ intExpr 1 ]), callExpr (varExpr name) [ varExpr "y" ] ] ]


{-| The program before the edit: `fs`, and a `testValue` that uses it.
-}
before : Src.Module
before =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = applied "fs" }
        ]


{-| `before` with another body of `testValue`.
-}
changed : Src.Module
changed =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = binopsExpr [ ( applied "fs", "+" ) ] (intExpr 1) }
        ]


{-| `before` with `hs` before `fs`, so `fs`'s lambdas get other run-wide ids, and
used by `testValue`.
-}
after : Src.Module
after =
    makeModuleWithTypedDefs "TestMod"
        [ hs
        , fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = binopsExpr [ ( applied "fs", "+" ) ] (applied "hs") }
        ]
