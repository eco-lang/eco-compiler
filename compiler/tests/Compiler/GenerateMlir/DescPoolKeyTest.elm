module Compiler.GenerateMlir.DescPoolKeyTest exposing (suite)

{-| A unit of the type descriptor pool is taken from the fragment cache under
`Compiler.GenerateMlir.Slices.descPoolKey`, which reads only the symbol and the `shape` of each
descriptor. If a descriptor could change without either of them changing, a build would take the old
descriptor, and the program would print or compare values of the type wrongly. These tests check what
the key and the `shape` cover.

The fixtures are programs written as source text and compiled with
`TestLogic.TestPipeline.runToMlir`. The descriptors of a program are divided into units as code
generation divides them, by `Units.typeDescUnit`. `typesSource` compares two values of a record type
whose fields have types of every kind of descriptor. The others are `typesSource` with some text
replaced.

What the tests establish:

  - "a new constructor changes the key of its type's unit": the descriptor of `Color` is in both
    programs under one symbol, and its unit has another key in the second.
  - "a definition without a new type changes no key": the second program has a further function, and
    code that differs, and each unit has the key it had.
  - "every kind of descriptor is in the fixture": the numbers of the kinds are 0 to 9. The next test
    relies on this.
  - "shape is the hash of the whole descriptor": the `shape` of each emitted descriptor is the
    `StableHash` of its printed text without `shape`. This fails when an attribute is added after
    `shape` is computed.
  - "the key covers what it is made from": it changes with the stamp, the unit, the `shape` or the
    symbol of one descriptor, their order and their number.
  - "a descriptor without a shape gives no key": nor does one whose `shape` is not an integer.

Among what is not tested: that the fragment is a function of the descriptors, and the use of the key
in the cache, which `test/scripts/check-unit-cache.py` covers.

-}

import Compiler.Core.StableHash as StableHash
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Units as Units
import Compiler.Parse.Module as Parse
import Dict exposing (Dict)
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Mlir.Pretty as Pretty
import Set
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.Slices.descPoolKey"
        [ test "a new constructor changes the key of its type's unit" <|
            \_ ->
                withDescs2 typesSource (String.replace "| Blue" "| Blue\n    | Green" typesSource) <|
                    \before after ->
                        case ( symbolOf "Test.Color" before, symbolOf "Test.Color" after ) of
                            ( Just old, Just new ) ->
                                let
                                    keyIn descs =
                                        Dict.get (Units.typeDescUnit old) (poolKeys descs)
                                in
                                Expect.all
                                    [ \_ -> Expect.equal old new
                                    , \_ -> Expect.notEqual Nothing (keyIn before)
                                    , \_ -> Expect.notEqual (keyIn before) (keyIn after)
                                    ]
                                    ()

                            _ ->
                                Expect.fail "a program has no descriptor of Color"
        , test "a definition without a new type changes no key" <|
            \_ ->
                let
                    edited =
                        typesSource
                            |> String.replace "testValue =\n    if" "testValue =\n    if again 3 == 4 then\n        3\n\n    else if"
                            |> (\text -> text ++ "\n\nagain : Int -> Int\nagain n =\n    if n > 100 then\n        n\n\n    else\n        again (n * 2)\n")
                in
                case ( compile typesSource, compile edited ) of
                    ( Ok before, Ok after ) ->
                        Expect.all
                            [ \_ -> Expect.notEqual before.text after.text
                            , \_ -> Expect.notEqual [] (Dict.keys (poolKeys before.descs))
                            , \_ -> Expect.equal (poolKeys before.descs) (poolKeys after.descs)
                            ]
                            ()

                    ( Err message, _ ) ->
                        Expect.fail message

                    ( _, Err message ) ->
                        Expect.fail message
        , test "every kind of descriptor is in the fixture" <|
            \_ ->
                withDescs typesSource <|
                    \descs ->
                        List.filterMap (intAttr "kind") descs
                            |> Set.fromList
                            |> Set.toList
                            |> Expect.equal (List.range 0 9)
        , test "shape is the hash of the whole descriptor" <|
            \_ ->
                withDescs typesSource <|
                    \descs ->
                        let
                            textHash op =
                                StableHash.finish (StableHash.string (Pretty.ppTopLevelOp { op | attrs = Dict.remove "shape" op.attrs }) StableHash.init)
                        in
                        descs
                            |> List.filter (\op -> intAttr "shape" op /= Just (textHash op))
                            |> List.map Units.opSymbol
                            |> Expect.equal []
        , test "the key covers what it is made from" <|
            \_ ->
                withDescs typesSource <|
                    \descs ->
                        case descs of
                            first :: second :: rest ->
                                let
                                    withAttr name value op =
                                        { op | attrs = Dict.insert name value op.attrs }

                                    changedShape =
                                        withAttr "shape" (IntAttr Nothing (1 + Maybe.withDefault 0 (intAttr "shape" second))) second

                                    keys =
                                        [ Slices.descPoolKey stamp unit descs
                                        , Slices.descPoolKey "another stamp" unit descs
                                        , Slices.descPoolKey stamp ( 3, "typedesc", 1 ) descs
                                        , Slices.descPoolKey stamp unit (first :: changedShape :: rest)
                                        , Slices.descPoolKey stamp unit (first :: withAttr "sym_name" (StringAttr "another") second :: rest)
                                        , Slices.descPoolKey stamp unit (second :: first :: rest)
                                        , Slices.descPoolKey stamp unit (first :: rest)
                                        , Slices.descPoolKey stamp unit (first :: first :: second :: rest)
                                        , Slices.descPoolKey stamp unit []
                                        ]
                                            |> List.filterMap identity
                                in
                                Expect.all
                                    [ \_ -> Expect.equal 9 (List.length keys)
                                    , \_ -> Expect.equal 9 (Set.size (Set.fromList keys))
                                    ]
                                    ()

                            _ ->
                                Expect.fail "the program has fewer than two descriptors"
        , test "a descriptor without a shape gives no key" <|
            \_ ->
                withDescs typesSource <|
                    \descs ->
                        case List.reverse descs of
                            last :: others ->
                                [ { last | attrs = Dict.remove "shape" last.attrs }
                                , { last | attrs = Dict.insert "shape" (StringAttr "1") last.attrs }
                                ]
                                    |> List.map (\op -> Slices.descPoolKey stamp unit (List.reverse (op :: others)))
                                    |> Expect.equal [ Nothing, Nothing ]

                            [] ->
                                Expect.fail "the program has no descriptors"
        ]



-- ====== THE FIXTURE ======


stamp : Slices.Stamp
stamp =
    "0123456789abcdef0123456789abcdef"


unit : Units.UnitId
unit =
    ( 3, "typedesc", 0 )


{-| A program with descriptors of every kind. Comparing two values of `All` needs its
descriptor, and that refers to those of its fields: primitives, a list, a tuple, a function, an
enumeration (`Color`), a nullable type (`Maybe Pair`) and a tagged union (`Shape`). The type of the
empty list has a type variable left open. `Meters` is a wrapper that is erased, so that only what
prints it needs its descriptor. It is a module of elm/core because only those can call a kernel
function by its name.
-}
typesSource : String
typesSource =
    """module Test exposing (..)

import Basics exposing (..)
import Elm.Kernel.Debug
import List exposing ((::))
import Maybe exposing (Maybe(..))
import String exposing (String)


type Color
    = Red
    | Blue


type Meters
    = Meters Int


type alias Pair =
    { left : Int, right : String }


type Shape
    = Named Pair
    | Sized Int Int


type alias All =
    { color : Color
    , maybe : Maybe Pair
    , shape : Shape
    , list : List Int
    , tuple : ( Int, String )
    , function : Int -> Int
    }


all : Int -> All
all n =
    { color =
        if n > 1 then
            Red

        else
            Blue
    , maybe =
        if n > 2 then
            Just { left = n, right = "a" }

        else
            Nothing
    , shape =
        if n > 3 then
            Named { left = n, right = "b" }

        else
            Sized n n
    , list = [ n ]
    , tuple = ( n, "c" )
    , function = \\x -> x + n
    }


testValue : Int
testValue =
    if all 1 == all 2 then
        1

    else if [] == [] then
        2

    else if Elm.Kernel.Debug.toString (Meters 3) == "Meters 3" then
        3

    else
        0
"""



-- ====== HELPERS ======


{-| Compiles the source text, and returns the module's text and its descriptors in the
order they are emitted.
-}
compile : String -> Result String { text : String, descs : List MlirOp }
compile text =
    case Parse.fromByteString (Parse.Package Pkg.core) text of
        Ok srcModule ->
            Pipeline.runToMlir srcModule
                |> Result.map (\mlir -> { text = mlir.mlirOutput, descs = List.filter (\op -> op.name == "eco.type_desc") mlir.mlirModule.body })
                |> Result.mapError ((++) "compilation failed: ")

        Err _ ->
            Err ("the fixture does not parse:\n" ++ text)


{-| Compiles the source text and checks its descriptors.
-}
withDescs : String -> (List MlirOp -> Expectation) -> Expectation
withDescs text check =
    case compile text of
        Ok { descs } ->
            check descs

        Err message ->
            Expect.fail message


{-| Compiles two source texts and checks the descriptors of both.
-}
withDescs2 : String -> String -> (List MlirOp -> List MlirOp -> Expectation) -> Expectation
withDescs2 textA textB check =
    withDescs textA (\a -> withDescs textB (check a))


{-| Returns the key of each unit of the pool that has a descriptor.
-}
poolKeys : List MlirOp -> Dict Units.UnitId (Maybe String)
poolKeys descs =
    List.foldl (\op -> Dict.update (Units.typeDescUnit (Units.opSymbol op)) (\ops -> Just (op :: Maybe.withDefault [] ops))) Dict.empty descs
        |> Dict.map (\id ops -> Slices.descPoolKey stamp id (Units.sortOps ops))


{-| Returns the symbol of the descriptor of the custom type `name`.
-}
symbolOf : String -> List MlirOp -> Maybe String
symbolOf name descs =
    descs
        |> List.filter (\op -> Dict.get "type_name" op.attrs == Just (StringAttr name))
        |> List.head
        |> Maybe.map Units.opSymbol


intAttr : String -> MlirOp -> Maybe Int
intAttr name op =
    case Dict.get name op.attrs of
        Just (IntAttr _ n) ->
            Just n

        _ ->
            Nothing
