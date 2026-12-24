module Compiler.Monomorphize.Solver.SpecStateTest exposing (suite)

{-| Tests of the solver's state file (`names.specState`,
`Compiler.Monomorphize.Solver.SpecState`) on small programs. The whole pipeline
with the file on disk is tested by `test/scripts/check-state-file.py`.

What the tests establish:

  - "second run": a run given the file of a run of the same program takes every
    record, translates nothing and has nothing to write.
  - "after an edit": given the file of another program, a run takes the records
    that hold and writes the bytes that a run from nothing writes.
  - "verify": translating everything finds no record that holds and differs, and
    every stored node decodes to itself, but for source positions.
  - "file: round trip": the file parses and is written again as the same bytes.
  - "file: cut short": no prefix of the file parses.
  - "unreadable file": bytes that are no file give a run from nothing.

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
        ]


run : Config.UnitCache -> Maybe Bytes -> Src.Module -> Result String SpecState.Output
run mode bytes program =
    Pipeline.runSolverWithState { mode = mode, bytes = bytes } program
        |> Result.map Tuple.second


{-| The file a run from nothing writes.
-}
fileOf : Src.Module -> Result String Bytes
fileOf program =
    run Config.CacheOn Nothing program
        |> Result.andThen (\out -> Result.fromMaybe "no file" out.bytes)


count : String -> SpecState.Output -> Int
count name out =
    let
        counts : Dict String Int
        counts =
            Dict.fromList out.counts
    in
    Maybe.withDefault -1 (Dict.get name counts)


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


int : Src.Type
int =
    tType "Int" []


{-| `fs k = [ \\x -> x + k, \\x -> x * k ]`.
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


{-| `hs m = [ \\z -> z - m ]`.
-}
hs : TypedDef
hs =
    { name = "hs"
    , args = [ pVar "m" ]
    , tipe = tLambda int (tType "List" [ tLambda int int ])
    , body = listExpr [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "-" ) ] (varExpr "m")) ]
    }


{-| `List.map (\\h -> h 1) (name y)`, and its length.
-}
applied : String -> Src.Expr
applied name =
    callExpr (qualVarExpr "List" "length")
        [ callExpr (qualVarExpr "List" "map") [ lambdaExpr [ pVar "h" ] (callExpr (varExpr "h") [ intExpr 1 ]), callExpr (varExpr name) [ varExpr "y" ] ] ]


before : Src.Module
before =
    makeModuleWithTypedDefs "TestMod"
        [ fs
        , { name = "testValue", args = [ pVar "y" ], tipe = tLambda int int, body = applied "fs" }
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
