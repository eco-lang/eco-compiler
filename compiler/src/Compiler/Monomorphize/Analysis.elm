module Compiler.Monomorphize.Analysis exposing
    ( computeCtorShapesForGraph, ctorShapesOf
    , lookupUnion
    , convertCanTypeNameToMVarId, instantiateCtorField
    )

{-| The code generator lays out every value of a custom type by its constructor,
so it needs to know every constructor of every custom type the program uses,
including constructors the program never builds. This module computes that
table from a monomorphized graph.

A _ctor shape_ is one constructor of one instantiation of a custom type: its
name, its runtime tag, and the `MonoType` of each of its fields. The tag is the
one `Compiler.IR.Runtime.CtorTag.effective` gives.

`computeCtorShapesForGraph` works in two steps. It first walks every node of the
graph, its types, expressions (with the `printType` of their calls), closure
captures and parameters, destructuring paths and decision-tree paths, and
collects each distinct `MCustom` type it finds, together with those in the root
types it is given. Then for each one it looks up the union declaration and
instantiates every constructor's field types with the type's arguments, and
does the same for every custom type those field types hold, transitively. A
type reached only through a constructor field, such as `Point` in a port
payload `Shape = Circle Point` that the program never takes apart, gets its
shapes too, so that whatever reads a value of the root type (the runtime's type
table, a check for functions inside it) sees every constructor below it. Most
of the file is the first step.

`lookupUnion` and `convertCanTypeNameToMVarId` are the two pieces of the second
step that other modules use as well.

@docs computeCtorShapesForGraph, ctorShapesOf

@docs lookupUnion

@docs convertCanTypeNameToMVarId, instantiateCtorField

-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.State as State exposing (MVarEnv, Substitution)
import Compiler.Monomorphize.TypeSubst as TypeSubst
import Data.Map
import Data.NonEmptyList as NE
import Dict
import Hash
import Kv exposing (Kv)
import System.Crash



-- ========== CUSTOM TYPE COLLECTION ==========


{-| A collected `MCustom` type's home module, type name and type arguments,
kept as the value of its layout-map entry.
-}
type alias CustomType =
    ( ModuleName.Canonical, Name, List Mono.MonoType )


{-| The layout map still chooses the first representative and the order in
which constructor shapes are built. The exact-type set is only a shortcut:
within one traversal the map grows monotonically, so revisiting the same
composite cannot contribute any new custom types. Never enumerate this set.
-}
type alias Collected =
    { layouts : Mono.LayoutMap CustomType
    , seen : Kv Mono.MonoType ()
    }


emptyCollection : Collected
emptyCollection =
    { layouts = Mono.layoutMapEmpty, seen = Kv.empty }


{-| Collect custom types from a type and its children. Only a new custom
layout needs to contribute its arguments, even on an exact-type miss.
-}
collectCustomTypesFromMonoType : Mono.MonoType -> Collected -> Collected
collectCustomTypesFromMonoType monoType previous =
    if isLeaf monoType || Kv.member monoType previous.seen then
        previous

    else
        let
            acc =
                { previous | seen = Kv.insert monoType () previous.seen }
        in
        case monoType of
            Mono.MCustom home name args ->
                if Mono.layoutMapMember monoType acc.layouts then
                    acc

                else
                    List.foldl (\t a -> collectCustomTypesFromMonoType (Hash.value t) a)
                        { acc | layouts = Mono.layoutMapInsert monoType ( home, name, List.map Hash.value args ) acc.layouts }
                        args

            Mono.MList elem ->
                collectCustomTypesFromMonoType (Hash.value elem) acc

            Mono.MTuple elementTypes ->
                List.foldl (\t a -> collectCustomTypesFromMonoType (Hash.value t) a) acc (Mono.tupleToList elementTypes)

            Mono.MRecord fields ->
                Dict.foldl (\_ t a -> collectCustomTypesFromMonoType (Hash.value t) a) acc fields

            Mono.MFunction _ argTypes resultType ->
                List.foldl (\t a -> collectCustomTypesFromMonoType (Hash.value t) a)
                    (collectCustomTypesFromMonoType (Hash.value resultType) acc)
                    argTypes

            _ ->
                acc


isLeaf : Mono.MonoType -> Bool
isLeaf t =
    case t of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MBool ->
            True

        Mono.MChar ->
            True

        Mono.MString ->
            True

        Mono.MUnit ->
            True

        Mono.MVar _ _ ->
            True

        _ ->
            False


{-| Returns `acc` with every `MCustom` type found in the types along `path` added:
the root's type and the result type of each step.
-}
collectCustomTypesFromPath : Mono.MonoPath -> Collected -> Collected
collectCustomTypesFromPath path acc =
    case path of
        Mono.MonoRoot _ rootType ->
            collectCustomTypesFromMonoType rootType acc

        Mono.MonoIndex _ _ resultType subPath ->
            collectCustomTypesFromPath subPath
                (collectCustomTypesFromMonoType resultType acc)

        Mono.MonoField _ resultType subPath ->
            collectCustomTypesFromPath subPath
                (collectCustomTypesFromMonoType resultType acc)

        Mono.MonoUnbox resultType subPath ->
            collectCustomTypesFromPath subPath
                (collectCustomTypesFromMonoType resultType acc)


{-| Returns `acc` with every `MCustom` type found in `expr` and its
sub-expressions added.

Besides each expression's own type, this takes in closure parameter types,
destructuring paths and decision-tree paths. A record or tuple construction's
or record update's own type already holds its field or element types.

-}
collectCustomTypesFromExpr : Mono.MonoExpr -> Collected -> Collected
collectCustomTypesFromExpr expr acc =
    let
        accWithType =
            collectCustomTypesFromMonoType (Mono.typeOf expr) acc
    in
    case expr of
        Mono.MonoLiteral _ _ ->
            accWithType

        Mono.MonoVarLocal _ _ ->
            accWithType

        Mono.MonoVarGlobal _ _ _ ->
            accWithType

        Mono.MonoVarKernel _ _ _ _ _ ->
            accWithType

        Mono.MonoList _ exprs _ ->
            List.foldl collectCustomTypesFromExpr accWithType exprs

        Mono.MonoClosure closureInfo body _ ->
            let
                accWithCaptures =
                    List.foldl
                        (\( _, captureExpr, _ ) a -> collectCustomTypesFromExpr captureExpr a)
                        accWithType
                        closureInfo.captures

                accWithParams =
                    List.foldl
                        (\( _, paramType ) a -> collectCustomTypesFromMonoType paramType a)
                        accWithCaptures
                        closureInfo.params
            in
            collectCustomTypesFromExpr body accWithParams

        Mono.MonoCall _ func args _ callInfo ->
            List.foldl collectCustomTypesFromExpr
                (collectCustomTypesFromExpr func
                    (case callInfo.printType of
                        Just printType ->
                            collectCustomTypesFromMonoType printType accWithType

                        Nothing ->
                            accWithType
                    )
                )
                args

        Mono.MonoTailCall _ namedExprs _ ->
            List.foldl (\( _, e ) a -> collectCustomTypesFromExpr e a) accWithType namedExprs

        Mono.MonoIf branches final _ ->
            let
                branchAcc =
                    List.foldl
                        (\( cond, body ) a ->
                            collectCustomTypesFromExpr body (collectCustomTypesFromExpr cond a)
                        )
                        accWithType
                        branches
            in
            collectCustomTypesFromExpr final branchAcc

        Mono.MonoLet def body _ ->
            let
                defAcc =
                    case def of
                        Mono.MonoDef _ e ->
                            collectCustomTypesFromExpr e accWithType

                        Mono.MonoTailDef _ _ e ->
                            collectCustomTypesFromExpr e accWithType
            in
            collectCustomTypesFromExpr body defAcc

        Mono.MonoDestruct (Mono.MonoDestructor _ path destructType) body _ ->
            collectCustomTypesFromExpr body
                (collectCustomTypesFromPath path
                    (collectCustomTypesFromMonoType destructType accWithType)
                )

        Mono.MonoCase _ _ decider jumps _ ->
            let
                deciderAcc =
                    collectCustomTypesFromDecider decider accWithType
            in
            List.foldl (\( _, e ) a -> collectCustomTypesFromExpr e a) deciderAcc jumps

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( _, e ) a -> collectCustomTypesFromExpr e a) accWithType fields

        Mono.MonoRecordAccess record _ _ ->
            collectCustomTypesFromExpr record accWithType

        Mono.MonoRecordUpdate record updates _ ->
            List.foldl (\( _, e ) a -> collectCustomTypesFromExpr e a)
                (collectCustomTypesFromExpr record accWithType)
                updates

        Mono.MonoTupleCreate _ exprs _ ->
            List.foldl collectCustomTypesFromExpr accWithType (Mono.tupleToList exprs)

        Mono.MonoUnit ->
            accWithType

        Mono.MonoAccessorValue _ _ _ ->
            accWithType


{-| Returns `acc` with every `MCustom` type found in `decider` added: in the
paths it tests and in its inline leaf expressions. A leaf that jumps to a shared
branch adds nothing; the branch itself is walked with the `case` expression.
-}
collectCustomTypesFromDecider : Mono.Decider Mono.MonoChoice -> Collected -> Collected
collectCustomTypesFromDecider decider acc =
    case decider of
        Mono.Leaf choice ->
            case choice of
                Mono.Inline expr ->
                    collectCustomTypesFromExpr expr acc

                Mono.Jump _ ->
                    acc

        Mono.Chain tests success failure ->
            let
                accWithTests =
                    List.foldl (\( dtPath, _ ) a -> collectCustomTypesFromDtPath dtPath a) acc (NE.toList tests)
            in
            collectCustomTypesFromDecider failure (collectCustomTypesFromDecider success accWithTests)

        Mono.FanOut dtPath edges fallback ->
            let
                accWithPath =
                    collectCustomTypesFromDtPath dtPath acc

                edgeAcc =
                    List.foldl (\( _, d ) a -> collectCustomTypesFromDecider d a) accWithPath (NE.toList edges)
            in
            collectCustomTypesFromDecider fallback edgeAcc


{-| Returns `acc` with every `MCustom` type found in the types along the
decision-tree path `dtPath` added.
-}
collectCustomTypesFromDtPath : Mono.MonoDtPath -> Collected -> Collected
collectCustomTypesFromDtPath dtPath acc =
    case dtPath of
        Mono.DtRoot _ rootType ->
            collectCustomTypesFromMonoType rootType acc

        Mono.DtIndex _ _ resultType subPath ->
            collectCustomTypesFromDtPath subPath
                (collectCustomTypesFromMonoType resultType acc)

        Mono.DtUnbox resultType subPath ->
            collectCustomTypesFromDtPath subPath
                (collectCustomTypesFromMonoType resultType acc)


{-| Returns every distinct `MCustom` type found in `nodes`, in their declared
types and, for nodes that have one, in their bodies. Empty slots are skipped.
-}
collectAllCustomTypes : Array (Maybe Mono.MonoNode) -> Collected
collectAllCustomTypes nodes =
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Nothing ->
                    acc

                Just node ->
                    case node of
                        Mono.MonoDefine expr monoType ->
                            collectCustomTypesFromExpr expr
                                (collectCustomTypesFromMonoType monoType acc)

                        Mono.MonoTailFunc params expr monoType ->
                            let
                                accWithParams =
                                    List.foldl (\( _, ty ) a -> collectCustomTypesFromMonoType ty a) acc params
                            in
                            collectCustomTypesFromExpr expr
                                (collectCustomTypesFromMonoType monoType accWithParams)

                        Mono.MonoCtor _ shape monoType ->
                            List.foldl collectCustomTypesFromMonoType
                                (collectCustomTypesFromMonoType monoType acc)
                                shape.fieldTypes

                        Mono.MonoEnum _ _ _ monoType ->
                            collectCustomTypesFromMonoType monoType acc

                        Mono.MonoExtern monoType ->
                            collectCustomTypesFromMonoType monoType acc

                        Mono.MonoManagerLeaf _ monoType ->
                            collectCustomTypesFromMonoType monoType acc

                        Mono.MonoPortIncoming expr monoType ->
                            collectCustomTypesFromExpr expr
                                (collectCustomTypesFromMonoType monoType acc)

                        Mono.MonoPortOutgoing expr monoType ->
                            collectCustomTypesFromExpr expr
                                (collectCustomTypesFromMonoType monoType acc)
        )
        emptyCollection
        nodes



-- ========== UNION LOOKUP ==========


{-| Returns the declaration of the custom type `typeName` from module
`canonical`, or `Nothing` if the module or the type is not in `typeEnv`.

The exceptions are the types the type checker gives a `[glsl| |]` literal
whether or not the program depends on their packages: `WebGL.Shader`, and the
types of its inputs, `Math.Vector2.Vec2`, `Math.Vector3.Vec3`,
`Math.Vector4.Vec4`, `Math.Matrix4.Mat4` and `WebGL.Texture.Texture`
(`Compiler.Type.Constrain.Common.glToType`). When `typeEnv` does not hold one
of them, its declaration in elm-explorations/webgl 1.1.3 or linear-algebra
1.0.3 is returned (`shaderTypeUnion`), so a shader in a program without those
dependencies still has its ctor shapes
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md).

-}
lookupUnion : TypeEnv.GlobalTypeEnv -> ModuleName.Canonical -> Name -> Maybe Can.Union
lookupUnion typeEnv canonical typeName =
    case
        Data.Map.get ModuleName.toComparableCanonical canonical typeEnv
            |> Maybe.andThen (\moduleEnv -> Dict.get typeName moduleEnv.unions)
    of
        Just union ->
            Just union

        Nothing ->
            shaderTypeUnion canonical typeName


{-| The package declaration of a type the type checker gives a shader, each a
single constructor with no arguments, named like the type: `type Shader
attributes uniforms varyings = Shader` (webgl), `type Vec2 = Vec2`, `Vec3`,
`Vec4`, `Mat4` (linear-algebra) and `type Texture = Texture` (webgl).
-}
shaderTypeUnion : ModuleName.Canonical -> Name -> Maybe Can.Union
shaderTypeUnion canonical typeName =
    let
        opaque vars =
            Just
                (Can.Union
                    { vars = vars
                    , alts = [ Can.Ctor { name = typeName, index = Index.first, numArgs = 0, args = [] } ]
                    , numAlts = 1
                    , opts = Can.Enum
                    }
                )
    in
    if canonical == ModuleName.webgl && typeName == Name.shader then
        opaque [ "attributes", "uniforms", "varyings" ]

    else if
        (canonical == ModuleName.vector2 && typeName == "Vec2")
            || (canonical == ModuleName.vector3 && typeName == "Vec3")
            || (canonical == ModuleName.vector4 && typeName == "Vec4")
            || (canonical == ModuleName.matrix4 && typeName == "Mat4")
            || (canonical == ModuleName.texture && typeName == "Texture")
    then
        opaque []

    else
        Nothing



-- ========== CTOR SHAPE COMPUTATION ==========


{-| Returns the ctor shapes of every constructor in `alts`, in declaration
order, for the custom type from module `home` whose type parameters `vars` are
instantiated to `monoArgs`.

Each parameter gets a fresh variable from `env`, bound to its argument. If
`vars` and `monoArgs` differ in length, the parameters without an argument are
left unbound.

-}
buildCompleteCtorShapes : ModuleName.Canonical -> MVarEnv -> List Name -> List Mono.MonoType -> List Can.Ctor -> ( List Mono.CtorShape, MVarEnv )
buildCompleteCtorShapes home env vars monoArgs alts =
    let
        ( nameToId, substById, env2 ) =
            bindTypeParams env vars monoArgs

        ( revShapes, finalEnv ) =
            List.foldl
                (\ctor ( acc, e ) ->
                    let
                        ( shape, e1 ) =
                            buildCtorShapeFromUnion home e substById nameToId ctor
                    in
                    ( shape :: acc, e1 )
                )
                ( [], env2 )
                alts
    in
    ( List.reverse revShapes, finalEnv )


{-| Gives each of a custom type's parameters `vars` a fresh variable from `env`,
in order, and returns the name-to-id map, the substitution binding each
parameter's id to its argument in `monoArgs`, and the advanced `env`. When
`vars` and `monoArgs` differ in length, the parameters without an argument are
left unbound.
-}
bindTypeParams : MVarEnv -> List Name -> List Mono.MonoType -> ( Dict.Dict Name TypeIds.MVarId, Substitution, MVarEnv )
bindTypeParams env vars monoArgs =
    let
        ( revIds, env1 ) =
            List.foldl
                (\varName ( acc, e ) ->
                    let
                        ( mvarId, e1 ) =
                            State.freshMVar Mono.CEcoValue e
                    in
                    ( ( varName, mvarId ) :: acc, e1 )
                )
                ( [], env )
                vars

        ids : List ( Name, TypeIds.MVarId )
        ids =
            List.reverse revIds
    in
    ( Dict.fromList ids
    , List.foldl
        (\( ( _, mvarId ), monoType ) s -> Dict.insert (Id.toComparable mvarId) monoType s)
        Dict.empty
        (List.map2 Tuple.pair ids monoArgs)
    , env1
    )


{-| Returns the ctor shape of one constructor of a type from module `home`:
each field type has its type parameters renamed through `nameToId` and then
`subst` applied. The tag is `CtorTag.effective` of `home`, the name and the
declaration index. `env` is returned unchanged.
-}
buildCtorShapeFromUnion : ModuleName.Canonical -> MVarEnv -> Substitution -> Dict.Dict Name TypeIds.MVarId -> Can.Ctor -> ( Mono.CtorShape, MVarEnv )
buildCtorShapeFromUnion home env subst nameToId (Can.Ctor ctorData) =
    let
        monoFieldTypes =
            List.map
                (\t -> TypeSubst.applySubstPure env subst (convertCanTypeNameToMVarId nameToId t))
                ctorData.args
    in
    ( { name = ctorData.name
      , tag = CtorTag.effective home ctorData.name ctorData.index
      , fieldTypes = monoFieldTypes
      }
    , env
    )


{-| Returns `canType` with each type variable name replaced by its id in
`nameToId`.

A type variable missing from `nameToId` crashes the compiler. A record
extension variable missing from it is dropped, leaving a closed record. Inside
an alias, the alias's own parameters are not looked up in `nameToId`: each
formal gets its own id by position (`TypeIds.firstMVarId`, then the next ...),
used both as its parameter id in the argument list and in the body. These ids
may coincide with ids in `nameToId`; that is safe because an alias body
mentions only its own formals and the arguments are converted with the outer
`nameToId`.

Arrows are built with `Can.tLambda`, so they carry no arrow identity. A type
from here must not be loaded into a `Compiler.Monomorphize.Solver.Store`; the store
treats an unstamped arrow as always new and shares nothing for it.

-}
convertCanTypeNameToMVarId : Dict.Dict Name TypeIds.MVarId -> Can.Type Name -> Can.Type TypeIds.MVarId
convertCanTypeNameToMVarId nameToId canType =
    case canType of
        Can.TVar name ->
            case Dict.get name nameToId of
                Just mvarId ->
                    Can.TVar mvarId

                Nothing ->
                    System.Crash.crash "Analysis" "convertCanTypeNameToMVarId" ("Unbound type variable: " ++ name)

        Can.TLambda _ from to ->
            Can.tLambda (convertCanTypeNameToMVarId nameToId from) (convertCanTypeNameToMVarId nameToId to)

        Can.TType canonical name args ->
            Can.TType canonical name (List.map (convertCanTypeNameToMVarId nameToId) args)

        Can.TRecord fields ext ->
            Can.TRecord
                (Dict.map (\_ (Can.FieldType idx t) -> Can.FieldType idx (convertCanTypeNameToMVarId nameToId t)) fields)
                (Maybe.andThen (\n -> Dict.get n nameToId) ext)

        Can.TUnit ->
            Can.TUnit

        Can.TTuple a b rest ->
            Can.TTuple
                (convertCanTypeNameToMVarId nameToId a)
                (convertCanTypeNameToMVarId nameToId b)
                (Maybe.map (convertCanTypeNameToMVarId nameToId) rest)

        Can.TAlias canonical name args aliasType ->
            let
                -- The alias's formal parameters are bound by the alias, not the union.
                -- One id per formal, by position; the body mentions only the formals.
                formalIds : List ( Name, TypeIds.MVarId )
                formalIds =
                    List.foldl
                        (\( n, _ ) ( acc, nextId ) -> ( ( n, nextId ) :: acc, Id.succ nextId ))
                        ( [], TypeIds.firstMVarId )
                        args
                        |> Tuple.first
                        |> List.reverse

                innerNameToId : Dict.Dict Name TypeIds.MVarId
                innerNameToId =
                    List.foldl (\( n, pid ) acc -> Dict.insert n pid acc) nameToId formalIds
            in
            Can.TAlias canonical
                name
                (List.map2
                    (\( _, pid ) ( _, t ) ->
                        ( pid, convertCanTypeNameToMVarId nameToId t )
                    )
                    formalIds
                    args
                )
                (case aliasType of
                    Can.Holey inner ->
                        Can.Holey (convertCanTypeNameToMVarId innerNameToId inner)

                    Can.Filled inner ->
                        Can.Filled (convertCanTypeNameToMVarId innerNameToId inner)
                )


{-| Returns, for every distinct custom type found anywhere in `nodes` or in
`roots`, and every custom type their constructors' fields hold, transitively,
the ctor shapes of all its constructors, including ones the program never
builds, in declaration order. The table is keyed by layout, as
`Mono.LayoutMap` describes.

`roots` are types the program hands to the runtime that no node need mention in
full: the payload types of its ports and the type of its host flags.

A custom type found in `nodes` or `roots` whose declaration is not in
`globalTypeEnv` crashes the compiler. One reached only through a constructor
field is left out instead.

-}
computeCtorShapesForGraph :
    TypeEnv.GlobalTypeEnv
    -> List Mono.MonoType
    -> Array (Maybe Mono.MonoNode)
    -> Mono.LayoutMap (List Mono.CtorShape)
computeCtorShapesForGraph globalTypeEnv roots nodes =
    let
        customTypes =
            List.foldl collectCustomTypesFromMonoType (collectAllCustomTypes nodes) roots

        shapesFor ( canonical, typeName, monoArgs ) =
            lookupUnion globalTypeEnv canonical typeName
                |> Maybe.map
                    (\(Can.Union unionData) ->
                        Tuple.first (buildCompleteCtorShapes canonical (State.initMVarEnv TypeIds.firstMVarId Dict.empty) unionData.vars monoArgs unionData.alts)
                    )

        processCustomType monoType customType ( acc, fieldTypes ) =
            case shapesFor customType of
                Nothing ->
                    case customType of
                        ( canonical, typeName, _ ) ->
                            System.Crash.crash
                                ("Missing union for ctor shape: "
                                    ++ ModuleName.toComparableCanonical canonical
                                    ++ "."
                                    ++ typeName
                                )

                Just completeCtors ->
                    ( Mono.layoutMapInsert monoType completeCtors acc
                    , List.concatMap .fieldTypes completeCtors ++ fieldTypes
                    )

        ( direct, directFieldTypes ) =
            Mono.layoutMapFoldl processCustomType
                ( Mono.layoutMapEmpty, [] )
                customTypes.layouts
    in
    closeOverFields shapesFor directFieldTypes direct


{-| Returns `acc` with the shapes of every custom type held by the types in
`pending`, and by those types' constructor fields, transitively, that `acc`
does not hold yet. `shapesFor` gives a type's shapes, and a type it has none
for is left out.
-}
closeOverFields : (CustomType -> Maybe (List Mono.CtorShape)) -> List Mono.MonoType -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape)
closeOverFields shapesFor pending acc =
    case pending of
        [] ->
            acc

        t :: rest ->
            let
                found =
                    collectCustomTypesFromMonoType t emptyCollection

                ( acc1, newFieldTypes ) =
                    Mono.layoutMapFoldl
                        (\monoType customType ( a, more ) ->
                            if Mono.layoutMapMember monoType a then
                                ( a, more )

                            else
                                case shapesFor customType of
                                    Just completeCtors ->
                                        ( Mono.layoutMapInsert monoType completeCtors a
                                        , List.concatMap .fieldTypes completeCtors ++ more
                                        )

                                    Nothing ->
                                        ( a, more )
                        )
                        ( acc, [] )
                        found.layouts
            in
            closeOverFields shapesFor (newFieldTypes ++ rest) acc1


{-| Returns the ctor shapes of the custom type `monoType` computed from its
union declaration, as `computeCtorShapesForGraph` computes them for the types
it collects, or `Nothing` for a type that is not a custom type or whose
declaration `globalTypeEnv` does not hold. For a type the graph's table may
not list, such as an effect manager's command type, which only a
`MonoManagerLeaf` node's type mentions.
-}
ctorShapesOf : TypeEnv.GlobalTypeEnv -> Mono.MonoType -> Maybe (List Mono.CtorShape)
ctorShapesOf globalTypeEnv monoType =
    case monoType of
        Mono.MCustom canonical typeName monoArgs ->
            case lookupUnion globalTypeEnv canonical typeName of
                Just (Can.Union unionData) ->
                    Just
                        (Tuple.first
                            (buildCompleteCtorShapes canonical (State.initMVarEnv TypeIds.firstMVarId Dict.empty) unionData.vars (List.map Hash.value monoArgs) unionData.alts)
                        )

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns a constructor field's declared type `fieldType` with the custom
type's parameters `vars` replaced by `typeArgs`.
-}
instantiateCtorField : List Name -> List Mono.MonoType -> Can.Type Name -> Mono.MonoType
instantiateCtorField vars typeArgs fieldType =
    let
        ( nameToId, subst, env ) =
            bindTypeParams (State.initMVarEnv TypeIds.firstMVarId Dict.empty) vars typeArgs
    in
    TypeSubst.applySubstPure env subst (convertCanTypeNameToMVarId nameToId fieldType)
