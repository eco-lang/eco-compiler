module Compiler.Canonicalize.ImportUseTest exposing (suite)

{-| Tests which names `Compiler.Canonicalize.ImportUse.asked` finds that a module
asks each import for (CANON\_007).

A name that is missed makes the module fail against the part of the interface it
is compiled against. A name that is asked of one import and not of another that
also offers it hides a clash, and nothing else would show that. So there is a
case for each way to write a name, for each place a name can stand, and for each
kind of name that two imports can clash on.

Each program is parsed from text. Its default imports, such as
`import Basics exposing (..)`, are asked for names too, but only the modules a
case names are compared.

-}

import Compiler.Canonicalize.ImportUse as ImportUse
import Compiler.IR.Canonical.Interface as I
import Compiler.Parse.Module as Parse
import Dict
import Expect
import Test exposing (Test)


{-| All the cases.
-}
suite : Test
suite =
    Test.describe "The names a module asks its imports for (CANON_007)"
        [ Test.describe "how a name is written" writtenCases
        , Test.describe "where a name stands" placeCases
        , Test.describe "names that two imports may clash on" clashCases
        ]


{-| No names. Cases update it.
-}
none : I.Asked
none =
    I.nothingAsked


{-| Checks what the module with the import lines `imports` and the declarations
`body` asks each module of `expected` for.
-}
asks : String -> List String -> List String -> List ( String, I.Asked ) -> Test
asks title imports body expected =
    asksIn "module M exposing (..)" title imports body expected


{-| The same with another `module` line.
-}
asksIn : String -> String -> List String -> List String -> List ( String, I.Asked ) -> Test
asksIn header title imports body expected =
    Test.test title <|
        \_ ->
            case Parse.fromByteString Parse.Application (String.join "\n" (header :: "" :: imports ++ "" :: body) ++ "\n") of
                Ok modul ->
                    let
                        found =
                            ImportUse.asked modul
                    in
                    List.map (\( name, _ ) -> ( name, Dict.get name found )) expected
                        |> Expect.equal (List.map (Tuple.mapSecond Just) expected)

                Err _ ->
                    Expect.fail "the program does not parse"


{-| One case for each row of the plan's table of what is asked for.
-}
writtenCases : List Test
writtenCases =
    [ asks "with the module's name as prefix"
        [ "import D.E" ]
        [ "x = D.E.v", "y = D.E.C", "z : D.E.T", "z = 1" ]
        [ ( "D.E", { none | values = [ "v" ], ctors = [ "C" ], types = [ "T" ] } ) ]
    , asks "with the alias as prefix"
        [ "import D as P" ]
        [ "x = P.v", "y = Other.w" ]
        [ ( "D", { none | values = [ "v" ] } ) ]
    , asks "the module's name is no prefix when there is an alias"
        [ "import D as P" ]
        [ "x = D.v" ]
        [ ( "D", none ) ]
    , asks "listed, and never written"
        [ "import D exposing (v, T, U(..), (+++))" ]
        [ "x = 1" ]
        [ ( "D", { none | values = [ "v" ], types = [ "T" ], openTypes = [ "U" ], ops = [ "+++" ] } ) ]
    , asks "a bare name is not asked of an import with an explicit list"
        [ "import D exposing (v)" ]
        [ "x = v + w" ]
        [ ( "D", { none | values = [ "v" ] } ) ]
    , asks "every bare name is asked of an import with exposing (..)"
        [ "import D exposing (..)" ]
        [ "x = v +++ C", "y : T", "y = (***)" ]
        [ ( "D", { none | values = [ "v" ], types = [ "T" ], ctors = [ "C" ], ops = [ "***", "+++" ] } ) ]
    , asks "a prefixed name is asked of its import only"
        [ "import D exposing (..)", "import E" ]
        [ "x = E.v" ]
        [ ( "D", none ), ( "E", { none | values = [ "v" ] } ) ]
    , asks "an import of which nothing is used"
        [ "import D" ]
        [ "x = 1" ]
        [ ( "D", none ) ]
    , asks "a type and a constructor of one name are apart"
        [ "import D" ]
        [ "x : D.A", "x = D.B" ]
        [ ( "D", { none | types = [ "A" ], ctors = [ "B" ] } ) ]
    , asks "and both are asked for when both are written"
        [ "import D" ]
        [ "x : D.A", "x = D.A" ]
        [ ( "D", { none | types = [ "A" ], ctors = [ "A" ] } ) ]
    , asks "two imports of one module give the names of both"
        [ "import D as P exposing (a)", "import D as Q exposing (T(..))" ]
        [ "x = P.v", "y = Q.w" ]
        [ ( "D", { none | values = [ "a", "v", "w" ], openTypes = [ "T" ] } ) ]
    , asks "names are sorted and not repeated"
        [ "import D exposing (b)" ]
        [ "x = [ D.c, D.a, D.b, D.a ]" ]
        [ ( "D", { none | values = [ "a", "b", "c" ] } ) ]
    , asks "the module's own names are asked for too"
        [ "import D exposing (..)" ]
        [ "x = y", "y = 1" ]
        [ ( "D", { none | values = [ "y" ] } ) ]
    , asks "a default import is asked like any other"
        []
        [ "x = Just (y |> negate)" ]
        [ ( "Maybe", { none | ctors = [], openTypes = [ "Maybe" ] } )
        , ( "Basics", { none | values = [ "negate", "y" ], ctors = [ "Just" ], ops = [ "|>" ] } )
        ]
    ]


{-| Checks that the declarations `body` ask `D` for exactly `expected`. Every
name of `D` in them has the prefix `D`.
-}
place : String -> List String -> I.Asked -> Test
place title body expected =
    asks title [ "import D" ] body [ ( "D", expected ) ]


{-| One case for each form of expression, pattern, type and declaration that can
hold a name.
-}
placeCases : List Test
placeCases =
    [ place "a list" [ "x = [ D.a, D.b ]" ] { none | values = [ "a", "b" ] }
    , place "a negation" [ "x = -D.a" ] { none | values = [ "a" ] }
    , place "each operand of a chain of operators" [ "x = D.a + D.b * D.c" ] { none | values = [ "a", "b", "c" ] }
    , place "a lambda" [ "x = \\(D.C y) -> D.a" ] { none | values = [ "a" ], ctors = [ "C" ] }
    , place "a call" [ "x = D.f D.a D.B D.c" ] { none | values = [ "a", "c", "f" ], ctors = [ "B" ] }
    , place "an if" [ "x = if D.a then D.b else if D.c then D.d else D.e" ] { none | values = [ "a", "b", "c", "d", "e" ] }
    , place "a case" [ "x = case D.a of", "        D.C y -> D.b", "        _ -> D.c" ] { none | values = [ "a", "b", "c" ], ctors = [ "C" ] }
    , place "a let, with its annotation"
        [ "x =", "    let", "        f : D.T -> D.U", "        f (D.C y) = D.a", "        ( D.E p, q ) = D.b", "    in", "    D.c" ]
        { none | values = [ "a", "b", "c" ], types = [ "T", "U" ], ctors = [ "C", "E" ] }
    , place "a field access" [ "x = D.a.b.c" ] { none | values = [ "a" ] }
    , place "a record" [ "x = { a = D.a, b = D.B }" ] { none | values = [ "a" ], ctors = [ "B" ] }
    , place "a tuple" [ "x = ( D.a, D.b, D.c )" ] { none | values = [ "a", "b", "c" ] }
    , place "parentheses" [ "x = (D.a)" ] { none | values = [ "a" ] }
    , place "a record update" [ "x r = { r | a = D.a, b = D.b }" ] { none | values = [ "a", "b" ] }
    , asks "the record that is updated"
        [ "import D exposing (..)" ]
        [ "x = { r | a = 1 }" ]
        [ ( "D", { none | values = [ "r" ] } ) ]
    , place "arguments of a definition" [ "x (D.C y) { z } _ = 1" ] { none | ctors = [ "C" ] }
    , place "nested patterns"
        [ "x v = case v of", "        ( D.A (D.B _), [ D.C, D.E ], ((D.F :: D.G) as w) ) -> 1", "        _ -> 2" ]
        { none | ctors = [ "A", "B", "C", "E", "F", "G" ] }
    , place "arguments of an annotation's types"
        [ "x : D.T (D.U a) -> ( D.V, D.W, () ) -> { f : D.X } -> { r | g : D.Y, h : D.Z }", "x = 1" ]
        { none | types = [ "T", "U", "V", "W", "X", "Y", "Z" ] }
    , place "a type in parentheses with a comment" [ "x : ({- c -} D.T {- c -})", "x = 1" ] { none | types = [ "T" ] }
    , place "a custom type" [ "type T = A D.A D.B | B (List D.C)" ] { none | types = [ "A", "B", "C" ] }
    , place "an alias" [ "type alias T = { a : D.A, b : D.B -> D.C }" ] { none | types = [ "A", "B", "C" ] }
    , asksIn "port module M exposing (..)"
        "a port"
        [ "import D" ]
        [ "port p : (D.T -> msg) -> Sub msg" ]
        [ ( "D", { none | types = [ "T" ] } ) ]
    ]


{-| Checks that the declarations `body` ask both of two imports for `expected`,
once with `exposing (..)` and bare names.
-}
bothOpen : String -> List String -> I.Asked -> Test
bothOpen title body expected =
    asks title [ "import D exposing (..)", "import E exposing (..)" ] body [ ( "D", expected ), ( "E", expected ) ]


{-| A name is asked of every import that could offer it, for each kind of name.
-}
clashCases : List Test
clashCases =
    [ bothOpen "a bare value" [ "x = v" ] { none | values = [ "v" ] }
    , bothOpen "a bare type" [ "x : T", "x = 1" ] { none | types = [ "T" ] }
    , bothOpen "a bare constructor in an expression" [ "x = C" ] { none | ctors = [ "C" ] }
    , bothOpen "a bare constructor in a pattern" [ "x C = 1" ] { none | ctors = [ "C" ] }
    , bothOpen "an operator between operands" [ "x = 1 +++ 2" ] { none | ops = [ "+++" ] }
    , bothOpen "an operator as a function" [ "x = (+++)" ] { none | ops = [ "+++" ] }
    , asks "a value, a type and a constructor under a prefix of two imports"
        [ "import D as P", "import E as P" ]
        [ "x : P.T", "x = P.v P.C" ]
        [ ( "D", { none | values = [ "v" ], types = [ "T" ], ctors = [ "C" ] } )
        , ( "E", { none | values = [ "v" ], types = [ "T" ], ctors = [ "C" ] } )
        ]
    , asks "a name that one import lists and the other may expose"
        [ "import D exposing (v)", "import E exposing (..)" ]
        [ "x = v" ]
        [ ( "D", { none | values = [ "v" ] } ), ( "E", { none | values = [ "v" ] } ) ]
    ]
