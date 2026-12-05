module Compiler.GenerateMlir.Context exposing
    ( Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo
    , withIdentityGraph, lambdaIdentityName, freshTailIdentity, identityForName, identityForSpec
    , initContext, withInlineBodies, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain, withFlagsSchema
    , freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp
    , getOrCreateTypeIdForMonoType, registerKernelCall
    , buildSignatures, signatureOf, kernelFuncSignatureFromType
    , KernelDeclInfo
    , registerKernelInstance
    , PsplitInfo, SlotPlan, SplitParamInfo, SplitSpec(..), SretInfo, freshSlotVars, residualResultType, closureResultType, Arity0Ref(..), withArity0BySpec, withCtorCensus, withReprInfo, printShapesOf, nullableInfo, nullableOfPrintType, taggedOfPrintType, tagFormOf, isTagged, withPsplitPromoted, withSretPromoted
    , withHashedPromoted
    )

{-| MLIR code generation is a pure fold over each function's expression
tree, so every piece of state it needs travels in one record, the `Context`,
threaded through every generator. This module defines that record and the
operations that read and update it.

The state falls into four kinds.

  - Counters. `freshVar` and `freshOpId` hand out the next SSA variable name
    (`%N`) and operation id (`opN`) from a counter.
  - Lexical scope. `varMappings` maps an Elm name to the SSA variable that
    holds its value and that variable's MLIR type. MLIR regions scope SSA
    values: a value defined in one alternative of a branch is not visible in
    a sibling alternative, nor after the branch op. `ctxForSiblingRegion` and
    `ctxAfterBranchOp` carry the counters and accumulators forward across a
    branch while putting the scope back.
  - Accumulators. Lambdas and functions to emit later, the kernel
    declarations the module will need, the eco/system effect managers
    reached, and the debug type graph, all collected as code is generated.
  - Tables installed once at codegen entry and only read afterwards: the
    function signatures, the inlinable bodies, the constructor shapes, the
    three constant maps, the `$sret` and `$psplit` promotions, the project
    configuration and the `List.map` templates. The signature table is
    passed to `initContext`; the others start empty (or at their default)
    and a `with*` function installs each.

A _signature table_ is an `Array` indexed by SpecId, holding the parameter and
result types of each callable node; `buildSignatures` makes it.

A _kernel declaration_ is the `func.func private` that the emitted module
needs for every kernel symbol it calls. Each symbol has exactly one ABI: a
second registration with different argument or result types crashes the
compile.

The debug type graph gives every `MonoType` printed by `eco.dbg` a numeric
TypeId; `getOrCreateTypeIdForMonoType` registers the types reached from a
type before the type itself.


# Types

@docs Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo


# Building a context

@docs withIdentityGraph, lambdaIdentityName, freshTailIdentity, identityForName, identityForSpec
@docs initContext, withInlineBodies, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain, withFlagsSchema


# Names and scope

@docs freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp


# Type graph and kernel calls

@docs getOrCreateTypeIdForMonoType, registerKernelCall


# Signatures

@docs buildSignatures, signatureOf, kernelFuncSignatureFromType


# Kernel declarations

@docs KernelDeclInfo


# Kernel instances

@docs registerKernelInstance


# Promotions and constant tables

@docs PsplitInfo, SlotPlan, SplitParamInfo, SplitSpec, SretInfo, freshSlotVars, residualResultType, closureResultType, Arity0Ref, withArity0BySpec, withCtorCensus, withReprInfo, printShapesOf, nullableInfo, nullableOfPrintType, taggedOfPrintType, tagFormOf, isTagged, withPsplitPromoted, withSretPromoted

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.KernelAbi as KernelAbi
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.StableIdentity as StableIdentity
import Dict
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirOp, MlirType)
import Set
import System.Crash exposing (crash)



-- ====== CONTEXT ======


{-| The parameter and result types of one callable node, as code generation
sees it.

`returnType` is what a call that supplies all of `paramTypes` returns, which
for a staged definition is itself a function type (see `residualResultType`).
A definition or port whose body is not a closure or tail-recursive
function, an enum, and an extern or effect-manager leaf whose type is not a
function, has no parameters. `evaluatorBoxesAll` is `True`
only for externs and effect-manager leaves, whose closure evaluator takes
every parameter as `!eco.value`.

-}
type alias FuncSignature =
    { paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , evaluatorBoxesAll : Bool
    }


{-| A tuple or constructor value held as one SSA variable per field rather
than as one boxed value, a _scalar-split_ value.

`slots` are the SSA variables holding the fields in layout order, each with
its MLIR type: an unboxed primitive or an `!eco.value`, as the layout stores
that field. `split` says how the fields map back onto the boxed value.

-}
type alias SplitParamInfo =
    { slots : List ( String, MlirType )
    , split : SplitSpec
    }


{-| How a boxed value is split into scalar slots.

`SplitTuple` splits a tuple and `SplitCtor` a constructor; each carries the
layout that places the fields.

-}
type SplitSpec
    = SplitTuple Types.TupleLayout
    | SplitCtor Types.CtorLayout


{-| The result promotion of one function that has a `$sret` worker: a
version of the function that returns each field of its tuple result as a
separate result instead of one boxed tuple.

`slotTypes` are the MLIR types of those results, in the order of `layout`.

`ctor` is `Just` the constructor when the result is a custom type with one
constructor of two or three fields (plans/constructor-representation-levels.md
S1): its fields are then laid out and returned as a tuple's, a result leaf is a
call of that constructor, and the shim rebuilds the custom value.

-}
type alias SretInfo =
    { layout : Types.TupleLayout
    , slotTypes : Mono.TupleShape MlirType
    , ctor : Maybe Mono.CtorShape
    }


{-| What a reference to an arity-0 spec emits in place of a call.

`NullWordRef` is the null word of the nullary constructor of a nullable type
(HEAP\_085); `NullConsRef` the tag of a nullary constructor or enum that is a
null-cons constant; `ConstCtorRef` marks a nullary constructor that is a
well-known constant (`Nothing`); `ConstThunkRef` carries the body of a
constant thunk. A spec that several apply to gets the first in that order.

-}
type Arity0Ref
    = NullWordRef Mono.NullWord
    | NullConsRef Int
    | ConstCtorRef
    | ConstThunkRef Mono.MonoExpr


{-| Gives each slot type a fresh SSA variable, in order, and returns the
variables with their types.
-}
freshSlotVars : Context -> Mono.TupleShape MlirType -> ( Mono.TupleShape ( String, MlirType ), Context )
freshSlotVars ctx slots =
    Mono.tupleMapAccum
        (\ty c ->
            let
                ( v, c1 ) =
                    freshVar c
            in
            ( ( v, ty ), c1 )
        )
        ctx
        slots


{-| Returns the context with the `$sret` result promotions installed, keyed
by SpecId.
-}
withSretPromoted : Kv Int SretInfo -> Context -> Context
withSretPromoted d ctx =
    { ctx | sretPromoted = d }


{-| Returns the context with the `$hashed` workers installed: for each SpecId
that has one, the `Hash.hashed` template its result leaves are hashed with
(`Compiler.GenerateMlir.HashedSpine.promote`).
-}
withHashedPromoted : Kv Int HashedSpine.Template -> Context -> Context
withHashedPromoted d ctx =
    { ctx | hashedPromoted = d }


{-| The parameter promotion of one function that has a `$psplit` worker: a
version of the function that takes some boxed parameters as their fields.

`paramPlans` has one entry per parameter of the original function, in order;
`Nothing` means that parameter is passed as it is.

-}
type alias PsplitInfo =
    { paramPlans : List (Maybe SlotPlan)
    }


{-| The plan for one promoted parameter of a `$psplit` worker: how the boxed
value is split, and the MLIR type of each slot it becomes.
-}
type alias SlotPlan =
    { spec : SplitSpec
    , slotTypes : List MlirType
    }


{-| Returns the context with the `$psplit` parameter promotions installed,
keyed by SpecId.
-}
withPsplitPromoted : Dict.Dict Int PsplitInfo -> Context -> Context
withPsplitPromoted d ctx =
    { ctx | psplitPromoted = d }


{-| Returns the signature of a kernel function of type `funcType`: every
arrow flattened into one parameter list, and the final result type.
-}
kernelFuncSignatureFromType : Mono.MonoType -> FuncSignature
kernelFuncSignatureFromType funcType =
    let
        ( argTypes, retType ) =
            Mono.decomposeFunctionType funcType
    in
    { paramTypes = argTypes
    , returnType = retType
    , evaluatorBoxesAll = False
    }


{-| The SSA variable that holds a name's value, and that variable's MLIR
type.
-}
type alias VarInfo =
    { ssaVar : String
    , mlirType : MlirType
    }


{-| The state threaded through code generation; the module docstring
describes its four kinds of field.

Several fields mean more than their names say. `signatures` is the signature
table. `currentLetSiblings` maps the names bound by the let chain being
generated to their placeholder SSA variables, so that its bindings can refer
to one another. `fwdRefdLetNames` holds the names of that chain referred to
by an earlier binding of it; it is computed only when the chain holds a tuple
or constructor that could be promoted, and is empty otherwise.
`tailRecLetBody` is the real loop body while the lets of a tail-recursive
step are generated, and `Nothing` otherwise. `splitAggParams` holds the
scalar-split values in scope, by name: tail-loop parameters, `$psplit`
worker parameters and promoted let bindings. `sretTailLayout` is set only
while the result of a `$sret` worker's body is generated.

`arity0BySpec` lets a reference to an arity-0 spec emit its constant value,
or a constant thunk's body, in place of a call; the spec's own function is
still emitted. It holds one `Arity0Ref` per such spec (see there for which one
a spec gets when several apply).

`listTemplates` holds the elm/core `List` specs compiled as one `eco.list.*`
template op (`Compiler.MonoOpt.ListTemplate`); it is empty when `list.chunks`
is off.

`entryMainSpec` is the SpecId of the program's `main` (`MonoGraph`'s
`StaticMain`), the one global whose node is generated as the entry; a `main`
of any other module is an ordinary top-level value.

-}
type alias Context =
    { nextVar : Int
    , nextOpId : Int
    , stableSymbols : StableIdentity.SymbolTable
    , stableSymbolArray : Array (Maybe StableIdentity.Identity)
    , lambdaIdentities : Kv Mono.LambdaId String
    , lambdaDefinitions : Kv Mono.LambdaId ( String, Mono.MonoExpr )
    , privateIdentities : Dict.Dict String StableIdentity.Identity
    , identityCollisionKeys : Dict.Dict String String
    , nextPrivateOrdinal : Int
    , registry : Mono.SpecializationRegistry
    , pendingLambdas : List PendingLambda
    , pendingFuncOps : List MlirOp
    , signatures : Array (Maybe FuncSignature)
    , varMappings : Dict.Dict String VarInfo
    , currentLetSiblings : Dict.Dict String VarInfo
    , kernelDecls : Dict.Dict String KernelDeclInfo -- by symbol name
    , ecoSystemManagers : Set.Set String -- home modules of the eco/system effect-manager leaves reached
    , flagsSchema : String -- the program's `Mono.flagsSchema`, "" without flags; becomes @main's `eco.flags_schema`
    , typeRegistry : TypeRegistry
    , decoderExprs : Dict.Dict String Mono.MonoExpr -- let-bound expressions, by name, for decoder fusion
    , currentFuncName : String -- for crash messages only
    , currentOwnerName : String -- canonical owning symbol for derived identities
    , localEvaluatorParams : Dict.Dict String (List MlirType) -- a local naming a known function -> its evaluator\'s parameter types
    , inlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
    , ctorBySpec : Kv Int Mono.CtorShape
    , arity0BySpec : Kv Int Arity0Ref
    , fwdRefdLetNames : Set.Set String
    , tailRecLetBody : Maybe Mono.MonoExpr
    , splitAggParams : Dict.Dict String SplitParamInfo
    , sretPromoted : Kv Int SretInfo
    , psplitPromoted : Dict.Dict Int PsplitInfo
    , hashedPromoted : Kv Int HashedSpine.Template -- the specs with a `$hashed` worker (Compiler.GenerateMlir.HashedSpine)
    , sretTailLayout : Maybe Types.TupleLayout
    , sretTailCtor : Maybe Name.Name -- the constructor of a custom `$sret` result (S1), with `sretTailLayout`
    , ecoConfig : Config.EcoConfig
    , listTemplates : ListTemplate.Templates
    , entryMainSpec : Maybe Mono.SpecId
    , ctorCensus : CtorCensus.Table
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    }


{-| The debug type graph built so far: a TypeId for every registered
`MonoType`, as `eco.dbg` uses for typed printing.

`typeInfos` lists the registered types newest first. `ctorShapes` gives the
constructors of each custom type, so that their field types are registered
too.

`printShapes` and `erasedKeys` are the graph's `repr` tables from
`EraseWrappers` (MONO\_031): the constructors of the types as they were before
erasure, and the types it erased. The debug type graph describes a type by
`printShapes` first, so that a `Debug.toString` type from before erasure
(`CallInfo.printType`) is described in full, and an erased type as a wrapper.
Neither is used for heap layout, which reads `ctorShapes` only.

-}
type alias TypeRegistry =
    { nextTypeId : Int
    , typeIds : Mono.LayoutMap Int
    , typeInfos : List ( Int, Mono.MonoType )
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , printShapes : Mono.LayoutMap (List Mono.CtorShape)
    , erasedKeys : Mono.LayoutMap ()
    , erasable : EraseWrappers.Erasable
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    }


{-| A lambda whose body is to be generated later as a function of its own.

`siblingMappings` are the let-bound names of the enclosing let chain the body
may refer to. `tailRecSelf` is `Just` the Elm name by which a local
tail-recursive function refers to itself, and `Nothing` for any other lambda.

-}
type alias PendingLambda =
    { name : String
    , captures : List ( Name.Name, Mono.MonoType )
    , params : List ( Name.Name, Mono.MonoType )
    , body : Mono.MonoExpr
    , returnType : Mono.MonoType
    , siblingMappings : Dict.Dict String VarInfo
    , tailRecSelf : Maybe String
    }


{-| Creates a context with zeroed counters, empty scope and accumulators, the
given signature table, and the given constructor shapes in its type graph.
Every other table is empty, `ecoConfig` is `Config.default` and
`listTemplates` is `ListTemplate.empty`, until a `with*` function installs it.
-}
initContext : Mono.SpecializationRegistry -> Array (Maybe FuncSignature) -> Mono.LayoutMap (List Mono.CtorShape) -> Context
initContext registry signatures initialCtorShapes =
    let
        stableSymbols =
            StableIdentity.build registry

        stableSymbolArray =
            Array.indexedMap (\sid _ -> Dict.get sid stableSymbols) registry.reverseMapping
    in
    { nextVar = 0
    , nextOpId = 0
    , stableSymbols = stableSymbols
    , stableSymbolArray = stableSymbolArray
    , lambdaIdentities = Kv.empty
    , lambdaDefinitions = Kv.empty
    , privateIdentities = Dict.fromList (List.map (\i -> ( i.symbol, i )) (Dict.values stableSymbols))
    , identityCollisionKeys = Dict.fromList (List.map (\i -> ( i.symbol, i.key )) (Dict.values stableSymbols))
    , nextPrivateOrdinal = 0
    , registry = registry
    , pendingLambdas = []
    , pendingFuncOps = []
    , signatures = signatures
    , varMappings = Dict.empty
    , currentLetSiblings = Dict.empty
    , kernelDecls = Dict.empty
    , ecoSystemManagers = Set.empty
    , flagsSchema = ""
    , typeRegistry =
        { emptyTypeRegistry
            | ctorShapes = initialCtorShapes
        }
    , decoderExprs = Dict.empty
    , currentFuncName = ""
    , currentOwnerName = ""
    , localEvaluatorParams = Dict.empty
    , inlineBodies = Dict.empty
    , ctorBySpec = Kv.empty
    , arity0BySpec = Kv.empty
    , fwdRefdLetNames = Set.empty
    , tailRecLetBody = Nothing
    , splitAggParams = Dict.empty
    , sretPromoted = Kv.empty
    , psplitPromoted = Dict.empty
    , hashedPromoted = Kv.empty
    , sretTailLayout = Nothing
    , sretTailCtor = Nothing
    , ecoConfig = Config.default
    , listTemplates = ListTemplate.empty
    , entryMainSpec = Nothing
    , ctorCensus = CtorCensus.empty
    , nullable = Mono.layoutMapEmpty
    , tagged = Mono.layoutMapEmpty
    }


{-| Installs whole-graph lambda identities before any forward reference is emitted.
A lambda's dense id is a lookup handle; its key is its enclosing specialization
symbol and deterministic definition-local traversal ordinal.
-}
withIdentityGraph : Mono.MonoGraph -> Context -> Context
withIdentityGraph (Mono.MonoGraph graph) ctx =
    let
        visit owner work ordinal c =
            case work of
                [] -> c
                expr :: rest ->
                    let
                        ( nextOrdinal, c1 ) =
                            case expr of
                                Mono.MonoClosure info _ _ ->
                                    case Kv.get info.lambdaId c.lambdaDefinitions of
                                        Just ( previousOwner, previousExpr ) ->
                                            if previousOwner == owner.symbol && previousExpr == expr then
                                                ( ordinal, c )

                                            else
                                                crash "A lambda id has multiple stable owners or bodies"

                                        Nothing ->
                                            let
                                                ( identity, seen ) =
                                                    StableIdentity.derived "lambda" owner ordinal c.identityCollisionKeys
                                            in
                                            ( ordinal + 1
                                            , { c
                                                | lambdaIdentities = Kv.insert info.lambdaId identity.symbol c.lambdaIdentities
                                                , lambdaDefinitions = Kv.insert info.lambdaId ( owner.symbol, expr ) c.lambdaDefinitions
                                                , privateIdentities = Dict.insert identity.symbol identity c.privateIdentities
                                                , identityCollisionKeys = seen
                                              }
                                            )

                                _ ->
                                    ( ordinal, c )

                        nextWork =
                            case expr of
                                Mono.MonoLiteral _ _ ->
                                    rest

                                Mono.MonoVarLocal _ _ ->
                                    rest

                                Mono.MonoVarGlobal _ _ _ ->
                                    rest

                                Mono.MonoVarKernel _ _ _ _ _ ->
                                    rest

                                Mono.MonoUnit ->
                                    rest

                                Mono.MonoAccessorValue _ _ _ ->
                                    rest

                                _ ->
                                    case Traverse.childrenOf expr of
                                        [] ->
                                            rest

                                        children ->
                                            children ++ rest
                    in
                    visit owner nextWork nextOrdinal c1

        body node =
            case node of
                Mono.MonoDefine expr _ ->
                    Just expr

                Mono.MonoTailFunc _ expr _ ->
                    Just expr

                Mono.MonoPortIncoming expr _ ->
                    Just expr

                Mono.MonoPortOutgoing expr _ ->
                    Just expr

                _ ->
                    Nothing
    in
    Array.toIndexedList graph.nodes
        |> List.foldl
            (\( sid, entry ) c ->
                case entry |> Maybe.andThen body of
                    Just expr ->
                        visit (identityForSpec c sid) [ expr ] 0 c

                    Nothing ->
                        c
            )
            ctx


{-| Returns the precomputed external name of a lambda, including forward refs.
-}
lambdaIdentityName : Context -> Mono.LambdaId -> String
lambdaIdentityName ctx lambda =
    case Kv.get lambda ctx.lambdaIdentities of
        Just name ->
            name

        Nothing ->
            crash "Missing stable lambda identity; install withIdentityGraph at codegen entry"


{-| Allocates a local tail name under the stable enclosing function.
-}
freshTailIdentity : Context -> ( String, Context )
freshTailIdentity ctx =
    let
        owner =
            identityForName ctx ctx.currentOwnerName

        ( identity, seen ) =
            StableIdentity.derived "tail" owner ctx.nextPrivateOrdinal ctx.identityCollisionKeys
    in
    ( identity.symbol, { ctx | nextPrivateOrdinal = ctx.nextPrivateOrdinal + 1, identityCollisionKeys = seen, privateIdentities = Dict.insert identity.symbol identity ctx.privateIdentities } )


{-| O(1) lookup of a specialization's stable identity via `stableSymbolArray`,
falling back to `stableSymbols` if out of bounds.
-}
identityForSpec : Context -> Int -> StableIdentity.Identity
identityForSpec ctx sid =
    case Array.get sid ctx.stableSymbolArray of
        Just (Just identity) ->
            identity

        _ ->
            StableIdentity.identityFor ctx.stableSymbols sid


{-| The explicit source identity of a function currently being emitted.
-}
identityForName : Context -> String -> StableIdentity.Identity
identityForName ctx name =
    case Dict.get name ctx.privateIdentities of
        Just identity ->
            identity

        Nothing ->
            crash ("Missing source ownership for " ++ name)


{-| Returns the context with the table of inlinable function bodies
installed: for each SpecId, the parameters and body of the function. Bytes
encoder fusion reads it to see into the functions an encoder calls.
-}
withInlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr ) -> Context -> Context
withInlineBodies bodies ctx =
    { ctx | inlineBodies = bodies }


{-| Returns the context with the constructor census table installed
(`Compiler.GenerateMlir.CtorCensus`).
-}
withCtorCensus : CtorCensus.Table -> Context -> Context
withCtorCensus table ctx =
    { ctx | ctorCensus = table }


{-| Returns the context with the constructor shape of each constructor spec
installed, keyed by SpecId.
-}
withCtorBySpec : Kv Int Mono.CtorShape -> Context -> Context
withCtorBySpec d ctx =
    { ctx | ctorBySpec = d }


{-| Returns the context with the arity-0 constant table installed
(`Arity0Ref`), keyed by SpecId.
-}
withArity0BySpec : Kv Int Arity0Ref -> Context -> Context
withArity0BySpec d ctx =
    { ctx | arity0BySpec = d }


{-| Returns the context with the project configuration installed.
-}
withEcoConfig : Config.EcoConfig -> Context -> Context
withEcoConfig cfg ctx =
    { ctx | ecoConfig = cfg }


{-| Returns the context with the program's flags descriptor, `Mono.flagsSchema`,
installed (PORT\_009).
-}
withFlagsSchema : String -> Context -> Context
withFlagsSchema schema ctx =
    { ctx | flagsSchema = schema }


{-| Returns the context with the `List.map` template table installed.
-}
withListTemplates : ListTemplate.Templates -> Context -> Context
withListTemplates t ctx =
    { ctx | listTemplates = t }


{-| Returns the context knowing the SpecId of the program's `main`.
-}
withEntryMain : Mono.MainInfo -> Context -> Context
withEntryMain (Mono.StaticMain specId) ctx =
    { ctx | entryMainSpec = Just specId }


{-| The type graph with no types registered and TypeIds starting at 0.
-}
emptyTypeRegistry : TypeRegistry
emptyTypeRegistry =
    { nextTypeId = 0
    , typeIds = Mono.layoutMapEmpty
    , typeInfos = []
    , ctorShapes = Mono.layoutMapEmpty
    , printShapes = Mono.layoutMapEmpty
    , erasedKeys = Mono.layoutMapEmpty
    , erasable = EraseWrappers.erasableFromList []
    , nullable = Mono.layoutMapEmpty
    , tagged = Mono.layoutMapEmpty
    }


{-| Returns the constructors the debug type graph describes the custom type
`mt` with: from `printShapes` when it has the type, else from `ctorShapes`.
-}
printShapesOf : TypeRegistry -> Mono.MonoType -> List Mono.CtorShape
printShapesOf reg mt =
    case Mono.layoutMapGet mt reg.printShapes of
        Just shapes ->
            shapes

        Nothing ->
            Mono.layoutMapGet mt reg.ctorShapes |> Maybe.withDefault []


{-| Returns the context with the graph's `repr` tables from `EraseWrappers`
installed in its type registry.
-}
withReprInfo : Mono.ReprInfo -> Context -> Context
withReprInfo repr ctx =
    let
        reg =
            ctx.typeRegistry
    in
    { ctx
        | typeRegistry =
            { reg
                | printShapes = repr.printShapes
                , erasedKeys = repr.erasedKeys
                , erasable = erasableOf repr
                , nullable = repr.nullable
                , tagged = repr.tagged
            }
        , nullable = repr.nullable
        , tagged = repr.tagged
    }


{-| The wrappers `EraseWrappers` erased, each with the field type it became,
from the graph's `repr` tables.
-}
erasableOf : Mono.ReprInfo -> EraseWrappers.Erasable
erasableOf repr =
    Mono.layoutMapFoldl
        (\key _ acc ->
            case Mono.layoutMapGet key repr.printShapes of
                Just [ { fieldTypes } ] ->
                    case fieldTypes of
                        [ field ] ->
                            ( key, field ) :: acc

                        _ ->
                            acc

                _ ->
                    acc
        )
        []
        repr.erasedKeys
        |> EraseWrappers.erasableFromList


{-| Returns the declaration index and form of the constructor `ctorName` of `t`
when `t` is a tagged union (`Compiler.MonoOpt.TaggedUnions`, HEAP\_086), and
`Nothing` otherwise.
-}
tagFormOf : Context -> Mono.MonoType -> Name.Name -> Maybe ( Int, Mono.TagForm )
tagFormOf ctx t ctorName =
    case t of
        Mono.MCustom _ _ _ ->
            case Mono.layoutMapGet t ctx.tagged of
                Just forms ->
                    case ( List.filter (\( n, _ ) -> n == ctorName) forms, Mono.layoutMapGet t ctx.typeRegistry.ctorShapes ) of
                        ( ( _, form ) :: _, Just shapes ) ->
                            case List.filter (\sh -> sh.name == ctorName) shapes of
                                sh :: _ ->
                                    Just ( sh.tag, form )

                                [] ->
                                    Nothing

                        _ ->
                            Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns whether `t` is a tagged union (HEAP\_086).
-}
isTagged : Context -> Mono.MonoType -> Bool
isTagged ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapMember t ctx.tagged

        _ ->
            False


{-| Returns the constructor forms of the type `printType` of the debug type graph
when its erased form is a tagged union (HEAP\_086), as `nullableOfPrintType`
does for nullable types (and, as there, `Nothing` for an erased wrapper).
-}
taggedOfPrintType : TypeRegistry -> Mono.MonoType -> Maybe (List ( Name.Name, Mono.TagForm ))
taggedOfPrintType reg printType =
    case printType of
        Mono.MCustom _ _ _ ->
            if Mono.layoutMapMember printType reg.erasedKeys then
                Nothing

            else
                Mono.layoutMapGet (EraseWrappers.eraseType reg.erasable printType) reg.tagged

        _ ->
            Nothing


{-| Returns how the type `printType` of the debug type graph is represented when
its erased form (`EraseWrappers.eraseType`) is nullable: a type registered for
printing keeps its erased wrappers (`Maybe (Box String)`), while `nullable` is
keyed by the types after erasure (`Maybe String`). An erased wrapper is
`Nothing`: it is described as a wrapper (`TKWrapper`), and its field's type
carries the representation, so `W` of `type W = W (Maybe String)` still prints
its constructor although its erased form is nullable.
-}
nullableOfPrintType : TypeRegistry -> Mono.MonoType -> Maybe Mono.NullableInfo
nullableOfPrintType reg printType =
    case printType of
        Mono.MCustom _ _ _ ->
            if Mono.layoutMapMember printType reg.erasedKeys then
                Nothing

            else
                Mono.layoutMapGet (EraseWrappers.eraseType reg.erasable printType) reg.nullable

        _ ->
            Nothing


{-| Returns how the type `t` is represented when `NullableMaybe` made it
nullable (REP\_CONSTANT\_003), and `Nothing` otherwise.
-}
nullableInfo : Context -> Mono.MonoType -> Maybe Mono.NullableInfo
nullableInfo ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t ctx.nullable

        _ ->
            Nothing


{-| Returns the TypeId of `monoType`, registering it first if it is new.

Registering a type registers the new types reached from it first, so they
get smaller TypeIds than it does. The nested types of a custom
type are its type arguments and its constructors' field types, leaving out a
field of the custom type itself. The types are explored with an explicit
worklist rather than by recursion, so a deeply nested type does not
overflow the stack.

-}
getOrCreateTypeIdForMonoType : Mono.MonoType -> Context -> ( Int, Context )
getOrCreateTypeIdForMonoType monoType ctx =
    let
        getNestedTypes : Mono.MonoType -> Context -> List Mono.MonoType
        getNestedTypes mt c =
            case mt of
                Mono.MList elemType ->
                    [ Hash.value elemType ]

                Mono.MTuple elementTypes ->
                    List.map Hash.value (Mono.tupleToList elementTypes)

                Mono.MRecord fields ->
                    List.map Hash.value (Dict.values fields)

                Mono.MCustom _ _ args ->
                    let
                        ctorShapesForType =
                            printShapesOf c.typeRegistry mt

                        fieldTypes =
                            List.concatMap .fieldTypes ctorShapesForType
                                |> List.filter
                                    (\ft ->
                                        not (Mono.eqKeyLayout ft mt)
                                    )
                    in
                    List.map Hash.value args ++ fieldTypes

                Mono.MFunction _ argTypes resultType ->
                    List.map Hash.value (argTypes ++ [ resultType ])

                Mono.MInt ->
                    []

                Mono.MFloat ->
                    []

                Mono.MChar ->
                    []

                Mono.MBool ->
                    []

                Mono.MString ->
                    []

                Mono.MUnit ->
                    []

                Mono.MVar _ _ ->
                    []

        -- Only called on types processWorklist queued: none is registered,
        -- and none is queued twice.
        registerSingleType : Mono.MonoType -> Context -> Context
        registerSingleType mt c =
            let
                reg =
                    c.typeRegistry

                typeId =
                    reg.nextTypeId

                newReg =
                    { nextTypeId = typeId + 1
                    , typeIds = Mono.layoutMapInsert mt typeId reg.typeIds
                    , typeInfos = ( typeId, mt ) :: reg.typeInfos
                    , ctorShapes = reg.ctorShapes
                    , printShapes = reg.printShapes
                    , erasedKeys = reg.erasedKeys
                    , erasable = reg.erasable
                    , nullable = reg.nullable
                    , tagged = reg.tagged
                    }
            in
            { c | typeRegistry = newReg }

        -- toRegister is in reverse discovery order, so a fold registers the
        -- starting type last; queued is the set of types already in it.
        processWorklist : List Mono.MonoType -> List Mono.MonoType -> Mono.LayoutMap () -> Context -> Context
        processWorklist pending toRegister queued c =
            case pending of
                [] ->
                    List.foldl registerSingleType c toRegister

                current :: rest ->
                    if Mono.layoutMapMember current c.typeRegistry.typeIds then
                        processWorklist rest toRegister queued c

                    else if Mono.layoutMapMember current queued then
                        processWorklist rest toRegister queued c

                    else
                        let
                            nested =
                                getNestedTypes current c
                        in
                        processWorklist (nested ++ rest)
                            (current :: toRegister)
                            (Mono.layoutMapInsert current () queued)
                            c
    in
    case Mono.layoutMapGet monoType ctx.typeRegistry.typeIds of
        Just typeId ->
            ( typeId, ctx )

        Nothing ->
            let
                finalCtx =
                    processWorklist [ monoType ] [] Mono.layoutMapEmpty ctx
            in
            -- monoType was not registered, so processWorklist registered it,
            -- last.
            ( finalCtx.typeRegistry.nextTypeId - 1, finalCtx )


{-| Returns the context in which to generate the next alternative region of
a branch op: `afterPrevious`, the context after the previous alternative,
with `varMappings` and `localEvaluatorParams` taken from `base`, the context
before the branch op.
-}
ctxForSiblingRegion : Context -> Context -> Context
ctxForSiblingRegion base afterPrevious =
    { afterPrevious
        | varMappings = base.varMappings
        , localEvaluatorParams = base.localEvaluatorParams
    }


{-| Returns the context in which to continue after a branch op: `afterBranch`,
the context after its last alternative, with `varMappings` taken from `base`,
the context before the op. `localEvaluatorParams` is left as `afterBranch` has
it.
-}
ctxAfterBranchOp : Context -> Context -> Context
ctxAfterBranchOp base afterBranch =
    { afterBranch
        | varMappings = base.varMappings
    }


{-| Returns a new SSA variable name, and the context with it counted.
-}
freshVar : Context -> ( String, Context )
freshVar ctx =
    let
        varName =
            "%" ++ String.fromInt ctx.nextVar
    in
    ( varName
    , { ctx | nextVar = ctx.nextVar + 1 }
    )


{-| Returns a new operation id, and the context with it counted.
-}
freshOpId : Context -> ( String, Context )
freshOpId ctx =
    ( "op" ++ String.fromInt ctx.nextOpId
    , { ctx | nextOpId = ctx.nextOpId + 1 }
    )


{-| Returns the SSA variable bound to `name` in `varMappings`, and its MLIR
type. Crashes the compile if `name` is not bound, naming the function being
generated.
-}
lookupVar : Context -> String -> ( String, MlirType )
lookupVar ctx name =
    case Dict.get name ctx.varMappings of
        Just info ->
            ( info.ssaVar, info.mlirType )

        Nothing ->
            crash
                ("lookupVar: unbound variable "
                    ++ name
                    ++ " [in "
                    ++ ctx.currentFuncName
                    ++ "; in-scope mono_inline: "
                    ++ String.join "," (List.filter (String.startsWith "mono_inline") (Dict.keys ctx.varMappings))
                    ++ "]"
                )


{-| Returns the context with `name` bound to `ssaVar` of type `mlirTy`.
-}
addVarMapping : String -> String -> MlirType -> Context -> Context
addVarMapping name ssaVar mlirTy ctx =
    let
        info : VarInfo
        info =
            { ssaVar = ssaVar
            , mlirType = mlirTy
            }
    in
    { ctx | varMappings = Dict.insert name info ctx.varMappings }


{-| Returns the context with `expr` recorded as the expression bound to
`name`, so that bytes decoder fusion can see through a variable to the
decoder it names.
-}
addDecoderExpr : String -> Mono.MonoExpr -> Context -> Context
addDecoderExpr name expr ctx =
    { ctx | decoderExprs = Dict.insert name expr ctx.decoderExprs }



-- ======= KERNEL DECLARATION TRACKING


{-| The declaration recorded for one kernel symbol: its ABI argument and
result types, and whether it is a gc-leaf.

`gcLeaf` is `True` only when some registration through
`registerKernelInstance` found the kernel's row in `KernelFacts` and the row
is `gcLeafEligible`; it is `False` for a kernel with no row and for one
registered only through `registerKernelCall`. Some instance symbols carry an
`_Int`, `_Float` or `_Char` suffix, so the row is looked up from the instance
key, not the symbol name.

-}
type alias KernelDeclInfo =
    { symbolName : String
    , abiArgTypes : List MlirType
    , abiResultType : MlirType
    , gcLeaf : Bool
    }


{-| Returns the context with kernel symbol `name` recorded as a declaration
whose ABI is the call site's own MLIR types, and with `gcLeaf` false.

Crashes the compile if `name` is already recorded with different argument or
result types.

-}
registerKernelCall : Context -> String -> List MlirType -> MlirType -> Context
registerKernelCall ctx name callSiteArgTypes callSiteReturnType =
    insertKernelDecl ctx
        { symbolName = name
        , abiArgTypes = callSiteArgTypes
        , abiResultType = callSiteReturnType
        , gcLeaf = False
        }


{-| Returns the ABI that `KernelAbi.deriveKernelInstanceAbi` gives the kernel
instance `key`, and the context with its declaration recorded. The
declaration is a gc-leaf when the kernel's `KernelFacts` row is
`gcLeafEligible`.

Crashes the compile if the symbol is already recorded with different
argument or result types.

-}
registerKernelInstance : KernelAbi.KernelInstanceKey -> Context -> ( KernelAbi.KernelInstanceAbi, Context )
registerKernelInstance key ctx =
    let
        abi : KernelAbi.KernelInstanceAbi
        abi =
            KernelAbi.deriveKernelInstanceAbi key

        info : KernelDeclInfo
        info =
            { symbolName = abi.symbolName
            , abiArgTypes = abi.abiArgTypes
            , abiResultType = abi.abiResultType
            , gcLeaf =
                KernelFacts.lookup ( key.prefix, key.home, key.name )
                    |> Maybe.map KernelFacts.gcLeafEligible
                    |> Maybe.withDefault False
            }
    in
    ( abi, insertKernelDecl ctx info )


{-| Returns the context with `info` recorded for its symbol. When the symbol is
already recorded with the same types, the entry is kept and becomes a
gc-leaf if `info` is one; with different types, the compile crashes.
-}
insertKernelDecl : Context -> KernelDeclInfo -> Context
insertKernelDecl ctx info =
    case Dict.get info.symbolName ctx.kernelDecls of
        Nothing ->
            { ctx | kernelDecls = Dict.insert info.symbolName info ctx.kernelDecls }

        Just existing ->
            if existing.abiArgTypes == info.abiArgTypes && existing.abiResultType == info.abiResultType then
                if info.gcLeaf && not existing.gcLeaf then
                    { ctx | kernelDecls = Dict.insert info.symbolName { existing | gcLeaf = True } ctx.kernelDecls }

                else
                    ctx

            else
                let
                    showTypes ts =
                        ts |> List.map Types.mlirTypeToString |> String.join ", "
                in
                crash
                    ("Kernel signature mismatch for "
                        ++ info.symbolName
                        ++ ": existing ("
                        ++ showTypes existing.abiArgTypes
                        ++ " -> "
                        ++ Types.mlirTypeToString existing.abiResultType
                        ++ ") vs new ("
                        ++ showTypes info.abiArgTypes
                        ++ " -> "
                        ++ Types.mlirTypeToString info.abiResultType
                        ++ ") [in "
                        ++ ctx.currentFuncName
                        ++ "]"
                    )



-- ====== SIGNATURE EXTRACTION


{-| Returns what a function of type `monoType` returns once given its first
`numParams` arguments.

A _staged_ definition takes fewer parameters than its type has arrows:
`mk : Int -> Int -> Int` defined as `mk a = \b -> ...` has one parameter, and
returns `Int -> Int`. The arguments beyond `numParams` therefore stay in the
result as a function type. With `numParams` at least the number of arguments,
or a `monoType` that is not a function, the result is the final result type.

-}
residualResultType : Int -> Mono.MonoType -> Mono.MonoType
residualResultType numParams monoType =
    case monoType of
        Mono.MFunction anno _ _ ->
            let
                ( allArgTypes, finalLeaf ) =
                    Mono.decomposeFunctionType monoType
            in
            if List.length allArgTypes > numParams then
                -- The rebuilt function type keeps the outer arrow's annotation.
                Mono.mFunction anno (List.drop numParams allArgTypes) finalLeaf

            else
                finalLeaf

        _ ->
            monoType


{-| Returns the result type of the outermost stage of a function type (which
may itself be a function type), or the type itself when it is not a function
type. A closure's type is always a function type.
-}
closureResultType : Mono.MonoType -> Mono.MonoType
closureResultType monoType =
    case monoType of
        Mono.MFunction _ _ retType ->
            Hash.value retType

        _ ->
            monoType


{-| Returns the signature of `node`.

A closure or tail-recursive function takes its own parameters, and its
result is the residual result type. Any other definition or port, and an
enum, has no parameters; a constructor's parameters are its field types; an
extern or manager leaf of function type takes all its arrows as parameters,
and one of any other type has none.

-}
extractNodeSignature : Mono.MonoNode -> FuncSignature
extractNodeSignature node =
    let
        closureOr : Mono.MonoExpr -> Mono.MonoType -> FuncSignature
        closureOr expr monoType =
            case expr of
                Mono.MonoClosure closureInfo _ _ ->
                    { paramTypes = List.map Tuple.second closureInfo.params
                    , returnType = residualResultType (List.length closureInfo.params) monoType
                    , evaluatorBoxesAll = False
                    }

                _ ->
                    { paramTypes = []
                    , returnType = monoType
                    , evaluatorBoxesAll = False
                    }

        external : Mono.MonoType -> FuncSignature
        external monoType =
            case monoType of
                Mono.MFunction _ _ _ ->
                    let
                        ( argMonoTypes, resultMonoType ) =
                            Mono.decomposeFunctionType monoType
                    in
                    { paramTypes = argMonoTypes
                    , returnType = resultMonoType
                    , evaluatorBoxesAll = True
                    }

                _ ->
                    { paramTypes = []
                    , returnType = monoType
                    , evaluatorBoxesAll = True
                    }
    in
    case node of
        Mono.MonoDefine expr monoType ->
            closureOr expr monoType

        Mono.MonoTailFunc params _ monoType ->
            { paramTypes = List.map Tuple.second params
            , returnType = residualResultType (List.length params) monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoCtor _ ctorShape monoType ->
            { paramTypes = ctorShape.fieldTypes
            , returnType = monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoEnum _ _ _ monoType ->
            { paramTypes = []
            , returnType = monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoExtern monoType ->
            external monoType

        Mono.MonoManagerLeaf _ monoType ->
            external monoType

        Mono.MonoPortIncoming expr monoType ->
            closureOr expr monoType

        Mono.MonoPortOutgoing expr monoType ->
            closureOr expr monoType


{-| Returns the signature table for `nodes`, indexed like it: `Nothing` for
an absent node.
-}
buildSignatures : Array (Maybe Mono.MonoNode) -> Array (Maybe FuncSignature)
buildSignatures nodes =
    Array.map (Maybe.map extractNodeSignature) nodes


{-| Returns the signature of the node of `specId`. Every SpecId that reaches
code generation has a node (MONO\_011), so a missing one crashes the compile.
-}
signatureOf : Int -> Context -> FuncSignature
signatureOf specId ctx =
    case Array.get specId ctx.signatures of
        Just (Just sig) ->
            sig

        _ ->
            crash ("Context.signatureOf: MONO_011 no node for SpecId " ++ String.fromInt specId)
