module Builder.Deps.Solver exposing
    ( Solver, SolverResult(..), State
    , Env(..), EnvData, Connection(..), initEnv
    , Details(..)
    , AppSolution(..), addToApp, removeFromApp
    , verify
    , envEncoder, envDecoder
    )

{-| A package says in its `elm.json` which versions of other packages it works
with. Given constraints on some packages, this module looks for one version of
every package involved such that those constraints, and the ones the chosen
versions bring with them, hold at once. It does not try every combination, so it
can report that there is no solution when one exists.

A _constraint_ is a range of versions (`Compiler.Elm.Constraint`). From the
`elm.json` of a package version the solver takes the range of Elm versions it
works with and a range for each package it depends on, but not the ranges of its
test dependencies. A version's constraints are known only once that `elm.json`
has been read, so solving and fetching are interleaved: a version's `elm.json`
is read, usually from the package cache or the package website, when the search
considers that version.

The search keeps a set of _pending_ packages, each with the constraint it must
satisfy, and a set of _solved_ ones, each with its chosen version. It takes the
pending package whose name sorts first and tries the registry's versions of it
that satisfy its constraint, in the order the registry lists them. A candidate
is rejected unless its Elm range admits a supported Elm
(`Compiler.Elm.Constraint.goodElm`). Otherwise its dependency constraints are
merged into the pending set. A merge fails when a dependency is already solved
at a version outside the new range, or when `Compiler.Elm.Constraint.intersect`
gives `Nothing` for two ranges on the same pending package. The search succeeds
when nothing is pending.

A step that meets a dead end, such as a failed merge, _backtracks_, and the next
candidate for the same package, if any, is tried. The first candidate whose own
constraints merge is final: when a later package runs out of candidates, the
versions already chosen are not revised, and the whole search backtracks. Only
`addToApp` then searches again, under other constraints.

Two things change what the search may use. A _local package_ is one linked into
the package cache from a directory on disk (`Builder.Stuff.localPackageSource`);
the solver offers it only at version 1.0.0 and looks for its `elm.json` in that
directory. And whether the solver is _online_ (`Connection`) decides what it may
use: offline, a version is eligible only if its `elm.json` and its `src`
directory are already on disk where the solver looks for them (the package
cache, or a local package's own directory).

The search is written in a small state monad, `Solver`, whose state carries the
constraints read so far.


# Solver Types

@docs Solver, SolverResult, State


# Environment

@docs Env, EnvData, Connection, initEnv


# Dependency Details

@docs Details


# Application Solutions

@docs AppSolution, addToApp, removeFromApp


# Package Verification

@docs verify


# Serialization

@docs envEncoder, envDecoder

-}

import Builder.Deps.Registry as Registry
import Builder.Deps.Website as Website
import Builder.Elm.Outline as Outline
import Builder.File as File
import Builder.Http as Http
import Builder.Reporting.Exit as Exit
import Builder.Stuff as Stuff
import Bytes.Decode
import Bytes.Encode
import Compiler.Elm.Constraint as C
import Compiler.Elm.Package as Pkg
import Compiler.Elm.Version as V
import Compiler.Json.Decode as D
import Dict exposing (Dict)
import System.IO as IO
import Task exposing (Task)
import Utils.Main as Utils



-- ====== SOLVER ======


{-| A step of the dependency search, which runs as a task and ends in one of
three ways: it succeeds with a value, it backtracks, or it fails with an
`Exit.Solver` error that ends the whole search.

A step that backtracks has met a dead end. If it is one of several alternatives
and not the last, the next one is tried; otherwise the step it is part of
backtracks too. A step that has succeeded is not run again when a later one
backtracks.

A failure is not a backtrack. A package `elm.json` that cannot be downloaded or
decoded fails the search, while an unmet constraint, or a version that is
unavailable offline, backtracks.

-}
type Solver a
    = Solver (State -> Task Never (InnerSolver a))


{-| The outcome of running one `Solver` step, with the state it leaves.

`ISOk` is success with a value. `ISBack` means that the step met a dead end, so
that an alternative to it, if there is one, should be tried. `ISErr` ends the
search.

-}
type InnerSolver a
    = ISOk State a
    | ISBack State
    | ISErr Exit.Solver


{-| What the search carries from step to step: where to read packages from and
the constraints learned so far.

`cDict` maps a package name and version, in their comparable forms, to that
version's constraints.

-}
type alias StateData =
    { cache : Stuff.PackageCache
    , connection : Connection
    , registry : Registry.Registry
    , cDict : Dict ( ( String, String ), ( Int, Int, Int ) ) Constraints
    }


{-| The state a `Solver` runs in. Each solve starts with one in which no package
version has been read yet.
-}
type State
    = State StateData


{-| What one package version's `elm.json` requires: the range of Elm versions,
then the range for each package it depends on.
-}
type Constraints
    = Constraints C.Constraint (Dict Pkg.Name C.Constraint)


{-| Whether the solver may use the network.

`Online` carries the HTTP manager used to download a package `elm.json` that
is not in the cache. `Offline` permits no download, and a version is then
eligible only when both its `elm.json` and its `src` directory are already on
disk where the solver looks for them (the package cache, or a local package's
own directory).

-}
type Connection
    = Online Http.Manager
    | Offline



-- ====== RESULT ======


{-| The outcome of a whole solve.

`SolverOk` carries the solution.

`NoSolution` and `NoOfflineSolution` both mean that the search met a dead end.
A solution may still exist, since the search does not revise a version it has
accepted. Which of the two is returned depends only on the connection the
solve ran with, `Online` or `Offline`, not on why the search failed.

`SolverErr` means the search stopped on an error: a package `elm.json` that
could not be downloaded, or that did not decode as a package outline. A copy in
the package cache that does not decode is deleted before this is returned; the
`elm.json` of a local package is kept.

-}
type SolverResult a
    = SolverOk a
    | NoSolution
    | NoOfflineSolution
    | SolverErr Exit.Solver



-- ====== VERIFY ======


{-| One package in a solution: the version chosen, and the dependency
constraints that version's `elm.json` declares.
-}
type Details
    = Details V.Version (Dict Pkg.Name C.Constraint)


{-| Solves `constraints` and returns `Details` for every package in the
solution, the indirect dependencies included.

The `Details` of a package holds the constraints its own `elm.json` declares on
its direct dependencies, not the versions chosen for them.

-}
verify : Stuff.PackageCache -> Connection -> Registry.Registry -> Dict Pkg.Name C.Constraint -> Task Never (SolverResult (Dict Pkg.Name Details))
verify cache connection registry constraints =
    Stuff.withRegistryLock cache <|
        case try constraints of
            Solver solver ->
                solver (State { cache = cache, connection = connection, registry = registry, cDict = Dict.empty })
                    |> Task.map
                        (\result ->
                            case result of
                                ISOk _ a ->
                                    SolverOk a

                                ISBack _ ->
                                    noSolution connection

                                ISErr e ->
                                    SolverErr e
                        )


{-| Returns the no-solution result that matches `connection`.
-}
noSolution : Connection -> SolverResult a
noSolution connection =
    case connection of
        Online _ ->
            NoSolution

        Offline ->
            NoOfflineSolution



-- ====== APP SOLUTION ======


{-| The result of changing an application's dependencies: every dependency
version before the change, every dependency version after it, and the
application outline rewritten to the new versions.

In the rewritten outline, the direct dependencies and the direct test
dependencies are the packages the old outline listed as such, with the change
applied. The indirect dependencies are what the direct ones need and are not
themselves direct; a direct test dependency that a direct one needs is listed
there too. The indirect test dependencies are the rest of the solution.

-}
type AppSolution
    = AppSolution (Dict Pkg.Name V.Version) (Dict Pkg.Name V.Version) Outline.AppOutline


{-| Returns `visited` extended with the packages in `unvisited`, each at the
version it is paired with, and with those reached from them through the
dependency constraints in `constraints`, each at its version in `solution`.

A dependency that is not in `solution` is not followed, and nor are the
dependencies of a package already in `visited`.

The program crashes if `constraints` has no entry for a package version it
adds.

-}
getTransitive :
    Dict ( ( String, String ), ( Int, Int, Int ) ) Constraints
    -> Dict Pkg.Name V.Version
    -> List ( Pkg.Name, V.Version )
    -> Dict Pkg.Name V.Version
    -> Dict Pkg.Name V.Version
getTransitive constraints solution unvisited visited =
    case unvisited of
        [] ->
            visited

        (( pkg, vsn ) as info) :: infos ->
            if Dict.member pkg visited then
                getTransitive constraints solution infos visited

            else
                let
                    (Constraints _ newDeps) =
                        Utils.dictFind (Tuple.mapSecond V.toComparable info) constraints

                    newUnvisited : List ( Pkg.Name, V.Version )
                    newUnvisited =
                        Dict.toList (Dict.filter (\k _ -> Dict.member k (Dict.diff newDeps visited)) solution)

                    newVisited : Dict Pkg.Name V.Version
                    newVisited =
                        Dict.insert pkg vsn visited
                in
                getTransitive constraints solution newUnvisited newVisited |> getTransitive constraints solution infos



-- ====== ADD TO APP ======


{-| Solves the application's dependencies with `pkg` added at any version,
and returns the old and new versions with the rewritten outline.

The other packages are held tightly at first. Up to five searches are made, with
these constraints in turn, and the first that finds a solution is used: every
current dependency, direct and indirect, at its exact version; the direct ones
at their exact versions; the direct ones up to their next minor version; up to
their next major version; and the direct ones at any version from 1.0.0. The
direct ones include the direct test dependencies.

When `forTest` is true, `pkg` becomes a direct test dependency; otherwise it
becomes a direct dependency and is removed from the direct test dependencies.

-}
addToApp : Stuff.PackageCache -> Connection -> Registry.Registry -> Pkg.Name -> Outline.AppOutline -> Bool -> Task Never (SolverResult AppSolution)
addToApp cache connection registry pkg (Outline.AppOutline appData) forTest =
    Stuff.withRegistryLock cache <|
        let
            allIndirects : Dict Pkg.Name V.Version
            allIndirects =
                Dict.union appData.depsIndirect appData.testIndirect

            allDirects : Dict Pkg.Name V.Version
            allDirects =
                Dict.union appData.depsDirect appData.testDirect

            allDeps : Dict Pkg.Name V.Version
            allDeps =
                Dict.union allDirects allIndirects

            attempt : (a -> C.Constraint) -> Dict Pkg.Name a -> Solver (Dict Pkg.Name V.Version)
            attempt toConstraint deps =
                try (Dict.insert pkg C.anything (Dict.map (\_ -> toConstraint) deps))
                    |> map solvedVersions
        in
        case
            oneOf
                (attempt C.exactly allDeps)
                [ attempt C.exactly allDirects
                , attempt C.untilNextMinor allDirects
                , attempt C.untilNextMajor allDirects
                , attempt (\_ -> C.anything) allDirects
                ]
        of
            Solver solver ->
                solver (State { cache = cache, connection = connection, registry = registry, cDict = Dict.empty })
                    |> Task.map
                        (\result ->
                            case result of
                                ISOk (State st) new ->
                                    let
                                        d : Dict Pkg.Name V.Version
                                        d =
                                            if forTest then
                                                Dict.intersect new appData.depsDirect

                                            else
                                                Dict.intersect new (Dict.insert pkg V.one appData.depsDirect)

                                        i : Dict Pkg.Name V.Version
                                        i =
                                            Dict.diff (getTransitive st.cDict new (Dict.toList d) Dict.empty) d

                                        td : Dict Pkg.Name V.Version
                                        td =
                                            if forTest then
                                                Dict.intersect new (Dict.insert pkg V.one appData.testDirect)

                                            else
                                                Dict.intersect new (Dict.remove pkg appData.testDirect)

                                        ti : Dict Pkg.Name V.Version
                                        ti =
                                            Dict.diff new (List.foldr Dict.union Dict.empty [ d, i, td ])
                                    in
                                    SolverOk (AppSolution allDeps new (Outline.AppOutline { appData | depsDirect = d, depsIndirect = i, testDirect = td, testIndirect = ti }))

                                ISBack _ ->
                                    noSolution connection

                                ISErr e ->
                                    SolverErr e
                        )



-- ====== REMOVE FROM APP ======


{-| Solves the application's dependencies with `pkg` removed from the direct
ones, and returns the old and new versions with the rewritten outline.

Every other direct dependency, test ones included, is held at its exact
version. Indirect dependencies are not constrained, so they are re-solved, and
one that nothing needs any more drops out. If something else still needs `pkg`,
it stays, as an indirect dependency or an indirect test dependency.

-}
removeFromApp : Stuff.PackageCache -> Connection -> Registry.Registry -> Pkg.Name -> Outline.AppOutline -> Task Never (SolverResult AppSolution)
removeFromApp cache connection registry pkg (Outline.AppOutline appData) =
    Stuff.withRegistryLock cache <|
        let
            allDirects : Dict Pkg.Name V.Version
            allDirects =
                Dict.union appData.depsDirect appData.testDirect
        in
        case map solvedVersions (try (Dict.map (\_ -> C.exactly) (Dict.remove pkg allDirects))) of
            Solver solver ->
                solver (State { cache = cache, connection = connection, registry = registry, cDict = Dict.empty })
                    |> Task.map
                        (\result ->
                            case result of
                                ISOk (State st) new ->
                                    let
                                        allIndirects : Dict Pkg.Name V.Version
                                        allIndirects =
                                            Dict.union appData.depsIndirect appData.testIndirect

                                        allDeps : Dict Pkg.Name V.Version
                                        allDeps =
                                            Dict.union allDirects allIndirects

                                        d : Dict Pkg.Name V.Version
                                        d =
                                            Dict.remove pkg appData.depsDirect

                                        i : Dict Pkg.Name V.Version
                                        i =
                                            Dict.diff (getTransitive st.cDict new (Dict.toList d) Dict.empty) d

                                        td : Dict Pkg.Name V.Version
                                        td =
                                            Dict.remove pkg appData.testDirect

                                        ti : Dict Pkg.Name V.Version
                                        ti =
                                            Dict.diff new (List.foldr Dict.union Dict.empty [ d, i, td ])
                                    in
                                    SolverOk (AppSolution allDeps new (Outline.AppOutline { appData | depsDirect = d, depsIndirect = i, testDirect = td, testIndirect = ti }))

                                ISBack _ ->
                                    noSolution connection

                                ISErr e ->
                                    SolverErr e
                        )



-- ====== TRY ======


{-| Produces the search for a version of every package in `constraints`, and of
every package they depend on, that satisfies all of the constraints. Each
solved package comes with the dependency constraints of its chosen version.
As `exploreGoals` describes, the search can backtrack although a solution
exists.
-}
try : Dict Pkg.Name C.Constraint -> Solver (Dict Pkg.Name Details)
try constraints =
    exploreGoals (Goals constraints Dict.empty)


{-| Returns the version chosen for each package of a solution.
-}
solvedVersions : Dict Pkg.Name Details -> Dict Pkg.Name V.Version
solvedVersions =
    Dict.map (\_ (Details version _) -> version)



-- ====== EXPLORE GOALS ======


{-| The search's progress: the pending packages with the constraint each must
satisfy, then the solved packages with the version chosen for each and that
version's dependency constraints.
-}
type Goals
    = Goals (Dict Pkg.Name C.Constraint) (Dict Pkg.Name Details)


{-| Produces the search that solves every pending package in `Goals`, taking them
in name order and trying each one's eligible versions in registry order, and returns
the solved set.

The first version that `addVersion` accepts is final. If a package solved later
has no version left to try, the whole search backtracks, without trying another
version of the packages before it.

-}
exploreGoals : Goals -> Solver (Dict Pkg.Name Details)
exploreGoals (Goals pending solved) =
    case dictMinViewWithKey pending of
        Nothing ->
            pure solved

        Just ( ( name, constraint ), otherPending ) ->
            let
                goals1 : Goals
                goals1 =
                    Goals otherPending solved

                addVsn : V.Version -> Solver Goals
                addVsn =
                    addVersion goals1 name
            in
            getRelevantVersions name constraint
                |> andThen (\( v, vs ) -> oneOf (addVsn v) (List.map addVsn vs))
                |> andThen (\goals2 -> exploreGoals goals2)


{-| Produces the step that solves `name` at `version` and returns the goals with
that version's dependency constraints merged in by `addConstraint`.

It backtracks if the version's Elm range admits no supported Elm, if a
dependency constraint cannot be merged in, or if `getConstraints` does.

-}
addVersion : Goals -> Pkg.Name -> V.Version -> Solver Goals
addVersion (Goals pending solved) name version =
    getConstraints name version
        |> andThen
            (\(Constraints elm deps) ->
                if C.goodElm elm then
                    foldM (addConstraint solved) pending (Dict.toList deps)
                        |> map
                            (\newPending ->
                                Goals newPending (Dict.insert name (Details version deps) solved)
                            )

                else
                    backtrack
            )


{-| Produces the step that adds the constraint `newConstraint` on `name` to the
pending constraints `unsolved`.

If `name` is already solved, nothing is added, and the step backtracks when the
solved version is outside the constraint. If `name` is pending, its constraint
is replaced by the intersection of the two, which may be one that no version
satisfies, and the step backtracks when `Compiler.Elm.Constraint.intersect`
gives `Nothing`.

-}
addConstraint : Dict Pkg.Name Details -> Dict Pkg.Name C.Constraint -> ( Pkg.Name, C.Constraint ) -> Solver (Dict Pkg.Name C.Constraint)
addConstraint solved unsolved ( name, newConstraint ) =
    case Dict.get name solved of
        Just (Details version _) ->
            if C.satisfies newConstraint version then
                pure unsolved

            else
                backtrack

        Nothing ->
            case Dict.get name unsolved of
                Nothing ->
                    pure (Dict.insert name newConstraint unsolved)

                Just oldConstraint ->
                    case C.intersect oldConstraint newConstraint of
                        Nothing ->
                            backtrack

                        Just mergedConstraint ->
                            if oldConstraint == mergedConstraint then
                                pure unsolved

                            else
                                pure (Dict.insert name mergedConstraint unsolved)



-- ====== GET RELEVANT VERSIONS ======


{-| Produces the step that returns the versions of `name` satisfying
`constraint`, the first one apart, or backtracks if there are none.

A local package has only version 1.0.0. Any other package has the versions the
registry lists, in the registry's order; a package the registry does not list
backtracks.

-}
getRelevantVersions : Pkg.Name -> C.Constraint -> Solver ( V.Version, List V.Version )
getRelevantVersions name constraint =
    Solver <|
        \((State st) as state) ->
            if Stuff.isLocalPackage st.cache name then
                case List.filter (C.satisfies constraint) [ V.one ] of
                    [] ->
                        Task.succeed (ISBack state)

                    v :: vs ->
                        Task.succeed (ISOk state ( v, vs ))

            else
                case Registry.getVersions name st.registry of
                    Just (Registry.KnownVersions newest previous) ->
                        case List.filter (C.satisfies constraint) (newest :: previous) of
                            [] ->
                                Task.succeed (ISBack state)

                            v :: vs ->
                                Task.succeed (ISOk state ( v, vs ))

                    Nothing ->
                        Task.succeed (ISBack state)



-- ====== GET CONSTRAINTS ======


{-| Produces the step that returns the constraints of `pkg` at `vsn`, reading its
`elm.json` the first time and remembering it in the state.

The `elm.json` is read from the local package's directory for a local package,
and from the package cache otherwise. When it is not there, it is downloaded
and, if it decodes, written to that same place. Offline, the step backtracks
instead when it is not there or there is no `src` directory beside it.

-}
getConstraints : Pkg.Name -> V.Version -> Solver Constraints
getConstraints pkg vsn =
    Solver <|
        \((State st) as state) ->
            let
                key : ( Pkg.Name, V.Version )
                key =
                    ( pkg, vsn )
            in
            case Dict.get (Tuple.mapSecond V.toComparable key) st.cDict of
                Just cs ->
                    Task.succeed (ISOk state cs)

                Nothing ->
                    let
                        -- A local package may not be copied into the cache yet,
                        -- so its elm.json is read from its source directory.
                        localSource : Maybe String
                        localSource =
                            Stuff.localPackageSource st.cache pkg

                        home : String
                        home =
                            case localSource of
                                Just source ->
                                    source

                                Nothing ->
                                    Stuff.package st.cache pkg vsn

                        ctx : ConstraintLoadContext
                        ctx =
                            { state = state
                            , cache = st.cache
                            , connection = st.connection
                            , registry = st.registry
                            , cDict = st.cDict
                            , key = key
                            , pkg = pkg
                            , vsn = vsn
                            , home = home
                            , path = home ++ "/elm.json"
                            , isLocal = localSource /= Nothing
                            }
                    in
                    File.exists ctx.path
                        |> Task.andThen (loadConstraintsFromCacheOrNetwork ctx)


{-| Everything the steps that load one package version's constraints need: the
state they started from, the package and version, and where its `elm.json` is.

`home` is the directory the `elm.json` and `src` are looked for in, and `path`
is the `elm.json` inside it.

-}
type alias ConstraintLoadContext =
    { state : State
    , cache : Stuff.PackageCache
    , connection : Connection
    , registry : Registry.Registry
    , cDict : Dict ( ( String, String ), ( Int, Int, Int ) ) Constraints
    , key : ( Pkg.Name, V.Version )
    , pkg : Pkg.Name
    , vsn : V.Version
    , home : String
    , path : String
    , isLocal : Bool
    }


{-| Loads the constraints from `ctx.path` when `outlineExists`, and otherwise
from the package website, or backtracks when offline.
-}
loadConstraintsFromCacheOrNetwork : ConstraintLoadContext -> Bool -> Task Never (InnerSolver Constraints)
loadConstraintsFromCacheOrNetwork ctx outlineExists =
    if outlineExists then
        loadConstraintsFromCache ctx

    else
        loadConstraintsFromNetwork ctx


{-| Reads the `elm.json` at `ctx.path` and returns its constraints.
-}
loadConstraintsFromCache : ConstraintLoadContext -> Task Never (InnerSolver Constraints)
loadConstraintsFromCache ctx =
    File.readUtf8 ctx.path
        |> Task.andThen (parseAndValidateCachedConstraints ctx)


{-| Decodes the `elm.json` text `bytes` read from `ctx.path` and returns its constraints.

If it does not decode as a package outline, the search fails without
backtracking: for a local package with `SolverBadLocalOutline`, leaving the
user's file alone, and otherwise the cached file at `ctx.path` is deleted and
it fails with `SolverBadCacheData`.

-}
parseAndValidateCachedConstraints : ConstraintLoadContext -> String -> Task Never (InnerSolver Constraints)
parseAndValidateCachedConstraints ctx bytes =
    case D.fromByteString constraintsDecoder bytes of
        Ok cs ->
            validateCachedConstraints ctx cs

        Err _ ->
            if ctx.isLocal then
                -- The user's own file (--local-package): never delete it.
                Task.succeed (ISErr (Exit.SolverBadLocalOutline ctx.pkg ctx.path (localOutlineError bytes)))

            else
                File.remove ctx.path
                    |> Task.map (\_ -> ISErr (Exit.SolverBadCacheData ctx.pkg ctx.vsn))


{-| Returns the decoding error of a local package's `elm.json` text, or `Nothing`
when it decodes as an outline, as an application's does.
-}
localOutlineError : String -> Maybe (D.Error Exit.OutlineProblem)
localOutlineError bytes =
    case D.fromByteString Outline.decoder bytes of
        Err e ->
            Just e

        Ok _ ->
            Nothing


{-| Returns `cs` with the state that remembers them.

Offline, it backtracks instead, from the state before they were read, when the
package has no `src` directory under `ctx.home`.

-}
validateCachedConstraints : ConstraintLoadContext -> Constraints -> Task Never (InnerSolver Constraints)
validateCachedConstraints ctx cs =
    let
        newState : State
        newState =
            State { cache = ctx.cache, connection = ctx.connection, registry = ctx.registry, cDict = Dict.insert (Tuple.mapSecond V.toComparable ctx.key) cs ctx.cDict }
    in
    case ctx.connection of
        Online _ ->
            Task.succeed (ISOk newState cs)

        Offline ->
            Utils.dirDoesDirectoryExist (ctx.home ++ "/src")
                |> Task.map (checkSrcExists ctx.state newState cs)


{-| Returns `cs` with `newState` if `srcExists`, and otherwise backtracks with
`oldState`.
-}
checkSrcExists : State -> State -> Constraints -> Bool -> InnerSolver Constraints
checkSrcExists oldState newState cs srcExists =
    if srcExists then
        ISOk newState cs

    else
        ISBack oldState


{-| Downloads the package version's `elm.json` and returns its constraints, or
backtracks when offline.
-}
loadConstraintsFromNetwork : ConstraintLoadContext -> Task Never (InnerSolver Constraints)
loadConstraintsFromNetwork ctx =
    case ctx.connection of
        Offline ->
            Task.succeed (ISBack ctx.state)

        Online manager ->
            Website.metadata ctx.pkg ctx.vsn "elm.json"
                |> Task.andThen (fetchAndCacheConstraints ctx manager)


{-| Downloads the `elm.json` at `url` and returns its constraints.
-}
fetchAndCacheConstraints : ConstraintLoadContext -> Http.Manager -> String -> Task Never (InnerSolver Constraints)
fetchAndCacheConstraints ctx manager url =
    Http.get manager url [] identity (Task.succeed << Ok)
        |> Task.andThen (handleHttpResult ctx url)


{-| Returns the constraints in the downloaded body, or fails the search with
`SolverBadHttp` when the download failed.
-}
handleHttpResult : ConstraintLoadContext -> String -> Result Http.Error String -> Task Never (InnerSolver Constraints)
handleHttpResult ctx url result =
    case result of
        Err httpProblem ->
            Task.succeed (ISErr (Exit.SolverBadHttp ctx.pkg ctx.vsn httpProblem))

        Ok body ->
            parseAndCacheConstraints ctx url body


{-| Decodes the downloaded `elm.json` `body` and caches it, or fails the search
with `SolverBadHttpData` when it does not decode as a package outline.
-}
parseAndCacheConstraints : ConstraintLoadContext -> String -> String -> Task Never (InnerSolver Constraints)
parseAndCacheConstraints ctx url body =
    case D.fromByteString constraintsDecoder body of
        Ok cs ->
            cacheConstraintsAndReturn ctx cs body

        Err _ ->
            Task.succeed (ISErr (Exit.SolverBadHttpData ctx.pkg ctx.vsn url))


{-| Writes `body` to `ctx.path`, creating `ctx.home` if needed, and returns `cs`
with the state that remembers them.
-}
cacheConstraintsAndReturn : ConstraintLoadContext -> Constraints -> String -> Task Never (InnerSolver Constraints)
cacheConstraintsAndReturn ctx cs body =
    let
        newState : State
        newState =
            State { cache = ctx.cache, connection = ctx.connection, registry = ctx.registry, cDict = Dict.insert (Tuple.mapSecond V.toComparable ctx.key) cs ctx.cDict }
    in
    Utils.dirCreateDirectoryIfMissing True ctx.home
        |> Task.andThen (\_ -> File.writeUtf8 ctx.path body)
        |> Task.map (\_ -> ISOk newState cs)


{-| A decoder for the constraints of a package `elm.json`. An application
`elm.json` fails to decode, as does anything `Outline.decoder` rejects.
-}
constraintsDecoder : D.Decoder () Constraints
constraintsDecoder =
    D.mapError (\_ -> ()) Outline.decoder
        |> D.andThen
            (\outline ->
                case outline of
                    Outline.Pkg (Outline.PkgOutline pkgData) ->
                        D.pure (Constraints pkgData.elm pkgData.deps)

                    Outline.App _ ->
                        D.failure ()
            )



-- ====== ENVIRONMENT ======


{-| What a command needs before it can solve: the package cache, an HTTP
manager, the connection to solve with, and the registry of known package
versions.

`manager` is present even when `connection` is `Offline`.

-}
type alias EnvData =
    { cache : Stuff.PackageCache
    , manager : Http.Manager
    , connection : Connection
    , registry : Registry.Registry
    }


{-| The solver environment, as `initEnv` builds it.
-}
type Env
    = Env EnvData


{-| Builds the solver environment: an HTTP manager, the package cache with the
local packages `locals` linked in, and the registry.

With no usable registry in the cache, the registry is downloaded, and a failure
is the error returned. With one, it is refreshed as `policy` and
`Builder.Deps.Registry.update` decide; if the refresh fails, the cached registry
is used and the environment is `Offline`. Otherwise the environment is
`Online`.

-}
initEnv : Registry.RegistryPolicy -> List ( Pkg.Name, IO.FilePath ) -> Task Never (Result Exit.RegistryProblem Env)
initEnv policy locals =
    Utils.newEmptyMVar
        |> Task.andThen (forkHttpManagerAndInitCache policy locals)


{-| Builds the environment as `initEnv` describes, creating the HTTP manager on a
separate thread that hands it over through `mvar`.
-}
forkHttpManagerAndInitCache : Registry.RegistryPolicy -> List ( Pkg.Name, IO.FilePath ) -> IO.MVar Http.Manager -> Task Never (Result Exit.RegistryProblem Env)
forkHttpManagerAndInitCache policy locals mvar =
    Utils.forkIO (Http.getManager |> Task.andThen (Utils.putMVar Http.managerEncoder mvar))
        |> Task.andThen (\_ -> Stuff.getPackageCache locals)
        |> Task.andThen (\cache -> initEnvWithCache policy cache mvar)


{-| Builds the environment over `cache`, starting from the registry cached
there, if any.
-}
initEnvWithCache : Registry.RegistryPolicy -> Stuff.PackageCache -> IO.MVar Http.Manager -> Task Never (Result Exit.RegistryProblem Env)
initEnvWithCache policy cache mvar =
    Stuff.withRegistryLock cache
        (Registry.read cache
            |> Task.andThen (loadRegistry policy cache mvar)
        )


{-| Builds the environment from the cached registry `maybeRegistry`, waiting
for the HTTP manager in `mvar` first.
-}
loadRegistry : Registry.RegistryPolicy -> Stuff.PackageCache -> IO.MVar Http.Manager -> Maybe Registry.Registry -> Task Never (Result Exit.RegistryProblem Env)
loadRegistry policy cache mvar maybeRegistry =
    Utils.readMVar Http.managerDecoder mvar
        |> Task.andThen
            (\manager ->
                case maybeRegistry of
                    Nothing ->
                        fetchNewRegistry policy cache manager

                    Just cachedRegistry ->
                        updateCachedRegistry policy cache manager cachedRegistry
            )


{-| Builds an `Online` environment from a freshly downloaded registry, or
returns the download's error. `policy` decides only whether the download prints
its timing line (`Registry.NormalQuiet` does not).
-}
fetchNewRegistry : Registry.RegistryPolicy -> Stuff.PackageCache -> Http.Manager -> Task Never (Result Exit.RegistryProblem Env)
fetchNewRegistry policy cache manager =
    Registry.fetch manager cache policy
        |> Task.map
            (\eitherRegistry ->
                case eitherRegistry of
                    Ok latestRegistry ->
                        Env { cache = cache, manager = manager, connection = Online manager, registry = latestRegistry } |> Ok

                    Err problem ->
                        Err problem
            )


{-| Builds an `Online` environment from `cachedRegistry` refreshed, or an
`Offline` one from `cachedRegistry` unchanged when the refresh fails.
-}
updateCachedRegistry : Registry.RegistryPolicy -> Stuff.PackageCache -> Http.Manager -> Registry.Registry -> Task Never (Result Exit.RegistryProblem Env)
updateCachedRegistry policy cache manager cachedRegistry =
    Registry.update manager cache policy cachedRegistry
        |> Task.map
            (\eitherRegistry ->
                case eitherRegistry of
                    Ok latestRegistry ->
                        Env { cache = cache, manager = manager, connection = Online manager, registry = latestRegistry } |> Ok

                    Err _ ->
                        Env { cache = cache, manager = manager, connection = Offline, registry = cachedRegistry } |> Ok
            )



-- ====== HELPERS ======


{-| Returns the entry with the smallest key and the dictionary without it, or
`Nothing` for an empty dictionary.
-}
dictMinViewWithKey : Dict comparable v -> Maybe ( ( comparable, v ), Dict comparable v )
dictMinViewWithKey dict =
    case Dict.toList dict of
        first :: tail ->
            Just ( first, Dict.fromList tail )

        [] ->
            Nothing



-- ====== INSTANCES ======


{-| Produces a step that applies `func` to the value of a successful one.
-}
map : (a -> b) -> Solver a -> Solver b
map func (Solver solver) =
    Solver <|
        \state ->
            solver state
                |> Task.map
                    (\result ->
                        case result of
                            ISOk stateA arg ->
                                ISOk stateA (func arg)

                            ISBack stateA ->
                                ISBack stateA

                            ISErr e ->
                                ISErr e
                    )


{-| Produces a step that succeeds with `a` and leaves the state unchanged.
-}
pure : a -> Solver a
pure a =
    Solver (\state -> Task.succeed (ISOk state a))


{-| Produces a step that runs `callback` on the value of a successful one. A
backtrack or an error is passed on without running it.
-}
andThen : (a -> Solver b) -> Solver a -> Solver b
andThen callback (Solver solverA) =
    Solver <|
        \state ->
            solverA state
                |> Task.andThen
                    (\resA ->
                        case resA of
                            ISOk stateA a ->
                                case callback a of
                                    Solver solverB ->
                                        solverB stateA

                            ISBack stateA ->
                                Task.succeed (ISBack stateA)

                            ISErr e ->
                                Task.succeed (ISErr e)
                    )


{-| Produces a step that tries `solver`, then each of `solvers` in turn while the
one before backtracks, and ends as the last one tried does. Each alternative
starts from the state the previous one backtracked with. An error stops the
search. What follows this step is not part of the alternatives, so a backtrack
there does not come back to try the next one.
-}
oneOf : Solver a -> List (Solver a) -> Solver a
oneOf ((Solver solverHead) as solver) solvers =
    case solvers of
        [] ->
            solver

        s :: ss ->
            Solver <|
                \state0 ->
                    solverHead state0
                        |> Task.andThen
                            (\result ->
                                case result of
                                    ISOk stateA arg ->
                                        Task.succeed (ISOk stateA arg)

                                    ISBack stateA ->
                                        let
                                            (Solver solverTail) =
                                                oneOf s ss
                                        in
                                        solverTail stateA

                                    ISErr e ->
                                        Task.succeed (ISErr e)
                            )


{-| A step that backtracks.
-}
backtrack : Solver a
backtrack =
    Solver <|
        \state ->
            Task.succeed (ISBack state)


{-| Produces a step that runs `f` over the list from the left, threading the
accumulator, and stops at the first backtrack or error.
-}
foldM : (b -> a -> Solver b) -> b -> List a -> Solver b
foldM f b =
    List.foldl (\a -> andThen (\acc -> f acc a)) (pure b)



-- ====== ENCODERS and DECODERS ======


{-| Produces a binary encoder for an environment, which `envDecoder` reads back.
-}
envEncoder : Env -> Bytes.Encode.Encoder
envEncoder (Env env) =
    Bytes.Encode.sequence
        [ Stuff.packageCacheEncoder env.cache
        , Http.managerEncoder env.manager
        , connectionEncoder env.connection
        , Registry.registryEncoder env.registry
        ]


{-| A binary decoder for an environment written by `envEncoder`.
-}
envDecoder : Bytes.Decode.Decoder Env
envDecoder =
    Bytes.Decode.map4 (\cache manager connection registry -> Env { cache = cache, manager = manager, connection = connection, registry = registry })
        Stuff.packageCacheDecoder
        Http.managerDecoder
        connectionDecoder
        Registry.registryDecoder


{-| Produces a binary encoder for `connection`: a tag byte, 0 for `Online` followed
by its manager, and 1 for `Offline`.
-}
connectionEncoder : Connection -> Bytes.Encode.Encoder
connectionEncoder connection =
    case connection of
        Online manager ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , Http.managerEncoder manager
                ]

        Offline ->
            Bytes.Encode.unsignedInt8 1


{-| A binary decoder for a connection written by `connectionEncoder`. Any
other tag fails.
-}
connectionDecoder : Bytes.Decode.Decoder Connection
connectionDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Online Http.managerDecoder

                    1 ->
                        Bytes.Decode.succeed Offline

                    _ ->
                        Bytes.Decode.fail
            )
