module Compiler.Compile exposing
    ( compile, compileTyped
    , Artifacts(..), TypedArtifacts(..), TypedArtifactsData
    , typeCheck
    )

{-| Turns one parsed module into the per-module results the rest of the
compiler builds on, or into the error that stops it.

There are two ways through, which differ in whether the optimized code has types.
Both canonicalize the module (resolve the names in it), type check it, check its
pattern matches for missing and redundant patterns (_nitpicking_), and optimize
it into a local graph, which holds the module's definitions.

`compile` is the _erased path_, for JavaScript output. Its optimizer,
`Compiler.LocalOpt.Erased.Module`, makes an `Opt.LocalGraph`, whose expressions
carry no types. Port payloads are checked for `Effects.JsPorts`.

`compileTyped` is the _typed path_, for output that is made through MLIR. Its
optimizer, `Compiler.LocalOpt.Typed.Module`, makes a `TOpt.LocalGraph`, whose
expressions carry their types. Port payloads are checked for
`Effects.NativePorts`. The erased optimizer does not run on this path.

Among the further steps of the typed path, once a module type checks:

  - `Compiler.Type.PostSolve` corrects the solver's types for some literals and for
    references to kernel functions.
  - `Compiler.Type.SolverRoots` keeps what later stages need of the solver's store,
    which is dropped when type checking ends. Variables the solver proved equal
    usually share one _root_ there. The module replaces solver variables by their
    roots, finds the _scheme roots_, which are the roots of the type variables in a
    definition's annotation, and _stamps_ function arrows in types with the roots
    they were matched with.

Errors are wrapped by phase: canonicalization errors in `E.BadNames`, type
errors in `E.BadTypes`, pattern errors in `E.BadPatterns`, and optimizer errors
in `E.BadMains`.


# Compilation

@docs compile, compileTyped


# Artifacts

@docs Artifacts, TypedArtifacts, TypedArtifactsData


# Phases

@docs typeCheck

-}

import Array
import Compiler.Canonicalize.Effects as Effects
import Compiler.Canonicalize.Module as Canonicalize
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Error as E
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Canonical as TCan
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.LocalOpt.Erased.Module as Optimize
import Compiler.LocalOpt.Erased.Names as ErasedNames
import Compiler.LocalOpt.Typed.Module as TypedOptimize
import Compiler.Nitpick.PatternMatches as PatternMatches
import Compiler.Reporting.Render.Type.Localizer as Localizer
import Compiler.Reporting.Result as ReportingResult
import Compiler.Type.Constrain.Erased.Module as TypeErased
import Compiler.Type.Constrain.Typed.Module as TypeTyped
import Compiler.Type.KernelTypes as KernelTypes
import Compiler.Type.PostSolve as PostSolve
import Compiler.Type.Solve as Type
import Compiler.Type.SolverRoots as SolverRoots
import Compiler.Type.State.IO as TypeCheck
import Compiler.Type.Type as TypeType
import Compiler.Type.TypedCanonical as TCanBuild
import Data.Set as EverySet
import Dict
import System.IO
import Task exposing (Task)
import Utils.Main as Utils



-- ====== Artifacts ======


{-| What the erased path produces for one module: the canonical module, the
annotations the type checker returned, by name, and the erased local graph.
-}
type Artifacts
    = Artifacts Can.Module (Dict.Dict Name (Can.Annotation Name)) Opt.LocalGraph


{-| What the typed path produces for one module.

`annotations` are the solver's, with no arrow stamped, because the module's
interface is built from them: a stamp is an index into this module's solver
state, which an edit that no importer can see may shift. The stamped annotations
are in `typedObjects`.
`objects` is not an erased graph of the module. It is `Opt.typedPathStub`, which
records only whether the module has a `main`. `typedObjects` is the typed local
graph. `typeEnv` holds the custom types and type aliases the module declares.

-}
type alias TypedArtifactsData =
    { canonical : Can.Module
    , annotations : Dict.Dict Name (Can.Annotation Name)
    , objects : Opt.LocalGraph
    , typedObjects : TOpt.LocalGraph Name
    , typeEnv : TypeEnv.ModuleTypeEnv
    }


{-| What the typed path produces for one module, as described at
`TypedArtifactsData`.
-}
type TypedArtifacts
    = TypedArtifacts TypedArtifactsData



-- ====== Compilation ======


{-| Compiles `modul` of package `pkg` along the erased path, given the
interfaces of the modules it imports.

Pattern matches are checked even when type checking has failed. When both fail,
the type error is the one returned. The optimizer runs only when both succeed.

-}
compile : Pkg.Name -> Dict.Dict ModuleName.Raw I.Interface -> Src.Module -> Task Never (Result E.Error Artifacts)
compile pkg ifaces modul =
    phase
        |> Task.map (\_ -> canonicalize Effects.JsPorts pkg ifaces modul)
        |> Task.andThen
            (\canonicalResult ->
                case canonicalResult of
                    Ok canonical ->
                        phase
                            |> Task.map (\_ -> typeCheck modul canonical)
                            |> Task.andThen
                                (\tcResult ->
                                    phase
                                        |> Task.map (\_ -> nitpick canonical)
                                        |> Task.andThen
                                            (\nitpickResult ->
                                                case Result.map2 (\annotationsAndEnv () -> annotationsAndEnv) tcResult nitpickResult of
                                                    Ok ( annotations, env ) ->
                                                        phase
                                                            |> Task.map
                                                                (\_ ->
                                                                    optimize modul annotations env canonical
                                                                        |> Result.map (\objects -> Artifacts canonical annotations objects)
                                                                )

                                                    Err err ->
                                                        Task.succeed (Err err)
                                            )
                                )

                    Err err ->
                        Task.succeed (Err err)
            )


{-| A task that does nothing and succeeds. `compile` and `compileTyped` run their
phases in a `Task.map` or `Task.andThen` after one of these, so that a phase is
computed when the task gets there and not when the task is built.
-}
phase : Task Never ()
phase =
    Task.succeed ()


{-| Compiles `modul` of package `pkg` along the typed path, given the
interfaces of the modules it imports.

Unlike in `compile`, pattern matches are checked only once type checking has
succeeded.

When the environment variable `ECO_STAMP_GUARD_CENSUS` is `1`, `true` or `yes`,
a module that type checks also writes one line to standard error. It counts the
node types that had a solver variable to be stamped from, those that had none,
and the annotations.

-}
compileTyped : Pkg.Name -> Dict.Dict ModuleName.Raw I.Interface -> Src.Module -> Task Never (Result E.Error TypedArtifacts)
compileTyped pkg ifaces modul =
    let
        modName : Name
        modName =
            Src.getName modul
    in
    phase
        |> Task.map (\_ -> canonicalize Effects.NativePorts pkg ifaces modul)
        |> Task.andThen
            (\canonicalResult ->
                case canonicalResult of
                    Ok canonical ->
                        let
                            moduleTypeEnv : TypeEnv.ModuleTypeEnv
                            moduleTypeEnv =
                                TypeEnv.fromCanonical (importedModules ifaces modul) canonical
                        in
                        phase
                            |> Task.andThen (\_ -> stampGuardEnabled)
                            |> Task.andThen
                                (\census ->
                                    case typeCheckTyped modul canonical census of
                                        Ok { annotations, interfaceAnnotations, typedCanonical, nodeTypes, kernelEnv, nodeVars, annotationVars, allSchemeRoots, stampWalked, stampSkipped, annWalked, typeIds } ->
                                            emitStampGuard census modName stampWalked stampSkipped annWalked
                                                |> Task.andThen
                                                    (\_ -> phase)
                                                |> Task.map (\_ -> nitpick canonical)
                                                |> Task.andThen
                                                    (\nitpickResult ->
                                                        case nitpickResult of
                                                            Ok () ->
                                                                phase
                                                                    |> Task.map
                                                                        (\_ ->
                                                                            typedOptimizeFromTyped modul annotations nodeTypes nodeVars kernelEnv annotationVars allSchemeRoots typedCanonical
                                                                                |> Result.map
                                                                                    (\typedObjects0 ->
                                                                                        let
                                                                                            typedObjects =
                                                                                                case typedObjects0 of
                                                                                                    TOpt.LocalGraph d ->
                                                                                                        TOpt.LocalGraph { d | typeIds = typeIds }
                                                                                        in
                                                                                        TypedArtifacts
                                                                                            { canonical = canonical
                                                                                            , annotations = interfaceAnnotations
                                                                                            , objects =
                                                                                                case typedObjects of
                                                                                                    TOpt.LocalGraph d ->
                                                                                                        Opt.typedPathStub (d.main /= Nothing)
                                                                                            , typedObjects = typedObjects
                                                                                            , typeEnv = moduleTypeEnv
                                                                                            }
                                                                                    )
                                                                        )

                                                            Err err ->
                                                                Task.succeed (Err err)
                                                    )

                                        Err err ->
                                            Task.succeed (Err err)
                                )

                    Err err ->
                        Task.succeed (Err err)
            )



-- ====== Internal Compilation Phases ======


{-| Returns the modules that `modul` imports, by their names in the whole program.
`ifaces` has the interface of each, by the name the import uses. Kernel modules have
none and are left out.
-}
importedModules : Dict.Dict ModuleName.Raw I.Interface -> Src.Module -> List ModuleName.Canonical
importedModules ifaces (Src.Module modul) =
    List.filterMap
        (\import_ ->
            let
                name : Name
                name =
                    Src.getImportName import_
            in
            Dict.get name ifaces
                |> Maybe.map (\(I.Interface iface) -> ModuleName.Canonical iface.home name)
        )
        modul.imports


{-| Canonicalizes `modul` with its ports checked for `target`, wrapping any
errors in `E.BadNames`.
-}
canonicalize : Effects.PortTarget -> Pkg.Name -> Dict.Dict ModuleName.Raw I.Interface -> Src.Module -> Result E.Error Can.Module
canonicalize target pkg ifaces modul =
    case ReportingResult.run (Canonicalize.canonicalizeWith target pkg ifaces modul) of
        Ok canonical ->
            Ok canonical

        Err errors ->
            Err (E.BadNames errors)


{-| Type checks `canonical` along the erased path. Returns the annotations by
name and the environment for the erased optimizer, or the type errors in
`E.BadTypes`.

The environment lists the integer literals with a `Can.WideInt` whose solved
type is `Int`, by node id. `modul` is the source of `canonical`, and is used only
to choose how types are named in the errors.

-}
typeCheck : Src.Module -> Can.Module -> Result E.Error ( Dict.Dict Name (Can.Annotation Name), ErasedNames.Env )
typeCheck modul canonical =
    let
        solved =
            TypeErased.constrainWithWideInts canonical
                |> TypeCheck.andThen
                    (\( constraint, wideInts ) ->
                        Type.run constraint
                            |> TypeCheck.andThen
                                (\result ->
                                    case result of
                                        Ok annotations ->
                                            wideIntsAtInt wideInts
                                                |> TypeCheck.map (\atInt -> Ok ( annotations, { wideIntsAtInt = atInt } ))

                                        Err errors ->
                                            TypeCheck.pure (Err errors)
                                )
                    )
    in
    case TypeCheck.unsafePerformIO solved of
        Ok annotationsAndEnv ->
            Ok annotationsAndEnv

        Err errors ->
            Err (E.BadTypes (Localizer.fromModule modul) errors)


{-| Returns the node ids of those `wideInts` whose solved type is `Int`. Each
entry pairs an integer literal's node id with its solver variable.
-}
wideIntsAtInt : List ( Int, Vars.Variable ) -> TypeCheck.IO (EverySet.EverySet Int Int)
wideIntsAtInt wideInts =
    TypeCheck.foldM
        (\acc ( id, var ) ->
            TypeType.isIntVariable var
                |> TypeCheck.map
                    (\isInt ->
                        if isInt then
                            EverySet.insert (\i -> i) id acc

                        else
                            acc
                    )
        )
        EverySet.empty
        wideInts


{-| Type checks `canonical` along the typed path, and copies out of the solver's
state what the typed optimizer needs, or returns the type errors in
`E.BadTypes`.

The parts of a successful result are:

  - `annotations` and `nodeTypes`, the types of names and of nodes. The node
    types are those `PostSolve.postSolve` returns. Each type that has a solver
    variable is stamped against it, as `SolverRoots.stampArrowRoots` describes. An
    arrow that is not matched with a function type of the solver keeps the slot it
    had.
  - `interfaceAnnotations`, the same annotations before stamping, for the
    module's interface.
  - `typedCanonical`, the module with those node types put on its definitions'
    bodies.
  - `nodeVars` and `annotationVars`, the solver variables of the nodes and of
    the annotations, each replaced by its root.
  - `kernelEnv`, the types `PostSolve` found for kernel functions.
  - `allSchemeRoots`, the scheme roots by definition name. Those of a definition
    with a written annotation come from the variables recorded while its
    constraint was built, and local definitions are among them. For any other name
    in `annotations` they are found by walking its annotation, and a name for
    which the walk finds none has no entry.
  - `typeIds`, the ids of the stamped node types, for writing the type table of
    the typed graph.
  - `stampWalked`, `stampSkipped` and `annWalked`, which are 0 unless `census` is
    true. They count the node types that have a solver variable, the node types
    that have none, and the annotations.

-}
typeCheckTyped :
    Src.Module
    -> Can.Module
    -> Bool
    ->
        Result
            E.Error
            { annotations : Dict.Dict Name (Can.Annotation Name)
            , interfaceAnnotations : Dict.Dict Name (Can.Annotation Name)
            , typedCanonical : TCan.Module
            , nodeTypes : TCan.ExprTypes
            , nodeVars : TCan.ExprVars
            , kernelEnv : KernelTypes.KernelTypeEnv
            , annotationVars : Dict.Dict Name Vars.Variable
            , allSchemeRoots : SolverRoots.AllSchemeRoots

            -- Three counts, all zero unless `census` is true
            , stampWalked : Int
            , stampSkipped : Int
            , annWalked : Int
            , typeIds : TypeIntern.TypeIds
            }
typeCheckTyped modul canonical census =
    let
        ioResult =
            TypeTyped.constrainWithIds canonical
                |> TypeCheck.andThen
                    (\( constraint, nodeVars, schemeBinderVars ) ->
                        Type.runWithIds constraint nodeVars
                            |> TypeCheck.map (\result -> ( result, schemeBinderVars ))
                    )
                |> TypeCheck.unsafePerformIO
    in
    case ioResult of
        ( Err errors, _ ) ->
            Err (E.BadTypes (Localizer.fromModule modul) errors)

        ( Ok { annotations, nodeTypes, nodeVars, solverState }, schemeBinderVars ) ->
            let
                solvedAnnotations : Dict.Dict Name (Can.Annotation Name)
                solvedAnnotations =
                    Dict.map (\_ entry -> entry.annotation) annotations

                rootedNodeVars =
                    SolverRoots.normalizeNodeVars solverState nodeVars

                rootedAnnotationVars =
                    SolverRoots.normalizeAnnotationVars solverState (Dict.map (\_ entry -> entry.var) annotations)

                annotatedSchemeRoots =
                    SolverRoots.normalizeAllSchemeRoots solverState schemeBinderVars

                inferredSchemeRoots =
                    Dict.foldl
                        (\defName entry acc ->
                            if Dict.member defName annotatedSchemeRoots then
                                acc

                            else
                                let
                                    roots =
                                        SolverRoots.extractBinderRootsFromInferred
                                            solverState
                                            entry.annotation
                                            entry.var
                                in
                                if Dict.isEmpty roots then
                                    acc

                                else
                                    Dict.insert defName roots acc
                        )
                        Dict.empty
                        annotations

                normalizedSchemeRoots =
                    Dict.foldl
                        (\defName roots acc -> Dict.insert defName roots acc)
                        annotatedSchemeRoots
                        inferredSchemeRoots

                postSolveResult =
                    PostSolve.postSolve solvedAnnotations canonical nodeTypes

                fixedNodeTypes =
                    postSolveResult.nodeTypes

                kernelEnv =
                    postSolveResult.kernelEnv

                -- Stamped here because `solverState` is not returned.
                ( stampedNodeTypes, typeIds ) =
                    SolverRoots.stampAndInternNodes solverState fixedNodeTypes rootedNodeVars

                -- Counted with the same condition as the stamping above.
                stampGuardCounts =
                    if census then
                        stampGuardGo 0 0 0

                    else
                        ( 0, 0 )

                nodeTypeCount : Int
                nodeTypeCount =
                    Array.length fixedNodeTypes

                stampGuardGo : Int -> Int -> Int -> ( Int, Int )
                stampGuardGo i walked skipped =
                    if i >= nodeTypeCount then
                        ( walked, skipped )

                    else
                        case Maybe.withDefault Nothing (Array.get i fixedNodeTypes) of
                            Nothing ->
                                stampGuardGo (i + 1) walked skipped

                            Just _ ->
                                case Maybe.withDefault Nothing (Array.get i rootedNodeVars) of
                                    Just _ ->
                                        stampGuardGo (i + 1) (walked + 1) skipped

                                    Nothing ->
                                        stampGuardGo (i + 1) walked (skipped + 1)

                -- `stampArrowRoots` resolves the variable to its root itself.
                stampedAnnotations =
                    Dict.map
                        (\_ entry -> SolverRoots.stampArrowRootsInAnnotation solverState entry.annotation entry.var)
                        annotations

                annWalkedCount =
                    if census then
                        Dict.size annotations

                    else
                        0
            in
            Ok
                { annotations = stampedAnnotations
                , interfaceAnnotations = solvedAnnotations
                , typedCanonical = TCanBuild.fromCanonical canonical stampedNodeTypes rootedNodeVars
                , nodeTypes = stampedNodeTypes
                , kernelEnv = kernelEnv
                , nodeVars = rootedNodeVars
                , annotationVars = rootedAnnotationVars
                , allSchemeRoots = normalizedSchemeRoots
                , stampWalked = Tuple.first stampGuardCounts
                , stampSkipped = Tuple.second stampGuardCounts
                , annWalked = annWalkedCount
                , typeIds = typeIds
                }


{-| Writes one `[stampguard]` line to standard error when `census` is true, with
the three counts from `typeCheckTyped` and the module name, and does nothing
otherwise.

A node type in `walked` had a solver variable to be stamped from. That does not
mean that all its arrows were stamped.

-}
emitStampGuard : Bool -> Name -> Int -> Int -> Int -> Task Never ()
emitStampGuard census modName walked skipped annW =
    if census then
        System.IO.writeLn System.IO.stderr
            ("[stampguard] walked="
                ++ String.fromInt walked
                ++ " skipped="
                ++ String.fromInt skipped
                ++ " annWalked="
                ++ String.fromInt annW
                ++ " module="
                ++ modName
            )

    else
        Task.succeed ()


{-| A task that tells whether the environment variable `ECO_STAMP_GUARD_CENSUS`
is `1`, `true` or `yes`.
-}
stampGuardEnabled : Task Never Bool
stampGuardEnabled =
    Utils.envLookupEnv "ECO_STAMP_GUARD_CENSUS"
        |> Task.map
            (\maybeVal ->
                case maybeVal of
                    Just v ->
                        v == "1" || v == "true" || v == "yes"

                    Nothing ->
                        False
            )


{-| Checks the pattern matches of `canonical` for missing and redundant
patterns, wrapping any errors in `E.BadPatterns`.
-}
nitpick : Can.Module -> Result E.Error ()
nitpick canonical =
    case PatternMatches.check canonical of
        Ok () ->
            Ok ()

        Err errors ->
            Err (E.BadPatterns errors)


{-| Runs the erased optimizer over `canonical`, wrapping any errors in
`E.BadMains`.
-}
optimize : Src.Module -> Dict.Dict Name.Name (Can.Annotation Name) -> ErasedNames.Env -> Can.Module -> Result E.Error Opt.LocalGraph
optimize modul annotations env canonical =
    case ReportingResult.run (Optimize.optimize annotations env canonical) of
        Ok localGraph ->
            Ok localGraph

        Err errors ->
            Err (E.BadMains (Localizer.fromModule modul) errors)


{-| Runs the typed optimizer over the typed canonical module and the solver
information copied out of the type check, wrapping any errors in `E.BadMains`.
-}
typedOptimizeFromTyped : Src.Module -> Dict.Dict Name.Name (Can.Annotation Name) -> TCan.ExprTypes -> TCan.ExprVars -> KernelTypes.KernelTypeEnv -> Dict.Dict Name.Name Vars.Variable -> SolverRoots.AllSchemeRoots -> TCan.Module -> Result E.Error (TOpt.LocalGraph Name)
typedOptimizeFromTyped modul annotations nodeTypes nodeVars kernelEnv annotationVars allSchemeRoots tcanModule =
    case
        TypedOptimize.optimizeTyped annotations nodeTypes nodeVars kernelEnv annotationVars allSchemeRoots tcanModule
            |> ReportingResult.run
    of
        Ok localGraph ->
            Ok localGraph

        Err errors ->
            Err (E.BadMains (Localizer.fromModule modul) errors)
