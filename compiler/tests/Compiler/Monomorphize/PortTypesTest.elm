module Compiler.Monomorphize.PortTypesTest exposing (suite)

{-| Tests of `Compiler.Monomorphize.PortTypes.check`, which rejects a port or flags
type whose values cannot be read and built outside Elm code from the type alone. A
type it let through by mistake could fail only when the program runs.

The fixtures are `MonoGraph`s without nodes, built by `graphWith`. What the check
reads of them is the ports, the host flags' type, the constructor shapes, and the
registry, where it finds the module of a port.

  - Accepted as an outgoing port's payload: a record of a `List Int` and a
    `Maybe String`; an `Array Int`, though the table has no constructors for it, since
    the elm/core `JsArray` inside an `Array` is the runtime's own; a custom type
    whose constructor holds an `Int`; and a phantom argument, the `Regex` of `Id Regex`
    for `type Id a = Id Int`, which no value holds.
  - Rejected as an incoming port's payload, with a `PORT TYPE` message that
    mentions the part at fault: a `Task`, which holds functions; a `Regex`, whose
    values only a kernel makes; a `Kv`, whose constructor holds eco/system's
    `JsArray`; a custom type with a function in the constructor of a type it holds
    only as a field (`Shape = Circle Point`, `Point = Point (Int -> Int)`); and a
    custom type with no constructors in the table; and one that is not in the table, as an
    instance of a nested type is not that the program does not name, whose message says that the
    type holds itself at larger and larger types.
  - The message for a rejected port names it as `Module.port`.
  - A `Task` as the host flags' type is rejected, and the message names
    `the flags`. A graph with a flags init but no `flagsType`, as a program that takes
    eco/system's `Environment` has, is accepted.

Among what is not tested: a type variable left in a payload, a graph with several
rejected types, the report `Builder.Reporting.Exit` builds from the message, and
whether the pipelines run the check.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.PortTypes as PortTypes
import Data.BitSet as BitSet
import Dict
import Expect
import Test exposing (Test)


{-| The tests that the module docstring lists.
-}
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
            , rejects "a custom type that is not in the table" (nested (Mono.mList Mono.MInt)) "holds itself at larger and larger types"
            , rejects "a nested type, for the instance in its field" (nested Mono.MInt) "Main.Nested (List Int)"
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


{-| Builds a test, named `label`, that an outgoing port of `payload` passes the check.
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


{-| Builds a test, named `label`, that an incoming port of `payload` is rejected with
a `PORT TYPE` message that mentions `part`.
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


{-| The module `Main` of an application, home of the ports and of the fixtures' own types.
-}
mainHome : ModuleName.Canonical
mainHome =
    ModuleName.Canonical ( "author", "project" ) "Main"


{-| `Maybe String`.
-}
maybeString : Mono.MonoType
maybeString =
    Mono.mCustom ModuleName.maybe "Maybe" [ Mono.MString ]


{-| `Array Int`. `shapes` has no entry for it.
-}
arrayInt : Mono.MonoType
arrayInt =
    Mono.mCustom ModuleName.array "Array" [ Mono.MInt ]


{-| The `Regex` of elm/regex, whose values only a kernel makes.
-}
regex : Mono.MonoType
regex =
    Mono.mCustom (ModuleName.Canonical ( "elm", "regex" ) "Regex") "Regex" []


{-| `Task String Int`.
-}
task : Mono.MonoType
task =
    Mono.mCustom ModuleName.platform "Task" [ Mono.MString, Mono.MInt ]


{-| The `Kv String Int` of eco/system.
-}
kv : Mono.MonoType
kv =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "Kv") "Kv" [ Mono.MString, Mono.MInt ]


{-| The `JsArray Int` of eco/system, which `shapes` puts in a field of `kv`.
-}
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


{-| Returns the type `Id a` for `type Id a = Id Int`. `shapes` has only `Id Regex`.
-}
idOf : Mono.MonoType -> Mono.MonoType
idOf a =
    Mono.mCustom mainHome "Id" [ a ]


{-| Returns the type `Nested a` for `type Nested a = Nest (Nested (List a))`. `shapes` has only
`Nested Int`.
-}
nested : Mono.MonoType -> Mono.MonoType
nested a =
    Mono.mCustom mainHome "Nested" [ a ]


{-| A custom type whose entry in the table has no constructors.
-}
noCtors : Mono.MonoType
noCtors =
    Mono.mCustom mainHome "Empty" []


{-| The constructor shapes of the fixtures' custom types.
-}
shapes : Mono.LayoutMap (List Mono.CtorShape)
shapes =
    Mono.layoutMapEmpty
        |> Mono.layoutMapInsert noCtors []
        |> Mono.layoutMapInsert (nested Mono.MInt) [ { name = "Nest", tag = 0, fieldTypes = [ nested (Mono.mList Mono.MInt) ] } ]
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


{-| Returns the registration of an outgoing port `name` of `Main` with the given payload
type.
-}
outgoing : String -> Mono.MonoType -> Mono.PortRegistration
outgoing name payload =
    { name = name, key = portKey name, incoming = False, payloadType = payload }


{-| Returns the registration of an incoming port `name` of `Main` with the given payload
type.
-}
incoming : String -> Mono.MonoType -> Mono.PortRegistration
incoming name payload =
    { name = name, key = portKey name, incoming = True, payloadType = payload }


{-| Returns the key of the global `name` of `Main`, by which the check finds a port's
module.
-}
portKey : String -> String
portKey name =
    Mono.toComparableGlobal (Mono.Global mainHome name)


{-| Builds a graph with no nodes, the given ports and host flags' type, and the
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
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }


{-| Returns the graph with a flags init, as an eco/system `Environment` program has
in place of host flags.
-}
withFlagsInit : Mono.MonoGraph -> Mono.MonoGraph
withFlagsInit (Mono.MonoGraph g) =
    Mono.MonoGraph { g | flagsDecoder = Just 0 }
