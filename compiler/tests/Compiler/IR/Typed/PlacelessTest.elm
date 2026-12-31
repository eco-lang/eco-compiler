module Compiler.IR.Typed.PlacelessTest exposing (suite)

{-| An edit of comments or blank lines must not count as a change of the program, and any
other edit must (`Compiler.IR.Typed.Placeless`). A difference that the comparison misses would
give the output of the program before the edit. These tests compare the typed artifacts of
programs that are parsed from text.

What the tests establish:

  - "moved": a program and the same one with comments, blank lines and other line breaks between
    and inside its definitions have artifacts that differ, and are the same but for places. The
    program has literals, operators, records and their updates, accessors, tuples, lists,
    lambdas, `let`s, `case`s, `if`s, a tail-recursive function and two functions that call each
    other.
  - "changed": each of several small changes of that program, some of which move nothing, is found.
  - "not an artifact": bytes that cannot be decoded are the same as nothing, not even themselves.

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.Placeless as Placeless
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Parse.Module as M
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.IR.Typed.Placeless"
        [ test "moved" <|
            \_ ->
                Result.map2 (\a b -> ( Eco.Hash.bytes128 a == Eco.Hash.bytes128 b, Placeless.sameButPlaces a b, Placeless.sameButPlaces a a ))
                    (artifactOf source)
                    (artifactOf moved)
                    |> Expect.equal (Ok ( False, True, True ))
        , test "changed" <|
            \_ ->
                List.map (\( old, new ) -> ( new, Result.map2 Placeless.sameButPlaces (artifactOf source) (artifactOf (String.replace old new source)) )) changes
                    |> Expect.equal (List.map (\( _, new ) -> ( new, Ok False )) changes)
        , test "not an artifact" <|
            \_ ->
                Placeless.sameButPlaces (BE.encode (BE.string "no artifact")) (BE.encode (BE.string "no artifact"))
                    |> Expect.equal False
        ]


{-| Returns the bytes of the typed artifact of a program.
-}
artifactOf : String -> Result String Bytes
artifactOf text =
    case M.fromByteString M.Application text of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Pipeline.runToTypedOpt (Src.Module { m | imports = template.imports })
                |> Result.map
                    (\{ localGraph, canonical } ->
                        TMod.typedModuleArtifactEncoder { typedGraph = localGraph, typeEnv = TypeEnv.fromCanonical [] canonical }
                            |> BE.encode
                    )

        Err _ ->
            Err "the text does not parse"


{-| Changes of `source`: a text that it has, and what is put in its place.
-}
changes : List ( String, String )
changes =
    [ ( "'c'", "'d'" )
    , ( "\"text\"", "\"tex2\"" )
    , ( "1.5", "2.5" )
    , ( "p.x + 1", "p.x + 2" )
    , ( "x = 7", "x = 8" )
    , ( "{ p | x", "{ p | y" )
    , ( ".y q", ".x q" )
    , ( "loop (n - 1) (acc + n)", "loop (n - 1) (acc - n)" )
    , ( "odd (n - 1)", "even (n - 1)" )
    , ( "Full n ->\n            n", "Full k ->\n            k" )
    , ( "\\a b -> a + b + k", "\\b a -> a + b + k" )
    , ( "Empty ->\n            0", "Empty ->\n            9" )
    ]


{-| The program before the edits.
-}
source : String
source =
    """
module Test exposing (..)


type Cup
    = Empty
    | Full Int


move p =
    { p | x = p.x + 1 }


pick q =
    ( .y q, 'c', "text" )


loop n acc =
    if n <= 0 then
        acc

    else
        loop (n - 1) (acc + n)


even n =
    if n == 0 then
        1

    else
        odd (n - 1)


odd n =
    if n == 0 then
        0

    else
        even (n - 1)


amount cup =
    case cup of
        Empty ->
            0

        Full n ->
            n


testValue : Int
testValue =
    let
        k =
            amount (Full 3) + amount Empty

        ( y, _, _ ) =
            pick (move { x = 7, y = 8 })

        f =
            \\a b -> a + b + k

        half =
            1.5
    in
    if even 4 == 1 then
        List.length [ loop 10 0, f y (round half) ]

    else
        k
"""


{-| `source` with comments, blank lines and line breaks.
-}
moved : String
moved =
    source
        |> String.replace "move p" "{-| A comment\nof two lines.\n-}\nmove p"
        |> String.replace "{ p | x = p.x + 1 }" "{ p\n        | x =\n            p.x\n                + 1\n    }"
        |> String.replace "( .y q, 'c', \"text\" )" "-- a comment\n    ( .y q\n    , 'c'\n    , \"text\"\n    )"
        |> String.replace "even n =\n" "\n\n\n\n\neven n =\n    -- a comment\n"
        |> String.replace "Full n ->\n" "Full n ->\n            {- a comment -}\n\n"
        |> String.replace "\\a b -> a" "\\a b ->\n                a"
        |> String.replace "[ loop 10 0, f y (round half) ]" "[ loop 10 0\n            , f y   (round half)\n            ]"
