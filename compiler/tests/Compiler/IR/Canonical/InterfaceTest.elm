module Compiler.IR.Canonical.InterfaceTest exposing (suite)

{-| Tests for the normal form and the encoding of `Compiler.IR.Canonical.Interface`.

An interface is written with each distinct type once, and a build compares a
module's new interface with the one on disk to decide whether the modules that
import it must be compiled again. A mistake here either makes files large again
or, worse, hides a change and leaves an importer compiled against the old types.

The tests establish:

  - A round trip through the encoding gives back the same interface, whole and
    `Private`, for a hand-written module and for 100 modules of fuzzed types.
  - Uses of one alias, written (`Holey`) and inferred (`Filled`), have one body.
  - An interface does not depend on arrow slots.
  - A change inside an alias of another module changes the interface.
  - The indices of the module's own record aliases are kept, since they order the
    constructor's arguments, and those inside another module's alias are not.
  - Forty levels of aliases that each use the one before twice are put in normal
    form, encoded, decoded and compared. Written out, that is 2^40 types, so the
    test finishes only if no step walks a body at each use.
  - An interface of 200 functions over one 100-field record is under 20 KB.

-}

import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Source as Src
import Dict exposing (Dict)
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test)


{-| The group "Interface", with its tests.
-}
suite : Test
suite =
    Test.describe "Interface"
        [ Test.test "a whole interface survives the round trip" <|
            \_ -> expectRoundTrip (exampleInterface model)
        , Test.test "a private interface survives the round trip" <|
            \_ ->
                let
                    private =
                        I.private (exampleInterface model)
                in
                Expect.equal (Just private)
                    (recode I.dependencyInterfaceEncoder I.dependencyInterfaceDecoder private)
        , Test.fuzzWith { runs = 100, distribution = Test.noDistribution } (Fuzz.listOfLengthBetween 1 6 (typeFuzzer 3)) "fuzzed types survive the round trip" <|
            \types ->
                expectRoundTrip
                    (interfaceOf Dict.empty (Dict.fromList (List.indexedMap (\i t -> ( "v" ++ String.fromInt i, t )) types)))
        , Test.test "written and inferred uses of an alias have one body" <|
            \_ ->
                interfaceOf Dict.empty
                    (Dict.fromList
                        [ ( "a", use Can.Holey "Model" model )
                        , ( "b", use Can.Filled "Model" (zeroIndices model) )
                        ]
                    )
                    |> valueTypes
                    |> (\types -> Expect.equal (Dict.get "a" types) (Dict.get "b" types))
        , Test.test "an interface does not depend on arrow slots" <|
            \_ ->
                let
                    withSlot n =
                        interfaceOf Dict.empty (Dict.singleton "f" (Can.TLambda (TypeIds.SolverRoot n) int int))
                in
                Expect.all
                    [ \_ -> Expect.equal (withSlot 3) (withSlot 8)
                    , \_ -> Expect.equal True (I.same (withSlot 3) (withSlot 8))
                    ]
                    ()
        , Test.test "a change inside another module's alias is a change" <|
            \_ ->
                Expect.equal False (I.same (exampleInterface model) (exampleInterface changedModel))
        , Test.test "an interface is the same as itself read back" <|
            \_ ->
                recode I.interfaceEncoder I.interfaceDecoder (exampleInterface model)
                    |> Maybe.map (I.same (exampleInterface model))
                    |> Expect.equal (Just True)
        , Test.test "a record alias keeps the order of its own fields" <|
            \_ ->
                case interfaceOf (Dict.singleton "Own" (Can.Alias [] model)) Dict.empty |> recode I.interfaceEncoder I.interfaceDecoder of
                    Just (I.Interface i) ->
                        Expect.equal (Just (I.PublicAlias (Can.Alias [] model))) (Dict.get "Own" i.aliases)

                    Nothing ->
                        Expect.fail "the interface did not decode"
        , Test.test "field indices inside another module's alias are dropped" <|
            \_ ->
                interfaceOf (Dict.singleton "Own" (Can.Alias [] (use Can.Holey "Model" model))) Dict.empty
                    |> (\(I.Interface i) -> Dict.get "Own" i.aliases)
                    |> Expect.equal (Just (I.PublicAlias (Can.Alias [] (use Can.Holey "Model" (zeroIndices model)))))
        , Test.test "aliases that double at each level cost their distinct bodies" <|
            \_ ->
                let
                    build () =
                        interfaceOf Dict.empty (Dict.singleton "deep" (doubling 40))
                in
                recode I.interfaceEncoder I.interfaceDecoder (build ())
                    |> Maybe.map (I.same (build ()))
                    |> Expect.equal (Just True)
        , Test.test "a record used by 200 functions is written once" <|
            \_ ->
                let
                    big =
                        List.range 1 100
                            |> List.map (\i -> ( "field" ++ String.fromInt i, Can.FieldType i int ))
                            |> Dict.fromList
                            |> (\fields -> use Can.Holey "Big" (Can.TRecord fields Nothing))
                in
                List.range 1 200
                    |> List.map (\i -> ( "f" ++ String.fromInt i, Can.tLambda big int ))
                    |> Dict.fromList
                    |> interfaceOf Dict.empty
                    |> I.interfaceEncoder
                    |> BE.encode
                    |> Bytes.width
                    |> Expect.lessThan 20000
        ]



-- HELPERS


{-| Returns `x` written with `encoder` and read back with `decoder`.
-}
recode : (a -> BE.Encoder) -> BD.Decoder a -> a -> Maybe a
recode encoder decoder x =
    BD.decode decoder (BE.encode (encoder x))


{-| Expects an interface to survive its encoding.
-}
expectRoundTrip : I.Interface -> Expect.Expectation
expectRoundTrip interface =
    Expect.equal (Just interface) (recode I.interfaceEncoder I.interfaceDecoder interface)


{-| The types of an interface's values.
-}
valueTypes : I.Interface -> Dict Name (Can.Type Name)
valueTypes (I.Interface i) =
    Dict.map (\_ (Can.Forall _ t) -> t) i.values


{-| The interface `I.fromModule` makes for the module `Main` with the given
aliases and with values of the given types, all exposed.
-}
interfaceOf : Dict Name Can.Alias -> Dict Name (Can.Type Name) -> I.Interface
interfaceOf aliases values =
    I.fromModule ( "author", "project" )
        (Can.Module { emptyModule | aliases = aliases })
        (Dict.map (\_ t -> Can.Forall Dict.empty t) values)


{-| The interface of a module with a value, a custom type and an alias that all
mention another module's `Model`, whose body is given.
-}
exampleInterface : Can.Type Name -> I.Interface
exampleInterface modelBody =
    let
        modelUse =
            use Can.Holey "Model" modelBody
    in
    I.fromModule ( "author", "project" )
        (Can.Module
            { emptyModule
                | aliases = Dict.fromList [ ( "Pair", Can.Alias [ "a" ] (Can.TTuple (Can.TVar "a") modelUse Nothing) ) ]
                , unions =
                    Dict.singleton "Msg"
                        (Can.Union
                            { vars = [ "msg" ]
                            , alts = [ Can.Ctor { name = "Got", index = Index.first, numArgs = 2, args = [ modelUse, Can.TVar "msg" ] } ]
                            , numAlts = 1
                            , opts = Can.Normal
                            }
                        )
            }
        )
        (Dict.fromList
            [ ( "update", Can.Forall (Dict.singleton "a" ()) (Can.tLambda (Can.TVar "a") (use Can.Filled "Model" (zeroIndices modelBody))) )
            , ( "unit", Can.Forall Dict.empty Can.TUnit )
            ]
        )


{-| The module `Main` with nothing in it, exposing everything.
-}
emptyModule : Can.ModuleData
emptyModule =
    { name = ModuleName.Canonical ( "author", "project" ) "Main"
    , exports = Can.ExportEverything A.zero
    , docs = Src.NoDocs A.zero []
    , decls = Can.SaveTheEnvironment
    , unions = Dict.empty
    , aliases = Dict.empty
    , binops = Dict.empty
    , effects = Can.NoEffects
    }


{-| A use of the alias `name` of another module, without arguments.
-}
use : (Can.Type Name -> Can.AliasType Name) -> Name -> Can.Type Name -> Can.Type Name
use form name body =
    Can.TAlias (ModuleName.Canonical ( "author", "project" ) "Other") name [] (form body)


{-| A record whose fields are not declared in alphabetical order.
-}
model : Can.Type Name
model =
    Can.TRecord (Dict.fromList [ ( "a", Can.FieldType 1 int ), ( "b", Can.FieldType 0 Can.TUnit ) ]) Nothing


{-| `model` with the type of one field changed.
-}
changedModel : Can.Type Name
changedModel =
    Can.TRecord (Dict.fromList [ ( "a", Can.FieldType 1 Can.TUnit ), ( "b", Can.FieldType 0 Can.TUnit ) ]) Nothing


{-| A record type with its field indices 0, as the type checker gives them.
-}
zeroIndices : Can.Type Name -> Can.Type Name
zeroIndices t =
    case t of
        Can.TRecord fields ext ->
            Can.TRecord (Dict.map (\_ (Can.FieldType _ ft) -> Can.FieldType 0 ft) fields) ext

        _ ->
            t


{-| An alias of a pair of the alias of the level below, `n` levels deep.
-}
doubling : Int -> Can.Type Name
doubling n =
    List.foldl (\i t -> use Can.Holey ("Level" ++ String.fromInt i) (Can.TTuple t t Nothing)) int (List.range 1 n)


{-| The type `Int`.
-}
int : Can.Type Name
int =
    Can.TType ModuleName.basics "Int" []


{-| A fuzzer for types nested at most `depth` levels. An alias is named after
its body, so that every use of one alias has one body, as in a real program.
-}
typeFuzzer : Int -> Fuzzer (Can.Type Name)
typeFuzzer depth =
    if depth <= 0 then
        Fuzz.oneOfValues [ int, Can.TUnit, Can.TVar "a", Can.TVar "b" ]

    else
        let
            sub =
                typeFuzzer (depth - 1)
        in
        Fuzz.oneOf
            [ sub
            , Fuzz.map3 (\slot -> Can.TLambda (TypeIds.SolverRoot slot)) (Fuzz.intRange 0 5) sub sub
            , Fuzz.map (\args -> Can.TType ModuleName.basics "T" args) (Fuzz.listOfLengthBetween 0 2 sub)
            , Fuzz.map2 (\x y -> Can.TRecord (Dict.fromList [ ( "x", Can.FieldType 0 x ), ( "y", Can.FieldType 1 y ) ]) Nothing) sub sub
            , Fuzz.map3 Can.TTuple sub sub (Fuzz.maybe sub)
            , Fuzz.map2 (\arg body -> Can.TAlias ModuleName.basics "P" [ ( "a", arg ) ] (Can.Holey body)) sub sub
            , Fuzz.map (\args -> use Can.Holey ("Alias" ++ String.fromInt (List.length args)) (Can.TType ModuleName.basics "U" (List.map (\_ -> int) args))) (Fuzz.listOfLengthBetween 0 3 Fuzz.unit)
            ]
