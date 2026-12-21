module Compiler.Parse.RecoveryTest exposing (suite)

{-| Without these tests, a change could go unnoticed in how the recovering parse
(`Compiler.Parse.Module.fromByteStringRecovering`) keeps the code that doesn't
parse, or in whether the ordinary parse still refuses it.

When recovering, a definition's body, a `case` branch's body or a `let`'s body
that doesn't parse becomes a `Src.BadSyntax` holding its text; a `let` definition
or a `case` branch that doesn't parse once started becomes a `Src.BadDefinition`
or a branch whose pattern is a `Src.PBadSyntax`; and parsing goes on at the next
line that starts in the enclosing indent's column or to its left. A top-level
declaration that doesn't parse at all is kept as a value of the lower-case name
it starts with, its whole text a `Src.BadSyntax` body.

The fixture is small modules, each with one mistake. The tests establish:

  - the ordinary parse (`fromByteString`) of a module with a broken body fails;
  - a `let` definition whose body doesn't parse keeps its name, the other
    definitions and the `let`'s body;
  - a `let` definition that is only a name becomes a `Src.BadDefinition`;
  - a `case` branch being typed (a pattern with no `->`) becomes a `Src.PBadSyntax`
    branch, after the branches before it;
  - a declaration whose start doesn't parse becomes a value of its name, and the
    declaration after it still parses.

Among what is not tested: recovery inside nested parentheses, lists or records
(which recover at the enclosing definition, branch or declaration), comments in
the skipped text, and positions of what is kept.

-}

import Compiler.Core.Annotation as A
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Module
import Expect
import Test exposing (Test)


{-| The recovery tests, grouped under "Parse.Recovery".
-}
suite : Test
suite =
    Test.describe "Parse.Recovery"
        [ Test.test "the ordinary parse refuses a broken body" <|
            \_ ->
                Module.fromByteString Module.Application (moduleOf "foo =\n    1 +\n")
                    |> Result.toMaybe
                    |> Expect.equal Nothing
        , Test.test "a let definition's body that doesn't parse keeps the rest" <|
            \_ ->
                found "foo =\n    let\n        a =\n            1 +\n\n        b =\n            2\n    in\n    a + b\n"
                    |> Expect.equal (Ok [ "value foo", "bad expression: 1 +", "body" ])
        , Test.test "a let definition that is only a name" <|
            \_ ->
                found "foo =\n    let\n        a\n\n        b =\n            2\n    in\n    b\n"
                    |> Expect.equal (Ok [ "value foo", "bad definition: a", "body" ])
        , Test.test "a case branch being typed" <|
            \_ ->
                found "foo x =\n    case x of\n        Nothing ->\n            0\n\n        Just\n"
                    |> Expect.equal (Ok [ "value foo", "branch", "bad branch: Just" ])
        , Test.test "a declaration whose start doesn't parse becomes a value of its name" <|
            \_ ->
                found "foo x y\n\n\nbar =\n    1\n"
                    |> Expect.equal (Ok [ "value bar", "value foo", "bad expression: foo x y" ])
        ]


moduleOf : String -> String
moduleOf declarations =
    "module A exposing (..)\n\n\n" ++ declarations


{-| What the recovering parse of a module with these declarations kept: each value
by name (in the order the parser returns them), then what is in its body, in short.
-}
found : String -> Result () (List String)
found declarations =
    Module.fromByteStringRecovering Module.Application (moduleOf declarations)
        |> Result.mapError (\_ -> ())
        |> Result.map
            (\(Src.Module m) ->
                List.concatMap
                    (\(A.At _ (Src.Value v)) ->
                        ("value " ++ A.toValue (Tuple.second v.name)) :: foundIn (Tuple.second v.body)
                    )
                    (List.sortBy (\(A.At _ (Src.Value v)) -> A.toValue (Tuple.second v.name)) m.values)
            )


foundIn : Src.Expr -> List String
foundIn (A.At _ expr) =
    case expr of
        Src.BadSyntax text ->
            [ "bad expression: " ++ text ]

        Src.Let defs _ _ ->
            List.concatMap
                (\( _, A.At _ def ) ->
                    case def of
                        Src.Define _ _ ( _, body ) _ ->
                            foundIn body

                        Src.Destruct _ ( _, body ) ->
                            foundIn body

                        Src.BadDefinition text ->
                            [ "bad definition: " ++ text ]
                )
                defs
                ++ [ "body" ]

        Src.Case _ branches ->
            List.map
                (\( ( _, A.At _ pattern ), _ ) ->
                    case pattern of
                        Src.PBadSyntax text ->
                            "bad branch: " ++ text

                        _ ->
                            "branch"
                )
                branches

        _ ->
            []
