module Compiler.Pipeline.Bodies exposing
    ( Program, Decoded, Rows, After, More
    , Stubs, noModules, withModule, programOf, possibleFor
    , prepare, decodeWith
    , solverInput
    )

{-| The passes before the monomorphizer on the bodies that a build needs, and no others.

A build that follows an edit has the stub of every module (`Compiler.IR.Typed.Stub`), and of most of
them it never looks at a body. What it needs to know of those bodies after the passes is in the
definitions file of the last build (`Compiler.Monomorphize.Solver.DefFacts`). This module finds out
for which modules that file still holds, and has the bodies of the others decoded.


# When the file holds for a module

Its artefact has to be the one that the file was made from, and what the passes read of other modules
has to be what it was (`DefFacts.readsOf`). The second is known only after the passes, as it has the
number of parameters that a definition of another module gets by them. So they run first on the modules
that changed, with the stored numbers of all others; then a module for which the second does not hold is
decoded too, and the passes run again, until there is none.

At the end every module that is not decoded reads what it read when its numbers were stored. No module
imports itself through others, so by induction over the imports the stored numbers are those that the
bodies would give. A module for which that induction fails, one in a circle, has no artefact in the file
and is always decoded.

@docs Program, Decoded, Rows, After, More


# A program from the files of its modules

@docs Stubs, noModules, withModule, programOf, possibleFor


# Decoding

@docs prepare, decodeWith


# For the solver

@docs solverInput

-}

import Bytes exposing (Bytes)
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.ModuleFile as ModuleFile
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Data.Map as DMap
import Dict exposing (Dict)
import System.Crash exposing (crash)


{-| A program as its stubs have it, and a way to its bodies.

  - `whole`: every node that a stub has whole, and all annotations with their scheme roots.
  - `outside`: every other definition, as its stub has it.
  - `bodies`: the nodes with a body of a module, by `DefFacts.moduleKey`, or `Nothing` if they cannot
    be read.

-}
type alias Program =
    { config : Config.EcoConfig
    , rootHome : ModuleName.Canonical
    , whole : TOpt.GlobalGraph SharedType.Var
    , outside : AssignMVarIds.Outside SharedType.Var
    , bodies : String -> Maybe (List ( TOpt.Global, TOpt.Node SharedType.Var ))
    }


{-| A program of which the files of some modules are opened (`Compiler.IR.Typed.ModuleFile`) and their stubs read. `whole` and `outside` are as in
`Program`, `env` has the types that the modules declare, and `debug` the modules that use `Debug`.
-}
type alias Stubs =
    { whole : TOpt.GlobalGraph SharedType.Var
    , outside : AssignMVarIds.Outside SharedType.Var
    , env : TypeEnv.GlobalTypeEnv
    , files : Dict String Opened
    , debug : List ModuleName.Canonical
    }


{-| A module's file, with the names of its definitions whose bodies are not in the stub.
-}
type alias Opened =
    { home : ModuleName.Canonical
    , file : ModuleFile.Opened
    , names : List Name
    }


{-| Starts from a program that is there whole, that of the packages.
-}
noModules : TOpt.GlobalGraph SharedType.Var -> TypeEnv.GlobalTypeEnv -> Stubs
noModules graph env =
    { whole = graph, outside = DMap.empty, env = env, files = Dict.empty, debug = [] }


{-| Adds a module from its file, as `Builder.GraphAssembly.addTypedLocalGraph` adds its graph. `Nothing` is for a file whose stub cannot be read.
-}
withModule : ModuleFile.Opened -> Stubs -> Maybe ( ModuleName.Canonical, Stubs )
withModule file stubs =
    ModuleFile.stub ModuleFile.shared file
        |> Maybe.map
            (\stub ->
                let
                    home : ModuleName.Canonical
                    home =
                        stub.env.home

                    insert : Name -> a -> DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a
                    insert name =
                        DMap.insert TOpt.toComparableGlobal (TOpt.Global home name)

                    (TOpt.GlobalGraph nodes0 fields annotations0 roots0) =
                        stubs.whole

                    add : Name -> Stub.Entry SharedType.Var -> Adding -> Adding
                    add name entry acc =
                        let
                            annotations : DMap.Dict String TOpt.Global (Can.Annotation SharedType.Var)
                            annotations =
                                entry.annotation |> Maybe.map (\a -> insert name a acc.annotations) |> Maybe.withDefault acc.annotations

                            roots : TOpt.SchemeRootsByGlobal
                            roots =
                                entry.roots |> Maybe.map (\r -> insert name r acc.roots) |> Maybe.withDefault acc.roots
                        in
                        case entry.shape of
                            Stub.Whole node ->
                                { acc | nodes = insert name node acc.nodes, annotations = annotations, roots = roots }

                            shape ->
                                { acc | outside = insert name shape acc.outside, names = name :: acc.names, annotations = annotations, roots = roots }

                    added : Adding
                    added =
                        Dict.foldl add { nodes = nodes0, outside = stubs.outside, annotations = annotations0, roots = roots0, names = [] } stub.globals
                in
                ( home
                , { whole = TOpt.GlobalGraph added.nodes fields added.annotations added.roots
                  , outside = added.outside
                  , env = DMap.insert ModuleName.toComparableCanonical home stub.env stubs.env
                  , files = Dict.insert (DefFacts.moduleKey home) { home = home, file = file, names = List.reverse added.names } stubs.files
                  , debug =
                        if stub.usesDebug then
                            home :: stubs.debug

                        else
                            stubs.debug
                  }
                )
            )


type alias Adding =
    { nodes : DMap.Dict String TOpt.Global (TOpt.Node SharedType.Var)
    , outside : AssignMVarIds.Outside SharedType.Var
    , annotations : DMap.Dict String TOpt.Global (Can.Annotation SharedType.Var)
    , roots : TOpt.SchemeRootsByGlobal
    , names : List Name
    }


{-| The program for `prepare`, whose entry is in `rootHome`.
-}
programOf : Config.EcoConfig -> ModuleName.Canonical -> Stubs -> Program
programOf config rootHome stubs =
    { config = config
    , rootHome = rootHome
    , whole = stubs.whole
    , outside = stubs.outside
    , bodies =
        \key ->
            case Dict.get key stubs.files of
                Nothing ->
                    -- A module of a package: all of it is in `whole`.
                    Just []

                Just opened ->
                    ModuleFile.node ModuleFile.shared opened.file
                        |> Maybe.andThen
                            (\nodeNamed ->
                                List.foldr
                                    (\name -> Maybe.map2 (\node acc -> ( TOpt.Global opened.home name, node ) :: acc) (nodeNamed name))
                                    (Just [])
                                    opened.names
                            )
    }


{-| Tells whether a build with these settings can leave bodies where they are. It cannot if a step reads every body: a report or a check of the
passes or of the solver does, and so does the inliner before the monomorphizer. Nor can it without `inline.etaExpand`: the pass predicts no
number of parameters then, and the passes need one for each definition whose body is not there.
-}
possibleFor : Config.EcoConfig -> Bool
possibleFor config =
    config.mono.engine
        == Config.EngineSolver
        && config.inline.etaExpand
        && not (config.inline.preMono || config.inline.report || config.mono.validate || config.mono.lss.report)
        && not (config.test.stubCheck || config.test.staleCheck || config.test.shuffleSolver)
        && (config.test.loopCheck == 0)
        && (config.test.inject == 0)


{-| What the definitions file has of the modules, and their artefacts in this build.
-}
type alias Rows =
    { rows : Dict String DefFacts.ModuleRow
    , artefact : String -> String
    }


{-| The program after the passes with the bodies of `modules` and without those of all others. `runs` is how often the passes ran.

`after` has the predicted numbers of parameters of every module, those of the decoded ones as they
are now. `more` is given it, since to it these modules are others.

-}
type alias Decoded =
    { program : Steps.PreMonoWithout
    , modules : Dict String ()
    , after : After
    , runs : Int
    }


{-| The number of parameters that the η-expansion predicts for each definition of which its stub does not say it, by module and name (`DefFacts.Beside`).
-}
type alias After =
    Dict String (Dict String Int)


{-| Decodes the modules for which the definitions file does not hold, and runs the passes on them.
The error names a module whose bodies cannot be read, or a definition of which nothing says how many
parameters it has.
-}
prepare : Rows -> Program -> Result String Decoded
prepare given program =
    let
        homesOf : DMap.Dict String TOpt.Global a -> Dict String () -> Dict String ()
        homesOf table found =
            DMap.foldl (\(TOpt.Global home _) _ acc -> Dict.insert (DefFacts.moduleKey home) () acc) found table

        homes : Dict String ()
        homes =
            Dict.empty |> homesOf program.outside |> homesOf (nodesOf program.whole)

        -- The file may have modules that the program no longer has.
        rows : Dict String DefFacts.ModuleRow
        rows =
            Dict.filter (\key _ -> Dict.member key homes) given.rows

        holdsFor : String -> Bool
        holdsFor key =
            case Dict.get key given.rows of
                Just row ->
                    row.artefact /= "" && row.artefact == given.artefact key

                Nothing ->
                    False
    in
    prepareFrom 1 rows program Dict.empty (Dict.filter (\key () -> not (holdsFor key)) homes) program.whole


{-| Runs the passes on `decoded` and on the modules `next`, and again with more modules until there is none for which the file does not hold.
`graph` has the bodies of `decoded`, so that no module is decoded twice.
-}
prepareFrom : Int -> Dict String DefFacts.ModuleRow -> Program -> Dict String () -> Dict String () -> TOpt.GlobalGraph SharedType.Var -> Result String Decoded
prepareFrom runs rows program decoded next graph =
    let
        modules : Dict String ()
        modules =
            Dict.union next decoded

        stored : After
        stored =
            Dict.map (\_ row -> Dict.fromList row.beside.after) rows
    in
    case withBodiesOf program next graph |> Result.andThen (\g -> passesOn stored program modules g |> Result.map (Tuple.pair g)) of
        Err e ->
            Err e

        Ok ( graph1, done ) ->
            let
                -- No body is decoded for this: an alias is whole in its stub.
                before : DefFacts.Before {}
                before =
                    { node = \g -> DMap.get TOpt.toComparableGlobal g (nodesOf done.prepared.graph)
                    , eta = Maybe.withDefault (\_ -> []) done.passed.etaFacts
                    }

                others : Dict String ()
                others =
                    Dict.foldl
                        (\key row acc ->
                            if Dict.member key modules || DefFacts.readsOf before row.foreign == row.beside.reads then
                                acc

                            else
                                Dict.insert key () acc
                        )
                        Dict.empty
                        rows
            in
            if Dict.isEmpty others then
                Ok { program = done, modules = modules, after = Dict.union (afterNow before modules done) stored, runs = runs }

            else
                prepareFrom (runs + 1) rows program modules others graph1


afterNow : DefFacts.Before a -> Dict String () -> Steps.PreMonoWithout -> After
afterNow before modules done =
    DMap.foldl
        (\((TOpt.Global home _) as g) _ acc ->
            let
                key : String
                key =
                    DefFacts.moduleKey home
            in
            if Dict.member key modules then
                Dict.update key (Maybe.withDefault [] >> (::) g >> Just) acc

            else
                acc
        )
        (Dict.map (\_ () -> []) modules)
        (nodesOf done.prepared.graph)
        |> Dict.map (\_ globals -> Dict.fromList (DefFacts.afterFor before globals))


nodesOf : TOpt.GlobalGraph id -> DMap.Dict String TOpt.Global (TOpt.Node id)
nodesOf (TOpt.GlobalGraph nodes _ _ _) =
    nodes


{-| Returns what the solver needs beside the decoded part of the program: what it has of the modules that are not
decoded, with a way to decode them, and the source of the definitions file, whose bytes are `definitions`.

The solver stops the compiler if a module cannot be decoded then, since `prepare` has run on the same bytes.

-}
solverInput : Maybe Bytes -> Rows -> Program -> Decoded -> { without : Engine.Without, definitions : Maybe DefFacts.Source }
solverInput definitions given program decoded =
    let
        numbering : AssignMVarIds.Numbering
        numbering =
            AssignMVarIds.numbering decoded.program.passed.assigned.mvarState

        eta : TOpt.Global -> List Int
        eta =
            Maybe.withDefault (\_ -> []) decoded.program.passed.etaFacts

        unpredicted : Dict String (Dict String Int)
        unpredicted =
            Dict.diff given.rows decoded.modules |> Dict.map (\_ row -> Dict.fromList row.beside.parameters)

        -- A stub has the number of parameters that is written, and the solver reads the one after the passes.
        expanded : TOpt.Global -> Stub.Callee -> Stub.Callee
        expanded ((TOpt.Global home _) as g) callee =
            { callee | arity = DefFacts.told { eta = eta } (Dict.get (DefFacts.moduleKey home) unpredicted |> Maybe.withDefault Dict.empty) g callee.arity }

        shapeNow : TOpt.Global -> Stub.Shape id -> Stub.Shape id
        shapeNow ((TOpt.Global home _) as g) shape =
            case shape of
                Stub.Body definition ->
                    Stub.Body { definition | callee = expanded g definition.callee }

                Stub.Group cycle ->
                    Stub.Group { cycle | functions = List.map (\member -> { member | callee = expanded (TOpt.Global home member.name) member.callee }) cycle.functions }

                Stub.Whole _ ->
                    shape

        lambdas : { places : Dict Int String, free : Dict Int (List String) }
        lambdas =
            Dict.diff given.rows decoded.modules |> Dict.values |> DefFacts.lambdasIn numbering

        -- The solver names modules as the ids are given to them.
        keys : Dict String String
        keys =
            DMap.foldl
                (\(TOpt.Global home _) _ -> Dict.insert (ModuleName.toComparableCanonical home) (DefFacts.moduleKey home))
                Dict.empty
                decoded.program.outside

        decodeModules : Dict String () -> Result String More
        decodeModules =
            decodeWith program decoded

        decode : Dict String () -> Engine.DecodedBodies
        decode names =
            let
                modules : Dict String ()
                modules =
                    Dict.foldl (\name () -> Dict.insert (Maybe.withDefault name (Dict.get name keys)) ()) Dict.empty names

            in
            case decodeModules modules of
                Ok part ->
                    { before = DMap.foldl (\g node -> Dict.insert (BodyHash.globalName g) node) Dict.empty part.before
                    , after = DMap.toList part.after
                    , classes = part.classes
                    }

                Err message ->
                    crash ("bodies on demand: " ++ message)

        before : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
        before =
            nodesOf decoded.program.prepared.graph
    in
    { without =
        { outside = DMap.map shapeNow decoded.program.outside
        , holders = lambdas.places
        , freeLocals = lambdas.free
        , decode = decode
        }
    , definitions =
        Just
            { artefact = given.artefact
            , node = \g -> DMap.get TOpt.toComparableGlobal g before
            , eta = eta
            , numbering = numbering
            , besideDiffers = \_ -> []
            , bytes = definitions
            }
    }


{-| The nodes of some modules before and after the passes, and the classes of their type variables.
-}
type alias More =
    { before : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
    , after : DMap.Dict String TOpt.Global (TOpt.Node TypeIds.MVarId)
    , classes : Dict Int Vars.SuperType
    }


{-| Returns a function that decodes further modules of a program after `prepare`. Each node comes out as in the whole program. What is
needed of the rest of the program is made once, when this is given the program, and not for each call: a call goes over its modules only.
-}
decodeWith : Program -> Decoded -> Dict String () -> Result String More
decodeWith program decoded =
    let
        known : Result String Steps.Known
        known =
            Steps.knownOf program.config (afterIn decoded.after) decoded.program
                |> Result.mapError unknownAfter

        (TOpt.GlobalGraph nodes fields annotations roots) =
            program.whole

        nodesByModule : Dict String (DMap.Dict String TOpt.Global (TOpt.Node SharedType.Var))
        nodesByModule =
            byModule nodes

        annotationsByModule : Dict String (DMap.Dict String TOpt.Global (Can.Annotation SharedType.Var))
        annotationsByModule =
            byModule annotations

        of_ : Dict String (DMap.Dict String TOpt.Global a) -> Dict String () -> DMap.Dict String TOpt.Global a
        of_ tables modules =
            Dict.foldl (\key () acc -> Dict.get key tables |> Maybe.map (joined acc) |> Maybe.withDefault acc) DMap.empty modules
    in
    \modules ->
        let
            isIn : TOpt.Global -> Bool
            isIn (TOpt.Global home _) =
                Dict.member (DefFacts.moduleKey home) modules
        in
        Result.map2
            (\before graph ->
                let
                    part : { before : TOpt.GlobalGraph TypeIds.MVarId, passed : Steps.PreMono }
                    part =
                        Steps.preMonoMore program.config program.rootHome before isIn program.outside graph
                in
                { before = nodesOf part.before
                , after = nodesOf part.passed.assigned.graph
                , classes = part.passed.assigned.mvarState.superVars
                }
            )
            known
            (withBodiesOf program modules (TOpt.GlobalGraph (of_ nodesByModule modules) fields (of_ annotationsByModule modules) roots))


{-| Returns a table by global as one for each module, by `DefFacts.moduleKey`.
-}
byModule : DMap.Dict String TOpt.Global a -> Dict String (DMap.Dict String TOpt.Global a)
byModule =
    DMap.foldl
        (\((TOpt.Global home _) as g) a ->
            Dict.update (DefFacts.moduleKey home) (Maybe.withDefault DMap.empty >> DMap.insert TOpt.toComparableGlobal g a >> Just)
        )
        Dict.empty


{-| Returns the first table with the entries of the second, which take the place of what the first has.
-}
joined : DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a
joined old new =
    DMap.foldl (\g a acc -> DMap.insert TOpt.toComparableGlobal g a acc) old new


{-| Runs the passes on `modules`, whose bodies `graph` has, with what `after` has of all others. Each node
comes out as in the whole program when that is right, as `Decoded.after` is.
-}
passesOn : After -> Program -> Dict String () -> TOpt.GlobalGraph SharedType.Var -> Result String Steps.PreMonoWithout
passesOn after program modules graph =
    let
        isLeftOut : TOpt.Global -> Bool
        isLeftOut (TOpt.Global home _) =
            not (Dict.member (DefFacts.moduleKey home) modules)
    in
    Steps.preMonoWithout program.config program.rootHome isLeftOut (afterIn after) (DMap.filter (\g _ -> isLeftOut g) program.outside) graph
        |> Result.mapError unknownAfter


afterIn : After -> TOpt.Global -> Maybe Int
afterIn after (TOpt.Global home name) =
    Dict.get (DefFacts.moduleKey home) after |> Maybe.andThen (Dict.get name)


unknownAfter : TOpt.Global -> String
unknownAfter (TOpt.Global home name) =
    "nothing says how many parameters are predicted for " ++ DefFacts.moduleKey home ++ "." ++ name


{-| Decodes the bodies of `modules` and adds them to a graph that does not have them.
-}
withBodiesOf : Program -> Dict String () -> TOpt.GlobalGraph SharedType.Var -> Result String (TOpt.GlobalGraph SharedType.Var)
withBodiesOf program modules (TOpt.GlobalGraph before fields annotations roots) =
    Dict.foldl
        (\key () ->
            Result.andThen
                (\acc ->
                    case program.bodies key of
                        Just nodes ->
                            Ok (List.foldl (\( g, node ) -> DMap.insert TOpt.toComparableGlobal g node) acc nodes)

                        Nothing ->
                            Err ("the bodies of module " ++ key ++ " cannot be read")
                )
        )
        (Ok before)
        modules
        |> Result.map (\nodes -> TOpt.GlobalGraph nodes fields annotations roots)
