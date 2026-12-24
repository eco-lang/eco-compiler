module Terminal.ExposedTypesTest exposing (suite)

{-| Checks the `head` chains that `eco make --exposed-types` writes
(`Builder.ExposedTypes`), from which eco-test decides which exposed values are
tests. Without these tests, a value of type `Int -> Test` or `List Test`, or a
polymorphic one, could be taken for a test and named in the generated runner,
which would then fail to compile; or an annotated `suite : Test` could be
missed.

There is no fixture: the annotations are built by hand, and the tests drive the
pure encoder, not the command line.

What the tests establish, for `Builder.ExposedTypes.head`:

  - `suite : Test` (the alias `Test.Test` of `Test.Internal.Test`) gives the
    alias, then the custom type.
  - An unannotated test, whose inferred type is `Test.Internal.Test` with no
    alias, gives the custom type alone.
  - `Int -> Test` and `List Test` give nothing.
  - `IndexedSuite`, a custom type of `eco/test` with no arguments, gives
    itself.
  - An alias applied to a type variable gives nothing, even though it stands for
    `Test`, and whether or not the annotation quantifies the variable. A bare
    type variable gives nothing either.
  - A record gives nothing.

For `encodeValue`, the written JSON begins with the value's name, names the
package, module and name of each link of the chain, and has an empty array for
an empty chain. For `encode`, a build with no modules gives a file with
`"version": 1` and an empty module list.

Among what is not tested: an alias with a `Filled` body, the form an alias has
in the annotations the type checker makes (these all have a `Holey` one), the
text of a value's `type`, and the order of modules and values.

-}

import Builder.ExposedTypes as ExposedTypes
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.Json.Encode as E
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The package that defines `Test`.
-}
testPkg : ( String, String )
testPkg =
    ( "elm-explorations", "test" )


{-| The module `Test`, which defines the alias `Test`.
-}
testModule : ModuleName.Canonical
testModule =
    ModuleName.Canonical testPkg "Test"


{-| The module `Test.Internal`, which defines the custom type `Test`.
-}
internalModule : ModuleName.Canonical
internalModule =
    ModuleName.Canonical testPkg "Test.Internal"


{-| The module of eco/test that defines `IndexedSuite`.
-}
indexedModule : ModuleName.Canonical
indexedModule =
    ModuleName.Canonical ( "eco", "test" ) "Test.Indexed"


{-| The module that defines `Int`.
-}
basicsModule : ModuleName.Canonical
basicsModule =
    ModuleName.Canonical ( "elm", "core" ) "Basics"


{-| The module that defines `List`.
-}
listModule : ModuleName.Canonical
listModule =
    ModuleName.Canonical ( "elm", "core" ) "List"


{-| The custom type `Test.Internal.Test`, the type of a test with no alias.
-}
internalTest : Can.Type String
internalTest =
    Can.TType internalModule "Test" []


{-| The alias `Test.Test` of `internalTest`, the type of an annotated test.
-}
aliasTest : Can.Type String
aliasTest =
    Can.TAlias testModule "Test" [] (Can.Holey internalTest)


{-| Returns the annotation of `tipe` that quantifies no type variables.
-}
closed : Can.Type String -> Can.Annotation String
closed tipe =
    Can.Forall Dict.empty tipe


{-| The tests of `head` and of the JSON encoders.
-}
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
