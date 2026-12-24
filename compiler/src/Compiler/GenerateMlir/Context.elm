module Compiler.GenerateMlir.Context exposing
    ( Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo
    , initContext, withInlineBodies, withLambdaSymbols, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain
    , freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp
    , getOrCreateTypeIdForMonoType, collectUsedTypes, usedTypes, typeInfosResolved, typeDescsOn, typeDescSymbolOf, typeIdAttr, registerKernelCall
    , buildSignatures, signatureOf, kernelFuncSignatureFromType
    , KernelDeclInfo
    , registerKernelInstance
    , PsplitInfo, SlotPlan, SplitParamInfo, SplitSpec(..), SretInfo, freshSlotVars, residualResultType, closureResultType, Arity0Ref(..), withArity0BySpec, withCtorCensus, withReprInfo, printShapesOf, nullableInfo, nullableOfPrintType, taggedOfPrintType, tagFormOf, isTagged, withPsplitPromoted, withSretPromoted, withHashedPromoted
    )

{-| MLIR code generation is written as pure functions, so the state it needs
travels in one record, the `Context`, that they take and return. This module
defines that record and operations that read and update it.

Most of the state is of four kinds.

  - Counters. `freshVar` and `freshOpId` hand out the next SSA variable name
    (`%N`) and operation id (`opN`) from a counter.
  - Lexical scope. `varMappings` maps an Elm name to the SSA variable that
    holds its value and that variable's MLIR type. MLIR regions scope SSA
    values: a value defined in one alternative of a branch is not visible in
    a sibling alternative, nor after the branch op. `ctxForSiblingRegion` and
    `ctxAfterBranchOp` therefore put `varMappings` back as it was before the
    branch, while they carry the counters and accumulators forward.
  - Accumulators, collected as code is generated: lambdas and functions to emit
    later, the kernel functions used, the eco/system effect managers reached,
    and the types to describe to the runtime.
  - Tables made before code is generated: among them the function signatures,
    the inlinable bodies, the constructor shapes, what a reference to a constant
    emits (`Arity0Ref`), the functions that get workers, and the project
    configuration. `initContext` takes the signatures and the constructor
    shapes; `with*` functions install the others.

A _signature table_ is an `Array` indexed by SpecId, holding the parameter and
result types of each specialization's node; `buildSignatures` makes it.

A _worker_ is a second function made for a specialization, with another calling
convention. A `$sret` worker returns the fields of its result as separate
results (`SretInfo`), a `$psplit` worker takes some parameters as their fields
(`PsplitInfo`), and a `$hashed` worker returns its result hashed
(`Compiler.GenerateMlir.HashedSpine`).

A _kernel declaration_ is the private `func.func` emitted for a kernel function
that the code uses. A context holds one ABI per kernel symbol: recording a
symbol again with different argument or result types crashes the compile.

The _type registry_ holds the types to describe to the runtime, such as the type
of a value given to `Debug.toString`. It gives each a number, its TypeId
(`getOrCreateTypeIdForMonoType`), and `Compiler.GenerateMlir.TypeTable` writes the
descriptions. How the output refers to a type depends on the configuration;
`typeIdAttr` gives the right form.


# Types

@docs Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo


# Building a context

@docs initContext, withInlineBodies, withLambdaSymbols, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain


# Names and scope

@docs freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp


# Type graph and kernel calls

@docs getOrCreateTypeIdForMonoType, collectUsedTypes, usedTypes, typeDescsOn, typeDescSymbolOf, typeIdAttr, registerKernelCall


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
import Bitwise
import Compiler.Config as Config
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.KernelAbi as KernelAbi
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Dict
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType)
import Set
import System.Crash exposing (crash)



-- ====== CONTEXT ======


{-| The parameter and result types of one specialization's node, or of a kernel
function, as code generation sees them.

`paramTypes` is empty for a `MonoDefine` whose expression is not a closure, even
one whose type is a function type. `returnType` is what a call that supplies all of
`paramTypes` returns, which can itself be a function type (see
`residualResultType`). `evaluatorBoxesAll` marks externs and effect-manager
leaves.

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
version of the function that returns each field of its result, a tuple or a
constructor, as a separate result instead of one boxed value.

`slotTypes` are the MLIR types of those results, in the order of `layout`.

`ctor` is `Nothing` for a tuple. It is `Just` the constructor when the result is
a custom type with one constructor of two or three fields. Its fields are then
laid out and returned as a tuple's, so `layout` is a tuple layout here too.

-}
type alias SretInfo =
    { layout : Types.TupleLayout
    , slotTypes : Mono.TupleShape MlirType
    , ctor : Maybe Mono.CtorShape
    }


{-| What a reference to an arity-0 specialization emits in place of a call.

`NullWordRef` is for the nullary constructor of a nullable type, and carries the
constant word that stands for it.

`NullConsRef` is for a nullary constructor held as a null-cons constant
(`Compiler.IR.Runtime.CtorTag`), and carries its tag.

`ConstCtorRef` is for `Maybe`'s `Nothing`, emitted as its constant.

`ConstThunkRef` is for a constant thunk (`Compiler.GenerateMlir.ConstThunks`),
and carries the body to emit.

Where several apply to a specialization, the first in this order is meant.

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
describes its main kinds of field.

Several fields mean more than their names say. `signatures` is the signature
table. `currentLetSiblings` maps the names bound by the let chain being
generated to their placeholder SSA variables, so that its bindings can refer
to one another. `fwdRefdLetNames` holds names of that chain referred to by an
earlier binding of it, which must not be held as value aggregates; it is
gathered only when `aggPromote` is on and the chain has a candidate for that.
`tailRecLetBody` can hold the real body of a let in a tail-recursive loop, while
that let is generated with an empty body in its place. `splitAggParams` holds the
scalar-split values in scope, by name: tail-loop parameters, `$psplit` worker
parameters and let-bound results of `$sret` workers. `sretTailLayout` is `Just`
while an expression whose value a `$sret` worker returns is generated, and
`sretTailCtor` is then the constructor of `SretInfo.ctor`, if there is one.

`arity0BySpec` lets a reference to an arity-0 specialization emit its constant
value, or a constant thunk's body, in place of a call; the specialization's own
function is still emitted.

`listTemplates` holds the elm/core `List` specializations compiled as one
`eco.list.*` template op (`Compiler.MonoOpt.ListTemplate`).

`entryMainSpec` is the SpecId of the program's `main` (`Mono.MainInfo`); a `main`
of any other module is an ordinary top-level value.

`nullable` and `tagged` are the tables of `Mono.ReprInfo` with those names, and
the type registry holds them too.

-}
type alias Context =
    { nextVar : Int
    , nextOpId : Int
    , registry : Mono.SpecializationRegistry
    , pendingLambdas : List PendingLambda
    , pendingFuncOps : List MlirOp
    , signatures : Array (Maybe FuncSignature)
    , varMappings : Dict.Dict String VarInfo
    , currentLetSiblings : Dict.Dict String VarInfo
    , kernelDecls : Dict.Dict String KernelDeclInfo -- by symbol name
    , ecoSystemManagers : Set.Set String -- home modules of the eco/system effect-manager leaves reached
    , typeRegistry : TypeRegistry
    , decoderExprs : Dict.Dict String Mono.MonoExpr -- let-bound expressions, by name, for bytes fusion
    , currentFuncName : String -- for crash messages, and the enclosing symbol of stable `_tail_`/`_lazy` names
    , localFnOrdinal : Int -- the next ordinal of a `_tail_`/`_lazy` name in `currentFuncName`
    , localEvaluatorParams : Dict.Dict String (List MlirType) -- of the function a local names
    , inlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
    , lambdaSymbols : Dict.Dict Int String -- LambdaId uid -> stable lambda symbol
    , ctorBySpec : Kv Int Mono.CtorShape
    , arity0BySpec : Kv Int Arity0Ref
    , fwdRefdLetNames : Set.Set String
    , tailRecLetBody : Maybe Mono.MonoExpr
    , splitAggParams : Dict.Dict String SplitParamInfo
    , sretPromoted : Kv Int SretInfo
    , psplitPromoted : Dict.Dict Int PsplitInfo
    , hashedPromoted : Kv Int HashedSpine.Template -- the specs with a `$hashed` worker (Compiler.GenerateMlir.HashedSpine)
    , sretTailLayout : Maybe Types.TupleLayout
    , sretTailCtor : Maybe Name.Name -- goes with `sretTailLayout`
    , ecoConfig : Config.EcoConfig
    , listTemplates : ListTemplate.Templates
    , entryMainSpec : Maybe Mono.SpecId
    , ctorCensus : CtorCensus.Table
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    }


{-| The types registered so far, each under a TypeId, and what is needed to
describe them.

What a TypeId is depends on the configuration.

  - With type descriptors on (`typeDescsOn`), it is a handle that never reaches
    the output, numbered from 0 in order of registration. `typeDescPairs` maps it
    to the type's descriptor key (`StableNames.typeKeyPair`), and the output names
    the type by that key's symbol (`typeDescSymbolOf`). A second type with a key
    already in `typePairsUsed` crashes the compile. `typeKeysUsed` holds the first
    halves of the keys, and `typeKeyCollisions` counts the types whose first half
    another type already had, for information.
  - With `names.stable` on but descriptors off, it is the type's stable key,
    `StableNames.typeKey`, which is at least 2^32. A key that another type already
    holds (`typeKeysUsed`) crashes the compile.
  - With `names.stable` off, it is numbered from 0 in order of registration.

`nextTypeId` counts the registered types in each case. `typeInfos` lists them,
newest first. Types that differ only in lambda sets, or in anything else that
`Mono.LayoutMap` ignores, are one registered type.

`ctorShapes` holds constructors of custom types, by type. `printShapes`,
`erasedKeys`, `nullable` and `tagged` are the tables of `Mono.ReprInfo`, and
`erasable` is made from the first two. `printShapes` holds the constructors as
they were before wrapper types were erased, so that `Debug.toString` can print the
wrappers.

`used`, when it is `Just`, collects by TypeId the types asked for since it was
last emptied (`collectUsedTypes`).

-}
type alias TypeRegistry =
    { nextTypeId : Int
    , typeIds : Mono.LayoutMap Int
    , typeInfos : List ( Int, Mono.MonoType )
    , typeKeysUsed : Set.Set Int
    , typeKeyCollisions : Int
    , typeDescPairs : Dict.Dict Int ( Int, Int )
    , typePairsUsed : Dict.Dict ( Int, Int ) Mono.MonoType
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , printShapes : Mono.LayoutMap (List Mono.CtorShape)
    , erasedKeys : Mono.LayoutMap ()
    , erasable : EraseWrappers.Erasable
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    , repOverride : Dict.Dict Int Mono.MonoType -- see `noteRepresentative`
    , repSwaps : Int -- how many times the probe changed a representative
    , used : Maybe (Dict.Dict Int Mono.MonoType)
    }


{-| Returns the registered types, each with its _representative_: of the
types that share its TypeId, the first registered, or one that can have been met
later when the bit of value 2 is set in `test.permutePicks`.

The choice is not meant to reach the output, although types that share a TypeId
can differ, for example in lambda sets. The `test.permutePicks` bit is a probe for
this: a build with it set should give the same output.

-}
typeInfosResolved : TypeRegistry -> List ( Int, Mono.MonoType )
typeInfosResolved reg =
    if Dict.isEmpty reg.repOverride then
        reg.typeInfos

    else
        List.map (\( tid, mt ) -> ( tid, Dict.get tid reg.repOverride |> Maybe.withDefault mt )) reg.typeInfos


{-| Makes `mt` the representative of the registered type `typeId`, counting a swap
when it differs from the current one. Does nothing unless the bit of value 2 is
set in `test.permutePicks`.
-}
noteRepresentative : Mono.MonoType -> Int -> Context -> Context
noteRepresentative mt typeId c =
    if Bitwise.and c.ecoConfig.test.permutePicks 2 == 0 then
        c

    else
        let
            reg =
                c.typeRegistry

            current =
                Dict.get typeId reg.repOverride
        in
        if current == Just mt then
            c

        else
            { c | typeRegistry = { reg | repOverride = Dict.insert typeId mt reg.repOverride, repSwaps = reg.repSwaps + 1 } }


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
given registry of specializations and signature table, and the given constructor
shapes in its type registry. The other tables are empty and `ecoConfig` is
`Config.default`, until a `with*` function installs them.
-}
initContext : Mono.SpecializationRegistry -> Array (Maybe FuncSignature) -> Mono.LayoutMap (List Mono.CtorShape) -> Context
initContext registry signatures initialCtorShapes =
    { nextVar = 0
    , nextOpId = 0
    , registry = registry
    , pendingLambdas = []
    , pendingFuncOps = []
    , signatures = signatures
    , varMappings = Dict.empty
    , currentLetSiblings = Dict.empty
    , kernelDecls = Dict.empty
    , ecoSystemManagers = Set.empty
    , typeRegistry =
        { emptyTypeRegistry
            | ctorShapes = initialCtorShapes
        }
    , decoderExprs = Dict.empty
    , currentFuncName = ""
    , localFnOrdinal = 0
    , localEvaluatorParams = Dict.empty
    , inlineBodies = Dict.empty
    , lambdaSymbols = Dict.empty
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


{-| Returns the context with the table of inlinable bodies installed: the
parameters and body of a specialization, by SpecId. Bytes encoder fusion reads it
to see into the functions an encoder calls.
-}
withInlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr ) -> Context -> Context
withInlineBodies bodies ctx =
    { ctx | inlineBodies = bodies }


{-| Returns the context with the stable lambda symbols installed, keyed by
LambdaId uid (`Compiler.IR.Mono.StableNames.lambdaSymbols`).
-}
withLambdaSymbols : Dict.Dict Int String -> Context -> Context
withLambdaSymbols symbols ctx =
    { ctx | lambdaSymbols = symbols }


{-| Returns the context with the constructor census table installed
(`Compiler.GenerateMlir.CtorCensus`).
-}
withCtorCensus : CtorCensus.Table -> Context -> Context
withCtorCensus table ctx =
    { ctx | ctorCensus = table }


{-| Returns the context with the constructor shapes of the `MonoCtor` nodes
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


{-| Returns the context with the table of `List` templates installed
(`Compiler.MonoOpt.ListTemplate`).
-}
withListTemplates : ListTemplate.Templates -> Context -> Context
withListTemplates t ctx =
    { ctx | listTemplates = t }


{-| Returns the context knowing the SpecId of the program's `main`.
-}
withEntryMain : Mono.MainInfo -> Context -> Context
withEntryMain (Mono.StaticMain specId) ctx =
    { ctx | entryMainSpec = Just specId }


{-| The type registry with no types registered, no tables and TypeIds starting
at 0.
-}
emptyTypeRegistry : TypeRegistry
emptyTypeRegistry =
    { nextTypeId = 0
    , typeIds = Mono.layoutMapEmpty
    , typeInfos = []
    , typeKeysUsed = Set.empty
    , typeKeyCollisions = 0
    , typeDescPairs = Dict.empty
    , typePairsUsed = Dict.empty
    , ctorShapes = Mono.layoutMapEmpty
    , printShapes = Mono.layoutMapEmpty
    , erasedKeys = Mono.layoutMapEmpty
    , erasable = EraseWrappers.erasableFromList []
    , repOverride = Dict.empty
    , repSwaps = 0
    , used = Nothing
    , nullable = Mono.layoutMapEmpty
    , tagged = Mono.layoutMapEmpty
    }


{-| Returns the constructors that the custom type `mt` is described with: from
`printShapes` when it has the type, else from `ctorShapes`. The list is empty when
neither has it.
-}
printShapesOf : TypeRegistry -> Mono.MonoType -> List Mono.CtorShape
printShapesOf reg mt =
    case Mono.layoutMapGet mt reg.printShapes of
        Just shapes ->
            shapes

        Nothing ->
            Mono.layoutMapGet mt reg.ctorShapes |> Maybe.withDefault []


{-| Returns the context with the graph's tables of changed representations
installed, in the context and in its type registry.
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


{-| Returns the erased wrapper types, each with its field's type from before
erasure, in the form `EraseWrappers.eraseType` takes.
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


{-| Returns the tag and form of the constructor `ctorName` of `t` when `t` is a
tagged union (`Mono.TagForm`), and `Nothing` when it is not or has no such
constructor.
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


{-| Returns whether `t` is a tagged union (`Mono.TagForm`).
-}
isTagged : Context -> Mono.MonoType -> Bool
isTagged ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapMember t ctx.tagged

        _ ->
            False


{-| Returns the constructor forms of `printType`, a registered type that can
mention erased wrapper types, when its erased form is a tagged union. Returns
`Nothing` otherwise, and also when `printType` is itself an erased wrapper.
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


{-| Returns how `printType`, a registered type that can mention erased wrapper
types, is represented when its erased form is nullable. The lookup needs the
erased form, since `nullable` holds `Maybe String` and not `Maybe (Box String)`.

Returns `Nothing` for any other type, and when `printType` is itself an erased wrapper. Its field's type
carries the representation, so `type W = W (Maybe String)` is described as a
wrapper although its erased form is nullable.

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


{-| Returns how the type `t` is represented when `Compiler.MonoOpt.NullableMaybe`
made it nullable, and `Nothing` otherwise.
-}
nullableInfo : Context -> Mono.MonoType -> Maybe Mono.NullableInfo
nullableInfo ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t ctx.nullable

        _ ->
            Nothing


{-| Returns the TypeId of `monoType`, registering it first if it is new.

Registering a type also registers the new types reached from it, before the type
itself. From a custom type these are its type arguments and the field types of the
constructors it is described with (`printShapesOf`).

Crashes the compile on a clash of the keys that the configuration tells types
apart by (see `TypeRegistry`).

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

                -- A clash crashes, here and in typeIdNoDesc: trying another key would make a
                -- type's key depend on which type was registered first.
                descPair =
                    if Config.typeDescsOn c.ecoConfig.names then
                        let
                            pair =
                                StableNames.typeKeyPair mt
                        in
                        case Dict.get pair reg.typePairsUsed of
                            Just other ->
                                crash
                                    ("Context.getOrCreateTypeIdForMonoType: stable type key clash: "
                                        ++ StableNames.typeDescSymbol pair
                                        ++ " is the key of two types, "
                                        ++ Mono.monoTypeToDebugString other
                                        ++ " and "
                                        ++ Mono.monoTypeToDebugString mt
                                        ++ " (CGEN_114)"
                                    )

                            Nothing ->
                                Just pair

                    else
                        Nothing

                ( typeId, keysUsed, collisions ) =
                    case descPair of
                        Just ( laneA, _ ) ->
                            ( reg.nextTypeId
                            , Set.insert laneA reg.typeKeysUsed
                            , if Set.member laneA reg.typeKeysUsed then
                                reg.typeKeyCollisions + 1

                              else
                                reg.typeKeyCollisions
                            )

                        Nothing ->
                            typeIdNoDesc ()

                -- A function, so that it is not evaluated with names.typeDescs on.
                typeIdNoDesc () =
                    if c.ecoConfig.names.stable then
                        let
                            wanted =
                                StableNames.typeKey mt

                            key =
                                if Set.member wanted reg.typeKeysUsed then
                                    crash
                                        ("Context.getOrCreateTypeIdForMonoType: stable type key clash: "
                                            ++ String.fromInt wanted
                                            ++ " is the key of two types, one of them "
                                            ++ Mono.monoTypeToDebugString mt
                                            ++ " (NAME_001)"
                                        )

                                else
                                    wanted
                        in
                        ( key
                        , Set.insert key reg.typeKeysUsed
                        , reg.typeKeyCollisions
                        )

                    else
                        ( reg.nextTypeId, reg.typeKeysUsed, reg.typeKeyCollisions )

                newReg =
                    { reg
                        | nextTypeId = reg.nextTypeId + 1
                        , typeIds = Mono.layoutMapInsert mt typeId reg.typeIds
                        , typeInfos = ( typeId, mt ) :: reg.typeInfos
                        , repOverride =
                            if Bitwise.and c.ecoConfig.test.permutePicks 2 /= 0 then
                                Dict.insert typeId mt reg.repOverride

                            else
                                reg.repOverride
                        , typeKeysUsed = keysUsed
                        , typeKeyCollisions = collisions
                        , typeDescPairs =
                            case descPair of
                                Just pair ->
                                    Dict.insert typeId pair reg.typeDescPairs

                                Nothing ->
                                    reg.typeDescPairs
                        , typePairsUsed =
                            case descPair of
                                Just pair ->
                                    Dict.insert pair mt reg.typePairsUsed

                                Nothing ->
                                    reg.typePairsUsed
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
                        processWorklist rest toRegister queued (noteRepresentative current (Mono.layoutMapGet current c.typeRegistry.typeIds |> Maybe.withDefault -1) c)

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
            ( typeId, noteUsed monoType typeId (noteRepresentative monoType typeId ctx) )

        Nothing ->
            let
                finalCtx =
                    processWorklist [ monoType ] [] Mono.layoutMapEmpty ctx
            in
            -- monoType was not registered, so processWorklist registered it.
            case Mono.layoutMapGet monoType finalCtx.typeRegistry.typeIds of
                Just typeId ->
                    ( typeId, noteUsed monoType typeId finalCtx )

                Nothing ->
                    crash "Context.getOrCreateTypeIdForMonoType: a type was not registered by its own registration"


{-| Returns the context with `monoType`, whose TypeId is `typeId`, added to the
types asked for (`TypeRegistry.used`) if they are being collected.
-}
noteUsed : Mono.MonoType -> Int -> Context -> Context
noteUsed monoType typeId ctx =
    case ctx.typeRegistry.used of
        Nothing ->
            ctx

        Just used ->
            if Dict.member typeId used then
                ctx

            else
                let
                    reg =
                        ctx.typeRegistry
                in
                { ctx | typeRegistry = { reg | used = Just (Dict.insert typeId monoType used) } }


{-| Returns the context collecting the types asked for from here on, starting from
none (see `usedTypes`).
-}
collectUsedTypes : Context -> Context
collectUsedTypes ctx =
    let
        reg =
            ctx.typeRegistry
    in
    { ctx | typeRegistry = { reg | used = Just Dict.empty } }


{-| Returns the types that `getOrCreateTypeIdForMonoType` was asked for since
`collectUsedTypes`. A type registered only because one asked for refers to it is
left out. The list is empty when types are not being collected.

They are in the order of their descriptor keys, which does not depend on what
else was registered. That order needs type descriptors to be on (`typeDescsOn`).

-}
usedTypes : Context -> List Mono.MonoType
usedTypes ctx =
    ctx.typeRegistry.used
        |> Maybe.withDefault Dict.empty
        |> Dict.foldl (\typeId t acc -> ( Dict.get typeId ctx.typeRegistry.typeDescPairs |> Maybe.withDefault ( 0, 0 ), t ) :: acc) []
        |> List.sortBy Tuple.first
        |> List.map Tuple.second


{-| Returns whether the output describes types by type descriptors, one op per
type, rather than by one type table (`Config.typeDescsOn`).
-}
typeDescsOn : Context -> Bool
typeDescsOn ctx =
    Config.typeDescsOn ctx.ecoConfig.names


{-| Returns the descriptor symbol, `__eco_type_<A>_<B>`, of the type whose TypeId is
`typeId`. Crashes on a TypeId that has no descriptor key: one not from
`getOrCreateTypeIdForMonoType`, or any TypeId with type descriptors off.
-}
typeDescSymbolOf : Context -> Int -> String
typeDescSymbolOf ctx typeId =
    case Dict.get typeId ctx.typeRegistry.typeDescPairs of
        Just pair ->
            StableNames.typeDescSymbol pair

        Nothing ->
            crash ("Context.typeDescSymbolOf: type id " ++ String.fromInt typeId ++ " has no type descriptor (CGEN_114)")


{-| Returns the attribute that names the type whose TypeId is `typeId`: a reference
to its descriptor's symbol with type descriptors on, otherwise the TypeId itself
as an untyped integer.
-}
typeIdAttr : Context -> Int -> MlirAttr
typeIdAttr ctx typeId =
    if typeDescsOn ctx then
        SymbolRefAttr (typeDescSymbolOf ctx typeId)

    else
        IntAttr Nothing typeId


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

`gcLeaf` is `True` when the kernel has a row in `Compiler.IR.Kernel.Facts` that is
`gcLeafEligible`: no garbage collection can happen during a call. It is `False` for
a kernel with no row.

-}
type alias KernelDeclInfo =
    { symbolName : String
    , abiArgTypes : List MlirType
    , abiResultType : MlirType
    , gcLeaf : Bool
    }


{-| Returns the context with kernel symbol `name` recorded as a declaration
whose ABI is the call site's own MLIR types.

Crashes the compile if `name` is already recorded with different argument or
result types.

-}
registerKernelCall : Context -> String -> List MlirType -> MlirType -> Context
registerKernelCall ctx name callSiteArgTypes callSiteReturnType =
    insertKernelDecl ctx
        { symbolName = name
        , abiArgTypes = callSiteArgTypes
        , abiResultType = callSiteReturnType
        , gcLeaf = kernelGcLeafOfSymbol name
        }


{-| Returns whether the kernel symbol `name` is a gc-leaf (see `KernelDeclInfo`).
The answer depends on the symbol alone, so output units that declare the same
kernel agree on it.
-}
kernelGcLeafOfSymbol : String -> Bool
kernelGcLeafOfSymbol name =
    KernelFacts.lookupSymbol name
        |> Maybe.map KernelFacts.gcLeafEligible
        |> Maybe.withDefault False


{-| Returns the ABI that `KernelAbi.deriveKernelInstanceAbi` gives the kernel
instance `key`, and the context with its declaration recorded.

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
            , gcLeaf = kernelGcLeafOfSymbol abi.symbolName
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


{-| Returns the direct result type of a function type, which may itself be a
function type, or the type itself when it is not a function type.
-}
closureResultType : Mono.MonoType -> Mono.MonoType
closureResultType monoType =
    case monoType of
        Mono.MFunction _ _ retType ->
            Hash.value retType

        _ ->
            monoType


{-| Returns the signature of `node`.

A definition or port that is a closure, and a `MonoTailFunc`, take their own
parameters, and the result is the residual result type. Any other definition or
port, and an enum, has no parameters; a constructor's parameters are its field
types; an extern or manager leaf of function type takes all its arrows as
parameters, and one of any other type has none.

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


{-| Returns the signature of the node of `specId`. A SpecId without a node crashes
the compile.
-}
signatureOf : Int -> Context -> FuncSignature
signatureOf specId ctx =
    case Array.get specId ctx.signatures of
        Just (Just sig) ->
            sig

        _ ->
            crash ("Context.signatureOf: MONO_011 no node for SpecId " ++ String.fromInt specId)
