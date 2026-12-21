module Compiler.Monomorphize.PortTypesTest exposing (suite)

{-| Tests for `Compiler.Monomorphize.PortTypes.check`, which rejects the port and
flags types a native program cannot carry, after monomorphization, when every
type is concrete and its constructors are known.

The fixtures are `MonoGraph`s built by `graphWith`, holding no nodes: only the
ports, the host flags' type and the constructor shapes the check reads.

  - Accepted: a record of a `List Int` and a `Maybe String`; an `Array Int`
    (whose `Elm.JsArray` inside is the runtime's); a custom type whose
    constructors hold only data; and a phantom argument (`Id Regex` for
    `type Id a = Id Int`), which no value holds.
  - Rejected, with a `PORT TYPE` message naming the port as `Module.port`:
    a `Task`, which holds functions; a `Regex`, which only its kernel knows;
    a `Kv`, whose constructor holds eco/system's `JsArray`; a custom type with
    a function in the constructor of a type it holds only as a field
    (`Shape = Circle Point`, `Point = Point (Int -> Int)`); and a custom type
    with no constructors in the table.
  - Host flags are checked too, and named `the flags`; a graph with no
    `flagsType`, as an eco/system `Environment` program has, is accepted
    whatever its flags init is.

Among what is not tested: a type variable left in a payload (monomorphization
gives none), the report `Builder.Reporting.Exit` builds from the message, and
the wiring of the check into the pipelines.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.PortTypes as PortTypes
import Data.BitSet as BitSet
import Dict
import Expect
import Test exposing (Test)


suite : Test
suite =
    Test.describe "PortTypes.check"
        [ Test.describe "accepts"
            [ accepts "a record of a list and a maybe"
                (Mono.mRecord
                    (Dict.fromList
                        [ ( "items", Mono.mList Mono.MInt )
                        , ( "label", maybeString )
                        ]
                    )
                )
            , accepts "an Array Int" arrayInt
            , accepts "a custom type of data" circle
            , accepts "a phantom argument" (idOf regex)
            ]
        , Test.describe "rejects"
            [ rejects "a Task" task "Platform.Task"
            , rejects "a Regex" regex "Regex.Regex"
            , rejects "a Kv, through its eco/system JsArray" kv "JsArray.JsArray"
            , rejects "a function in a nested-only constructor" shape "->"
            , rejects "a custom type with no constructors" noCtors "Main.Empty"
            ]
        , Test.test "names the port by module and name" <|
            \_ ->
                case PortTypes.check (graphWith [ outgoing "sendRegex" regex ] Nothing) of
                    Err message ->
                        Expect.equal True (String.contains "the port Main.sendRegex" message)

                    Ok _ ->
                        Expect.fail "expected the port to be rejected"
        , Test.test "checks the host flags" <|
            \_ ->
                case PortTypes.check (graphWith [] (Just task)) of
                    Err message ->
                        Expect.equal True (String.startsWith "PORT TYPE\nthe flags" message)

                    Ok _ ->
                        Expect.fail "expected the flags to be rejected"
        , Test.test "a program with no host flags (an eco/system Environment program) has none to check" <|
            \_ ->
                case PortTypes.check (withFlagsInit (graphWith [] Nothing)) of
                    Ok _ ->
                        Expect.pass

                    Err message ->
                        Expect.fail message
        ]


{-| A test that an outgoing port of `payload`, described by `label`, passes.
-}
accepts : String -> Mono.MonoType -> Test
accepts label payload =
    Test.test label <|
        \_ ->
            case PortTypes.check (graphWith [ outgoing "out" payload ] Nothing) of
                Ok _ ->
                    Expect.pass

                Err message ->
                    Expect.fail message


{-| A test that an incoming port of `payload`, described by `label`, is
rejected with a `PORT TYPE` message that mentions `part`.
-}
rejects : String -> Mono.MonoType -> String -> Test
rejects label payload part =
    Test.test label <|
        \_ ->
            case PortTypes.check (graphWith [ incoming "inp" payload ] Nothing) of
                Err message ->
                    Expect.all
                        [ \m -> Expect.equal True (String.startsWith "PORT TYPE\n" m)
                        , \m ->
                            if String.contains part m then
                                Expect.pass

                            else
                                Expect.fail ("expected the message to mention " ++ part ++ ": " ++ m)
                        ]
                        message

                Ok _ ->
                    Expect.fail "expected the payload to be rejected"



-- ====== TYPES ======


mainHome : ModuleName.Canonical
mainHome =
    ModuleName.Canonical ( "author", "project" ) "Main"


maybeString : Mono.MonoType
maybeString =
    Mono.mCustom ModuleName.maybe "Maybe" [ Mono.MString ]


arrayInt : Mono.MonoType
arrayInt =
    Mono.mCustom ModuleName.array "Array" [ Mono.MInt ]


regex : Mono.MonoType
regex =
    Mono.mCustom (ModuleName.Canonical ( "elm", "regex" ) "Regex") "Regex" []


task : Mono.MonoType
task =
    Mono.mCustom ModuleName.platform "Task" [ Mono.MString, Mono.MInt ]


kv : Mono.MonoType
kv =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "Kv") "Kv" [ Mono.MString, Mono.MInt ]


ecoJsArray : Mono.MonoType
ecoJsArray =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "JsArray") "JsArray" [ Mono.MInt ]


{-| `type Circle = Circle Int`: data only.
-}
circle : Mono.MonoType
circle =
    Mono.mCustom mainHome "Circle" []


{-| `type Shape = Circle Point`, with `Point` held only as its field.
-}
shape : Mono.MonoType
shape =
    Mono.mCustom mainHome "Shape" []


{-| `type Point = Point (Int -> Int)`.
-}
point : Mono.MonoType
point =
    Mono.mCustom mainHome "Point" []


{-| `type Id a = Id Int` at `a`.
-}
idOf : Mono.MonoType -> Mono.MonoType
idOf a =
    Mono.mCustom mainHome "Id" [ a ]


{-| A custom type the table has no constructors for.
-}
noCtors : Mono.MonoType
noCtors =
    Mono.mCustom mainHome "Empty" []


{-| The constructor shapes of the fixtures' custom types.
-}
shapes : Mono.LayoutMap (List Mono.CtorShape)
shapes =
    Mono.layoutMapEmpty
        |> Mono.layoutMapInsert circle [ { name = "Circle", tag = 0, fieldTypes = [ Mono.MInt ] } ]
        |> Mono.layoutMapInsert shape [ { name = "Circle", tag = 0, fieldTypes = [ point ] } ]
        |> Mono.layoutMapInsert point [ { name = "Point", tag = 0, fieldTypes = [ Mono.mFunction Mono.topPoison [ Mono.MInt ] Mono.MInt ] } ]
        |> Mono.layoutMapInsert (idOf regex) [ { name = "Id", tag = 0, fieldTypes = [ Mono.MInt ] } ]
        |> Mono.layoutMapInsert kv [ { name = "Kv", tag = 0, fieldTypes = [ Mono.MInt, ecoJsArray ] } ]
        |> Mono.layoutMapInsert regex [ { name = "Regex", tag = 0, fieldTypes = [] } ]
        |> Mono.layoutMapInsert task [ { name = "Task", tag = 0, fieldTypes = [] } ]
        |> Mono.layoutMapInsert maybeString
            [ { name = "Nothing", tag = 0, fieldTypes = [] }
            , { name = "Just", tag = 1, fieldTypes = [ Mono.MString ] }
            ]



-- ====== GRAPHS ======


outgoing : String -> Mono.MonoType -> Mono.PortRegistration
outgoing name payload =
    { name = name, key = portKey name, incoming = False, payloadType = payload }


incoming : String -> Mono.MonoType -> Mono.PortRegistration
incoming name payload =
    { name = name, key = portKey name, incoming = True, payloadType = payload }


portKey : String -> String
portKey name =
    Mono.toComparableGlobal (Mono.Global mainHome name)


{-| A graph with no nodes, the given ports and host flags' type, and the
fixtures' constructor shapes. Each port's global has a registry entry, as a
port specialization would, so that the message can name its module.
-}
graphWith : List Mono.PortRegistration -> Maybe Mono.MonoType -> Mono.MonoGraph
graphWith ports flagsType =
    let
        registry =
            List.foldl
                (\port_ reg ->
                    Tuple.second
                        (Registry.getOrCreateSpecId (Mono.Global mainHome port_.name)
                            (Mono.mFunction Mono.topPoison [ port_.payloadType ] Mono.MUnit)
                            reg
                        )
                )
                Registry.emptyRegistry
                ports
    in
    Mono.MonoGraph
        { nodes = Array.empty
        , main = Mono.StaticMain 0
        , registry = registry
        , ctorShapes = shapes
        , nextLambdaIndex = 0
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = ports
        , flagsDecoder = Nothing
        , flagsType = flagsType
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , repr = Mono.emptyReprInfo
        }


{-| The graph with a flags init, as an eco/system `Environment` program has
in place of host flags.
-}
withFlagsInit : Mono.MonoGraph -> Mono.MonoGraph
withFlagsInit (Mono.MonoGraph g) =
    Mono.MonoGraph { g | flagsDecoder = Just 0 }
