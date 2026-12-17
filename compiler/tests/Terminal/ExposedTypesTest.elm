module Terminal.ExposedTypesTest exposing (suite)

{-| Checks the `head` chains that `eco make --exposed-types` writes
(`Builder.ExposedTypes`), from which eco-test decides which exposed values are
tests. Without these tests, a value of type `Int -> Test` or `List Test`, or a
polymorphic one, could be taken for a test and named in the generated runner,
which would then fail to compile; or an annotated `suite : Test` could be
missed.

There is no fixture: the annotations are built by hand, as the type checker
and the canonicalizer leave them in an interface, and the tests drive the pure
encoder, not the command line.

What the tests establish, for `Builder.ExposedTypes.head`:

  - `suite : Test` (the alias `Test.Test` of `Test.Internal.Test`) gives the
    alias, then the custom type.
  - An unannotated test, whose inferred type is `Test.Internal.Test` with no
    alias, gives the custom type alone.
  - `Int -> Test` and `List Test` give nothing.
  - `IndexedSuite`, a custom type of `eco/test` with no arguments, gives
    itself.
  - An alias applied to a type variable, and a bare type variable, give
    nothing, even when the alias stands for `Test`.

For `encodeValue`, the written JSON names the package, module and name of each
link of the chain, and the file carries `"version": 1`.

-}

import Builder.ExposedTypes as ExposedTypes
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.Json.Encode as E
import Dict
import Expect
import Test exposing (Test, describe, test)


testPkg : ( String, String )
testPkg =
    ( "elm-explorations", "test" )


testModule : ModuleName.Canonical
testModule =
    ModuleName.Canonical testPkg "Test"


internalModule : ModuleName.Canonical
internalModule =
    ModuleName.Canonical testPkg "Test.Internal"


indexedModule : ModuleName.Canonical
indexedModule =
    ModuleName.Canonical ( "eco", "test" ) "Test.Indexed"


basicsModule : ModuleName.Canonical
basicsModule =
    ModuleName.Canonical ( "elm", "core" ) "Basics"


listModule : ModuleName.Canonical
listModule =
    ModuleName.Canonical ( "elm", "core" ) "List"


internalTest : Can.Type String
internalTest =
    Can.TType internalModule "Test" []


aliasTest : Can.Type String
aliasTest =
    Can.TAlias testModule "Test" [] (Can.Holey internalTest)


closed : Can.Type String -> Can.Annotation String
closed tipe =
    Can.Forall Dict.empty tipe


suite : Test
suite =
    describe "eco make --exposed-types"
        [ describe "head"
            [ test "an annotated Test gives the alias, then the custom type" <|
                \_ ->
                    ExposedTypes.head (closed aliasTest)
                        |> Expect.equal [ ( testModule, "Test" ), ( internalModule, "Test" ) ]
            , test "an unannotated Test gives the custom type alone" <|
                \_ ->
                    ExposedTypes.head (closed internalTest)
                        |> Expect.equal [ ( internalModule, "Test" ) ]
            , test "Int -> Test gives nothing" <|
                \_ ->
                    ExposedTypes.head (closed (Can.tLambda (Can.TType basicsModule "Int" []) aliasTest))
                        |> Expect.equal []
            , test "List Test gives nothing" <|
                \_ ->
                    ExposedTypes.head (closed (Can.TType listModule "List" [ aliasTest ]))
                        |> Expect.equal []
            , test "an IndexedSuite gives itself" <|
                \_ ->
                    ExposedTypes.head (closed (Can.TType indexedModule "IndexedSuite" []))
                        |> Expect.equal [ ( indexedModule, "IndexedSuite" ) ]
            , test "an alias of Test applied to a free variable gives nothing" <|
                \_ ->
                    ExposedTypes.head
                        (Can.Forall (Dict.singleton "a" ())
                            (Can.TAlias testModule "Phantom" [ ( "a", Can.TVar "a" ) ] (Can.Holey internalTest))
                        )
                        |> Expect.equal []
            , test "a variable in the type gives nothing even without a quantifier" <|
                \_ ->
                    ExposedTypes.head (closed (Can.TAlias testModule "Phantom" [ ( "a", Can.TVar "a" ) ] (Can.Holey internalTest)))
                        |> Expect.equal []
            , test "a bare type variable gives nothing" <|
                \_ ->
                    ExposedTypes.head (Can.Forall (Dict.singleton "a" ()) (Can.TVar "a"))
                        |> Expect.equal []
            , test "a record gives nothing" <|
                \_ ->
                    ExposedTypes.head (closed (Can.TRecord Dict.empty Nothing))
                        |> Expect.equal []
            ]
        , describe "encodeValue"
            [ test "writes each link with its package, module and name" <|
                \_ ->
                    E.encodeUgly (ExposedTypes.encodeValue "suite" (closed aliasTest))
                        |> String.contains "\"head\":[{\"package\":\"elm-explorations/test\",\"module\":\"Test\",\"name\":\"Test\"},{\"package\":\"elm-explorations/test\",\"module\":\"Test.Internal\",\"name\":\"Test\"}]"
                        |> Expect.equal True
            , test "writes the value's name" <|
                \_ ->
                    E.encodeUgly (ExposedTypes.encodeValue "suite" (closed aliasTest))
                        |> String.startsWith "{\"name\":\"suite\",\"type\":"
                        |> Expect.equal True
            , test "an empty chain is an empty array" <|
                \_ ->
                    E.encodeUgly (ExposedTypes.encodeValue "helper" (closed (Can.tLambda (Can.TType basicsModule "Int" []) aliasTest)))
                        |> String.endsWith "\"head\":[]}"
                        |> Expect.equal True
            , test "the file is version 1 with no modules for an empty build" <|
                \_ ->
                    E.encodeUgly (ExposedTypes.encode [])
                        |> Expect.equal "{\"version\":1,\"modules\":[]}"
            ]
        ]
