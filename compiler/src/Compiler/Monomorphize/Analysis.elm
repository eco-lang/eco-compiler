module Compiler.Monomorphize.Analysis exposing
    ( CustomTypes, noCustomTypes, collectCustomTypesFromMonoType, customTypesOfNode
    , computeCtorShapes, ctorShapesOf
    , lookupUnion
    , convertCanTypeNameToMVarId, instantiateCtorField
    )

{-| How a value of a custom type is laid out depends on the concrete types of its
constructors' fields. A `MonoType` names a custom type and its arguments but not
its constructors, so this module works them out from the type's declaration, and
makes a table of them for a whole monomorphized graph.

A _ctor shape_ is one constructor of one instantiation of a custom type: its
name, its runtime tag, and the `MonoType` of each of its fields. The tag is the
one `Compiler.IR.Runtime.CtorTag.effective` gives.

The table is made in two steps. First the distinct custom types are collected:
`customTypesOfNode` gives those of one node, and `collectCustomTypesFromMonoType`
puts them together with those of other nodes and of types that no node need
mention in full, such as the payload types of ports.
Then for each one `computeCtorShapes` looks up
the union declaration and instantiates the constructors' field types with the
type's arguments, and does the same for the custom types those field types hold,
transitively. So a type reached only through a constructor field, such as
`Point` in a port payload `Shape = Circle Point` that the program never takes
apart, gets its shapes too, and so does a constructor the program never builds.
The one exception is a type that holds itself at ever larger types
(`Compiler.Monomorphize.NestedTypes`). Of its instantiations only those get shapes
that the first step collected. All code that builds or takes apart a value names
its type, so the program has no values of the others.
Much of the file is the first step.

The other exposed functions serve single types. `ctorShapesOf` gives the shapes
of one custom type, `lookupUnion` finds a declaration, `instantiateCtorField`
instantiates one field type, and `convertCanTypeNameToMVarId` prepares a declared
type for substitution.

@docs CustomTypes, noCustomTypes, collectCustomTypesFromMonoType, customTypesOfNode

@docs computeCtorShapes, ctorShapesOf

@docs lookupUnion

@docs convertCanTypeNameToMVarId, instantiateCtorField

-}

import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Runtime.CtorTag as CtorTag
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.NestedTypes as NestedTypes
import Compiler.Monomorphize.State as State exposing (MVarEnv, Substitution)
import Compiler.Monomorphize.TypeSubst as TypeSubst
import Data.Map
import Data.NonEmptyList as NE
import Dict
import Hash
import System.Crash



-- ========== CUSTOM TYPE COLLECTION ==========


{-| A custom type's home module, type name and type arguments. In a collected one,
the lambda sets in the arguments are widened (`Mono.widenSets`).
-}
type alias CustomType =
    ( ModuleName.Canonical, Name, List Mono.MonoType )


{-| Custom types gathered to have their ctor shapes computed (`computeCtorShapes`),
one for each layout.
-}
type alias CustomTypes =
    Mono.LayoutMap CustomType


{-| No custom types.
-}
noCustomTypes : CustomTypes
noCustomTypes =
    Mono.layoutMapEmpty


{-| Returns `acc` with every `MCustom` type found in `monoType` added, including
those nested in type arguments, list elements, tuples, record fields and
function types.

A custom type already in `acc` is not entered again, so its arguments are only
walked the first time it is met.

-}
collectCustomTypesFromMonoType : Mono.MonoType -> Mono.LayoutMap CustomType -> Mono.LayoutMap CustomType
collectCustomTypesFromMonoType monoType acc =
    case monoType of
        Mono.MCustom home name args ->
            if Mono.layoutMapMember monoType acc then
                acc

            else
                List.foldl (\t a -> collectCustomTypesFromMonoType (Hash.value t) a)
                    (Mono.layoutMapInsert monoType ( home, name, List.map (\a -> Mono.widenSets (Hash.value a)) args ) acc)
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


{-| Returns `acc` with every `MCustom` type found in the types along `path` added:
the root's type and the result type of each step.
-}
collectCustomTypesFromPath : Mono.MonoPath -> Mono.LayoutMap CustomType -> Mono.LayoutMap CustomType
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


{-| Returns `acc` with the `MCustom` types found in `expr` and its
sub-expressions added.

Besides each expression's own type, this takes in the parameter types of
closures, and the types in destructurings and decision trees. The declared
parameter types of a local tail-recursive function are not read, nor is the
`printType` of calls.

-}
collectCustomTypesFromExpr : Mono.MonoExpr -> Mono.LayoutMap CustomType -> Mono.LayoutMap CustomType
collectCustomTypesFromExpr expr acc =
    let
        exprType =
            Mono.typeOf expr

        accWithType =
            case exprType of
                Mono.MInt ->
                    acc

                Mono.MFloat ->
                    acc

                Mono.MBool ->
                    acc

                Mono.MChar ->
                    acc

                Mono.MString ->
                    acc

                Mono.MUnit ->
                    acc

                _ ->
                    collectCustomTypesFromMonoType exprType acc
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

        Mono.MonoCall _ func args _ _ ->
            List.foldl collectCustomTypesFromExpr
                (collectCustomTypesFromExpr func accWithType)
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
collectCustomTypesFromDecider : Mono.Decider Mono.MonoChoice -> Mono.LayoutMap CustomType -> Mono.LayoutMap CustomType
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
collectCustomTypesFromDtPath : Mono.MonoDtPath -> Mono.LayoutMap CustomType -> Mono.LayoutMap CustomType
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


{-| Returns the `MCustom` types found in `node`, no two with the same layout: in
its own type, in the parameter types of a tail function and the field types of a
constructor, and in its body if it has one. The `printType` of calls is not read
(`Compiler.Monomorphize.Contribution.Part` holds those types apart).
-}
customTypesOfNode : Mono.MonoNode -> List Mono.MonoType
customTypesOfNode node =
    let
        ofType : Mono.MonoType -> CustomTypes
        ofType monoType =
            collectCustomTypesFromMonoType monoType noCustomTypes

        found : CustomTypes
        found =
            case node of
                Mono.MonoDefine expr monoType ->
                    collectCustomTypesFromExpr expr (ofType monoType)

                Mono.MonoTailFunc params expr monoType ->
                    collectCustomTypesFromExpr expr
                        (List.foldl (\( _, ty ) a -> collectCustomTypesFromMonoType ty a) (ofType monoType) params)

                Mono.MonoCtor _ shape monoType ->
                    List.foldl collectCustomTypesFromMonoType (ofType monoType) shape.fieldTypes

                Mono.MonoEnum _ _ _ monoType ->
                    ofType monoType

                Mono.MonoExtern monoType ->
                    ofType monoType

                Mono.MonoManagerLeaf _ monoType ->
                    ofType monoType

                Mono.MonoPortIncoming expr monoType ->
                    collectCustomTypesFromExpr expr (ofType monoType)

                Mono.MonoPortOutgoing expr monoType ->
                    collectCustomTypesFromExpr expr (ofType monoType)
    in
    Mono.layoutMapFoldl (\monoType _ acc -> monoType :: acc) [] found



-- ========== UNION LOOKUP ==========


{-| Returns the declaration of the custom type `typeName` from module
`canonical`, or `Nothing` if the module or the type is not in `typeEnv`.

The exceptions are types the type checker can give a `[glsl| |]` literal whether
or not the program depends on their packages: `WebGL.Shader`, and among the
types of its inputs `Math.Vector2.Vec2`, `Math.Vector3.Vec3`,
`Math.Vector4.Vec4`, `Math.Matrix4.Mat4` and `WebGL.Texture.Texture`. When
`typeEnv` does not hold one of them, the result is a declaration written in this
module, with one constructor that is named like the type and has no arguments.
So a shader in a program without those dependencies still has its ctor shapes.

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


{-| Returns the declaration `lookupUnion` falls back on for a type the type
checker can give a shader, or `Nothing` for any other type. `WebGL.Shader` has
three type parameters and the others have none.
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


{-| The environment the parameters of a union are numbered from. Its ids start at
`TypeIds.paramMVarId`, in a range apart from the program's type variables. The
type arguments may hold such variables, and `TypeSubst.applySubstPure` resolves
a binding under the whole substitution, so if a parameter had the id of a
variable in an argument, that variable would be replaced too.
-}
paramEnv : MVarEnv
paramEnv =
    State.initMVarEnv TypeIds.paramMVarId Dict.empty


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
extension variable missing from it is dropped, leaving a closed record.

An alias's own parameters are not looked up in `nameToId`. Each gets an id by
position, counting from `TypeIds.paramMVarId`, which is used in the alias's
argument list and in its body. These ids may coincide with ids in `nameToId`.
That does no harm in a `Holey` body, which mentions only the alias's own
parameters, and the arguments are converted with `nameToId`.

Arrows are built with `Can.tLambda`, so they carry no arrow identity. A type
from here should not be loaded into the store of
`Compiler.Monomorphize.Solver.Store`: when lambda sets are tracked, each arrow
without an identity gets a lambda-set slot shared with no other arrow.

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
                formalIds : List ( Name, TypeIds.MVarId )
                formalIds =
                    List.foldl
                        (\( n, _ ) ( acc, nextId ) -> ( ( n, nextId ) :: acc, Id.succ nextId ))
                        ( [], TypeIds.paramMVarId )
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


{-| Returns the ctor shapes of `customTypes` and
of the custom types their constructors' fields hold, transitively, except along the
growing steps of a nested type (`NestedTypes.isGrowing`), which have no end. Each type has the shapes
of all its constructors, in declaration order, including ones the program never
builds. The table is keyed by layout, as `Mono.LayoutMap` describes.

The lambda sets in a collected type's arguments are widened (`Mono.widenSets`)
before they go into its field types.

One of `customTypes` whose declaration `lookupUnion` does not find crashes the
compiler. One reached only through a constructor field is
left out instead.

-}
computeCtorShapes : TypeEnv.GlobalTypeEnv -> CustomTypes -> Mono.LayoutMap (List Mono.CtorShape)
computeCtorShapes globalTypeEnv customTypes =
    let
        shapesFor ( canonical, typeName, monoArgs ) =
            lookupUnion globalTypeEnv canonical typeName
                |> Maybe.map
                    (\(Can.Union unionData) ->
                        Tuple.first (buildCompleteCtorShapes canonical paramEnv unionData.vars monoArgs unionData.alts)
                    )

        steps : NestedTypes.Steps
        steps =
            Mono.layoutMapFoldl (\_ ( canonical, typeName, _ ) acc -> ( canonical, typeName ) :: acc) [] customTypes
                |> NestedTypes.steps (lookupUnion globalTypeEnv)

        -- The custom types in the fields of `customType` to go on with. Those in its arguments are left to whoever has
        -- named `customType`: a growing step that was left out there must not come back through a `Maybe`.
        held ( canonical, typeName, monoArgs ) completeCtors =
            let
                inArgs : CustomTypes
                inArgs =
                    List.foldl collectCustomTypesFromMonoType noCustomTypes monoArgs
            in
            List.concatMap .fieldTypes completeCtors
                |> List.foldl collectCustomTypesFromMonoType noCustomTypes
                |> Mono.layoutMapFoldl
                    (\monoType (( fieldHome, fieldName, _ ) as fieldType) acc ->
                        if
                            Mono.layoutMapMember monoType inArgs
                                || NestedTypes.isGrowing steps ( canonical, typeName ) ( fieldHome, fieldName )
                        then
                            acc

                        else
                            ( monoType, fieldType ) :: acc
                    )
                    []

        processCustomType monoType customType ( acc, pending ) =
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
                    , held customType completeCtors :: pending
                    )

        ( direct, directPending ) =
            Mono.layoutMapFoldl processCustomType
                ( Mono.layoutMapEmpty, [] )
                customTypes
    in
    closeOverFields shapesFor held directPending direct


{-| Returns `acc` with the shapes added of the custom types in `pending` that `acc` does
not hold yet and, transitively, of those that `held` finds in the constructor
fields of a type added. `shapesFor` gives a type's shapes, and a type it has none
for is left out.
-}
closeOverFields :
    (CustomType -> Maybe (List Mono.CtorShape))
    -> (CustomType -> List Mono.CtorShape -> List ( Mono.MonoType, CustomType ))
    -> List (List ( Mono.MonoType, CustomType ))
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> Mono.LayoutMap (List Mono.CtorShape)
closeOverFields shapesFor held pending acc =
    case pending of
        [] ->
            acc

        [] :: rest ->
            closeOverFields shapesFor held rest acc

        (( monoType, customType ) :: more) :: rest ->
            if Mono.layoutMapMember monoType acc then
                closeOverFields shapesFor held (more :: rest) acc

            else
                case shapesFor customType of
                    Just completeCtors ->
                        closeOverFields shapesFor
                            held
                            (held customType completeCtors :: more :: rest)
                            (Mono.layoutMapInsert monoType completeCtors acc)

                    Nothing ->
                        closeOverFields shapesFor held (more :: rest) acc


{-| Returns the ctor shapes of the custom type `monoType`, in declaration order,
or `Nothing` for a type that is not a custom type or whose declaration
`lookupUnion` does not find.

They are the shapes `computeCtorShapes` gives, except that the lambda
sets in the type's arguments are kept as they are, not widened.

-}
ctorShapesOf : TypeEnv.GlobalTypeEnv -> Mono.MonoType -> Maybe (List Mono.CtorShape)
ctorShapesOf globalTypeEnv monoType =
    case monoType of
        Mono.MCustom canonical typeName monoArgs ->
            case lookupUnion globalTypeEnv canonical typeName of
                Just (Can.Union unionData) ->
                    Just
                        (Tuple.first
                            (buildCompleteCtorShapes canonical paramEnv unionData.vars (List.map Hash.value monoArgs) unionData.alts)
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
            bindTypeParams paramEnv vars typeArgs
    in
    TypeSubst.applySubstPure env subst (convertCanTypeNameToMVarId nameToId fieldType)
