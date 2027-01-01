module Compiler.PreMono.EntryPrep exposing
    ( Assigned, Flags(..), FlagsInit, assignIn, assignInBeside, assignMoreIn
    , flagsDecoderName, findEntryPointId, findEntryPointIn, findNodeAnnotationType
    )

{-| Monomorphization starts from a typed graph in which every type variable,
lambda and arrow has a program-wide id, and from what the entry point's flags
are. This module produces both, in one place for every monomorphization engine.

There are three cases (`Flags`). A `Platform.Program flags model msg` entry
takes its flags from the host, as a value of type `flags`, which the
monomorphizers read from the entry's own type. A program whose flags are
eco/system's `Environment` takes none from the host: the runtime builds the
`Environment` by calling `System.environmentInit` with `()`. Any other entry has
no flags.

`assignIn` turns a `TOpt.GlobalGraph SharedType.Var` into an `Assigned` value in two
steps. First, for an `Environment` program only, it adds the _flags init_: a
synthetic `Define` named `flagsDecoderName` (`main$flagsDecoder`) in the
entry's home module, whose body is a reference to `System.environmentInit`.
Then it runs `AssignMVarIds.assignIds`, whose module docstring describes the
ids. The node is built with names and so is inserted before the ids are
assigned.

Before the assignment a type in the graph may be marked as shared
(`Compiler.IR.Typed.SharedType`), so the entry's type is expanded before it is
looked at.

The entry is the `Define` or `TrackedDefine` with a given name in a given root
module. An entry of another kind, such as one in a recursive group, is not found.
`findEntryPointId` and `findNodeAnnotationType` look up the entry and a node's
annotation, in a graph from before or after the assignment.

@docs Assigned, Flags, FlagsInit, assignIn, assignInBeside, assignMoreIn
@docs flagsDecoderName, findEntryPointId, findEntryPointIn, findNodeAnnotationType

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Type
import Compiler.IR.Runtime.EcoEnvironment as EcoEnvironment
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Data.Map as DMap
import Data.Set as EverySet


{-| A typed graph after id assignment, with the id supplies as the assignment left
them, the entry's flags, and the root module the entry is looked up in.

The type variables, lambdas and arrows of `graph` have ids drawn from `mvarState`.
A pass that creates or copies a node must take new ids from it, as
`Compiler.PreMono.Fresh` does, and keep the state that results with the graph.

-}
type alias Assigned =
    { graph : TOpt.GlobalGraph TypeIds.MVarId
    , flags : Flags
    , mvarState : AssignMVarIds.GlobalMVarState
    , entryHome : ModuleName.Canonical
    }


{-| What a program's flags are.

`FlagsFromHost` is a `Program` whose flags the host gives as a value of the
flags type, the first type argument of the entry's `Program` type.
`FlagsEnvironment` is a `Program` whose flags are eco/system's `Environment`,
which the runtime builds by calling the flags init with `()`. `NoFlags` is any
other entry, and the case where no entry was found.

-}
type Flags
    = FlagsFromHost
    | FlagsEnvironment FlagsInit
    | NoFlags


{-| The synthetic flags-init global and its annotation type, `() -> Environment`,
after id assignment.
-}
type alias FlagsInit =
    { global : TOpt.Global
    , tipe : Can.Type TypeIds.MVarId
    }


{-| Returns the `Assigned` form of `graph`: the flags of the entry named
`entryPointName` in module `entryHome` are classified, the flags init node is
inserted for an `Environment` program, then ids are assigned. The result keeps
`entryHome`, but not `entryPointName`.

The pair is passed to `AssignMVarIds.assignIds` as its `useSolverRoots` and
`censusOn` arguments.

-}
assignIn : ( Bool, Bool ) -> ModuleName.Canonical -> Name -> TOpt.GlobalGraph SharedType.Var -> Assigned
assignIn how entryHome entryPointName graph =
    (assignInBeside how entryHome entryPointName DMap.empty graph).assigned


{-| Does what `assignIn` does for a program without the bodies of the definitions in `outside`,
which are returned with their ids. The entry may be one of them.
-}
assignInBeside :
    ( Bool, Bool )
    -> ModuleName.Canonical
    -> Name
    -> AssignMVarIds.Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> { assigned : Assigned, outside : AssignMVarIds.Outside TypeIds.MVarId }
assignInBeside ( useSolverRoots, censusOn ) entryHome entryPointName outside graph =
    let
        ( graphWithFlags, flagsKind ) =
            insertFlagsInitNode entryHome entryPointName outside graph

        done : { graph : TOpt.GlobalGraph TypeIds.MVarId, outside : AssignMVarIds.Outside TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState }
        done =
            AssignMVarIds.assignBeside useSolverRoots censusOn outside graphWithFlags

        assignedNodes : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
        assignedNodes =
            case done.graph of
                TOpt.GlobalGraph nodes _ _ _ ->
                    nodes
    in
    { outside = done.outside
    , assigned = assignedWith entryHome flagsKind assignedNodes done
    }


{-| Gives ids to the modules for which `isWanted` holds, of a program of which the others have theirs
(`AssignMVarIds.assignMore`). `outside` and the graph are those of `assignInBeside`, with the bodies of these modules. Only
these modules are in the graph that is returned.
-}
assignMoreIn :
    AssignMVarIds.Numbering
    -> ( Bool, Bool )
    -> ModuleName.Canonical
    -> Name
    -> (TOpt.Global -> Bool)
    -> AssignMVarIds.Outside SharedType.Var
    -> TOpt.GlobalGraph SharedType.Var
    -> ( TOpt.GlobalGraph TypeIds.MVarId, AssignMVarIds.GlobalMVarState )
assignMoreIn numbering ( useSolverRoots, censusOn ) entryHome entryPointName isWanted outside graph =
    case insertFlagsInitNode entryHome entryPointName outside graph of
        ( TOpt.GlobalGraph nodes fields annotations roots, _ ) ->
            AssignMVarIds.assignMore numbering
                useSolverRoots
                censusOn
                (TOpt.GlobalGraph (DMap.filter (\g _ -> isWanted g) nodes) fields (DMap.filter (\g _ -> isWanted g) annotations) roots)


assignedWith : ModuleName.Canonical -> FlagsKind -> DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId) -> { a | graph : TOpt.GlobalGraph TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState } -> Assigned
assignedWith entryHome flagsKind assignedNodes done =
    { graph = done.graph
    , flags =
        case flagsKind of
            Host ->
                FlagsFromHost

            Environment global ->
                case findNodeAnnotationType global assignedNodes of
                    Just tipe ->
                        FlagsEnvironment (FlagsInit global tipe)

                    Nothing ->
                        NoFlags

            None ->
                NoFlags
    , mvarState = done.state
    , entryHome = entryHome
    }


{-| The name of the synthetic flags-init global. The `$` cannot appear in an
Elm identifier, so the name cannot collide with a user definition.
-}
flagsDecoderName : Name
flagsDecoderName =
    "main$flagsDecoder"


{-| The kind of flags an entry takes, found before ids are assigned: `Host`,
`Environment` with the global of the inserted flags-init node, or `None`.
-}
type FlagsKind
    = Host
    | Environment TOpt.Global
    | None


{-| Returns the graph, with a flags-init node added for an `Environment` program,
and the kind of the entry's flags, as `classifyFlags` decides for the entry named
`entryPointName`; a missing entry has `None`.

The entry is the `Define` or `TrackedDefine` with that name in `entryHome`, or the definition in
`outside`.

-}
insertFlagsInitNode : ModuleName.Canonical -> Name -> AssignMVarIds.Outside SharedType.Var -> TOpt.GlobalGraph SharedType.Var -> ( TOpt.GlobalGraph SharedType.Var, FlagsKind )
insertFlagsInitNode entryHome entryPointName outside ((TOpt.GlobalGraph nodes _ _ _) as graph) =
    case findEntryPointIn entryHome entryPointName outside nodes of
        Nothing ->
            ( graph, None )

        Just ( _, tipe ) ->
            classifyFlags entryHome (SharedType.expand tipe) graph


{-| Classifies the flags of an entry in `home` of type `tipe`.

The type is deep-dealiased. A `Platform.Program flags model msg` whose flags
are `System.Environment`, as `EcoEnvironment.isEnvironmentFlags` decides on the
type as written, gets a `Define` of type `() -> flags` under `flagsDecoderName`
in `home`, whose body is a reference to `System.environmentInit`, and is
`Environment`. Any other `Program` is `Host`, and any other type `None`.

-}
classifyFlags : ModuleName.Canonical -> Can.Type Name -> TOpt.GlobalGraph SharedType.Var -> ( TOpt.GlobalGraph SharedType.Var, FlagsKind )
classifyFlags home tipe ((TOpt.GlobalGraph nodes fields annots roots) as graph) =
    case Type.deepDealias tipe of
        Can.TType hm nm [ flagsType, _, _ ] ->
            if hm == ModuleName.platform && nm == Name.program then
                if EcoEnvironment.isEnvironmentFlags tipe then
                    let
                        initMeta : TOpt.Meta SharedType.Var
                        initMeta =
                            { tipe = SharedType.fromNames (Can.tLambda Can.TUnit flagsType), tvar = Nothing }

                        environmentInit : TOpt.Global
                        environmentInit =
                            TOpt.Global EcoEnvironment.systemHome EcoEnvironment.environmentInitName

                        initGlobal : TOpt.Global
                        initGlobal =
                            TOpt.Global home flagsDecoderName

                        node : TOpt.Node SharedType.Var
                        node =
                            TOpt.Define (TOpt.VarGlobal A.zero environmentInit initMeta)
                                (EverySet.insert TOpt.toComparableGlobal environmentInit EverySet.empty)
                                initMeta
                    in
                    ( TOpt.GlobalGraph (DMap.insert TOpt.toComparableGlobal initGlobal node nodes) fields annots roots
                    , Environment initGlobal
                    )

                else
                    ( graph, Host )

            else
                ( graph, None )

        _ ->
            ( graph, None )


{-| Returns the global and annotation type of the entry: the `Define` or
`TrackedDefine` named `entryPointName` in module `entryHome`, or `Nothing`.
-}
findEntryPointId : ModuleName.Canonical -> Name -> DMap.Dict String TOpt.Global (TOpt.Node id) -> Maybe ( TOpt.Global, Can.Type id )
findEntryPointId entryHome entryPointName nodes =
    let
        global =
            TOpt.Global entryHome entryPointName
    in
    Maybe.map (Tuple.pair global) (findNodeAnnotationType global nodes)


{-| `findEntryPointId` for a program without the bodies of the definitions in `outside`, of which the entry may be one.
-}
findEntryPointIn : ModuleName.Canonical -> Name -> AssignMVarIds.Outside id -> DMap.Dict String TOpt.Global (TOpt.Node id) -> Maybe ( TOpt.Global, Can.Type id )
findEntryPointIn entryHome entryPointName outside nodes =
    case DMap.get TOpt.toComparableGlobal (TOpt.Global entryHome entryPointName) outside of
        Just (Stub.Body definition) ->
            Just ( TOpt.Global entryHome entryPointName, definition.tipe )

        _ ->
            findEntryPointId entryHome entryPointName nodes


{-| Returns the annotation type of the node at `global` when it is a `Define` or
`TrackedDefine`, and `Nothing` for any other node or a missing one.
-}
findNodeAnnotationType : TOpt.Global -> DMap.Dict String TOpt.Global (TOpt.Node id) -> Maybe (Can.Type id)
findNodeAnnotationType global nodes =
    case DMap.get TOpt.toComparableGlobal global nodes of
        Just (TOpt.Define _ _ meta) ->
            Just meta.tipe

        Just (TOpt.TrackedDefine _ _ _ meta) ->
            Just meta.tipe

        _ ->
            Nothing
