module Compiler.GenerateMlir.EcoSystemManagerRegistrationTest exposing (suite)

{-| Tests that the generated module registers the eco/system effect managers that a
program uses before it calls the program's `main`. A module without the registration
would still be generated, so the mistake would otherwise show only when a program runs.

An _effect-manager leaf_ is a `Mono.MonoManagerLeaf` node: a command or
subscription of a module with an effect manager. When the module that the node
names is in package eco/system, the generated preamble
`@__eco_register_ports` calls `@Eco_System_registerManager_<home>`, where
`<home>` is the module name with every `.` replaced by `_`.

The fixtures are graphs built by `generate`, holding only the given leaves, an
extern `Main.main` and, optionally, a flags init (the `() -> Environment`
function the runtime calls to make an eco/system program's flags). Each is printed
with `Compiler.GenerateMlir.BackendModule.generateProgram`, and the tests read the
printed MLIR text.

  - Two eco/system leaves of the module `System` give exactly one registration
    call in the preamble, and it is the preamble's first call.
  - A leaf of `Socket.Udp` registers `Eco_System_registerManager_Socket_Udp`.
  - With a flags init, the preamble's calls are, in order, the registration and
    `Elm_Kernel_Platform_registerFlagsInit`, and the preamble makes a closure of
    the flags init, which here is the leaf's own specialization.
  - With a manager leaf and no ports or flags, `main` calls the preamble and then
    `Main.main`.
  - An elm/time `Time` leaf gives no registration symbol anywhere in the text, no
    preamble, and a `main` whose one call is of `Main.main`.

Among what is not tested: ports alongside a manager, leaves of two different
eco/system modules, and the streaming writers.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BackendModule as Backend
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Data.BitSet as BitSet
import Dict
import Expect
import Test exposing (Test)


{-| The five registration tests.
-}
suite : Test
suite =
    Test.describe "eco/system effect-manager registration (eco-system-library §3.6)"
        [ Test.test "two eco/system leaves of one home emit exactly one registration call, inside the preamble" <|
            \_ ->
                let
                    preamble =
                        registerPortsBody (generate [ ecoSystemLeaf "System" "command", ecoSystemLeaf "System" "subscription" ] False)
                in
                Expect.all
                    [ \body -> Expect.equal (Just [ "Eco_System_registerManager_System" ]) (Maybe.map (List.filter isManagerRegistration << callees) body)
                    , \body -> Expect.equal (Just (Just "Eco_System_registerManager_System")) (Maybe.map (List.head << callees) body)
                    ]
                    preamble
        , Test.test "a dotted home maps . to _ in the symbol" <|
            \_ ->
                registerPortsBody (generate [ ecoSystemLeaf "Socket.Udp" "subscription" ] False)
                    |> Maybe.map (List.filter isManagerRegistration << callees)
                    |> Expect.equal (Just [ "Eco_System_registerManager_Socket_Udp" ])
        , Test.test "the registration comes first, before the flags init registration" <|
            \_ ->
                case registerPortsBody (generate [ ecoSystemLeaf "System" "command" ] True) of
                    Nothing ->
                        Expect.fail "no @__eco_register_ports function was emitted"

                    Just body ->
                        -- The flags init is the leaf spec here, passed as a closure.
                        Expect.all
                            [ \b ->
                                Expect.equal
                                    [ "Eco_System_registerManager_System", "Elm_Kernel_Platform_registerFlagsInit" ]
                                    (callees b)
                            , \b -> Expect.equal True (String.contains "function = @System_command_$_" b)
                            ]
                            body
        , Test.test "the main entry calls the preamble when only a manager needs it" <|
            \_ ->
                generate [ ecoSystemLeaf "System" "command" ] False
                    |> funcBody "main"
                    |> Maybe.map (List.map specBase << callees)
                    |> Expect.equal (Just [ "__eco_register_ports", "Main_main_$_" ])
        , Test.test "a non-eco/system leaf (elm/time Time) emits no registration and no preamble" <|
            \_ ->
                let
                    text =
                        generate [ timeLeaf ] False
                in
                Expect.all
                    [ \t -> Expect.equal [] (String.indexes "Eco_System_registerManager_" t)
                    , \t -> Expect.equal Nothing (registerPortsBody t)
                    , \t -> Expect.equal (Just [ "Main_main_$_" ]) (Maybe.map (List.map specBase << callees) (funcBody "main" t))
                    ]
                    text
        ]



-- ====== FIXTURES ======


{-| An effect-manager leaf to put in a fixture: the package and module that own
it and the name of the command or subscription.
-}
type alias Leaf =
    { pkg : Pkg.Name
    , home : String
    , name : String
    }


{-| Returns a leaf named `name` in module `home` of package eco/system.
-}
ecoSystemLeaf : String -> String -> Leaf
ecoSystemLeaf home name =
    { pkg = Pkg.ecoSystem, home = home, name = name }


{-| A leaf of elm/time: `Time.every`.
-}
timeLeaf : Leaf
timeLeaf =
    { pkg = ( "elm", "time" ), home = "Time", name = "every" }


{-| The type given to each leaf, `String -> String`: one boxed argument to a boxed result.
-}
leafType : Mono.MonoType
leafType =
    Mono.mFunction Mono.topPoison [ Mono.MString ] Mono.MString


{-| Returns the printed MLIR module for a graph holding `leaves`, in order, and
an extern `Main.main` as the static main. When `withFlags` is true, the graph's
flags init is the first leaf's specialization, which serves only as a function
to name.
-}
generate : List Leaf -> Bool -> String
generate leaves withFlags =
    let
        ( leafIds, registry1 ) =
            List.foldl
                (\leaf ( ids, reg ) ->
                    let
                        ( id, reg1 ) =
                            Registry.getOrCreateSpecId
                                (Mono.Global (ModuleName.Canonical leaf.pkg leaf.home) leaf.name)
                                leafType
                                reg
                    in
                    ( ids ++ [ ( id, leaf ) ], reg1 )
                )
                ( [], Registry.emptyRegistry )
                leaves

        ( mainId, registry2 ) =
            Registry.getOrCreateSpecId
                (Mono.Global (ModuleName.Canonical Pkg.dummyName "Main") "main")
                Mono.MUnit
                registry1

        nodes =
            Array.fromList
                (List.map (\( _, leaf ) -> Just (Mono.MonoManagerLeaf (ModuleName.Canonical leaf.pkg leaf.home) leafType)) leafIds
                    ++ [ Just (Mono.MonoExtern Mono.MUnit) ]
                )

        graph =
            Mono.MonoGraph
                { nodes = nodes
                , main = Mono.StaticMain mainId
                , registry = registry2
                , ctorShapes = Mono.layoutMapEmpty
                , nextLambdaIndex = 0
                , callEdges = Array.repeat (Array.length nodes) Nothing
                , specHasEffects = BitSet.empty
                , specValueUsed = BitSet.empty
                , ports = []
                , flagsDecoder =
                    if withFlags then
                        List.head (List.map Tuple.first leafIds)

                    else
                        Nothing
                , flagsType = Nothing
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
    in
    Backend.generateProgram Config.default graph



-- ====== TEXT HELPERS ======


{-| Returns a symbol up to and including its first `_$_`, so that a spec's
symbol is compared without its suffix; any other symbol is returned unchanged.
-}
specBase : String -> String
specBase sym =
    case String.indexes "_$_" sym of
        i :: _ ->
            String.left (i + 3) sym

        [] ->
            sym


{-| Returns the printed text of the function whose `sym_name` is `name`, or
`Nothing` when `text` has none. The text is split at each `"func.func"() (`, the
prefix the generic MLIR form prints before every function, and the first chunk
containing the symbol name is returned.
-}
funcBody : String -> String -> Maybe String
funcBody name text =
    String.split "\"func.func\"() (" text
        |> List.filter (String.contains ("sym_name = \"" ++ name ++ "\""))
        |> List.head


{-| Returns the printed text of the `@__eco_register_ports` preamble, if any.
-}
registerPortsBody : String -> Maybe String
registerPortsBody =
    funcBody "__eco_register_ports"


{-| Returns the callee symbols named in `body`, in the order they appear, each
read from a `callee = @` up to the next `}`.
-}
callees : String -> List String
callees body =
    String.split "callee = @" body
        |> List.drop 1
        |> List.map (String.split "}" >> List.head >> Maybe.withDefault "")


{-| Tells whether a callee symbol is an eco/system manager registration.
-}
isManagerRegistration : String -> Bool
isManagerRegistration =
    String.startsWith "Eco_System_registerManager_"
