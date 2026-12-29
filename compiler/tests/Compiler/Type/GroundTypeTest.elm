module Compiler.Type.GroundTypeTest exposing (suite)

{-| Tests for finished types that the type checker holds as one variable
(`Vars.Ground`, `Compiler.Type.State.Ground`, `Compiler.Type.Open`).

A use of an alias such as a large `Model` is one solver variable until
unification has to look inside. That must not change which programs type check,
how many errors a wrong one gives, or the types found; it only changes how many
variables are made.

Each case is the source text of a module, parsed and canonicalized against the
mock interfaces of `Compiler.Elm.Interface.Basic.testIfaces`. The tests
establish:

  - Programs in which a ground type meets each other kind of content are
    accepted or rejected as the language says, with the expected number of
    errors: constrained variables through an alias, rigid variables, records
    written out, extensible records (whose extension is then an alias), aliases
    of aliases, aliases with arguments inside a closed record, and an alias with
    a function in one field, which is not ground.
  - Accepted programs pass `StampAndIntern.expectStampAndIntern`, which checks
    the stamped node types and their interned ids.
  - A string literal annotated with an alias of `String` type checks, and a wide
    integer literal used through an alias of `Int` is recognised as an `Int`.
  - A finished type is converted to the same `Can.Type` as the written-out one.
  - 100 functions that pass a 100-field record on make fewer than 3,000 solver
    variables; written out, the record alone would make over 20,000.
  - An error message shows the argument of an alias as the program writes it,
    although another place of the alias's body met an equal type under another
    name.
  - `Ground.internAlias` refuses arrows, type variables and extensible records,
    accepts an alias with arguments once they are given, and gives one id to one
    alias.

-}

import Array
import Compiler.Canonicalize.Module as Canonicalize
import Compiler.Compile as Compile
import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.Interface.Basic as Basic
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Error as E
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Compiler.Reporting.CompileReport as CompileReport
import Compiler.Reporting.Result as RResult
import Compiler.Type.State.Ground as Ground
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline
import TestLogic.Type.StampAndIntern as StampAndIntern


{-| The group "Ground types", with its tests.
-}
suite : Test
suite =
    Test.describe "Ground types"
        [ Test.describe "accepted" (List.map acceptedTest acceptedCases)
        , Test.describe "rejected" (List.map rejectedTest rejectedCases)
        , Test.test "a wide integer through aliases of Int is an Int" <|
            \_ ->
                case typeCheck (prelude ++ "type alias Id = Int\n\ntype alias UserId = Id\n\nx : UserId\nx = 9223372036854775808\n") of
                    Ok atInt ->
                        Expect.equal 1 atInt

                    Err problem ->
                        Expect.fail ("did not type check: " ++ problem)
        , Test.test "a wide integer through an alias of Float is not an Int" <|
            \_ ->
                typeCheck (prelude ++ "type alias Metres = Float\n\nx : Metres\nx = 9223372036854775808\n")
                    |> Expect.equal (Ok 0)
        , Test.test "a value of a ground type has the written-out type" <|
            \_ ->
                case parse (prelude ++ "type alias P = { b : Int, a : () }\n\nf : P -> P\nf p = p\n") |> Result.andThen Pipeline.runToPostSolve of
                    Ok artifacts ->
                        let
                            p =
                                Can.TAlias testModule
                                    "P"
                                    []
                                    (Can.Filled (Can.TRecord (Dict.fromList [ ( "a", Can.FieldType 0 Can.TUnit ), ( "b", Can.FieldType 0 int ) ]) Nothing))
                        in
                        Expect.equal (Just (Can.Forall Dict.empty (Can.tLambda p p))) (Dict.get "f" artifacts.annotations)

                    Err problem ->
                        Expect.fail problem
        , Test.test "passing a large record on makes few variables" <|
            \_ ->
                case parse largeRecord |> Result.andThen Pipeline.runToPostSolve of
                    Ok artifacts ->
                        Expect.lessThan 3000 (Array.length artifacts.solverState.cells)

                    Err problem ->
                        Expect.fail problem
        , Test.describe "an error shows the argument as it is written"
            [ Test.test "in an alias inside a finished alias" <|
                \_ -> CompileReport.expectReportContains "Pair (List Name)" (wrongArgument "Holder" "h.names")
            , Test.test "in an alias used directly" <|
                \_ -> CompileReport.expectReportContains "Pair (List Name)" (wrongArgument "Pair (List Name)" "h")
            ]
        , Test.describe "Ground.internAlias"
            [ Test.test "refuses an arrow" <|
                \_ -> Expect.equal Nothing (groundId (Can.tLambda int int))
            , Test.test "refuses an arrow inside a nested alias" <|
                \_ -> Expect.equal Nothing (groundId (record [ alias_ "Fn" [] (Can.tLambda int int) ]))
            , Test.test "refuses an extensible record" <|
                \_ -> Expect.equal Nothing (groundId (Can.TRecord Dict.empty (Just "r")))
            , Test.test "refuses a type variable" <|
                \_ -> Expect.equal Nothing (groundId (Can.TVar "a"))
            , Test.test "accepts an alias with arguments, and substitutes them" <|
                \_ ->
                    let
                        ( result, table ) =
                            internBody (alias_ "Box" [ ( "a", int ) ] (record [ Can.TVar "a" ]))
                    in
                    Expect.equal
                        (Just
                            (Can.TAlias testModule
                                "Test"
                                []
                                (Can.Filled (Can.TAlias testModule "Box" [ ( "a", int ) ] (Can.Filled (record [ int ]))))
                            )
                        )
                        (Maybe.map (\id -> Ground.canType id table) result)
            , Test.test "gives one alias one id" <|
                \_ ->
                    let
                        ( first, table ) =
                            internBody (record [ int ])

                        ( second, table1 ) =
                            Ground.internAlias testModule "Test" (Can.Holey (record [ int ])) table
                    in
                    Expect.equal ( first, Array.length table.canTypes ) ( second, Array.length table1.canTypes )
            , Test.test "forty doubling levels cost their distinct bodies" <|
                \_ ->
                    List.range 1 40
                        |> List.foldl (\i t -> alias_ ("Level" ++ String.fromInt i) [] (Can.TTuple t t Nothing)) int
                        |> internBody
                        |> Tuple.second
                        |> (\table -> Array.length table.canTypes)
                        |> Expect.lessThan 100
            ]
        ]



-- PROGRAMS


{-| The aliases the cases share.
-}
prelude : String
prelude =
    """module Test exposing (..)

type alias Model = { count : Int, name : String, pos : ( Int, Int ), next : Maybe Int }

type alias Same = Model

type alias Name = String

type alias Extensible r = { r | extra : Int }

type alias Pair a = { first : a, second : a }

type alias Holder = { pair : Pair Int, model : Model }

type alias Config = { onClick : Int -> Int, model : Model }

type Box a = Box a

model : Model
model = { count = 1, name = "a", pos = ( 1, 2 ), next = Nothing }

name : Name
name = "a"

"""


{-| Programs that must type check: a label, and the source after `prelude`.
-}
acceptedCases : List ( String, String )
acceptedCases =
    [ ( "field access", "x = model.count + 1\n" )
    , ( "record update", "x : Model\nx = { model | count = 2 }\n" )
    , ( "accessor function", "x = List.map .count [ model ]\n" )
    , ( "record pattern", "f : Model -> Int\nf { count } = count\n" )
    , ( "alias against alias of it", "f : Same -> Model\nf m = m\n" )
    , ( "alias of it against alias", "f : Model -> Same\nf m = m\n" )
    , ( "alias against the record written out", "f : Model -> { count : Int, name : String, pos : ( Int, Int ), next : Maybe Int }\nf m = m\n" )
    , ( "record written out against alias", "f : { count : Int, name : String, pos : ( Int, Int ), next : Maybe Int } -> Model\nf m = m\n" )
    , ( "extension is an alias", "f : Extensible Model -> Int\nf r = r.extra + r.count\n" )
    , ( "extension is an alias, given a literal", "x : Extensible Model\nx = { extra = 1, count = 1, name = \"a\", pos = ( 1, 2 ), next = Nothing }\n" )
    , ( "extension is an alias of an alias", "x : Extensible Same\nx = { extra = 1, count = 1, name = \"a\", pos = ( 1, 2 ), next = Nothing }\n\ny : Int\ny = x.count\n" )
    , ( "extension is an alias, passed to an extensible function", "g : { r | count : Int } -> Int\ng r = r.count\n\nf : Extensible Model -> Int\nf r = g r\n" )
    , ( "two extensions of aliases", "f : Extensible Model -> Extensible Same\nf r = r\n" )
    , ( "alias with arguments in a closed record", "f : Holder -> Int\nf h = h.pair.first + h.pair.second + h.model.count\n" )
    , ( "alias with arguments against its record", "f : Holder -> { first : Int, second : Int }\nf h = h.pair\n" )
    , ( "alias with arguments against another use of it", "swap : Pair a -> Pair a\nswap p = { first = p.second, second = p.first }\n\nf : Holder -> Pair Int\nf h = swap h.pair\n" )
    , ( "alias with a function in one field", "f : Config -> Int\nf c = c.onClick c.model.count\n" )
    , ( "alias with a function, built", "x : Config\nx = { onClick = \\n -> n, model = model }\n" )
    , ( "number through an alias", "type alias Id = Int\n\ni : Id\ni = 1\n\nx = i + 2\n\ny = 2 + i\n" )
    , ( "comparable through an alias", "x = name < name\n\ny = model.pos < ( 3, 4 )\n" )
    , ( "comparable list of a tuple alias", "type alias At = ( Int, Int )\n\np : At\np = ( 1, 2 )\n\nx = [ p ] < [ p ]\n" )
    , ( "appendable through an alias", "x = name ++ \"b\"\n\ny = \"b\" ++ name\n" )
    , ( "string literal in an aliased field", "x : List Name\nx = [ \"a\", name, \"b\" ]\n" )
    , ( "generalized local function", "f m =\n    let\n        pair v = ( v, m )\n    in\n    ( pair model, pair name )\n\nx = f model\n" )
    , ( "constructor of an aliased type", "x : Box Model\nx = Box model\n\nf : Box Same -> Model\nf (Box m) = m\n" )
    , ( "unit and empty record aliases", "type alias U = ()\n\ntype alias E = {}\n\nu : U\nu = ()\n\ne : E\ne = {}\n\nf : { r | a : Int } -> r -> Int\nf _ _ = 0\n\nx = f { a = 1 } e\n" )
    ]


{-| Programs that must not type check: a label, the number of errors, and the
source after `prelude`.
-}
rejectedCases : List ( String, Int, String )
rejectedCases =
    [ ( "missing field", 1, "x = model.missing\n" )
    , ( "wrong field type", 1, "x : Model\nx = { model | count = \"a\" }\n" )
    , ( "literal without a field", 1, "x : Model\nx = { count = 1 }\n" )
    , ( "two different aliases", 1, "f : Model -> Holder\nf m = m\n" )
    , ( "rigid variable against an alias", 1, "f : a -> List a\nf x = [ x, model ]\n" )
    , ( "alias against a rigid variable", 1, "f : a -> List a\nf x = [ model, x ]\n" )
    , ( "not a number", 1, "x = name + 1\n" )
    , ( "not a number, the other way round", 1, "x = 1 + name\n" )
    , ( "not comparable", 1, "x = model < model\n" )
    , ( "not appendable", 1, "x = model ++ model\n" )
    , ( "extension without a field", 1, "x : Extensible Model\nx = { extra = 1 }\n" )
    , ( "one wrong use does not spoil the next", 2, "x : Holder\nx = model\n\ny : Model\ny = { model | name = 1 }\n\nz : Model\nz = model\n" )
    ]


{-| A program with a function on a value `h` of the given type, in which `pair`
is a `Pair (List Name)`. The program unifies the `List Name` of one of its fields
with a `List Int`, and then uses the pair as a number, which is the error.
-}
wrongArgument : String -> String -> String
wrongArgument tipe pair =
    """module Main exposing (..)

type alias Name = Int

type alias Pair a = { first : a, second : a }

type alias Holder = { names : Pair (List Name), count : Int }

"""
        ++ "f : Int -> "
        ++ tipe
        ++ " -> Bool\nf n h = [ n ] == "
        ++ pair
        ++ ".first && "
        ++ pair
        ++ " + 1 > 0\n"


{-| A 100-field record, and 100 functions that pass one on.
-}
largeRecord : String
largeRecord =
    let
        fields =
            List.range 1 100
                |> List.map (\i -> "f" ++ String.fromInt i ++ " : Int")
                |> String.join ", "

        function i =
            "g" ++ String.fromInt i ++ " : Big -> Big\ng" ++ String.fromInt i ++ " x = x\n\n"
    in
    "module Test exposing (..)\n\ntype alias Big = { " ++ fields ++ " }\n\n" ++ String.concat (List.map function (List.range 1 100))



-- RUNNING PROGRAMS


{-| Expects a program to type check on both paths, and its node types to be
stamped and interned as `StampAndIntern` requires.
-}
acceptedTest : ( String, String ) -> Test
acceptedTest ( label, body ) =
    Test.test label <|
        \_ ->
            case typeCheck (prelude ++ body) of
                Ok _ ->
                    case parse (prelude ++ body) of
                        Ok modul ->
                            StampAndIntern.expectStampAndIntern modul

                        Err problem ->
                            Expect.fail problem

                Err problem ->
                    Expect.fail ("did not type check: " ++ problem)


{-| Expects a program to be rejected with the given number of type errors.
-}
rejectedTest : ( String, Int, String ) -> Test
rejectedTest ( label, count, body ) =
    Test.test label <|
        \_ ->
            Expect.equal (Err (String.fromInt count ++ " type errors")) (typeCheck (prelude ++ body))


{-| Type checks a program on the erased path, giving the number of wide integer
literals used at `Int`, or what is wrong.
-}
typeCheck : String -> Result String Int
typeCheck source =
    parse source
        |> Result.andThen
            (\modul ->
                case RResult.run (Canonicalize.canonicalize ( "eco", "example" ) Basic.testIfaces modul) of
                    Err _ ->
                        Err "it did not canonicalize"

                    Ok canonical ->
                        case Compile.typeCheck modul canonical of
                            Ok ( _, env ) ->
                                Ok (EverySet.size env.wideIntsAtInt)

                            Err (E.BadTypes _ (NE.Nonempty _ rest)) ->
                                Err (String.fromInt (1 + List.length rest) ++ " type errors")

                            Err _ ->
                                Err "another kind of error"
            )


{-| Parses a program, keeping only the imports the mock interfaces can resolve.
-}
parse : String -> Result String Src.Module
parse source =
    case Parse.fromByteString Parse.Application source of
        Err _ ->
            Err "it does not parse"

        Ok (Src.Module m) ->
            Ok (Src.Module { m | imports = List.filter isMockImport m.imports })


{-| Whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces



-- TYPES


{-| The module the test programs are.
-}
testModule : ModuleName.Canonical
testModule =
    ModuleName.Canonical ( "eco", "example" ) "Test"


{-| Interns the alias `Test` with the given body into an empty table.
-}
internBody : Can.Type Name -> ( Maybe Int, Ground.Table )
internBody body =
    Ground.internAlias testModule "Test" (Can.Holey body) Ground.empty


{-| The ground id of an alias with the given body.
-}
groundId : Can.Type Name -> Maybe Int
groundId body =
    Tuple.first (internBody body)


{-| A use of the alias `name` with the given arguments and declared body.
-}
alias_ : Name -> List ( Name, Can.Type Name ) -> Can.Type Name -> Can.Type Name
alias_ name args body =
    Can.TAlias testModule name args (Can.Holey body)


{-| A closed record of fields of the given types, named `x0`, `x1` and so on.
-}
record : List (Can.Type Name) -> Can.Type Name
record types =
    Can.TRecord (Dict.fromList (List.indexedMap (\i t -> ( "x" ++ String.fromInt i, Can.FieldType 0 t )) types)) Nothing


{-| The type `Int`.
-}
int : Can.Type Name
int =
    Can.TType ModuleName.basics "Int" []
