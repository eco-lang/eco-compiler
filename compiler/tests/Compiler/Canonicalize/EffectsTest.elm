module Compiler.Canonicalize.EffectsTest exposing (suite)

{-| Tests for `Compiler.Canonicalize.Effects.checkPayload`, which decides the
types a port, or a program's flags, may carry, for a `PortTarget`. Without them
JavaScript output could accept a type it has no codec for, or native output
could refuse a type it can carry.

JavaScript (`JsPorts`) takes a fixed set of types. The typed path
(`NativePorts`) carries Elm values, so it also takes `Char` and other named
types whose arguments it takes, as a `Can.PayloadNative` holding the type;
whether such a type can really cross is checked after monomorphization
(`Compiler.Monomorphize.PortTypes`).

The types are built by hand: the mock interfaces that test programs compile
against (`Compiler.Elm.Interface.Basic.testIfaces`) have no `Dict` or `Dynamic`
module, so no test program could name those types.

  - `JsPorts` rejects `Char`, a `Dict`, a custom type and `Dynamic` with
    `UnsupportedType` naming the type, and accepts `Int` and a `List Int`.
  - `NativePorts` accepts `Char`, a `Dict`, a custom type and `Dynamic` as
    `PayloadNative`, a `List Char` as a list of a `PayloadNative`, and a record
    holding a custom type.
  - `NativePorts` rejects a type variable, a function, an extensible record,
    and a `Dict` whose value type is a function, with the reason and the
    offending part.

Among what is not tested: aliases, tuples, what `JsPorts` does with a type
variable, a function or an extensible record, and the error reports built from
these results.

-}

import Compiler.Canonicalize.Effects as Effects
import Compiler.Canonicalize.Error as Error
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Dict
import Expect
import Test exposing (Test)


{-| The payload tests, grouped by target.
-}
suite : Test
suite =
    Test.describe "Effects.checkPayload"
        [ Test.describe "JsPorts keeps today's set"
            [ rejectsUnsupported Effects.JsPorts "Char" charType
            , rejectsUnsupported Effects.JsPorts "Dict" dictType
            , rejectsUnsupported Effects.JsPorts "Shape" shapeType
            , rejectsUnsupported Effects.JsPorts "Dynamic" dynamicType
            , Test.test "accepts Int" <|
                \_ -> Expect.equal (Ok Can.PayloadInt) (Effects.checkPayload Effects.JsPorts intType)
            , Test.test "accepts List Int" <|
                \_ -> Expect.equal (Ok (Can.PayloadList Can.PayloadInt)) (Effects.checkPayload Effects.JsPorts (listOf intType))
            ]
        , Test.describe "NativePorts takes named types"
            [ acceptsNative "Char" charType
            , acceptsNative "Dict" dictType
            , acceptsNative "Shape" shapeType
            , acceptsNative "Dynamic" dynamicType
            , Test.test "accepts List Char as a list of a native payload" <|
                \_ ->
                    Expect.equal (Ok (Can.PayloadList (Can.PayloadNative charType)))
                        (Effects.checkPayload Effects.NativePorts (listOf charType))
            , Test.test "accepts a record holding a custom type" <|
                \_ ->
                    Expect.equal
                        (Ok (Can.PayloadRecord (Dict.fromList [ ( "shape", ( 0, Can.PayloadNative shapeType ) ) ])))
                        (Effects.checkPayload Effects.NativePorts
                            (Can.TRecord (Dict.fromList [ ( "shape", Can.FieldType 0 shapeType ) ]) Nothing)
                        )
            ]
        , Test.describe "NativePorts still rejects"
            [ Test.test "a type variable" <|
                \_ ->
                    Expect.equal (Err ( Can.TVar "a", Error.TypeVariable "a" ))
                        (Effects.checkPayload Effects.NativePorts (Can.TVar "a"))
            , Test.test "a function" <|
                \_ ->
                    Expect.equal (Err ( functionType, Error.Function ))
                        (Effects.checkPayload Effects.NativePorts functionType)
            , Test.test "an extensible record" <|
                \_ ->
                    let
                        extensible =
                            Can.TRecord (Dict.fromList [ ( "x", Can.FieldType 0 intType ) ]) (Just "r")
                    in
                    Expect.equal (Err ( extensible, Error.ExtendedRecord ))
                        (Effects.checkPayload Effects.NativePorts extensible)
            , Test.test "a function inside a named type's arguments" <|
                \_ ->
                    Expect.equal (Err ( functionType, Error.Function ))
                        (Effects.checkPayload Effects.NativePorts
                            (Can.TType ModuleName.dict "Dict" [ stringType, functionType ])
                        )
            ]
        ]


{-| Makes a test that `target` rejects `tipe`, a named type called `name`, as an
unsupported type.
-}
rejectsUnsupported : Effects.PortTarget -> String -> Can.Type String -> Test
rejectsUnsupported target name tipe =
    Test.test ("rejects " ++ name) <|
        \_ ->
            Expect.equal (Err ( tipe, Error.UnsupportedType name ))
                (Effects.checkPayload target tipe)


{-| Makes a test that `NativePorts` accepts `tipe`, called `name`, as a
`PayloadNative` of itself.
-}
acceptsNative : String -> Can.Type String -> Test
acceptsNative name tipe =
    Test.test ("accepts " ++ name) <|
        \_ ->
            Expect.equal (Ok (Can.PayloadNative tipe))
                (Effects.checkPayload Effects.NativePorts tipe)



-- ====== TYPES ======


{-| The type `Int`.
-}
intType : Can.Type String
intType =
    Can.TType ModuleName.basics "Int" []


{-| The type `String`.
-}
stringType : Can.Type String
stringType =
    Can.TType ModuleName.string "String" []


{-| The type `Char`.
-}
charType : Can.Type String
charType =
    Can.TType ModuleName.char "Char" []


{-| Returns the type of lists of `element`.
-}
listOf : Can.Type String -> Can.Type String
listOf element =
    Can.TType ModuleName.list "List" [ element ]


{-| The type `Dict String Int`.
-}
dictType : Can.Type String
dictType =
    Can.TType ModuleName.dict "Dict" [ stringType, intType ]


{-| A custom type of the program, `Main.Shape`.
-}
shapeType : Can.Type String
shapeType =
    Can.TType (ModuleName.Canonical ( "author", "project" ) "Main") "Shape" []


{-| The type `Dynamic` of eco/experimental.
-}
dynamicType : Can.Type String
dynamicType =
    Can.TType (ModuleName.Canonical Pkg.ecoExperimental "Dynamic") "Dynamic" []


{-| The type `Int -> Int`, which no port can carry.
-}
functionType : Can.Type String
functionType =
    Can.tLambda intType intType
