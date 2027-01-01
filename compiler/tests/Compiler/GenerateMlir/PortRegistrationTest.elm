module Compiler.GenerateMlir.PortRegistrationTest exposing (suite)

{-| A native host reads and builds the values of a program's ports and its flags
by their types, which the generated module describes. The module tells the runtime
which description belongs to which port. If it named the wrong one, or none, the
program would still compile, and a host would misread the values. These tests check
the names.

The function `@__eco_register_ports` calls a runtime kernel for the type of the
_host flags_, the flags a program takes from its host, and one for each port, with the
port's name and the type of its payload. `@main` names the flags type too, in its
attribute `eco.flags_type`, which is `0xFFFFFFFF` when there are no host flags. The
types are described in one of two forms, chosen by the setting `names.typeDescs`: one
`eco.type_table` for the program, with the types named by number, or, by default, one
`eco.type_desc` op for each type, named by its symbol.

The fixtures are graphs that hold an extern `Main.main` and the given ports and flags:
an incoming port of a record, an outgoing port of a `List Int`, and flags of a tuple.
The MLIR is made in memory by
`Compiler.GenerateMlir.BackendModule.generateMlirModule`.

With a type table, the tests establish:

  - Of the kernels whose name starts with `Elm_Kernel_Platform_register`, the
    function calls `registerFlagsType`, `registerIncomingPort` and
    `registerOutgoingPort`, in that order, and no other.
  - The last operand of those calls is an `i64` constant that names an entry of
    the type table, of the tuple, record and list kind in turn.
  - The first operand of a port's call is the port's name.
  - `@main`'s `eco.flags_type` is the number in the flags call.
  - Without host flags, `@main`'s `eco.flags_type` is `0xFFFFFFFF` and only the
    port is registered.
  - The module has no call of `registerFlagsDecoder`, `registerIncomingBytesPort` or
    `registerOutgoingBytesPort`, names for which the runtime has no kernel.

With type descriptors, they establish:

  - The last operands of the three calls are `eco.type_id` ops that name
    descriptors of the tuple, record and list kind in turn. The module has no
    `eco.type_table` at its top level, and no op with the attribute
    `eco.type_key`, which marks a number that stands for a type.
  - `@main`'s `eco.flags_type` is the symbol that the flags call names, and
    `0xFFFFFFFF` without host flags.
  - A descriptor's key is a pair of hashes. Two ports of record types that agree
    in the first hash get two descriptors, and the two calls name one each.

With a type table a type is named by the first hash alone, so those two ports stop
the compiler with a crash. A test cannot catch that, and none covers it.

Among what else is not tested: which of those two descriptors each port names; the
fields of a payload's description beyond its kind; a payload of a custom type, which
would need its constructor shapes in the graph; the flags of an eco/system program (see
`Compiler.GenerateMlir.EcoSystemManagerRegistrationTest`); and the streaming writers,
which write the compiler's real output.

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
import Mlir.Mlir exposing (MlirAttr(..), MlirModule, MlirOp, MlirType(..))
import Test exposing (Test)
import TestLogic.Generate.CodeGen.Invariants exposing (getArrayAttr, walkOpAndChildren)


{-| The registration tests: first those with a type table, then those with type
descriptors, then one more with a type table.
-}
suite : Test
suite =
    Test.describe "port and flags type registration (PORT_002, PORT_007, CGEN_099)"
        [ Test.test "the preamble registers the flags type, then each port, and nothing else" <|
            \_ ->
                registerCalls (generate [ incomingPort, outgoingPort ] (Just flagsType))
                    |> List.map .callee
                    |> Expect.equal
                        [ "Elm_Kernel_Platform_registerFlagsType"
                        , "Elm_Kernel_Platform_registerIncomingPort"
                        , "Elm_Kernel_Platform_registerOutgoingPort"
                        ]
        , Test.test "every registered type id names a type-table entry of the payload's kind" <|
            \_ ->
                let
                    mlirModule =
                        generate [ incomingPort, outgoingPort ] (Just flagsType)

                    entries =
                        typeEntries mlirModule

                    kindOf call =
                        call.typeId |> Maybe.andThen (\id -> Dict.get id entries)
                in
                registerCalls mlirModule
                    |> List.map kindOf
                    |> Expect.equal [ Just tupleKind, Just recordKind, Just listKind ]
        , Test.test "a port registration passes the port's name first" <|
            \_ ->
                registerCalls (generate [ incomingPort, outgoingPort ] Nothing)
                    |> List.map .nameLiteral
                    |> Expect.equal [ Just "inPort", Just "outPort" ]
        , Test.test "@main's eco.flags_type is the registered flags type id" <|
            \_ ->
                let
                    mlirModule =
                        generate [ incomingPort ] (Just flagsType)

                    flagsCallId =
                        registerCalls mlirModule
                            |> List.filter (\call -> call.callee == "Elm_Kernel_Platform_registerFlagsType")
                            |> List.map .typeId
                in
                Expect.equal (List.map Just (mainFlagsType mlirModule)) flagsCallId
        , Test.test "with no host flags, @main's eco.flags_type is 0xFFFFFFFF and the flags type is not registered" <|
            \_ ->
                let
                    mlirModule =
                        generate [ outgoingPort ] Nothing
                in
                Expect.all
                    [ \m -> Expect.equal [ 4294967295 ] (mainFlagsType m)
                    , \m -> Expect.equal [ "Elm_Kernel_Platform_registerOutgoingPort" ] (List.map .callee (registerCalls m))
                    ]
                    mlirModule
        , Test.test "names.typeDescs: every registration names a type descriptor of the payload's kind" <|
            \_ ->
                let
                    mlirModule =
                        generateWith typeDescsConfig [ incomingPort, outgoingPort ] (Just flagsType)

                    kinds =
                        descKinds mlirModule
                in
                Expect.all
                    [ \m ->
                        registerDescs m
                            |> List.map (\( _, d ) -> d |> Maybe.andThen (\sym -> Dict.get sym kinds))
                            |> Expect.equal [ Just tupleKind, Just recordKind, Just listKind ]
                    , \m -> Expect.equal [] (List.filter (\op -> op.name == "eco.type_table") m.body)
                    , \m ->
                        Expect.equal []
                            (List.filter (\op -> Dict.member "eco.type_key" op.attrs)
                                (List.concatMap walkOpAndChildren m.body)
                            )
                    ]
                    mlirModule
        , Test.test "names.typeDescs: @main's eco.flags_type is the flags descriptor, or 0xFFFFFFFF" <|
            \_ ->
                let
                    withFlags =
                        generateWith typeDescsConfig [ incomingPort ] (Just flagsType)

                    flagsDesc =
                        registerDescs withFlags
                            |> List.filter (\( callee, _ ) -> callee == "Elm_Kernel_Platform_registerFlagsType")
                            |> List.map (\( _, d ) -> Maybe.map SymbolRefAttr d)
                in
                Expect.all
                    [ \_ -> Expect.equal (List.map Just (mainFlagsAttr withFlags)) flagsDesc
                    , \_ -> Expect.equal [ IntAttr (Just I64) 4294967295 ] (mainFlagsAttr (generateWith typeDescsConfig [ outgoingPort ] Nothing))
                    ]
                    ()
        , Test.test "names.typeDescs: a first-lane clash gives two descriptors, one per port" <|
            \_ ->
                let
                    mlirModule =
                        generateWith typeDescsConfig [ clashPortU, clashPortV ] Nothing

                    recordDescs =
                        mlirModule.body
                            |> List.filter (\op -> op.name == "eco.type_desc" && Dict.get "kind" op.attrs == Just (IntAttr (Just I32) recordKind))
                            |> List.filterMap
                                (\op ->
                                    case ( Dict.get "sym_name" op.attrs, getArrayAttr "key" op ) of
                                        ( Just (StringAttr sym), Just [ IntAttr _ a, _ ] ) ->
                                            Just ( sym, a )

                                        _ ->
                                            Nothing
                                )

                    portDescs =
                        registerDescs mlirModule |> List.filterMap Tuple.second
                in
                Expect.all
                    [ \_ -> Expect.equal 2 (List.length recordDescs)
                    , \_ -> Expect.equal 1 (List.length (List.foldl (\( _, a ) acc -> if List.member a acc then acc else a :: acc) [] recordDescs))
                    , \_ -> Expect.equal (List.sort (List.map Tuple.first recordDescs)) (List.sort portDescs)
                    ]
                    ()
        , Test.test "the decoder and bytes-port registration kernels are gone" <|
            \_ ->
                allCallees (generate [ incomingPort, outgoingPort ] (Just flagsType))
                    |> List.filter
                        (\callee ->
                            List.member callee
                                [ "Elm_Kernel_Platform_registerFlagsDecoder"
                                , "Elm_Kernel_Platform_registerIncomingBytesPort"
                                , "Elm_Kernel_Platform_registerOutgoingBytesPort"
                                ]
                        )
                    |> Expect.equal []
        ]



-- ====== FIXTURES ======


{-| An incoming port carrying `{ a : Int, b : String }`.
-}
incomingPort : Mono.PortRegistration
incomingPort =
    { name = "inPort"
    , key = "Gauthor\u{0000}project\u{0000}Main\u{0000}inPort"
    , incoming = True
    , payloadType = Mono.mRecord (Dict.fromList [ ( "a", Mono.MInt ), ( "b", Mono.MString ) ])
    }


{-| An outgoing port carrying a record of one field. The field's name and the one in
`clashPortV` collide in the first lane of `Compiler.Core.StableHash`, so the keys of the
two payload types agree in their first half. `Compiler.IR.Mono.StableNamesTest` tests the
same pair of names.
-}
clashPortU : Mono.PortRegistration
clashPortU =
    { name = "clashU"
    , key = "Gauthor\u{0000}project\u{0000}Main\u{0000}clashU"
    , incoming = False
    , payloadType = Mono.mRecord (Dict.fromList [ ( "\u{9C20}\u{9C20}\u{9C20}\u{9C20}\u{9C20}\u{9C20}", Mono.MInt ) ])
    }


{-| The port whose payload type clashes with that of `clashPortU`.
-}
clashPortV : Mono.PortRegistration
clashPortV =
    { name = "clashV"
    , key = "Gauthor\u{0000}project\u{0000}Main\u{0000}clashV"
    , incoming = False
    , payloadType = Mono.mRecord (Dict.fromList [ ( "\u{9CC9}\u{9C06}\u{9BDB}\u{9B08}\u{9CA2}\u{9BE1}", Mono.MInt ) ])
    }


{-| An outgoing port carrying `List Int`.
-}
outgoingPort : Mono.PortRegistration
outgoingPort =
    { name = "outPort"
    , key = "Gauthor\u{0000}project\u{0000}Main\u{0000}outPort"
    , incoming = False
    , payloadType = Mono.mList Mono.MInt
    }


{-| Host flags of type `( Int, Float )`.
-}
flagsType : Mono.MonoType
flagsType =
    Mono.mTuple (Mono.tupleOf Mono.MInt Mono.MFloat Nothing)


{-| The configuration with type descriptors. It sets them explicitly, so that the checks
do not depend on the default.
-}
typeDescsConfig : Config.EcoConfig
typeDescsConfig =
    withTypeDescs True


{-| Returns `Config.default` with `names.typeDescs` set to `on` and the other `names`
settings written out.
-}
withTypeDescs : Bool -> Config.EcoConfig
withTypeDescs on =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = on, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff, facts = Config.FactsOff, factsMost = 50, bodiesOnDemand = Nothing, cacheLimits = Config.defaultCacheLimits } }


{-| Returns the MLIR module for a graph holding only an extern `Main.main`, with
`ports` and the host flags' type `maybeFlags`, with `names.typeDescs` off (a
type table).
-}
generate : List Mono.PortRegistration -> Maybe Mono.MonoType -> MlirModule
generate =
    generateWith (withTypeDescs False)


{-| Returns the module that `generate` describes, but generated under `ecoConfig`.
-}
generateWith : Config.EcoConfig -> List Mono.PortRegistration -> Maybe Mono.MonoType -> MlirModule
generateWith ecoConfig ports maybeFlags =
    let
        ( mainId, registry ) =
            Registry.getOrCreateSpecId
                (Mono.Global (ModuleName.Canonical Pkg.dummyName "Main") "main")
                Mono.MUnit
                Registry.emptyRegistry

        nodes =
            Array.fromList [ Just (Mono.MonoExtern Mono.MUnit) ]
    in
    Backend.generateMlirModule ecoConfig
        (Mono.MonoGraph
            { nodes = nodes
            , main = Mono.StaticMain mainId
            , registry = registry
            , ctorShapes = Mono.layoutMapEmpty
            , nextLambdaIndex = 0
            , callEdges = Array.repeat (Array.length nodes) Nothing
            , specHasEffects = BitSet.empty
            , specValueUsed = BitSet.empty
            , ports = ports
            , flagsDecoder = Nothing
            , flagsType = maybeFlags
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
        )



-- ====== READING THE MODULE ======


{-| One call of a registration kernel in the preamble: the kernel, the value of
the `i64` `arith.constant` its last operand names, and the string literal its
first operand names, when they are so defined.
-}
type alias RegisterCall =
    { callee : String
    , typeId : Maybe Int
    , nameLiteral : Maybe String
    }


{-| Returns the calls of `Elm_Kernel_Platform_register*` kernels in
`@__eco_register_ports`, in order, each with the descriptor symbol of the
`eco.type_id` that defines its last operand, or `Nothing` when no such op does.
-}
registerDescs : MlirModule -> List ( String, Maybe String )
registerDescs mlirModule =
    let
        ops =
            funcOps "__eco_register_ports" mlirModule

        typeIdDesc var =
            ops
                |> List.filter (\op -> op.name == "eco.type_id" && List.any (\( result, _ ) -> result == var) op.results)
                |> List.head
                |> Maybe.andThen
                    (\op ->
                        case Dict.get "desc" op.attrs of
                            Just (SymbolRefAttr sym) ->
                                Just sym

                            _ ->
                                Nothing
                    )
    in
    List.filterMap
        (\op ->
            case calleeOf op of
                Just callee ->
                    if String.startsWith "Elm_Kernel_Platform_register" callee then
                        Just ( callee, List.reverse op.operands |> List.head |> Maybe.andThen typeIdDesc )

                    else
                        Nothing

                Nothing ->
                    Nothing
        )
        ops


{-| Returns the kind tag of each `eco.type_desc` of the module, by its symbol.
-}
descKinds : MlirModule -> Dict.Dict String Int
descKinds mlirModule =
    mlirModule.body
        |> List.filterMap
            (\op ->
                case ( op.name, Dict.get "sym_name" op.attrs, Dict.get "kind" op.attrs ) of
                    ( "eco.type_desc", Just (StringAttr sym), Just (IntAttr _ kind) ) ->
                        Just ( sym, kind )

                    _ ->
                        Nothing
            )
        |> Dict.fromList


{-| Returns the `eco.flags_type` attribute of `@main`, as a list of its one value
(empty when the attribute is missing).
-}
mainFlagsAttr : MlirModule -> List MlirAttr
mainFlagsAttr mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "func.func" && Dict.get "sym_name" op.attrs == Just (StringAttr "main"))
        |> List.filterMap (\op -> Dict.get "eco.flags_type" op.attrs)


{-| Returns the calls of `Elm_Kernel_Platform_register*` kernels in
`@__eco_register_ports`, in order.
-}
registerCalls : MlirModule -> List RegisterCall
registerCalls mlirModule =
    let
        ops =
            funcOps "__eco_register_ports" mlirModule

        definedBy var =
            List.filter (\op -> List.any (\( result, _ ) -> result == var) op.results) ops |> List.head

        intConstant var =
            case definedBy var of
                Just op ->
                    case ( op.name, Dict.get "value" op.attrs, op.results ) of
                        ( "arith.constant", Just (IntAttr _ n), [ ( _, I64 ) ] ) ->
                            Just n

                        _ ->
                            Nothing

                Nothing ->
                    Nothing

        stringLiteral var =
            definedBy var
                |> Maybe.andThen
                    (\op ->
                        case Dict.get "value" op.attrs of
                            Just (StringAttr s) ->
                                Just s

                            _ ->
                                Nothing
                    )
    in
    List.filterMap
        (\op ->
            case calleeOf op of
                Just callee ->
                    if String.startsWith "Elm_Kernel_Platform_register" callee then
                        Just
                            { callee = callee
                            , typeId = List.reverse op.operands |> List.head |> Maybe.andThen intConstant
                            , nameLiteral =
                                if List.length op.operands == 2 then
                                    List.head op.operands |> Maybe.andThen stringLiteral

                                else
                                    Nothing
                            }

                    else
                        Nothing

                Nothing ->
                    Nothing
        )
        ops


{-| Returns the ops, at any depth, of the `func.func` named `name`.
-}
funcOps : String -> MlirModule -> List MlirOp
funcOps name mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "func.func" && Dict.get "sym_name" op.attrs == Just (StringAttr name))
        |> List.concatMap walkOpAndChildren


{-| Returns the callee of a call op, or `Nothing` for an op without one.
-}
calleeOf : MlirOp -> Maybe String
calleeOf op =
    case Dict.get "callee" op.attrs of
        Just (SymbolRefAttr callee) ->
            Just callee

        _ ->
            Nothing


{-| Returns the callee of each call in the module, at any depth.
-}
allCallees : MlirModule -> List String
allCallees mlirModule =
    List.concatMap walkOpAndChildren mlirModule.body |> List.filterMap calleeOf


{-| Returns the `eco.flags_type` of `@main` where it is an `i64`, as a list of its one
value (empty when it is missing or is a descriptor's symbol).
-}
mainFlagsType : MlirModule -> List Int
mainFlagsType mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "func.func" && Dict.get "sym_name" op.attrs == Just (StringAttr "main"))
        |> List.filterMap
            (\op ->
                case Dict.get "eco.flags_type" op.attrs of
                    Just (IntAttr (Just I64) n) ->
                        Just n

                    _ ->
                        Nothing
            )


{-| Returns the kind tag of each entry of the module's type table, by the number
that names the type outside the table: the key at the entry's position in the table's
`type_keys`, or the position itself when the table has none. An entry whose first
element is not its own position is left out.
-}
typeEntries : MlirModule -> Dict.Dict Int Int
typeEntries mlirModule =
    let
        table =
            mlirModule.body
                |> List.filter (\op -> op.name == "eco.type_table")
                |> List.head

        keyAt : Int -> Int
        keyAt position =
            case table |> Maybe.andThen (getArrayAttr "type_keys") of
                Just keys ->
                    case List.drop position keys of
                        (IntAttr _ key) :: _ ->
                            key

                        _ ->
                            -1

                Nothing ->
                    position
    in
    table
        |> Maybe.andThen (getArrayAttr "types")
        |> Maybe.withDefault []
        |> List.indexedMap
            (\position entry ->
                case entry of
                    ArrayAttr _ ((IntAttr _ id) :: (IntAttr _ kind) :: _) ->
                        if id == position then
                            Just ( keyAt position, kind )

                        else
                            Nothing

                    _ ->
                        Nothing
            )
        |> List.filterMap identity
        |> Dict.fromList


{-| The kind tag of a list, as `Compiler.GenerateMlir.TypeTable.typeKindToTag` gives it.
-}
listKind : Int
listKind =
    1


{-| The kind tag of a tuple.
-}
tupleKind : Int
tupleKind =
    2


{-| The kind tag of a record.
-}
recordKind : Int
recordKind =
    3
