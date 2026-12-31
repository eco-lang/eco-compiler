module Builder.ExposedTypes exposing
    ( write
    , version, encode, encodeModule, encodeValue
    , TypeRef, head
    )

{-| Tells a tool outside the compiler which values a program's modules expose and
what types they have, so that it can pick out the values of a type it knows,
such as the tests of a test module. This is what
`eco make --exposed-types=<file.json>` writes: a JSON file with the exposed
values of the root modules of a build from paths (`Builder.Build.Root`).

The file has this shape:

    { "version": 1,
      "modules":
        [ { "name": "Tests",
            "values":
              [ { "name": "suite", "type": "Test.Test",
                  "head": [ { "package": "elm-explorations/test", "module": "Test", "name": "Test" },
                            { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] } ] } ] }

Modules are sorted by name, and so are the values of each module. `type` is the
value's type in Elm syntax, each named type written with its module. That is not
enough to recognize a type, since the package is left out and an alias hides the
type it stands for. `head` is there for that: it lists the named types that the
value's type _is_, each with its package and module (see the function `head`).

The values and their types are those of each module's interface
(`Compiler.IR.Canonical.Interface`). A root's interface comes from the build
when the module was compiled in it, and otherwise from the module's `.eci` file.


# Writing

@docs write


# Encoding

@docs version, encode, encodeModule, encodeValue


# Type Heads

@docs TypeRef, head

-}

import Builder.Build as Build
import Builder.File as File
import Builder.Reporting.Exit as Exit
import Builder.Stuff as Stuff
import Compiler.Core.Name exposing (Name)
import Compiler.Docs.Type as DocsType
import Compiler.Docs.Type.Extract as Extract
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.Json.Encode as E
import Data.NonEmptyList as NE
import Dict
import Maybe.Extra as Maybe
import System.IO exposing (FilePath)
import Task exposing (Task)
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== WRITING ======


{-| Writes the exposed values of the roots of `artifacts` to the file
`outputFile`, for the project at `root` built in the build dir
`maybeBuildDir`.

Fails with `GenerateCannotLoadArtifacts`, which names the roots, and writes nothing, when
the interface of a cached root cannot be read. The MVar that holds the interface of a cached
root must not have been dropped yet, or the program crashes.

-}
write : FilePath -> Maybe String -> FilePath -> Build.Artifacts -> Task Exit.Make ()
write root maybeBuildDir outputFile (Build.Artifacts artifacts) =
    let
        names : List ModuleName.Raw
        names =
            NE.toList (Build.getRootNames (Build.Artifacts artifacts))

        unread : List (Maybe a) -> List ModuleName.Raw
        unread found =
            List.map2 Tuple.pair names found
                |> List.filter (Tuple.second >> Maybe.isNothing)
                |> List.map Tuple.first
    in
    Task.mapM (rootInterface root maybeBuildDir artifacts.modules) (NE.toList artifacts.roots)
        |> Task.andThen
            (\found ->
                case Utils.sequenceListMaybe found of
                    Just modules ->
                        Task.io (E.write outputFile (encode modules))

                    Nothing ->
                        Task.throw (Exit.MakeBadGenerate (Exit.GenerateCannotLoadArtifacts (unread found)))
            )


{-| Returns the name and interface of one root, or `Nothing` when the interface of
a cached root cannot be read or no module in `modules` has the root's name.
-}
rootInterface : FilePath -> Maybe String -> List Build.Module -> Build.Root -> Task Exit.Make (Maybe ( ModuleName.Raw, I.Interface ))
rootInterface root maybeBuildDir modules buildRoot =
    case buildRoot of
        Build.Outside name iface _ _ ->
            Task.succeed (Just ( name, iface ))

        Build.Inside name ->
            case findModule name modules of
                Just (Build.Fresh _ iface _ _) ->
                    Task.succeed (Just ( name, iface ))

                Just (Build.Cached _ _ _ ciMVar) ->
                    Task.io (Utils.readMVar Build.cachedInterfaceDecoder ciMVar)
                        |> Task.andThen
                            (\cached ->
                                case cached of
                                    Build.Loaded iface ->
                                        Task.succeed (Just ( name, iface ))

                                    Build.Unneeded recorded ->
                                        Task.io (File.readRecorded recorded I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir name))
                                            |> Task.map (Maybe.map (\iface -> ( name, iface )))

                                    Build.Corrupted ->
                                        Task.succeed Nothing
                            )

                Nothing ->
                    Task.succeed Nothing


{-| Returns the first module named `name` among a build's modules, if there is
one.
-}
findModule : ModuleName.Raw -> List Build.Module -> Maybe Build.Module
findModule name modules =
    case modules of
        [] ->
            Nothing

        modul :: rest ->
            let
                moduleName : ModuleName.Raw
                moduleName =
                    case modul of
                        Build.Fresh n _ _ _ ->
                            n

                        Build.Cached n _ _ _ ->
                            n
            in
            if moduleName == name then
                Just modul

            else
                findModule name rest



-- ====== ENCODING ======


{-| The version of the file's shape, written as its `version` field, by which a
reader can tell whether it knows the shape.
-}
version : Int
version =
    1


{-| Encodes the whole file for the given modules, sorting them by name.
-}
encode : List ( ModuleName.Raw, I.Interface ) -> E.Value
encode modules =
    E.object
        [ ( "version", E.int version )
        , ( "modules", E.list (\( name, iface ) -> encodeModule name iface) (List.sortBy Tuple.first modules) )
        ]


{-| Encodes one module: its name and its exposed values, sorted by name.
-}
encodeModule : ModuleName.Raw -> I.Interface -> E.Value
encodeModule name (I.Interface iface) =
    E.object
        [ ( "name", E.string name )
        , ( "values", E.list (\( valueName, annotation ) -> encodeValue valueName annotation) (List.sortBy Tuple.first (Dict.toList iface.values)) )
        ]


{-| Encodes one value: its name, its type in Elm syntax and its `head`.
-}
encodeValue : Name -> Can.Annotation Name -> E.Value
encodeValue name ((Can.Forall _ tipe) as annotation) =
    E.object
        [ ( "name", E.string name )
        , ( "type", DocsType.encode (Extract.fromType tipe) )
        , ( "head", E.list encodeTypeRef (head annotation) )
        ]


{-| Encodes a named type as an object with its package, module and name.
-}
encodeTypeRef : TypeRef -> E.Value
encodeTypeRef ( ModuleName.Canonical pkg home, name ) =
    E.object
        [ ( "package", E.string (Pkg.toChars pkg) )
        , ( "module", E.string home )
        , ( "name", E.string name )
        ]



-- ====== HEADS ======


{-| A named type, alias or custom type: the canonical module that defines it,
and its name.
-}
type alias TypeRef =
    ( ModuleName.Canonical, Name )


{-| Returns the chain of named types that an annotation's type is, outermost
first.

Starting from the type, each alias adds itself and continues into its
definition, and a custom type with no arguments adds itself and ends the chain.
Anything else ends the chain and adds nothing: a custom type with arguments, a
function, a record, a tuple, unit or a type variable. The chain of a polymorphic
annotation is empty.

If `Test` is an alias of the custom type `Internal.Test`, the type `Test` gives
both, the alias first, and `Internal.Test` gives itself alone. `Int -> Test` and
`List Test` give nothing.

In the body of a `Holey` alias (`Compiler.IR.Canonical.AliasType`) the alias's
parameters are not replaced by the arguments.

-}
head : Can.Annotation Name -> List TypeRef
head (Can.Forall freeVars tipe) =
    if Dict.isEmpty freeVars && not (hasVariable tipe) then
        headHelp tipe

    else
        []


{-| Returns the chain of `tipe`, as `head` describes. It does not check for type
variables, so the caller must have done that.
-}
headHelp : Can.Type Name -> List TypeRef
headHelp tipe =
    case tipe of
        Can.TAlias home name _ aliasType ->
            ( home, name ) :: headHelp (aliasBody aliasType)

        Can.TType home name [] ->
            [ ( home, name ) ]

        _ ->
            []


{-| Returns the definition of an alias at one use. A `Holey` one still has the
alias's parameters where the arguments belong.
-}
aliasBody : Can.AliasType Name -> Can.Type Name
aliasBody aliasType =
    case aliasType of
        Can.Holey body ->
            body

        Can.Filled body ->
            body


{-| Returns whether a type variable occurs in `tipe`. For an alias with a `Holey`
body it looks at the arguments, since the variables in that body are only the
alias's parameters.
-}
hasVariable : Can.Type Name -> Bool
hasVariable tipe =
    case tipe of
        Can.TVar _ ->
            True

        Can.TLambda _ a b ->
            hasVariable a || hasVariable b

        Can.TType _ _ args ->
            List.any hasVariable args

        Can.TRecord fields ext ->
            ext /= Nothing || List.any (\( _, t ) -> hasVariable t) (Can.fieldsToList fields)

        Can.TUnit ->
            False

        Can.TTuple a b c ->
            hasVariable a || hasVariable b || Maybe.withDefault False (Maybe.map hasVariable c)

        Can.TAlias _ _ args aliasType ->
            case aliasType of
                Can.Holey _ ->
                    List.any (\( _, t ) -> hasVariable t) args

                Can.Filled body ->
                    hasVariable body
