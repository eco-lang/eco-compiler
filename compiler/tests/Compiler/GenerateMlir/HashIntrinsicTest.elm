module Compiler.GenerateMlir.HashIntrinsicTest exposing (suite)

{-| Tests that a call of eco/system's value hash (`Eco.Kernel.FNV.hash`) on an Int
or a String is emitted as the `eco.hash` op while the setting `hashIntrinsic` is on,
and that on an Int it is a call of the kernel while the setting is off. Both forms are
meant to give the same hash, so a program's results would not show which was emitted.

Each fixture is a graph whose static main is `Main.main`, defined as the hash of
one literal, printed with `Compiler.GenerateMlir.BackendModule.generateProgram`;
the tests read the printed MLIR text.

  - An Int argument gives `eco.hash` with kind `int`, and no kernel call.
  - A String argument gives `eco.hash` with kind `string`, and no kernel call.
  - With `hashIntrinsic` off, the Int argument gives a call of
    `Eco_Kernel_FNV_hash` and no `eco.hash`.

Among what is not tested: arguments of other types, such as tuples and records, which
`test/eco-system/src/HashTypedTest.elm` covers, and the hashes that the ops compute, which
`test/codegen/hash_inline_matches_runtime.mlir` compares with the runtime's.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BackendModule as Backend
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.Core.Annotation as A
import Data.BitSet as BitSet
import Dict
import Expect
import Test exposing (Test)


{-| The three tests, two with `hashIntrinsic` on and one with it off.
-}
suite : Test
suite =
    Test.describe "Compiler.GenerateMlir: FNV.hash at a known type is eco.hash"
        [ Test.test "an Int argument is eco.hash of kind int, not a kernel call" <|
            \_ ->
                generate Config.default (Mono.LInt 7) Mono.MInt
                    |> Expect.all
                        [ \t -> String.contains "\"eco.hash\"" t |> Expect.equal True
                        , \t -> String.contains "kind = \"int\"" t |> Expect.equal True
                        , \t -> String.contains "Eco_Kernel_FNV_hash" t |> Expect.equal False
                        ]
        , Test.test "a String argument is eco.hash of kind string, not a kernel call" <|
            \_ ->
                generate Config.default (Mono.LStr "abc") Mono.MString
                    |> Expect.all
                        [ \t -> String.contains "\"eco.hash\"" t |> Expect.equal True
                        , \t -> String.contains "kind = \"string\"" t |> Expect.equal True
                        , \t -> String.contains "Eco_Kernel_FNV_hash" t |> Expect.equal False
                        ]
        , Test.test "with hashIntrinsic off, an Int argument calls the kernel" <|
            \_ ->
                generate { default | hashIntrinsic = False } (Mono.LInt 7) Mono.MInt
                    |> Expect.all
                        [ \t -> String.contains "\"eco.hash\"" t |> Expect.equal False
                        , \t -> String.contains "Eco_Kernel_FNV_hash" t |> Expect.equal True
                        ]
        ]


{-| The default configuration, as a local name because record update syntax does not take
a qualified one.
-}
default : Config.EcoConfig
default =
    Config.default



-- ====== FIXTURES ======


{-| Returns the printed MLIR module for a graph whose static main is
`Main.main = FNV.hash <literal>`, generated under `cfg`.
-}
generate : Config.EcoConfig -> Mono.Literal -> Mono.MonoType -> String
generate cfg literal argType =
    let
        ( mainId, registry ) =
            Registry.getOrCreateSpecId
                (Mono.Global (ModuleName.Canonical Pkg.dummyName "Main") "main")
                Mono.MInt
                Registry.emptyRegistry

        hashCall =
            Mono.MonoCall A.zero
                (Mono.MonoVarKernel A.zero "Eco" "FNV" "hash" (Mono.mFunction Mono.topPoison [ argType ] Mono.MInt))
                [ Mono.MonoLiteral literal argType ]
                Mono.MInt
                kernelCallInfo

        -- a saturated call of a kernel, as GlobalOptimize.computeCallInfo marks it
        kernelCallInfo =
            let
                info =
                    Mono.defaultCallInfo
            in
            { info | callModel = Mono.FlattenedExternal, callKind = Mono.CallDirectFlat, evaluatorReturnType = Mono.MInt }

        nodes =
            Array.fromList [ Just (Mono.MonoDefine hashCall Mono.MInt) ]

        graph =
            Mono.MonoGraph
                { nodes = nodes
                , main = Mono.StaticMain mainId
                , registry = registry
                , ctorShapes = Mono.layoutMapEmpty
                , nextLambdaIndex = 0
                , callEdges = Array.repeat (Array.length nodes) Nothing
                , specHasEffects = BitSet.empty
                , specValueUsed = BitSet.empty
                , ports = []
                , flagsDecoder = Nothing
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
    Backend.generateProgram cfg graph
