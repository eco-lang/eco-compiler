module Compiler.GenerateMlir.TablesRun exposing
    ( ofRegistry, AllFacts, Others
    , collect, signatures, constructors, constants, thunks, structReturn, paramSplit, hashed, listTemplates, inlineBodies, inlineBodiesFrom, bodyOf
    )

{-| Makes the tables that code generation reads (`Compiler.GenerateMlir.Context.Tables`) for a whole program.

Each table is made from the facts of all specializations (`Compiler.GenerateMlir.SpecFacts`), by SpecId. Which of them are
loaded is said once, where the facts are collected.

A build that makes a part of the program has the facts of its own specializations and of those others whose rows it read. Of all the others it has the
rows that every build reads of the whole program (`Others`). What code generation decides for a function with the help of others is made from these for all, and
a table of what only the facts have says of such a specialization that it is not loaded.

@docs ofRegistry, AllFacts, Others
@docs collect, signatures, constructors, constants, thunks, structReturn, paramSplit, hashed, listTemplates, inlineBodies, inlineBodiesFrom, bodyOf

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.Facts.Rows as Rows
import Compiler.GenerateMlir.ConstThunksRun as ConstThunksRun
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpineRun as HashedSpineRun
import Compiler.GenerateMlir.ParamSplitRun as ParamSplitRun
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.GenerateMlir.StructReturnRun as StructReturnRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.ListTemplateRun as ListTemplateRun
import Data.BitSet as BitSet exposing (BitSet)
import Dict


{-| Returns the tables with what the registry of a program says: the global and the symbol of each
specialization. The other tables have nothing loaded, and closures have no stable names.
-}
ofRegistry : Mono.SpecializationRegistry -> Ctx.Tables
ofRegistry registry =
    { globals = Reads.fromRegistry registry "global" (Registry.globals registry)
    , symbols = Reads.fromRegistry registry "symbol" (StableNames.symbolsOf registry)
    , signatures = Reads.noneLoaded "signature"
    , constructors = Reads.noneLoaded "constructor"
    , constants = Reads.noneLoaded "constant"
    , structReturn = Reads.noneLoaded "struct-return worker"
    , paramSplit = Reads.noneLoaded "parameter-split worker"
    , hashed = Reads.noneLoaded "hashed worker"
    , listTemplates = Reads.noneLoaded "list template"
    , inlineBodies = Reads.noneLoaded "copyable body"
    , lambdaSymbols = Nothing
    }


{-| The facts of the specializations, by SpecId, and which specializations are loaded. `others` is there in a build that has the facts of a part of the
program only.
-}
type alias AllFacts =
    { loaded : Reads.Loaded
    , bySpec : Array (Maybe SpecFacts.Facts)
    , others : Maybe Others
    }


{-| What a build that has the facts of a part of the program knows of the rest.

  - `known` says of a specialization that `bySpec` says all there is of it: it has its facts, or the final program has no such specialization.
  - `chain` has the row of every specialization of the final program whose facts are not there, if it has one (`Compiler.Facts.Rows.ChainRow`), and
    `arities` the number of its parameters.

-}
type alias Others =
    { known : Mono.SpecId -> Bool
    , chain : Array (Maybe Rows.ChainRow)
    , arities : Array (Maybe Int)
    }


{-| Returns the facts of each node of a graph, of which `loaded` is loaded.
-}
collect : Reads.Loaded -> Config.EcoConfig -> Mono.MonoGraph -> AllFacts
collect loaded config (Mono.MonoGraph { nodes, ctorShapes }) =
    { loaded = loaded, bySpec = Array.map (Maybe.map (SpecFacts.factsOfNode config ctorShapes)) nodes, others = Nothing }


{-| Returns the table with the name `name` of what `f` finds in the facts of each specialization. Of one whose facts are not there and may be in
another part of the program, it says that it is not loaded.
-}
tableOf : String -> (SpecFacts.Facts -> Maybe a) -> AllFacts -> Reads.SpecTable a
tableOf name f { loaded, bySpec, others } =
    case others of
        Nothing ->
            Reads.fromAll loaded name (Array.map (Maybe.andThen f) bySpec)

        Just rest ->
            Reads.fromAnswers name
                (Array.indexedMap
                    (\specId maybeFacts ->
                        case maybeFacts of
                            Just own ->
                                answerOf (f own)

                            Nothing ->
                                if rest.known specId then
                                    Reads.Absent

                                else
                                    Reads.notLoadedSpec name specId
                    )
                    bySpec
                )


answerOf : Maybe a -> Reads.Read a
answerOf found =
    case found of
        Just a ->
            Reads.Known a

        Nothing ->
            Reads.Absent


{-| Returns for each specialization what `ofFacts` finds in its facts, or `ofChain` in its row when only that is there.
-}
ofAll : (SpecFacts.Facts -> Maybe a) -> (Rows.ChainRow -> Maybe a) -> AllFacts -> Array (Maybe a)
ofAll ofFacts ofChain { bySpec, others } =
    case others of
        Nothing ->
            Array.map (Maybe.andThen ofFacts) bySpec

        Just rest ->
            Array.indexedMap
                (\specId maybeFacts ->
                    case maybeFacts of
                        Just own ->
                            ofFacts own

                        Nothing ->
                            Array.get specId rest.chain |> Maybe.andThen identity |> Maybe.andThen ofChain
                )
                bySpec


{-| Returns the table with the name `name` of something that is known of every specialization of the program, also where only its row is there.
-}
wholeOf : String -> (SpecFacts.Facts -> Maybe a) -> (Rows.ChainRow -> Maybe a) -> AllFacts -> Reads.SpecTable a
wholeOf name ofFacts ofChain facts =
    Reads.fromAll facts.loaded name (ofAll ofFacts ofChain facts)


{-| Returns the signatures.
-}
signatures : AllFacts -> Reads.SpecTable Ctx.FuncSignature
signatures =
    tableOf "signature" (\f -> Just f.signature)


{-| Returns the shapes of the constructors.
-}
constructors : AllFacts -> Reads.SpecTable Mono.CtorShape
constructors =
    wholeOf "constructor" SpecFacts.shapeOf SpecFacts.shapeOf


{-| Returns what a reference to a value emits in place of a call (`Compiler.GenerateMlir.Context.Arity0Ref`), given
the constant thunks. A constructor that has a constant is none of these. The body of a constant thunk is in its facts only.
-}
constants : Mono.MonoGraph -> BitSet -> AllFacts -> Reads.SpecTable Ctx.Arity0Ref
constants (Mono.MonoGraph { repr }) constantThunks { loaded, bySpec, others } =
    let
        ofFacts : Mono.SpecId -> SpecFacts.Facts -> Maybe Ctx.Arity0Ref
        ofFacts specId f =
            case SpecFacts.constantOf repr.nullable f of
                Just constant ->
                    Just constant

                Nothing ->
                    if BitSet.member specId constantThunks then
                        Maybe.map (\thunk -> Ctx.ConstThunkRef thunk.body) f.thunk

                    else
                        Nothing
    in
    case others of
        Nothing ->
            Array.indexedMap (\specId -> Maybe.andThen (ofFacts specId)) bySpec
                |> Reads.fromAll loaded "constant"

        Just rest ->
            Reads.fromAnswers "constant"
                (Array.indexedMap
                    (\specId maybeFacts ->
                        case maybeFacts of
                            Just f ->
                                answerOf (ofFacts specId f)

                            Nothing ->
                                if rest.known specId then
                                    Reads.Absent

                                else
                                    case Array.get specId rest.chain |> Maybe.andThen identity |> Maybe.andThen (SpecFacts.constantOf repr.nullable) of
                                        Just constant ->
                                            Reads.Known constant

                                        Nothing ->
                                            if BitSet.member specId constantThunks then
                                                Reads.notLoadedSpec "constant" specId

                                            else
                                                Reads.Absent
                    )
                    bySpec
                )


{-| Returns the constant thunks (`Compiler.GenerateMlir.ConstThunksRun`), and what they are decided from.
-}
thunks : Mono.MonoGraph -> AllFacts -> ( BitSet, ConstThunksRun.Program )
thunks (Mono.MonoGraph { registry, main }) facts =
    let
        (Mono.StaticMain mainSpec) =
            main

        arities : Array (Maybe Int)
        arities =
            case facts.others of
                Nothing ->
                    Array.map (Maybe.map (\f -> List.length f.signature.paramTypes)) facts.bySpec

                Just rest ->
                    Array.indexedMap
                        (\specId maybeFacts ->
                            case maybeFacts of
                                Just f ->
                                    Just (List.length f.signature.paramTypes)

                                Nothing ->
                                    Array.get specId rest.arities |> Maybe.andThen identity
                        )
                        facts.bySpec

        program : ConstThunksRun.Program
        program =
            { globals = Reads.fromRegistry registry "global" (Registry.globals registry)
            , arities = Reads.fromAll facts.loaded "signature" arities
            , constants =
                wholeOf "constant constructor"
                    (\f ->
                        if SpecFacts.isConstant f then
                            Just ()

                        else
                            Nothing
                    )
                    (\row ->
                        if SpecFacts.isConstant row then
                            Just ()

                        else
                            Nothing
                    )
                    facts
            , main = mainSpec
            }
    in
    ( ConstThunksRun.decide program (wholeOf "constant thunk" (\f -> Maybe.map .asks f.thunk) .thunk facts), program )


{-| Returns the functions with a `$sret` worker.
-}
structReturn : Config.EcoConfig -> Reads.SpecTable Mono.CtorShape -> AllFacts -> Reads.SpecTable Ctx.SretInfo
structReturn config shapes facts =
    StructReturnRun.promoted config shapes (wholeOf "struct-return worker" .structReturn .structReturn facts)


{-| Returns the functions with a `$psplit` worker.
-}
paramSplit : AllFacts -> Reads.SpecTable Ctx.PsplitInfo
paramSplit facts =
    ParamSplitRun.promoted (wholeOf "parameter-split worker" .paramSplit .paramSplit facts)


{-| Returns the functions with a `$hashed` worker.
-}
hashed : Config.EcoConfig -> Reads.SpecTable Mono.CtorShape -> AllFacts -> HashedSpineRun.Promotion
hashed config shapes facts =
    HashedSpineRun.promote config shapes (wholeOf "hashed worker" .hashed .hashed facts)


{-| Returns the `List` functions that become one op.
-}
listTemplates : Mono.MonoGraph -> AllFacts -> Reads.SpecTable ListTemplate.Info
listTemplates graph facts =
    ListTemplate.templates (ListTemplateRun.tablesOf facts.loaded graph (ofAll .listTemplate .listTemplate facts))


{-| Returns the parameters and the body of each function that the fusion of bytes encoders may look into. Which functions are
recursive is found from the calls of the whole program.
-}
inlineBodies : Mono.MonoGraph -> AllFacts -> Reads.SpecTable ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
inlineBodies graph facts =
    inlineBodiesFrom (Array.indexedMap (\specId -> Maybe.map (bodyOf graph specId)) facts.bySpec) graph facts


{-| Returns the parameters and the body of a specialization of the graph that has these facts, if it is small enough to be copied.
-}
bodyOf : Mono.MonoGraph -> Int -> SpecFacts.Facts -> Maybe ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
bodyOf (Mono.MonoGraph { nodes }) specId own =
    if own.copyable then
        Array.get specId nodes
            |> Maybe.andThen identity
            |> Maybe.andThen InlineSimplify.getInlinableBody
            |> Maybe.map (\( params, body, _ ) -> ( params, body ))

    else
        Nothing


{-| Returns the same, given for each node the parameters and the body if it is small enough.
-}
inlineBodiesFrom : Array (Maybe (Maybe ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr ))) -> Mono.MonoGraph -> AllFacts -> Reads.SpecTable ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
inlineBodiesFrom given graph facts =
    let
        bodies =
            InlineRun.copyableBodies given graph
    in
    case facts.others of
        Nothing ->
            Reads.fromSome (Reads.wholeOnly facts.loaded) "copyable body" (\specId -> Dict.get specId bodies)

        Just rest ->
            -- Whether another specialization has a body to copy is in its facts.
            Reads.fromAnswers "copyable body"
                (Array.indexedMap
                    (\specId maybeFacts ->
                        if maybeFacts /= Nothing || rest.known specId then
                            answerOf (Dict.get specId bodies)

                        else
                            Reads.notLoadedSpec "copyable body" specId
                    )
                    facts.bySpec
                )
