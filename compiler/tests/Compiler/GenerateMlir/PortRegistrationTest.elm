module Compiler.GenerateMlir.PortRegistrationTest exposing (suite)

{-| Tests that the generated module tells the runtime the type of every port and
of the flags, by ids that name entries of the module's type table.

On native code a port carries an Elm value, which the host reads and builds by
its type's `eco.type_table` entry (PORT\_002, PORT\_007). The preamble
`@__eco_register_ports` registers each port with its name and its payload
type's id, an `i64` `arith.constant`, and the program's host flags with their
type's id; `@main` carries that id as its `eco.flags_type` attribute, or
`0xFFFFFFFF` when the program takes no flags from the host. The ids are
registered before the type table is built (`Backend.generateTrailer`), so each
must be less than the length of the table's `types` array and name the entry
for its type (CGEN\_099).

The fixtures are graphs built by `generate`, holding an extern `Main.main` and
the given ports and flags, and generated with
`Compiler.GenerateMlir.BackendModule.generateMlirModule`.

  - With an incoming port of a record, an outgoing port of a `List Int` and
    host flags of a tuple, the preamble calls, in order,
    `Elm_Kernel_Platform_registerFlagsType`, then
    `Elm_Kernel_Platform_registerIncomingPort` and
    `Elm_Kernel_Platform_registerOutgoingPort`, and nothing else.
  - Each of those calls ends with an `i64` operand defined by an
    `arith.constant`, whose value is the id of an entry of the type table of
    the right kind (record, list, tuple), and the port calls start with the
    port's name.
  - `@main`'s `eco.flags_type` is the flags call's id.
  - A program with no flags gives `@main` an `eco.flags_type` of `0xFFFFFFFF`
    and no `registerFlagsType` call.
  - The old registration kernels (`registerFlagsDecoder` and the bytes-port
    kernels) are never called.

Among what is not tested: a payload of a custom type (whose entry needs the
graph's constructor shapes), the flags init of an eco/system program (see
`Compiler.GenerateMlir.EcoSystemManagerRegistrationTest`), and the streaming
writers.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BackendModule as Backend
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Data.BitSet as BitSet
import Dict
import Expect
import Mlir.Mlir exposing (MlirAttr(..), MlirModule, MlirOp, MlirType(..))
import Test exposing (Test)
import TestLogic.Generate.CodeGen.Invariants exposing (getArrayAttr, walkOpAndChildren)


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


{-| Returns the MLIR module for a graph holding only an extern `Main.main`, with
`ports` and the host flags' type `maybeFlags`.
-}
generate : List Mono.PortRegistration -> Maybe Mono.MonoType -> MlirModule
generate ports maybeFlags =
    let
        ( mainId, registry ) =
            Registry.getOrCreateSpecId
                (Mono.Global (ModuleName.Canonical Pkg.dummyName "Main") "main")
                Mono.MUnit
                Registry.emptyRegistry

        nodes =
            Array.fromList [ Just (Mono.MonoExtern Mono.MUnit) ]
    in
    Backend.generateMlirModule Config.default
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
            , listCallbacks = Dict.empty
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


{-| The calls of `Elm_Kernel_Platform_register*` kernels in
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


{-| The ops, at any depth, of the `func.func` named `name`.
-}
funcOps : String -> MlirModule -> List MlirOp
funcOps name mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "func.func" && Dict.get "sym_name" op.attrs == Just (StringAttr name))
        |> List.concatMap walkOpAndChildren


{-| The callee of a call op, or `Nothing` for any other op.
-}
calleeOf : MlirOp -> Maybe String
calleeOf op =
    case Dict.get "callee" op.attrs of
        Just (SymbolRefAttr callee) ->
            Just callee

        _ ->
            Nothing


{-| Every callee called anywhere in the module.
-}
allCallees : MlirModule -> List String
allCallees mlirModule =
    List.concatMap walkOpAndChildren mlirModule.body |> List.filterMap calleeOf


{-| The `eco.flags_type` of `@main`, as a list of its one value (empty when
the attribute is missing).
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


{-| The kind tag of each entry of the module's type table, by type id. An
entry is listed only when its first element is its own position, so an id
that is out of range, or names an entry with another id, finds nothing.
-}
typeEntries : MlirModule -> Dict.Dict Int Int
typeEntries mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "eco.type_table")
        |> List.head
        |> Maybe.andThen (getArrayAttr "types")
        |> Maybe.withDefault []
        |> List.indexedMap
            (\position entry ->
                case entry of
                    ArrayAttr _ ((IntAttr _ id) :: (IntAttr _ kind) :: _) ->
                        if id == position then
                            Just ( id, kind )

                        else
                            Nothing

                    _ ->
                        Nothing
            )
        |> List.filterMap identity
        |> Dict.fromList


{-| The type-table kind tags (`Compiler.GenerateMlir.TypeTable.typeKindToTag`)
of a list, a tuple and a record.
-}
listKind : Int
listKind =
    1


tupleKind : Int
tupleKind =
    2


recordKind : Int
recordKind =
    3
