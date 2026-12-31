module Compiler.GenerateMlir.Functions exposing
    ( generateMainEntry, RuntimeTypeIds, registerRuntimeTypes
    , generateNode, generateKernelDecl
    )

{-| Each top-level definition of a monomorphized program becomes one or more
MLIR `func.func` ops, and this module builds them.

A _node_ is one specialization of a top-level definition: a function or value,
a tail-recursive function, a constructor, an enum constructor, an extern, an
effect-manager leaf or a port. `generateNode` turns one node into its function
ops. A node's name is `<Module>_<name>_$_<H>` (`accessor_<field>_$_<H>` for a
record accessor), with some variations, where `H` is a stable hash or, when the
registry has no stable symbol for the specialization, its SpecId.
`Compiler.IR.Mono.StableNames.symbolOf` gives the name from the registry, so a
reference to a specialization can be named from its SpecId alone.
`generateNode` clears `varMappings`, `sretTailLayout` and `splitAggParams` before
returning the context, so the next node cannot see this node's variables.

A few terms recur. A _thunk_ is the nullary function a top-level value compiles
to. _CAF memoisation_ gives a thunk an `eco.global` slot, its _CAF slot_, and
the attribute `eco.caf_memo`, so that lowering can make it compute its value
once. A function with a promoted result or promoted parameters is emitted as a
_worker_ with the promoted ABI and a _shim_ under the original name that keeps the
boxed ABI by calling the worker. The worker's name is the original name and a
suffix: a `$sret` worker returns each field of its result, a tuple or a
constructor's value, separately, and a `$psplit` worker takes promoted parameters
as their fields. A `$hashed` worker (`Compiler.GenerateMlir.HashedSpine`), which
returns the result already wrapped by `Hash.hashed`, is an extra function beside
the original one and has no shim. The closures of lambdas, which can have captures,
are not compiled here but by `Compiler.GenerateMlir.Lambdas`.

A specialization of certain elm/core `List` functions, such as `List.map` and
`List.reverse`, can have a _list template_ (`Compiler.MonoOpt.ListTemplate`). Its
function then does its work with an `eco.list.*` op in place of its compiled code,
unless the function has a `$sret` or `$psplit` worker or the op cannot be built
from its parameters.

The module also builds the program entry point `@main` with its registration
preamble `@__eco_register_ports`, and the stub declarations of kernel
functions.

@docs generateMainEntry, RuntimeTypeIds, registerRuntimeTypes
@docs generateNode, generateKernelDecl

-}

import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.LogicalTypes as LogicalTypes
import Compiler.GenerateMlir.Names as Names
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.Patterns as Patterns
import Compiler.GenerateMlir.TailRec as TailRec
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as Test
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Dict
import Hash
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirRegion, MlirType(..), Visibility(..))
import Set
import System.Crash exposing (crash)



-- ====== GENERATE MAIN ENTRY ======


{-| The TypeIds (`Ctx.getOrCreateTypeIdForMonoType`) of the types the
registration preamble hands to the runtime: each port's payload type, by the
port's `key`, and the host flags' type, `Nothing` when the program takes no flags
from the host.
-}
type alias RuntimeTypeIds =
    { ports : Dict.Dict String Int
    , flags : Maybe Int
    }


{-| Registers every port's payload type and the host flags' type `flagsType`
in the context's type registry (`Ctx.getOrCreateTypeIdForMonoType`), and
returns their ids with the context. The type table, or the type descriptors, must
be built from the context returned or a later one, so that every type the preamble
passes is among them.
-}
registerRuntimeTypes : List Mono.PortRegistration -> Maybe Mono.MonoType -> Ctx.Context -> ( RuntimeTypeIds, Ctx.Context )
registerRuntimeTypes ports flagsType ctx0 =
    let
        ( portIds, ctx1 ) =
            List.foldl
                (\port_ ( acc, c ) ->
                    let
                        ( typeId, c1 ) =
                            Ctx.getOrCreateTypeIdForMonoType port_.payloadType c
                    in
                    ( Dict.insert port_.key typeId acc, c1 )
                )
                ( Dict.empty, ctx0 )
                ports

        ( flagsId, ctx2 ) =
            case flagsType of
                Just t ->
                    Tuple.mapFirst Just (Ctx.getOrCreateTypeIdForMonoType t ctx1)

                Nothing ->
                    ( Nothing, ctx1 )
    in
    ( { ports = portIds, flags = flagsId }, ctx2 )


{-| The value of `@main`'s `eco.flags_type` when the program takes no flags
from the host: `ECO_TYPE_NONE`, the 32-bit all-ones id that names no entry.
-}
noFlagsType : Int
noFlagsType =
    0xFFFFFFFF


{-| Builds the program entry point `@main`, which calls the function of the
main specialization and returns its result, together with the
`@__eco_register_ports` function that `@main` calls first when there is
anything to register.

`typeIds` are the ids `registerRuntimeTypes` gave the ports' payload
types and the host flags' type, and `flagsDecoder` the flags init of an
eco/system program. `managers` is the set of home modules of the eco/system
effect managers to register. `@main` carries the host flags' type id as the
`i64` attribute `eco.flags_type` (when `Ctx.typeDescsOn`, the symbol of
the flags type's descriptor), or `noFlagsType` when there is none, and,
under chunked lists, the `eco.list_chunks` attribute, which tells lowering that
the program uses chunked lists. If `Config.ordinaryMaybes` gives a reason,
`@main` carries it as the string attribute `eco.ordinary_maybes`, with which the
native back end refuses the program. If it gives none, the compile crashes unless
the types of `exchangedMaybes` are nullable. The returned context records the
registration kernels as kernel declarations.

-}
generateMainEntry : Ctx.Context -> RuntimeTypeIds -> List Mono.PortRegistration -> Maybe Mono.SpecId -> Set.Set String -> Mono.MainInfo -> ( List MlirOp, Ctx.Context )
generateMainEntry ctx typeIds ports flagsDecoder managers mainInfo =
    case mainInfo of
        Mono.StaticMain mainSpecId ->
            let
                ( portFnOps, ctxPorts ) =
                    generateRegisterPorts ctx typeIds ports flagsDecoder managers

                ctxMain =
                    { ctxPorts | nextVar = 0, varMappings = Dict.empty }

                -- Registration must happen before the program's main runs.
                ( preambleOps, ctx0 ) =
                    if List.isEmpty portFnOps then
                        ( [], ctxMain )

                    else
                        let
                            ( regVar, ctxA ) =
                                Ctx.freshVar ctxMain

                            ( ctxB, regCallOp ) =
                                Ops.ecoCallNamed ctxA regVar "__eco_register_ports" [] Types.ecoValue
                        in
                        ( [ regCallOp ], ctxB )

                ( callVar, ctx1 ) =
                    Ctx.freshVar ctx0

                mainFuncName : String
                mainFuncName =
                    Ctx.symbolOf mainSpecId ctx

                ( ctx2, callOp ) =
                    Ops.ecoCallNamed ctx1 callVar mainFuncName [] Types.ecoValue

                ( ctx3, returnOp ) =
                    Ops.ecoReturn ctx2 callVar Types.ecoValue

                region : MlirRegion
                region =
                    Ops.mkRegion [] (preambleOps ++ [ callOp ]) returnOp

                ( ctx4, mainOp0 ) =
                    Ops.funcFunc ctx3 "main" [] Types.ecoValue region

                mainOp1 =
                    if ctx.ecoConfig.list.chunks then
                        { mainOp0 | attrs = Dict.insert "eco.list_chunks" UnitAttr mainOp0.attrs }

                    else
                        mainOp0

                mainOp2 =
                    case Config.ordinaryMaybes ctx.ecoConfig of
                        Just reason ->
                            { mainOp1 | attrs = Dict.insert "eco.ordinary_maybes" (StringAttr reason) mainOp1.attrs }

                        Nothing ->
                            checkExchangedMaybes ctx mainOp1

                -- The host flags' type, which lowering bakes into `__eco_program_info`
                -- so that a host can build the flags before the program starts. With type
                -- descriptors on, it is the flags type's descriptor symbol.
                flagsTypeAttr =
                    case typeIds.flags of
                        Just flagsId ->
                            if Ctx.typeDescsOn ctx then
                                Ctx.typeIdAttr ctx flagsId

                            else
                                IntAttr (Just I64) flagsId

                        Nothing ->
                            IntAttr (Just I64) noFlagsType

                mainOp =
                    { mainOp2
                        | attrs =
                            Dict.insert "eco.flags_type" flagsTypeAttr mainOp2.attrs
                    }
            in
            ( portFnOps ++ [ mainOp ], ctx4 )


{-| Returns `mainOp`, and crashes the compile if the program has a type of `exchangedMaybes` that is not
nullable. A native kernel would misread its values.
-}
checkExchangedMaybes : Ctx.Context -> MlirOp -> MlirOp
checkExchangedMaybes ctx mainOp =
    let
        isOrdinary : ( String, Mono.MonoType ) -> Bool
        isOrdinary ( _, t ) =
            Ctx.hasLayout "Functions.checkExchangedMaybes" ctx t
                && (Ctx.nullableInfo "Functions.checkExchangedMaybes" ctx t == Nothing)
    in
    case List.filter isOrdinary exchangedMaybes of
        [] ->
            mainOp

        ordinary ->
            crash
                ("Functions.checkExchangedMaybes: kernels take these types in the nullable form only, and they are not nullable: "
                    ++ String.join ", " (List.map Tuple.first ordinary)
                )


{-| The `Maybe` types that the native kernels build or read in the nullable form only, with the
helpers of runtime/src/allocator/KernelMaybe.hpp. `Visibility.kernelMaybes` says which kernel uses
which. The result of `Bytes.decode` is not among them, since the call tells that kernel the form.
Each comes with its Elm source.
-}
exchangedMaybes : List ( String, Mono.MonoType )
exchangedMaybes =
    let
        maybeOf : Mono.MonoType -> Mono.MonoType
        maybeOf payload =
            Mono.mCustom ModuleName.maybe "Maybe" [ payload ]
    in
    [ ( "Maybe String", maybeOf Mono.MString )
    , ( "Maybe ( String, String )", maybeOf (Mono.mTuple (Mono.T2 Mono.MString Mono.MString)) )
    , ( "Maybe ( Int, Int, Int )", maybeOf (Mono.mTuple (Mono.T3 Mono.MInt Mono.MInt Mono.MInt)) )
    , ( "Maybe { breaks : Bool, tables : Bool }", maybeOf (Mono.mRecord (Dict.fromList [ ( "breaks", Mono.MBool ), ( "tables", Mono.MBool ) ])) )
    ]


{-| Builds the `@__eco_register_ports` function, which registers the program's
eco/system effect managers, flags and ports with the runtime before the program
starts, and returns `unit`.

Its calls come in this order. First one call per home in `managers`, in set
order, to that manager's `ecoSystemRegisterManagerSymbol`. Then, when the
program takes flags from the host, `Elm_Kernel_Platform_registerFlagsType` with
the flags' type id (`i64`), and, when `flagsDecoder` gives one, a call to
`Elm_Kernel_Platform_registerFlagsInit` with the closure of the flags init,
which the runtime calls with `()` to make the flags. Then, for each port in
order, `Elm_Kernel_Platform_registerIncomingPort` or
`Elm_Kernel_Platform_registerOutgoingPort` with the port's name and its payload
type's id (`i64`). The type ids are those in `typeIds`, passed as
`Ops.arithConstantTypeId` gives them.

Returns no ops, and the context unchanged, when there are no ports, no flags
and no managers.

-}
generateRegisterPorts : Ctx.Context -> RuntimeTypeIds -> List Mono.PortRegistration -> Maybe Mono.SpecId -> Set.Set String -> ( List MlirOp, Ctx.Context )
generateRegisterPorts ctx0 typeIds ports flagsDecoder managers =
    if List.isEmpty ports && flagsDecoder == Nothing && typeIds.flags == Nothing && Set.isEmpty managers then
        ( [], ctx0 )

    else
        let
            ctxClean =
                { ctx0 | nextVar = 0, varMappings = Dict.empty }

            registerKernelIf used name argTypes c =
                if used then
                    Ctx.registerKernelCall c name argTypes Types.ecoValue

                else
                    c

            ctxKernels =
                ctxClean
                    |> registerKernelIf (List.any .incoming ports)
                        registerIncomingPortKernel
                        [ Types.ecoValue, I64 ]
                    |> registerKernelIf (List.any (not << .incoming) ports)
                        registerOutgoingPortKernel
                        [ Types.ecoValue, I64 ]
                    |> registerKernelIf (typeIds.flags /= Nothing)
                        registerFlagsTypeKernel
                        [ I64 ]
                    |> registerKernelIf (flagsDecoder /= Nothing)
                        registerFlagsInitKernel
                        [ Types.ecoValue ]

            ( managerRevOps, ctxAfterManagers ) =
                Set.foldl
                    (\home ( accOps, c ) ->
                        let
                            symbol =
                                ecoSystemRegisterManagerSymbol home

                            ( resultVar, c1 ) =
                                Ctx.freshVar (Ctx.registerKernelCall c symbol [] Types.ecoValue)

                            ( c2, registerOp ) =
                                Ops.ecoCallNamed c1 resultVar symbol [] Types.ecoValue
                        in
                        ( registerOp :: accOps, c2 )
                    )
                    ( [], ctxKernels )
                    managers

            ( flagsTypeOps, ctxAfterFlagsType ) =
                case typeIds.flags of
                    Just flagsId ->
                        registerTypeIdCall ctxAfterManagers registerFlagsTypeKernel [] flagsId

                    Nothing ->
                        ( [], ctxAfterManagers )

            ( flagsInitOps, ctxAfterFlags ) =
                case flagsDecoder of
                    Just initSpecId ->
                        let
                            initType : Mono.MonoType
                            initType =
                                case Reads.inSlice initSpecId ctxAfterFlagsType.tables.keys of
                                    Just ( _, t ) ->
                                        t

                                    Nothing ->
                                        crash ("Functions: MONO_005 no registry entry for SpecId " ++ String.fromInt initSpecId)

                            -- The closure value of the flags init, made as any reference to the global is.
                            initResult =
                                Expr.generateExpr ctxAfterFlagsType (Mono.MonoVarGlobal A.zero initSpecId initType)

                            ( resultVar, c1 ) =
                                Ctx.freshVar initResult.ctx

                            ( c2, registerOp ) =
                                Ops.ecoCallNamed c1
                                    resultVar
                                    registerFlagsInitKernel
                                    [ ( initResult.resultVar, initResult.resultType ) ]
                                    Types.ecoValue
                        in
                        ( initResult.ops ++ [ registerOp ], c2 )

                    Nothing ->
                        ( [], ctxAfterFlagsType )

            ( portRevOps, ctxAfterPorts ) =
                List.foldl
                    (\port_ ( accOps, c ) ->
                        let
                            ( nameVar, c1 ) =
                                Ctx.freshVar c

                            ( c2, nameOp ) =
                                Ops.ecoStringLiteral c1 nameVar port_.name

                            typeId =
                                case Dict.get port_.key typeIds.ports of
                                    Just id ->
                                        id

                                    Nothing ->
                                        crash ("Functions.generateRegisterPorts: port " ++ port_.name ++ " has no type id; registerRuntimeTypes must register every port")

                            kernel =
                                if port_.incoming then
                                    registerIncomingPortKernel

                                else
                                    registerOutgoingPortKernel

                            ( registerOps, c3 ) =
                                registerTypeIdCall c2 kernel [ ( nameVar, Types.ecoValue ) ] typeId
                        in
                        ( List.reverse registerOps ++ nameOp :: accOps, c3 )
                    )
                    ( [], ctxAfterFlags )
                    ports

            ( unitVar, ctxU ) =
                Ctx.freshVar ctxAfterPorts

            ( ctxU2, unitOp ) =
                Ops.ecoConstantUnit ctxU unitVar

            ( ctxU3, returnOp ) =
                Ops.ecoReturn ctxU2 unitVar Types.ecoValue

            region : MlirRegion
            region =
                Ops.mkRegion []
                    (List.reverse managerRevOps ++ flagsTypeOps ++ flagsInitOps ++ List.reverse portRevOps ++ [ unitOp ])
                    returnOp

            ( ctxF, funcOp ) =
                Ops.funcFunc ctxU3 "__eco_register_ports" [] Types.ecoValue region
        in
        ( [ funcOp ], ctxF )


{-| Returns the ops of a call of the registration kernel `kernel` with the
operands `args` followed by the type id `typeId` as an `i64` constant, in
order, and the context after them.
-}
registerTypeIdCall : Ctx.Context -> String -> List ( String, MlirType ) -> Int -> ( List MlirOp, Ctx.Context )
registerTypeIdCall ctx kernel args typeId =
    let
        ( idVar, c1 ) =
            Ctx.freshVar ctx

        ( c2, idOp ) =
            Ops.arithConstantTypeId c1 idVar typeId

        ( resultVar, c3 ) =
            Ctx.freshVar c2

        ( c4, registerOp ) =
            Ops.ecoCallNamed c3 resultVar kernel (args ++ [ ( idVar, I64 ) ]) Types.ecoValue
    in
    ( [ idOp, registerOp ], c4 )


{-| The kernel that registers an incoming port with its name and payload type
id.
-}
registerIncomingPortKernel : String
registerIncomingPortKernel =
    "Elm_Kernel_Platform_registerIncomingPort"


{-| The kernel that registers an outgoing port with its name and payload type
id.
-}
registerOutgoingPortKernel : String
registerOutgoingPortKernel =
    "Elm_Kernel_Platform_registerOutgoingPort"


{-| The kernel that registers the type id of the flags the host gives.
-}
registerFlagsTypeKernel : String
registerFlagsTypeKernel =
    "Elm_Kernel_Platform_registerFlagsType"


{-| The kernel that registers the flags init of an eco/system program, the
closure the runtime calls with `()` to make its `Environment`.
-}
registerFlagsInitKernel : String
registerFlagsInitKernel =
    "Elm_Kernel_Platform_registerFlagsInit"


{-| Returns the symbol of the function that registers the eco/system effect
manager of module `home`: `Eco_System_registerManager_` followed by `home` with
every `.` replaced by `_`.
-}
ecoSystemRegisterManagerSymbol : String -> String
ecoSystemRegisterManagerSymbol home =
    "Eco_System_registerManager_" ++ String.replace "." "_" home


{-| Returns `ctx` with the module name of `home` added to `ecoSystemManagers`
when the manager leaf's home `home` is a module in package eco/system, and
`ctx` unchanged otherwise. Being a set, it holds a home once however many leaf
specializations reach it.
-}
recordEcoSystemManager : ModuleName.Canonical -> Ctx.Context -> Ctx.Context
recordEcoSystemManager ((ModuleName.Canonical pkg _) as home) ctx =
    if pkg == Pkg.ecoSystem then
        { ctx | ecoSystemManagers = Set.insert (managerModuleName home) ctx.ecoSystemManagers }

    else
        ctx


{-| Returns the module name of an effect manager's home, without its package,
as the leaf's kernel call and the eco/system registration name it.
-}
managerModuleName : ModuleName.Canonical -> String
managerModuleName (ModuleName.Canonical _ modName) =
    Name.toElmString modName



-- ====== LIST COMBINATOR SHUNTS (chunked lists) ======
-- ====== GENERATE NODE ======


{-| Builds the ops for the node `specId`.

Most nodes give one function. A promoted function gives a worker and a shim,
and a memoised thunk gives its CAF slot and the thunk. A node in
the context's `hashed` table also gives its `$hashed` worker, after those.

The program's entry `main` (`ctx.entryMainSpec`) has its CAF memoisation
removed and its functions marked `eco.shadow_roots`, which asks the native
lowering to keep any boxed parameters in a shadow root frame across
collections. A memoised thunk returns early once its value is computed, which
would skip the balancing of that frame. A `main` of any other module is an
ordinary top-level value and is memoised as one.

-}
generateNode : Ctx.Context -> Mono.SpecId -> Mono.MonoNode -> ( List MlirOp, Ctx.Context )
generateNode ctx specId node =
    let
        funcName : String
        funcName =
            Ctx.symbolOf specId ctx

        -- The SSA counter is reset here, whatever node came before: an enum node
        -- names its one value without resetting the counter itself.
        ( nodeOps, nodeCtx ) =
            generateNodeInner { ctx | currentFuncName = funcName, localFnOrdinal = 0, nextVar = 0 }
                funcName
                specId
                node

        ( ops, dirtyCtx ) =
            case Reads.inSlice specId ctx.tables.hashed of
                Just template ->
                    let
                        ( workerOps, workerCtx ) =
                            generateHashedWorker
                                { nodeCtx | varMappings = Dict.empty, sretTailLayout = Nothing, splitAggParams = Dict.empty }
                                funcName
                                template
                                node
                    in
                    ( nodeOps ++ workerOps, workerCtx )

                Nothing ->
                    ( nodeOps, nodeCtx )

        isMainEntry =
            ctx.entryMainSpec == Just specId

        finalOps =
            if isMainEntry then
                ops
                    |> List.filter (\op -> op.name /= "eco.global")
                    |> List.map (\op -> { op | attrs = Dict.remove "eco.caf_memo" op.attrs })
                    |> List.map addShadowRootsAttr

            else
                ops

        -- The next node's functions must not see this node's variables.
        cleanCtx =
            { dirtyCtx | varMappings = Dict.empty, sretTailLayout = Nothing, splitAggParams = Dict.empty }
    in
    ( finalOps, cleanCtx )


{-| Builds the `$hashed` worker of the function `funcName` (`node`), which
`Compiler.GenerateMlir.HashedSpineRun.promote` chose: the same parameters, the body
with `Hash.hashed` pushed onto each leaf of its result spine with `template`,
and the result `Hashed T`, `!eco.value`. The function itself is generated as
usual, for every other caller. A tail-recursive function's loop is compiled as
for the function: its self tail calls are jumps, which `push` leaves alone.
Any other node, or one whose type is not a function type, gives no ops.
-}
generateHashedWorker : Ctx.Context -> String -> HashedSpine.Template -> Mono.MonoNode -> ( List MlirOp, Ctx.Context )
generateHashedWorker ctx funcName template node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure closureInfo body _) monoType ->
            case monoType of
                Mono.MFunction anno args _ ->
                    generateClosureFunc ctx
                        (funcName ++ "$hashed")
                        closureInfo
                        (HashedSpine.push template body)
                        (Mono.mFunction anno (List.map Hash.value args) template.resultType)
                        Nothing
                        Nothing

                _ ->
                    ( [], ctx )

        Mono.MonoTailFunc params body monoType ->
            case monoType of
                Mono.MFunction anno _ _ ->
                    generateTailFunc ctx
                        (funcName ++ "$hashed")
                        params
                        (HashedSpine.push template body)
                        (Mono.mFunction anno (Tuple.first (Mono.decomposeFunctionType monoType)) template.resultType)
                        Nothing

                _ ->
                    ( [], ctx )

        _ ->
            ( [], ctx )


{-| Builds the ops for `node`, named `funcName`, choosing the generator by
the kind of node.

A closure or tail-recursive function with a list template (`listTemplateOf`)
gets the body `generateListTemplateBody` builds, and is compiled as an ordinary
one when that gives `Nothing`. Ports are compiled as definitions that are never
memoised.

-}
generateNodeInner : Ctx.Context -> String -> Mono.SpecId -> Mono.MonoNode -> ( List MlirOp, Ctx.Context )
generateNodeInner ctx funcName specId node =
    case node of
        Mono.MonoDefine expr monoType ->
            case ( listTemplateOf ctx specId, expr ) of
                ( Just info, Mono.MonoClosure closureInfo _ _ ) ->
                    -- The original body is still generated, and its ops dropped, so that the lambdas nested in it
                    -- are emitted: specs it alone called may still be emitted and refer to them.
                    case generateListTemplateBody (Tuple.second (generateDefine ctx funcName (Just specId) expr monoType Nothing Nothing)) funcName info closureInfo.params monoType of
                        Just result ->
                            result

                        Nothing ->
                            generateDefine ctx funcName (Just specId) expr monoType (Reads.inSlice specId ctx.tables.structReturn) (Reads.inSlice specId ctx.tables.paramSplit)

                _ ->
                    generateDefine ctx funcName (Just specId) expr monoType (Reads.inSlice specId ctx.tables.structReturn) (Reads.inSlice specId ctx.tables.paramSplit)

        Mono.MonoTailFunc params expr monoType ->
            case listTemplateOf ctx specId of
                Just info ->
                    case generateListTemplateBody (Tuple.second (generateTailFunc ctx funcName params expr monoType Nothing)) funcName info params monoType of
                        Just result ->
                            result

                        Nothing ->
                            generateTailFunc ctx funcName params expr monoType (Reads.inSlice specId ctx.tables.structReturn)

                Nothing ->
                    generateTailFunc ctx funcName params expr monoType (Reads.inSlice specId ctx.tables.structReturn)

        Mono.MonoCtor home ctorShape monoType ->
            let
                ctorLayout =
                    Types.computeCtorLayout ctorShape

                ( ctx1, op ) =
                    generateCtor ctx funcName home ctorLayout monoType
            in
            ( [ op ], ctx1 )

        Mono.MonoEnum _ ctorName tag monoType ->
            let
                ( ctx1, op ) =
                    generateEnum ctx funcName tag monoType (Name.toElmString ctorName)
            in
            ( [ op ], ctx1 )

        Mono.MonoExtern monoType ->
            let
                ( ctx1, op ) =
                    generateExtern ctx funcName monoType
            in
            ( [ op ], ctx1 )

        Mono.MonoManagerLeaf home monoType ->
            let
                ( ctx1, op ) =
                    generateManagerLeaf (recordEcoSystemManager home ctx) funcName (managerModuleName home) monoType
            in
            ( [ op ], ctx1 )

        Mono.MonoPortIncoming expr monoType ->
            generateDefine ctx funcName Nothing expr monoType Nothing Nothing

        Mono.MonoPortOutgoing expr monoType ->
            generateDefine ctx funcName Nothing expr monoType Nothing Nothing


{-| Returns `op` with the `eco.shadow_roots` attribute. It is applied to the
ops of the main entry other than its `eco.global`: `main` is a value, so they
are the `func.func` of its thunk.
-}
addShadowRootsAttr : MlirOp -> MlirOp
addShadowRootsAttr op =
    { op | attrs = Dict.insert "eco.shadow_roots" UnitAttr op.attrs }



-- ====== GENERATE DEFINE ======


{-| Returns the name of the CAF slot of the thunk `funcName`. Each
specialization of one source value has a thunk of its own name, and so its own
slot. Lowering derives the slot from the thunk's name the same way, so the two
must agree.

A thunk returning `!eco.value` has its slot under `__eco_caf$`; one returning
an Int, Float or Char (`i64`, `f64`, `i32`) under `__eco_cafs$`. The scalar
prefix marks the slots that must never become GC roots: a raw scalar read as a
pointer would be followed.

-}
cafSlotName : MlirType -> String -> String
cafSlotName abiType funcName =
    if abiType == Types.ecoValue then
        "__eco_caf$" ++ funcName

    else
        "__eco_cafs$" ++ funcName


{-| Returns whether the thunk of the spec `specId`, for the value `expr` of type
`monoType`, is memoised. CAF memoisation must be enabled, and `expr` must not
be a literal or `unit`. It is asked only for a value that is not a closure.

  - A value whose ABI type is `!eco.value` qualifies.
  - A value whose ABI type is a scalar (`i64`, `f64` or `i32`: Int, Float or
    Char) qualifies only with `cafMemo.scalars`, only when `expr` makes a call,
    and only when references to the spec call its thunk, which they do not for
    a spec in the context's `constants`: each reference to a constant thunk
    (`Compiler.GenerateMlir.ConstThunks`) computes the body in place. Only a call
    is taken to be worth a slot check; a literal or folded arithmetic is not.

A literal or `unit` costs less to produce than the check of a slot would.

-}
cafMemoQualifies : Ctx.Context -> Mono.SpecId -> Mono.MonoExpr -> Mono.MonoType -> Bool
cafMemoQualifies ctx specId expr monoType =
    let
        abi =
            Types.monoTypeToAbi monoType

        notTrivial =
            case expr of
                Mono.MonoLiteral _ _ ->
                    False

                Mono.MonoUnit ->
                    False

                _ ->
                    True
    in
    ctx.ecoConfig.cafMemo.enabled
        && notTrivial
        && (if abi == Types.ecoValue then
                True

            else
                ctx.ecoConfig.cafMemo.scalars
                    && isScalarCafAbi abi
                    && makesCall expr
                    && not (Reads.inSlice specId ctx.tables.constants /= Nothing)
           )


{-| Returns whether a thunk of ABI result type `abi` can have a scalar CAF slot:
`i64` (Int), `f64` (Float) or `i32` (Char).
-}
isScalarCafAbi : MlirType -> Bool
isScalarCafAbi abi =
    abi == Types.ecoInt || abi == Types.ecoFloat || abi == Types.ecoChar


{-| Returns whether `expr` contains a call anywhere in it.
-}
makesCall : Mono.MonoExpr -> Bool
makesCall expr =
    Traverse.foldExprAccFirst
        (\found e ->
            found
                || (case e of
                        Mono.MonoCall _ _ _ _ _ ->
                            True

                        _ ->
                            False
                   )
        )
        False
        expr


{-| Builds the functions of the definition `funcName` with body `expr`.

A closure is compiled by `generateClosureFunc`, with its promotions. Any other
value becomes a thunk; when `cafSpec` is the definition's spec and
`cafMemoQualifies` holds, the thunk is marked `eco.caf_memo` and preceded by
its CAF slot (`cafSlotName`). Ports pass `Nothing`. Values of type `Task`,
`Cmd` and `Sub` are memoised like any other: a `Task` is a description of
work, not the work, so sharing one value is safe.

-}
generateDefine : Ctx.Context -> String -> Maybe Mono.SpecId -> Mono.MonoExpr -> Mono.MonoType -> Maybe Ctx.SretInfo -> Maybe Ctx.PsplitInfo -> ( List MlirOp, Ctx.Context )
generateDefine ctx funcName cafSpec expr monoType maybeSret maybePsplit =
    case expr of
        Mono.MonoClosure closureInfo body _ ->
            generateClosureFunc ctx funcName closureInfo body monoType maybeSret maybePsplit

        _ ->
            let
                ctxFreshScope : Ctx.Context
                ctxFreshScope =
                    { ctx | nextVar = 0, varMappings = Dict.empty }

                exprResult : Expr.ExprResult
                exprResult =
                    Expr.generateExpr ctxFreshScope expr

                retTy =
                    Types.monoTypeToAbi monoType

                ( coerceOps, finalVar, ctxFinal ) =
                    Expr.coerceResultToType exprResult.ctx exprResult.resultVar exprResult.resultType retTy

                ( _, returnOp ) =
                    Ops.ecoReturn ctxFinal finalVar retTy

                region : MlirRegion
                region =
                    Ops.mkRegion [] (exprResult.ops ++ coerceOps) returnOp

                ( ctx2, funcOp ) =
                    Ops.funcFunc exprResult.ctx funcName [] retTy region

                memoised =
                    case cafSpec of
                        Just specId ->
                            cafMemoQualifies ctx specId expr monoType

                        Nothing ->
                            False
            in
            if memoised then
                let
                    ( ctx3, globalOp ) =
                        Ops.ecoGlobal ctx2 (cafSlotName retTy funcName)

                    -- A scalar slot hands back the context from before it, so that memoising a
                    -- scalar leaves the op counter, and any name later made from it, as it was
                    -- without the slot. The slot's op id is then used again by a later op, which
                    -- does no harm: the ids are not written out.
                    ctxAfter =
                        if retTy == Types.ecoValue then
                            ctx3

                        else
                            ctx2

                    funcOpTagged =
                        { funcOp | attrs = Dict.insert "eco.caf_memo" UnitAttr funcOp.attrs }
                in
                ( [ globalOp, funcOpTagged ], ctxAfter )

            else
                ( [ funcOp ], ctx2 )


{-| Builds the function `funcName` for the closure of a definition, taking
the closure's parameters and returning the result of `monoType` at its ABI
type. A definition's closure is made from a top-level function, so it has no
captures.

With `maybeSret` it instead returns a `$sret` worker and a shim, and with
`maybePsplit` a `$psplit` worker and a shim. With both it returns both workers, each
with the whole body, and the shim of the `$sret` one: a caller that has the parts of an
argument at hand and one that takes the result apart both get what they can use.

-}
generateClosureFunc : Ctx.Context -> String -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Maybe Ctx.SretInfo -> Maybe Ctx.PsplitInfo -> ( List MlirOp, Ctx.Context )
generateClosureFunc ctx funcName closureInfo body monoType maybeSret maybePsplit =
    let
        argPairs : List ( String, MlirType )
        argPairs =
            List.map
                (\( name, ty ) -> ( "%" ++ name, Types.monoTypeToAbi ty ))
                closureInfo.params

        freshVarMappings : Dict.Dict String Ctx.VarInfo
        freshVarMappings =
            List.foldl
                (\( name, ty ) acc ->
                    Dict.insert name
                        { ssaVar = "%" ++ name
                        , mlirType = Types.monoTypeToAbi ty
                        }
                        acc
                )
                Dict.empty
                closureInfo.params

        paramSsaVars : List String
        paramSsaVars =
            List.map (\( name, _ ) -> "%" ++ name) closureInfo.params

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            { ctx | nextVar = List.length closureInfo.params, varMappings = freshVarMappings }

        exprResult : Expr.ExprResult
        exprResult =
            Expr.generateExpr ctxWithArgs body

        extractedReturnType : Mono.MonoType
        extractedReturnType =
            Ctx.closureResultType monoType

        returnType : MlirType
        returnType =
            Types.monoTypeToAbi extractedReturnType

        ( coerceOps, finalVar, ctxFinal ) =
            Expr.coerceResultToType exprResult.ctx exprResult.resultVar exprResult.resultType returnType

        ( _, returnOp ) =
            Ops.ecoReturn ctxFinal finalVar returnType

        region : MlirRegion
        region =
            Ops.mkRegion argPairs (exprResult.ops ++ coerceOps) returnOp

        ( ctx2, funcOp ) =
            Ops.funcFunc exprResult.ctx funcName argPairs returnType region

        argMonoTypes : List Mono.MonoType
        argMonoTypes =
            List.map Tuple.second closureInfo.params

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctx2.ecoConfig.logicalTypes.customMaxFields
                ctx2.layouts
                argMonoTypes
                extractedReturnType
                funcOp
    in
    case ( maybeSret, maybePsplit ) of
        ( Nothing, Just psplitInfo ) ->
            generatePsplitWorkerAndShim ctx funcName closureInfo body extractedReturnType psplitInfo

        ( Nothing, Nothing ) ->
            ( [ funcOpWithLogical ], ctx2 )

        ( Just sretInfo, Nothing ) ->
            generateSretWorkerAndShim ctx funcName closureInfo body extractedReturnType sretInfo

        ( Just sretInfo, Just psplitInfo ) ->
            let
                ( sretOps, ctxSret ) =
                    generateSretWorkerAndShim ctx funcName closureInfo body extractedReturnType sretInfo

                ( psplitWorker, ctxPsplit ) =
                    generatePsplitWorker { ctxSret | sretTailCtor = Nothing } funcName closureInfo body extractedReturnType psplitInfo
            in
            ( sretOps ++ [ psplitWorker ], ctxPsplit )


{-| Returns the list template of `specId`, if it has one. The result is `Nothing`
for a function promoted to a `$sret` or `$psplit` form, whose callers expect the
worker.
-}
listTemplateOf : Ctx.Context -> Mono.SpecId -> Maybe ListTemplate.Info
listTemplateOf ctx specId =
    case Reads.inSlice specId ctx.tables.listTemplates of
        Just info ->
            if Reads.inSlice specId ctx.tables.structReturn == Nothing && Reads.inSlice specId ctx.tables.paramSplit == Nothing then
                Just info

            else
                Nothing

        Nothing ->
            Nothing


{-| Builds the function `funcName`, which does its work with the `eco.list.*` op of
the template `info` over the parameters `params`. Returns `Nothing` when `params` are
not as many as the op takes, or when `filterMapRegions` cannot build the regions of
`List.filterMap`'s op.

An op that takes a callback names the function to call when `info.callee` gives
one, with the values the closure holds for it projected out of the closure first as
further operands. When `info.callee` is `Nothing`, it names none and the closure
itself is applied.

-}
generateListTemplateBody : Ctx.Context -> String -> ListTemplate.Info -> List ( Name.Name, Mono.MonoType ) -> Mono.MonoType -> Maybe ( List MlirOp, Ctx.Context )
generateListTemplateBody ctx funcName info params monoType =
    let
        argPairs : List ( String, MlirType )
        argPairs =
            List.map (\( name, ty ) -> ( "%" ++ name, Types.monoTypeToAbi ty )) params

        resultMonoType : Mono.MonoType
        resultMonoType =
            Ctx.residualResultType (List.length params) monoType

        returnType : MlirType
        returnType =
            Types.monoTypeToAbi resultMonoType

        ctx0 : Ctx.Context
        ctx0 =
            { ctx | nextVar = List.length params + 2, varMappings = Dict.empty }

        arg : Int -> ( String, MlirType )
        arg i =
            List.drop i argPairs |> List.head |> Maybe.withDefault ( "%_", Types.ecoValue )

        ( calleeAttrs, captureTypes ) =
            case info.callee of
                Just (Mono.CallbackLambda lambdaId maybeSpec caps) ->
                    ( [ ( "callee"
                        , SymbolRefAttr
                            (if List.isEmpty caps then
                                Expr.fastRefBaseName ctx ( lambdaId, maybeSpec )

                             else
                                Expr.fastRefBaseName ctx ( lambdaId, maybeSpec ) ++ "$cap"
                            )
                        )
                      ]
                    , List.map Types.monoTypeToAbi caps
                    )

                Just (Mono.CallbackSpec calleeSpecId) ->
                    ( [ ( "callee", SymbolRefAttr (Ctx.symbolOf calleeSpecId ctx) ) ], [] )

                Just (Mono.CallbackPap calleeSpecId bound) ->
                    ( [ ( "callee", SymbolRefAttr (Ctx.symbolOf calleeSpecId ctx) ) ], List.map Types.monoTypeToAbi bound )

                Nothing ->
                    ( [], [] )

        projectCaptures : Ctx.Context -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
        projectCaptures c0 =
            let
                ( opsRev, varsRev, c1 ) =
                    List.foldl
                        (\( idx, capTy ) ( accOps, accVars, c ) ->
                            let
                                ( capVar, cA ) =
                                    Ctx.freshVar c

                                ( cB, projectOp ) =
                                    Ops.mlirOp cA "eco.project.closure"
                                        |> Ops.opBuilder.withOperands [ Tuple.first (arg 0) ]
                                        |> Ops.opBuilder.withResults [ ( capVar, capTy ) ]
                                        |> Ops.opBuilder.withAttrs
                                            (Dict.fromList
                                                [ ( "index", IntAttr Nothing idx )
                                                , ( "is_unboxed", BoolAttr (not (Types.isEcoValueType capTy)) )
                                                ]
                                            )
                                        |> Ops.opBuilder.build
                            in
                            ( projectOp :: accOps, ( capVar, capTy ) :: accVars, cB )
                        )
                        ( [], [], c0 )
                        (List.indexedMap Tuple.pair captureTypes)
            in
            ( List.reverse opsRev, List.reverse varsRev, c1 )

        kinds : List Int -> MlirAttr
        kinds ks =
            ArrayAttr (Just I64) (List.map (IntAttr Nothing) ks)

        emit : String -> List ( String, MlirType ) -> MlirType -> List ( String, MlirAttr ) -> Bool -> List MlirRegion -> Maybe ( List MlirOp, Ctx.Context )
        emit =
            emitFrom ctx0

        -- One op over `operands` (with the captures after them for a callback op), giving `resTy`.
        -- `ctxStart` is the context the op's regions left: they are inside the function, so the names
        -- they use are taken.
        emitFrom : Ctx.Context -> String -> List ( String, MlirType ) -> MlirType -> List ( String, MlirAttr ) -> Bool -> List MlirRegion -> Maybe ( List MlirOp, Ctx.Context )
        emitFrom ctxStart opName operands resTy attrs withCallback regions =
            let
                ( projOps, captureVars, ctxP ) =
                    if withCallback then
                        projectCaptures ctxStart

                    else
                        ( [], [], ctxStart )

                allOperands =
                    operands ++ captureVars

                ( resultVar, ctxR ) =
                    Ctx.freshVar ctxP

                ( ctxOp, theOp ) =
                    Ops.mlirOp ctxR opName
                        |> Ops.opBuilder.withOperands (List.map Tuple.first allOperands)
                        |> Ops.opBuilder.withResults [ ( resultVar, resTy ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.fromList
                                (attrs
                                    ++ (if withCallback then
                                            calleeAttrs

                                        else
                                            []
                                       )
                                    ++ [ ( "_operand_types", ArrayAttr Nothing (List.map (TypeAttr << Tuple.second) allOperands) ) ]
                                )
                            )
                        |> Ops.opBuilder.withRegions regions
                        |> Ops.opBuilder.build

                ( coerceOps, finalVar, ctxCoerce ) =
                    Expr.coerceResultToType ctxOp resultVar resTy returnType

                ( ctxRet, returnOp ) =
                    Ops.ecoReturn ctxCoerce finalVar returnType

                ( ctxFunc, funcOp ) =
                    Ops.funcFunc ctxRet funcName argPairs returnType (Ops.mkRegion argPairs (projOps ++ [ theOp ] ++ coerceOps) returnOp)
            in
            Just
                ( [ LogicalTypes.addLogicalTypesAttr ctxFunc.ecoConfig.logicalTypes.customMaxFields
                        ctxFunc.layouts
                        (List.map Tuple.second params)
                        resultMonoType
                        funcOp
                  ]
                , ctxFunc
                )

        callbackAttrs : List ( String, MlirAttr )
        callbackAttrs =
            [ ( "in_kinds", kinds [ info.elemKind ] ), ( "result_kind", IntAttr Nothing info.resultKind ) ]

        kindAttr : List ( String, MlirAttr )
        kindAttr =
            [ ( "kind", IntAttr Nothing info.elemKind ) ]
    in
    case ( info.op, argPairs ) of
        ( ListTemplate.TMap, [ f, xs ] ) ->
            emit "eco.list.map" [ f, xs ] Types.ecoValue callbackAttrs True []

        ( ListTemplate.TIndexedMap, [ f, xs ] ) ->
            emit "eco.list.indexed_map" [ f, xs ] Types.ecoValue callbackAttrs True []

        ( ListTemplate.TFilter, [ f, xs ] ) ->
            emit "eco.list.filter" [ f, xs ] Types.ecoValue callbackAttrs True []

        ( ListTemplate.TFilterMap, [ f, xs ] ) ->
            case filterMapRegions ctx0 params info.resultKind of
                Just ( regions, ctxRegions ) ->
                    emitFrom { ctxRegions | varMappings = ctx0.varMappings } "eco.list.filter_map" [ f, xs ] Types.ecoValue callbackAttrs True regions

                Nothing ->
                    Nothing

        ( ListTemplate.TFoldl, [ f, acc, xs ] ) ->
            emit "eco.list.foldl" [ f, acc, xs ] (Tuple.second acc) callbackAttrs True []

        ( ListTemplate.TFoldr, [ f, acc, xs ] ) ->
            emit "eco.list.foldr" [ f, acc, xs ] (Tuple.second acc) callbackAttrs True []

        ( ListTemplate.TAny, [ f, xs ] ) ->
            emit "eco.list.any" [ f, xs ] Types.ecoValue callbackAttrs True []

        ( ListTemplate.TAll, [ f, xs ] ) ->
            emit "eco.list.all" [ f, xs ] Types.ecoValue callbackAttrs True []

        ( ListTemplate.TLength, [ xs ] ) ->
            emit "eco.list.length" [ xs ] I64 [] False []

        ( ListTemplate.TReverse, [ xs ] ) ->
            emit "eco.list.reverse" [ xs ] Types.ecoValue kindAttr False []

        ( ListTemplate.TAppend, [ xs, ys ] ) ->
            emit "eco.list.append" [ xs, ys ] Types.ecoValue kindAttr False []

        ( ListTemplate.TConcat, [ xss ] ) ->
            emit "eco.list.concat" [ xss ] Types.ecoValue kindAttr False []

        ( ListTemplate.TTake, [ n, xs ] ) ->
            emit "eco.list.take" [ n, xs ] Types.ecoValue kindAttr False []

        ( ListTemplate.TDrop, [ n, xs ] ) ->
            emit "eco.list.drop" [ n, xs ] Types.ecoValue kindAttr False []

        _ ->
            Nothing


{-| Builds the two regions of the op for `List.filterMap`, whose parameters are
`params`. Each region takes the callback's result, a `Maybe`. The first yields
whether it is a `Just`, and the second its field, of slot kind `payloadKind`. In
the returned context the SSA names the regions use are taken.

For a nullable `Maybe` (`Ctx.nullableInfo`), where a `Just` is its field itself
and `Nothing` a constant word, the regions compare with that word and unbox the
value if need be. For any other they use the code patterns are compiled with.

Returns `Nothing` when the first parameter is not a function to a custom type with
a type argument, or when that argument is not of kind `payloadKind`.

-}
filterMapRegions : Ctx.Context -> List ( Name.Name, Mono.MonoType ) -> Int -> Maybe ( List MlirRegion, Ctx.Context )
filterMapRegions ctx params payloadKind =
    case params of
        ( _, Mono.MFunction _ _ maybeTyH ) :: _ ->
            let
                maybeTy =
                    Hash.value maybeTyH

                rootName =
                    "_eco_fm"

                rootVar =
                    "%_eco_fm"

                ctxR =
                    Ctx.addVarMapping rootName rootVar Types.ecoValue ctx

                payloadTy =
                    case maybeTy of
                        Mono.MCustom _ _ (t :: _) ->
                            Just (Hash.value t)

                        _ ->
                            Nothing

                yieldOf c v ty =
                    Ops.mlirOp c "eco.list.unwrap_yield"
                        |> Ops.opBuilder.withOperands [ v ]
                        |> Ops.opBuilder.withAttrs (Dict.fromList [ ( "_operand_types", ArrayAttr Nothing [ TypeAttr ty ] ) ])
                        |> Ops.opBuilder.isTerminator True
                        |> Ops.opBuilder.build
            in
            case payloadTy of
                Nothing ->
                    Nothing

                Just pTy ->
                    let
                        pMlir =
                            Types.monoTypeToAbi pTy
                    in
                    if Types.mlirTypeToKind pMlir /= payloadKind then
                        Nothing

                    else
                        case Ctx.nullableInfo "Functions.filterMapRegions" ctxR maybeTy of
                            Just nullInfo ->
                                let
                                    ( isWordVar, c1 ) =
                                        Ctx.freshVar ctxR

                                    ( c2, isWordOp ) =
                                        Ops.ecoIsWord c1 isWordVar rootVar nullInfo.nullWord

                                    ( trueVar, c3 ) =
                                        Ctx.freshVar c2

                                    ( c4, trueOp ) =
                                        Ops.arithConstantBool c3 trueVar True

                                    ( isJustVar, c5 ) =
                                        Ctx.freshVar c4

                                    ( c6, xorOp ) =
                                        Ops.ecoBinaryOp c5 "arith.xori" isJustVar ( isWordVar, I1 ) ( trueVar, I1 ) I1

                                    ( c7, y1 ) =
                                        yieldOf c6 isJustVar I1

                                    ( coerceOps, pv, c8 ) =
                                        Expr.coerceResultToType c7 rootVar Types.ecoValue pMlir

                                    ( c9, y2 ) =
                                        yieldOf c8 pv pMlir
                                in
                                Just
                                    ( [ Ops.mkRegion [ ( rootVar, Types.ecoValue ) ] [ isWordOp, trueOp, xorOp ] y1
                                      , Ops.mkRegion [ ( rootVar, Types.ecoValue ) ] coerceOps y2
                                      ]
                                    , c9
                                    )

                            Nothing ->
                                let
                                    nothingTest =
                                        Test.IsCtor (ModuleName.Canonical Pkg.core "Maybe") "Nothing" Index.second 2 Can.Normal

                                    ( testOps, isNothingVar, c1 ) =
                                        Patterns.generateMonoTest ctxR ( Mono.DtRoot rootName maybeTy, nothingTest )

                                    ( trueVar, c2 ) =
                                        Ctx.freshVar c1

                                    ( c3, trueOp ) =
                                        Ops.arithConstantBool c2 trueVar True

                                    ( isJustVar, c4 ) =
                                        Ctx.freshVar c3

                                    ( c5, xorOp ) =
                                        Ops.ecoBinaryOp c4 "arith.xori" isJustVar ( isNothingVar, I1 ) ( trueVar, I1 ) I1

                                    ( c6, y1 ) =
                                        yieldOf c5 isJustVar I1

                                    ( pathOps, pv, c7 ) =
                                        Patterns.generateMonoPath c6
                                            (Mono.MonoIndex 0 (Mono.CustomContainer "Just") pTy (Mono.MonoRoot rootName maybeTy))
                                            pMlir

                                    ( c8, y2 ) =
                                        yieldOf c7 pv pMlir
                                in
                                Just
                                    ( [ Ops.mkRegion [ ( rootVar, Types.ecoValue ) ] (testOps ++ [ trueOp, xorOp ]) y1
                                      , Ops.mkRegion [ ( rootVar, Types.ecoValue ) ] pathOps y2
                                      ]
                                    , c8
                                    )

        _ ->
            Nothing


{-| Builds the `$sret` worker and the shim of the closure `funcName`, whose
result is the tuple or constructor value `sretInfo` describes.

The worker `funcName$sret` compiles `body` with `sretTailLayout` and
`sretTailCtor` set, so that a tuple or constructor value the body returns can be
built as a value rather than on the heap. It converts the result to the tuple
aggregate, projects each field and returns the fields as separate results. The
shim `funcName` takes the same parameters, calls the worker, builds the boxed
result from the worker's (`sretShimConstruct`) and returns it.

-}
generateSretWorkerAndShim : Ctx.Context -> String -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Ctx.SretInfo -> ( List MlirOp, Ctx.Context )
generateSretWorkerAndShim ctx funcName closureInfo body extractedReturnType sretInfo =
    let
        argPairs : List ( String, MlirType )
        argPairs =
            List.map
                (\( name, ty ) -> ( "%" ++ name, Types.monoTypeToAbi ty ))
                closureInfo.params

        freshVarMappings : Dict.Dict String Ctx.VarInfo
        freshVarMappings =
            List.foldl
                (\( name, ty ) acc ->
                    Dict.insert name
                        { ssaVar = "%" ++ name
                        , mlirType = Types.monoTypeToAbi ty
                        }
                        acc
                )
                Dict.empty
                closureInfo.params

        paramSsaVars =
            List.map (\( name, _ ) -> "%" ++ name) closureInfo.params

        aggTy =
            Ops.aggTupleType (Mono.tupleToList sretInfo.slotTypes)

        ctxWorker : Ctx.Context
        ctxWorker =
            { ctx
                | nextVar = List.length closureInfo.params
                , varMappings = freshVarMappings
                , sretTailLayout = Just sretInfo.layout
                , sretTailCtor = Maybe.map .name sretInfo.ctor
            }

        workerRes : Expr.ExprResult
        workerRes =
            Expr.generateExpr ctxWorker body

        ( wCoerceOps, wAggVar, wCtx1 ) =
            Expr.coerceResultToType workerRes.ctx workerRes.resultVar workerRes.resultType aggTy

        wKinds =
            Ops.projectionLayout ctx (\_ -> List.map Types.mlirTypeToKind (Mono.tupleToList sretInfo.slotTypes))

        ( wProjOpsRev, wSlotPairsRev, wCtx2 ) =
            List.foldl
                (\( idx, slotTy ) ( opsAcc, pairsAcc, ctxAcc ) ->
                    let
                        ( pv, ctxF ) =
                            Ctx.freshVar ctxAcc

                        ( ctxP, projOp ) =
                            if Mono.tupleArity sretInfo.layout.elements == 2 then
                                Ops.ecoProjectTuple2Agg ctxF pv idx wKinds slotTy ( wAggVar, aggTy )

                            else
                                Ops.ecoProjectTuple3Agg ctxF pv idx wKinds slotTy ( wAggVar, aggTy )
                    in
                    ( projOp :: opsAcc, ( pv, slotTy ) :: pairsAcc, ctxP )
                )
                ( [], [], wCtx1 )
                (List.indexedMap Tuple.pair (Mono.tupleToList sretInfo.slotTypes))

        ( wCtx3, wReturnOp ) =
            Ops.ecoReturnMulti wCtx2 (List.reverse wSlotPairsRev)

        workerRegion =
            Ops.mkRegion argPairs (workerRes.ops ++ wCoerceOps ++ List.reverse wProjOpsRev) wReturnOp

        ( wCtx4, workerOp ) =
            Ops.funcFuncMulti wCtx3 (funcName ++ "$sret") argPairs (Mono.tupleToList sretInfo.slotTypes) workerRegion

        ctxShim : Ctx.Context
        ctxShim =
            { wCtx4
                | nextVar = List.length closureInfo.params
                , varMappings = freshVarMappings
                , sretTailLayout = Nothing
            }

        ( sResultPairs, ctxS1 ) =
            Ctx.freshSlotVars ctxShim sretInfo.slotTypes

        ( ctxS2, sCallOp ) =
            Ops.ecoCallNamedMulti ctxS1 (Mono.tupleToList sResultPairs) (funcName ++ "$sret") argPairs

        ( sBoxVar, ctxS3 ) =
            Ctx.freshVar ctxS2

        ( ctxS4, sConstructOp ) =
            sretShimConstruct ctxS3 sBoxVar sResultPairs sretInfo

        ( _, sReturnOp ) =
            Ops.ecoReturn ctxS4 sBoxVar Types.ecoValue

        shimRegion =
            Ops.mkRegion argPairs [ sCallOp, sConstructOp ] sReturnOp

        ( ctxS5, shimOp ) =
            Ops.funcFunc ctxS4 funcName argPairs Types.ecoValue shimRegion

        argMonoTypes2 =
            List.map Tuple.second closureInfo.params

        shimWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxS5.ecoConfig.logicalTypes.customMaxFields
                ctxS5.layouts
                argMonoTypes2
                extractedReturnType
                shimOp

        ctxOut =
            { ctxS5 | sretTailLayout = Nothing }
    in
    ( [ workerOp, shimWithLogical ], ctxOut )


{-| Builds the boxed result of a `$sret` shim from the worker's results: the
tuple, or when `sretInfo.ctor` is given the constructor's heap value.
-}
sretShimConstruct : Ctx.Context -> String -> Mono.TupleShape ( String, MlirType ) -> Ctx.SretInfo -> ( Ctx.Context, MlirOp )
sretShimConstruct ctx boxVar resultPairs sretInfo =
    case sretInfo.ctor of
        Just shape ->
            let
                ctorLayout =
                    Types.computeCtorLayout shape
            in
            Ops.ecoConstructCustom ctx
                boxVar
                ctorLayout.tag
                (Name.toElmString shape.name)
                (List.map (\( v, t ) -> ( v, t, Types.mlirTypeToKind t )) (Mono.tupleToList resultPairs))
                |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForShape ctx.ctorCensus shape.name shape.fieldTypes))

        Nothing ->
            case resultPairs of
                Mono.T2 a b ->
                    Ops.ecoConstructTuple2 ctx boxVar a b sretInfo.layout.unboxedBitmap

                Mono.T3 a b c ->
                    Ops.ecoConstructTuple3 ctx boxVar a b c sretInfo.layout.unboxedBitmap


{-| Builds the `$psplit` worker (`generatePsplitWorker`) and the shim of the closure
`funcName`, whose promoted parameters `psplitInfo` describes.

The shim `funcName` takes the original parameters, projects the fields of each promoted
one, calls the worker and returns its result.

-}
generatePsplitWorkerAndShim : Ctx.Context -> String -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Ctx.PsplitInfo -> ( List MlirOp, Ctx.Context )
generatePsplitWorkerAndShim ctx funcName closureInfo body extractedReturnType psplitInfo =
    let
        ( workerOp, wCtx ) =
            generatePsplitWorker ctx funcName closureInfo body extractedReturnType psplitInfo

        ( shimOp, sCtx ) =
            generatePsplitShim wCtx funcName closureInfo extractedReturnType psplitInfo
    in
    ( [ workerOp, shimOp ], sCtx )


{-| Builds the `$psplit` worker of the closure `funcName`.

The worker `funcName$psplit` takes each promoted parameter as one parameter
per field, named `<param>_s<index>`, at the type the plan gives the field, and
every other parameter as it is. In the body, a promoted parameter is bound as
its fields in `splitAggParams` and has no variable of its own.

-}
generatePsplitWorker : Ctx.Context -> String -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Ctx.PsplitInfo -> ( MlirOp, Ctx.Context )
generatePsplitWorker ctx funcName closureInfo body extractedReturnType psplitInfo =
    let
        returnType =
            Types.monoTypeToAbi extractedReturnType

        paramsWithPlans =
            List.map2 Tuple.pair closureInfo.params psplitInfo.paramPlans

        workerPieces =
            List.map
                (\( ( name, ty ), mPlan ) ->
                    case mPlan of
                        Just plan ->
                            let
                                slotPairs =
                                    List.indexedMap
                                        (\i slotTy -> ( "%" ++ name ++ "$s" ++ String.fromInt i, slotTy ))
                                        plan.slotTypes
                            in
                            { args = slotPairs
                            , bind = \c -> { c | splitAggParams = Dict.insert name { slots = slotPairs, split = plan.spec } c.splitAggParams }
                            }

                        Nothing ->
                            let
                                abiTy =
                                    Types.monoTypeToAbi ty
                            in
                            { args = [ ( "%" ++ name, abiTy ) ]
                            , bind = Ctx.addVarMapping name ("%" ++ name) abiTy
                            }
                )
                paramsWithPlans

        workerArgPairs =
            List.concatMap .args workerPieces

        ctxWorkerBase =
            { ctx
                | nextVar = List.length workerArgPairs
                , varMappings = Dict.empty
                , splitAggParams = Dict.empty
                , sretTailLayout = Nothing
            }

        ctxWorker =
            List.foldl (\piece c -> piece.bind c) ctxWorkerBase workerPieces

        workerRes : Expr.ExprResult
        workerRes =
            Expr.generateExpr ctxWorker body

        ( wCoerceOps, wFinalVar, wCtx1 ) =
            Expr.coerceResultToType workerRes.ctx workerRes.resultVar workerRes.resultType returnType

        ( _, wReturnOp ) =
            Ops.ecoReturn wCtx1 wFinalVar returnType

        workerRegion =
            Ops.mkRegion workerArgPairs (workerRes.ops ++ wCoerceOps) wReturnOp

        wResCtx =
            workerRes.ctx

        ( wCtx2, workerOp ) =
            Ops.funcFunc { wResCtx | splitAggParams = ctx.splitAggParams } (funcName ++ "$psplit") workerArgPairs returnType workerRegion
    in
    ( workerOp, wCtx2 )


{-| Builds the shim of the closure `funcName` in front of its `$psplit` worker.
-}
generatePsplitShim : Ctx.Context -> String -> Mono.ClosureInfo -> Mono.MonoType -> Ctx.PsplitInfo -> ( MlirOp, Ctx.Context )
generatePsplitShim ctx funcName closureInfo extractedReturnType psplitInfo =
    let
        returnType =
            Types.monoTypeToAbi extractedReturnType

        paramsWithPlans =
            List.map2 Tuple.pair closureInfo.params psplitInfo.paramPlans

        shimArgPairs =
            List.map
                (\( name, ty ) -> ( "%" ++ name, Types.monoTypeToAbi ty ))
                closureInfo.params

        ctxShim =
            { ctx
                | nextVar = List.length closureInfo.params
                , varMappings = Dict.empty
                , splitAggParams = Dict.empty
                , sretTailLayout = Nothing
            }

        ( sProjOpsRev, sCallArgsRev, ctxS1 ) =
            List.foldl
                (\( ( name, ty ), mPlan ) ( opsAcc, argsAcc, ctxAcc ) ->
                    case mPlan of
                        Nothing ->
                            ( opsAcc, ( "%" ++ name, Types.monoTypeToAbi ty ) :: argsAcc, ctxAcc )

                        Just plan ->
                            let
                                -- A split has one slot per field: these kinds are the whole object's.
                                kinds =
                                    Ops.projectionLayout ctxAcc (\_ -> List.map Types.mlirTypeToKind plan.slotTypes)
                            in
                            List.foldl
                                (\( idx, slotTy ) ( oa, aa, ca ) ->
                                    let
                                        ( pv, ca1 ) =
                                            Ctx.freshVar ca

                                        ( ca2, projOp ) =
                                            case plan.spec of
                                                Ctx.SplitTuple layout ->
                                                    if Mono.tupleArity layout.elements == 2 then
                                                        Ops.ecoProjectTuple2 ca1 pv idx kinds slotTy ("%" ++ name)

                                                    else
                                                        Ops.ecoProjectTuple3 ca1 pv idx kinds slotTy ("%" ++ name)

                                                Ctx.SplitCtor _ ->
                                                    Ops.ecoProjectCustom ca1 pv idx kinds slotTy ("%" ++ name)
                                    in
                                    ( projOp :: oa, ( pv, slotTy ) :: aa, ca2 )
                                )
                                ( opsAcc, argsAcc, ctxAcc )
                                (List.indexedMap Tuple.pair plan.slotTypes)
                )
                ( [], [], ctxShim )
                paramsWithPlans

        ( sResultVar, ctxS2 ) =
            Ctx.freshVar ctxS1

        ( ctxS3, sCallOp ) =
            Ops.ecoCallNamed ctxS2 sResultVar (funcName ++ "$psplit") (List.reverse sCallArgsRev) returnType

        ( _, sReturnOp ) =
            Ops.ecoReturn ctxS3 sResultVar returnType

        shimRegion =
            Ops.mkRegion shimArgPairs (List.reverse sProjOpsRev ++ [ sCallOp ]) sReturnOp

        ( ctxS4, shimOp ) =
            Ops.funcFunc ctxS3 funcName shimArgPairs returnType shimRegion

        shimWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxS4.ecoConfig.logicalTypes.customMaxFields
                ctxS4.layouts
                (List.map Tuple.second closureInfo.params)
                extractedReturnType
                shimOp
    in
    ( shimWithLogical, { ctxS4 | splitAggParams = ctx.splitAggParams } )



-- ====== GENERATE TAIL FUNC ======


{-| Builds the function `funcName` of a tail-recursive definition, its body
compiled to a loop by `Compiler.GenerateMlir.TailRec`.

The function returns what `monoType` gives after `params`, which is itself a
function type when the definition has fewer parameters than its type has
arrows. With `maybeSret`, the loop returns the fields of the tuple or constructor
result separately: the function is emitted as the worker `funcName$sret` with a
shim under `funcName` that builds the boxed result, as for a closure.

-}
generateTailFunc : Ctx.Context -> String -> List ( Name.Name, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoType -> Maybe Ctx.SretInfo -> ( List MlirOp, Ctx.Context )
generateTailFunc ctx funcName params expr monoType maybeSret =
    let
        funcArgPairs : List ( String, MlirType )
        funcArgPairs =
            List.map
                (\( name, ty ) -> ( "%" ++ name, Types.monoTypeToAbi ty ))
                params

        freshVarMappings : Dict.Dict String Ctx.VarInfo
        freshVarMappings =
            List.foldl
                (\( name, ty ) acc ->
                    Dict.insert name
                        { ssaVar = "%" ++ name
                        , mlirType = Types.monoTypeToAbi ty
                        }
                        acc
                )
                Dict.empty
                params

        paramSsaVarsTail : List String
        paramSsaVarsTail =
            List.map (\( name, _ ) -> "%" ++ name) params

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            { ctx | nextVar = List.length params, varMappings = freshVarMappings, splitAggParams = Dict.empty }

        actualReturnType =
            Ctx.residualResultType (List.length params) monoType

        retTy =
            Types.monoTypeToAbi actualReturnType

        ( bodyOps, bodyTerminator, ctx1 ) =
            TailRec.compileTailFuncToWhile ctxWithArgs funcName funcArgPairs (List.map Tuple.second params) expr retTy maybeSret

        funcBodyRegion : MlirRegion
        funcBodyRegion =
            Ops.mkRegion funcArgPairs bodyOps bodyTerminator

        ( ctx2, funcOp ) =
            Ops.funcFunc ctx1 funcName funcArgPairs retTy funcBodyRegion

        argMonoTypes : List Mono.MonoType
        argMonoTypes =
            List.map Tuple.second params

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctx2.ecoConfig.logicalTypes.customMaxFields
                ctx2.layouts
                argMonoTypes
                actualReturnType
                funcOp
    in
    case maybeSret of
        Nothing ->
            ( [ funcOpWithLogical ], ctx2 )

        Just sretInfo ->
            let
                ( wCtx, workerOp ) =
                    Ops.funcFuncMulti ctx2 (funcName ++ "$sret") funcArgPairs (Mono.tupleToList sretInfo.slotTypes) funcBodyRegion

                ctxShim =
                    { wCtx | nextVar = List.length params, varMappings = freshVarMappings, splitAggParams = Dict.empty }

                ( sResultPairs, ctxS1 ) =
                    Ctx.freshSlotVars ctxShim sretInfo.slotTypes

                ( ctxS2, sCallOp ) =
                    Ops.ecoCallNamedMulti ctxS1 (Mono.tupleToList sResultPairs) (funcName ++ "$sret") funcArgPairs

                ( sBoxVar, ctxS3 ) =
                    Ctx.freshVar ctxS2

                ( ctxS4, sConstructOp ) =
                    sretShimConstruct ctxS3 sBoxVar sResultPairs sretInfo

                ( _, sReturnOp ) =
                    Ops.ecoReturn ctxS4 sBoxVar Types.ecoValue

                shimRegion =
                    Ops.mkRegion funcArgPairs [ sCallOp, sConstructOp ] sReturnOp

                ( ctxS5, shimOp ) =
                    Ops.funcFunc ctxS4 funcName funcArgPairs Types.ecoValue shimRegion

                shimWithLogical =
                    LogicalTypes.addLogicalTypesAttr
                        ctxS5.ecoConfig.logicalTypes.customMaxFields
                        ctxS5.layouts
                        argMonoTypes
                        actualReturnType
                        shimOp
            in
            ( [ workerOp, shimWithLogical ], ctxS5 )



-- ====== GENERATE CTOR ======


{-| Builds the constructor function `funcName` for the constructor of module
`home` laid out by `ctorLayout`, and registers its type with the context.

A nullary constructor gives a function with no parameters returning a
constant. For a nullable type (`Ctx.nullableInfo`) that is the type's null word.
Otherwise elm/core's `Nothing` gives its `eco.constant` (`True` and `False`
have no constructor node, their references being Bool literals), and any
other gives a null-cons constant carrying its tag, which must fit
(`CtorTag.checkNullConsCapacity`).

A constructor with fields takes one parameter per field at the field's ABI type
and boxes those the layout stores boxed. What it returns depends on how the type
is represented:

  - For a nullable type, its one field, with nothing allocated.
  - For a constructor held bare in a tagged union (`Mono.TagBare`), its one
    field with the constructor's index put in the word.
  - Otherwise a value allocated with `eco.construct.custom`, with the index put
    in its word when the type is a tagged union.

-}
generateCtor : Ctx.Context -> String -> ModuleName.Canonical -> Types.CtorLayout -> Mono.MonoType -> ( Ctx.Context, MlirOp )
generateCtor ctx funcName home ctorLayout monoType =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType monoType ctx

        ( ctorArgMonoTypes, ctorResultMonoType ) =
            Mono.decomposeFunctionType monoType

        attachLogical : MlirOp -> MlirOp
        attachLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxWithType.ecoConfig.logicalTypes.customMaxFields
                ctxWithType.layouts
                ctorArgMonoTypes
                ctorResultMonoType

        arity : Int
        arity =
            List.length ctorLayout.fields

        constructorName : String
        constructorName =
            Name.toElmString ctorLayout.name

        wellKnownName : Maybe String
        wellKnownName =
            if CtorTag.isEmbeddedConstantCtor home ctorLayout.name then
                Just constructorName

            else
                Nothing
    in
    if arity == 0 then
        let
            ( resultVar, ctx1 ) =
                Ctx.freshVar ctxWithType

            ( ctx2, valueOp ) =
                case Ctx.nullableInfo "Functions.generateCtor" ctx1 ctorResultMonoType of
                    Just info ->
                        Ops.ecoNullWord ctx1 resultVar info.nullWord

                    Nothing ->
                        case wellKnownName of
                            Just "Nothing" ->
                                Ops.ecoConstantNothing ctx1 resultVar

                            _ ->
                                Ops.ecoConstantNullCons ctx1
                                    resultVar
                                    (CtorTag.checkNullConsCapacity
                                        (Name.toElmString ctorLayout.name)
                                        ctorLayout.tag
                                    )

            ( ctx3, returnOp ) =
                Ops.ecoReturn ctx2 resultVar Types.ecoValue

            region : MlirRegion
            region =
                Ops.mkRegion [] [ valueOp ] returnOp

            ( ctxOut, funcOp ) =
                Ops.funcFunc ctx3 funcName [] Types.ecoValue region
        in
        ( ctxOut, attachLogical funcOp )

    else
        let
            argNames : List String
            argNames =
                List.indexedMap
                    (\i _ -> "%arg" ++ String.fromInt i)
                    ctorLayout.fields

            -- A parameter's ABI type and its field's stored type can differ:
            -- a field the layout stores boxed may still arrive as a primitive.
            argTypes : List MlirType
            argTypes =
                List.map (\field -> Types.monoTypeToAbi field.monoType) ctorLayout.fields

            slotTypes : List MlirType
            slotTypes =
                List.map
                    (\field ->
                        if field.isUnboxed then
                            Types.monoTypeToAbi field.monoType

                        else
                            Types.ecoValue
                    )
                    ctorLayout.fields

            argPairs : List ( String, MlirType )
            argPairs =
                List.map2 Tuple.pair argNames argTypes

            ctxFreshScope : Ctx.Context
            ctxFreshScope =
                { ctxWithType | nextVar = arity, varMappings = Dict.empty }

            ( boxOpsRev, slotPairsRev, ctxBoxed ) =
                List.foldl
                    (\( ( argName, argTy ), slotTy ) ( opsAcc, pairsAcc, ctxAcc ) ->
                        let
                            ( moreOps, slotVar, ctxNext ) =
                                Expr.coerceResultToType ctxAcc argName argTy slotTy
                        in
                        ( List.reverse moreOps ++ opsAcc, ( slotVar, slotTy ) :: pairsAcc, ctxNext )
                    )
                    ( [], [], ctxFreshScope )
                    (List.map2 Tuple.pair argPairs slotTypes)

            ( resultVar, ctx1 ) =
                Ctx.freshVar ctxBoxed

            -- The field constructor of a nullable type returns its (boxed) argument itself.
            nullableField =
                case ( Ctx.nullableInfo "Functions.generateCtor" ctxBoxed ctorResultMonoType, slotPairsRev ) of
                    ( Just info, [ ( slotVar, _ ) ] ) ->
                        if info.valueCtor == ctorLayout.name then
                            Just slotVar

                        else
                            Nothing

                    _ ->
                        Nothing

            -- Index 0 needs no op, since it leaves the word as it is.
            tagForm =
                Ctx.tagFormOf "Functions.generateCtor" ctxBoxed ctorResultMonoType ctorLayout.name

            tagged ctxT var =
                case tagForm of
                    Just ( index, _ ) ->
                        if index == 0 then
                            ( ctxT, [], var )

                        else
                            let
                                ( tv, ctxT1 ) =
                                    Ctx.freshVar ctxT

                                ( ctxT2, tagOp ) =
                                    Ops.ecoTagWord ctxT1 tv var index
                            in
                            ( ctxT2, [ tagOp ], tv )

                    Nothing ->
                        ( ctxT, [], var )

            ( ctx2, constructOps, returnVar ) =
                case ( nullableField, tagForm, slotPairsRev ) of
                    ( Just slotVar, _, _ ) ->
                        ( ctx1, [], slotVar )

                    ( Nothing, Just ( _, Mono.TagBare ), [ ( slotVar, _ ) ] ) ->
                        tagged ctx1 slotVar

                    _ ->
                        let
                            ( ctxC, constructOp ) =
                                Ops.ecoConstructCustom ctx1 resultVar ctorLayout.tag constructorName (List.map2 (\( v, t ) k -> ( v, t, k )) (List.reverse slotPairsRev) (Types.ctorSlotKinds ctorLayout))
                                    |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForShape ctx1.ctorCensus ctorLayout.name (List.map .monoType ctorLayout.fields)))

                            ( ctxT, tagOps, tv ) =
                                tagged ctxC resultVar
                        in
                        ( ctxT, constructOp :: tagOps, tv )

            ( _, returnOp ) =
                Ops.ecoReturn ctx2 returnVar Types.ecoValue

            region : MlirRegion
            region =
                Ops.mkRegion argPairs (List.reverse boxOpsRev ++ constructOps) returnOp

            ( ctxOut, funcOp ) =
                Ops.funcFunc ctx2 funcName argPairs Types.ecoValue region
        in
        ( ctxOut, attachLogical funcOp )



-- ====== GENERATE ENUM ======


{-| Builds the function `funcName` of an enum constructor: no parameters,
returning a null-cons constant carrying `tag`, which must fit
(`CtorTag.checkNullConsCapacity`). `ctorName` is the constructor's name, used
to name it in that check. No enum is one of elm/core's embedded
constants: `Maybe` has `Just a`, so `Nothing` is never an enum, and a
reference to `True` or `False` is a Bool literal by then
(`Compiler.LocalOpt.Typed.Names`), so neither has a node. The type is
registered with the context.
-}
generateEnum : Ctx.Context -> String -> Int -> Mono.MonoType -> String -> ( Ctx.Context, MlirOp )
generateEnum ctx funcName tag monoType ctorName =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType monoType ctx

        ( resultVar, ctx1 ) =
            Ctx.freshVar ctxWithType

        -- tag is already the effective tag; it is used as given.
        ( ctx2, valueOp ) =
            Ops.ecoConstantNullCons ctx1
                resultVar
                (CtorTag.checkNullConsCapacity ctorName tag)

        ( ctx3, returnOp ) =
            Ops.ecoReturn ctx2 resultVar Types.ecoValue

        region : MlirRegion
        region =
            Ops.mkRegion [] [ valueOp ] returnOp

        ( _, enumResultMonoType ) =
            Mono.decomposeFunctionType monoType

        ( ctxOut, funcOp ) =
            Ops.funcFunc ctx3 funcName [] Types.ecoValue region

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxOut.ecoConfig.logicalTypes.customMaxFields
                ctxOut.layouts
                []
                enumResultMonoType
                funcOp
    in
    ( ctxOut, funcOpWithLogical )



-- ====== GENERATE EXTERN ======


{-| Builds the private function `funcName` for an extern of type `monoType`.
Its body only returns a placeholder value of the result type, built by
`generateStubValue`.
-}
generateExtern : Ctx.Context -> String -> Mono.MonoType -> ( Ctx.Context, MlirOp )
generateExtern ctx funcName monoType =
    let
        ( argMonoTypes, resultMonoType ) =
            Mono.decomposeFunctionType monoType

        argMlirTypes : List MlirType
        argMlirTypes =
            List.map Types.monoTypeToAbi argMonoTypes

        resultMlirType : MlirType
        resultMlirType =
            Types.monoTypeToAbi resultMonoType

        argPairs : List ( String, MlirType )
        argPairs =
            List.indexedMap (\i ty -> ( "%arg" ++ String.fromInt i, ty )) argMlirTypes

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            { ctx | nextVar = List.length argPairs }

        ( stubVar, ctx1 ) =
            Ctx.freshVar ctxWithArgs

        ( ctx2, stubOp ) =
            generateStubValue ctx1 stubVar resultMlirType

        ( ctx3, returnOp ) =
            Ops.ecoReturn ctx2 stubVar resultMlirType

        region : MlirRegion
        region =
            Ops.mkRegion argPairs [ stubOp ] returnOp

        attrs =
            Dict.fromList
                [ ( "sym_name", StringAttr funcName )
                , ( "sym_visibility", VisibilityAttr Private )
                , ( "function_type"
                  , TypeAttr
                        (FunctionType
                            { inputs = argMlirTypes
                            , results = [ resultMlirType ]
                            }
                        )
                  )
                ]

        ( ctxOut, funcOp ) =
            Ops.mlirOp ctx3 "func.func"
                |> Ops.opBuilder.withRegions [ region ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxOut.ecoConfig.logicalTypes.customMaxFields
                ctxOut.layouts
                argMonoTypes
                resultMonoType
                funcOp
    in
    ( ctxOut, funcOpWithLogical )


{-| Builds the private function `funcName` of an effect manager leaf, the
`command` or `subscription` of the effect module `homeModuleName`. It returns
the result of `Elm_Kernel_Platform_leaf` given the module name as a string and
its first parameter, which makes the effect value into a leaf for that manager.
Only `%arg0` is passed, whatever the number of parameters `monoType` gives.
-}
generateManagerLeaf : Ctx.Context -> String -> String -> Mono.MonoType -> ( Ctx.Context, MlirOp )
generateManagerLeaf ctx funcName homeModuleName monoType =
    let
        ( argMonoTypes, resultMonoType ) =
            Mono.decomposeFunctionType monoType

        argMlirTypes : List MlirType
        argMlirTypes =
            List.map Types.monoTypeToAbi argMonoTypes

        resultMlirType : MlirType
        resultMlirType =
            Types.monoTypeToAbi resultMonoType

        argPairs : List ( String, MlirType )
        argPairs =
            List.indexedMap (\i ty -> ( "%arg" ++ String.fromInt i, ty )) argMlirTypes

        argSsaVars =
            List.map Tuple.first argPairs

        argVarMappings =
            List.foldl
                (\( ssaVar, mlirType ) acc ->
                    Dict.insert (String.dropLeft 1 ssaVar)
                        { ssaVar = ssaVar, mlirType = mlirType }
                        acc
                )
                Dict.empty
                argPairs

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            { ctx | nextVar = List.length argPairs, varMappings = argVarMappings }

        ( homeVar, ctx1 ) =
            Ctx.freshVar ctxWithArgs

        ( ctx2, homeOp ) =
            Ops.ecoStringLiteral ctx1 homeVar homeModuleName

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, callOp ) =
            Ops.ecoCallNamed ctx3
                resultVar
                "Elm_Kernel_Platform_leaf"
                [ ( homeVar, Types.ecoValue ), ( "%arg0", Types.ecoValue ) ]
                Types.ecoValue

        ( ctx5, returnOp ) =
            Ops.ecoReturn ctx4 resultVar Types.ecoValue

        region : MlirRegion
        region =
            Ops.mkRegion argPairs [ homeOp, callOp ] returnOp

        attrs =
            Dict.fromList
                [ ( "sym_name", StringAttr funcName )
                , ( "sym_visibility", VisibilityAttr Private )
                , ( "function_type"
                  , TypeAttr
                        (FunctionType
                            { inputs = argMlirTypes
                            , results = [ resultMlirType ]
                            }
                        )
                  )
                ]

        ( ctxOut, funcOp ) =
            Ops.mlirOp ctx5 "func.func"
                |> Ops.opBuilder.withRegions [ region ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttr
                ctxOut.ecoConfig.logicalTypes.customMaxFields
                ctxOut.layouts
                argMonoTypes
                resultMonoType
                funcOp
    in
    ( ctxOut, funcOpWithLogical )


{-| Builds a placeholder value of `mlirType` named `resultVar`, for the body
of an extern or kernel declaration: zero for `i64`, `f64` and `i32`, and
`unit` for any other type. `mlirType` should be an ABI type, so not `i1`.
-}
generateStubValue : Ctx.Context -> String -> MlirType -> ( Ctx.Context, MlirOp )
generateStubValue ctx resultVar mlirType =
    case mlirType of
        I64 ->
            Ops.arithConstantInt ctx resultVar 0

        F64 ->
            Ops.arithConstantFloat ctx resultVar 0.0

        I32 ->
            Ops.arithConstantChar ctx resultVar 0

        _ ->
            Ops.ecoConstantUnit ctx resultVar


{-| Builds the declaration of the kernel function `info` describes: a private
`func.func` at the recorded ABI types, marked `is_kernel`, whose body only
returns a placeholder value and is not kept: native lowering replaces the function by an
external declaration.

It is also marked `eco.gc_leaf` when the configuration enables kernel gc-leaf
marking and `info` records the kernel as a gc-leaf. Its logical types are
made from the ABI types alone, since a kernel declaration carries no Elm types.

-}
generateKernelDecl : Ctx.Context -> Ctx.KernelDeclInfo -> ( Ctx.Context, MlirOp )
generateKernelDecl ctx info =
    let
        argMlirTypes : List MlirType
        argMlirTypes =
            info.abiArgTypes

        resultMlirType : MlirType
        resultMlirType =
            info.abiResultType

        argPairs : List ( String, MlirType )
        argPairs =
            List.indexedMap (\i ty -> ( "%arg" ++ String.fromInt i, ty )) argMlirTypes

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            { ctx | nextVar = List.length argPairs }

        ( stubVar, ctx1 ) =
            Ctx.freshVar ctxWithArgs

        ( ctx2, stubOp ) =
            generateStubValue ctx1 stubVar resultMlirType

        ( ctx3, returnOp ) =
            Ops.ecoReturn ctx2 stubVar resultMlirType

        region : MlirRegion
        region =
            Ops.mkRegion argPairs [ stubOp ] returnOp

        baseAttrs =
            Dict.fromList
                [ ( "sym_name", StringAttr info.symbolName )
                , ( "sym_visibility", VisibilityAttr Private )
                , ( "is_kernel", BoolAttr True )
                , ( "function_type"
                  , TypeAttr
                        (FunctionType
                            { inputs = argMlirTypes
                            , results = [ resultMlirType ]
                            }
                        )
                  )
                ]

        -- A unit attribute: lowering tests only for its presence, so a false
        -- value would still read as set.
        attrs =
            if ctx.ecoConfig.kernelGcLeaf && info.gcLeaf then
                Dict.insert "eco.gc_leaf" UnitAttr baseAttrs

            else
                baseAttrs

        ( ctxOut, funcOp ) =
            Ops.mlirOp ctx3 "func.func"
                |> Ops.opBuilder.withRegions [ region ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build

        funcOpWithLogical =
            LogicalTypes.addLogicalTypesAttrUnknown
                argMlirTypes
                resultMlirType
                funcOp
    in
    ( ctxOut, funcOpWithLogical )
