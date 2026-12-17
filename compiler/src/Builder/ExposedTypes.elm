module Builder.ExposedTypes exposing
    ( write
    , version, encode, encodeModule, encodeValue
    , TypeRef, head
    )

{-| The answer to `eco make --exposed-types=<file.json>`: the exposed values of
every root module of a build from paths, with their types, written as JSON to a
file. eco-test (`eco-test/`) asks it which exposed values of the test modules
are a `Test` or an `IndexedSuite`, so that it can name them in the runner it
generates (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md, Design 5).

The file is version 1 of this shape:

    { "version": 1,
      "modules":
        [ { "name": "Tests",
            "values":
              [ { "name": "suite", "type": "Test",
                  "head": [ { "package": "elm-explorations/test", "module": "Test", "name": "Test" },
                            { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] } ] } ] }

Modules come sorted by name and the values of each module by name. `type` is
the value's annotation printed in Elm syntax, as `--docs` prints it. `head` is
the chain of named types the value's type _is_ (see `head`).

The values are those of each module's interface: the module's exports, with the
annotation written in the source or, for a value without one, the inferred one.
A root's interface comes from the build when the module was compiled, and from
its `.eci` file when it was cached.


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
import System.IO exposing (FilePath)
import Task exposing (Task)
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== WRITING ======


{-| Writes the exposed values of every root of `artifacts` to the file
`outputFile`, for the project at `root` built in the build dir
`maybeBuildDir`.

A root that is a cached module whose interface cannot be read fails with
`GenerateCannotLoadArtifacts`, as code generation does, rather than leaving the
module out.

-}
write : FilePath -> Maybe String -> FilePath -> Build.Artifacts -> Task Exit.Make ()
write root maybeBuildDir outputFile (Build.Artifacts artifacts) =
    Task.mapM (rootInterface root maybeBuildDir artifacts.modules) (NE.toList artifacts.roots)
        |> Task.andThen
            (\found ->
                case Utils.sequenceListMaybe found of
                    Just modules ->
                        Task.io (E.write outputFile (encode modules))

                    Nothing ->
                        Task.throw (Exit.MakeBadGenerate Exit.GenerateCannotLoadArtifacts)
            )


{-| The name and interface of one root, or `Nothing` when the interface of a
cached root cannot be read.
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

                Just (Build.Cached _ _ ciMVar) ->
                    Task.io (Utils.readMVar Build.cachedInterfaceDecoder ciMVar)
                        |> Task.andThen
                            (\cached ->
                                case cached of
                                    Build.Loaded iface ->
                                        Task.succeed (Just ( name, iface ))

                                    Build.Unneeded ->
                                        Task.io (File.readBinary I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir name))
                                            |> Task.map (Maybe.map (\iface -> ( name, iface )))

                                    Build.Corrupted ->
                                        Task.succeed Nothing
                            )

                Nothing ->
                    Task.succeed Nothing


{-| The module named `name` among a build's modules.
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

                        Build.Cached n _ _ ->
                            n
            in
            if moduleName == name then
                Just modul

            else
                findModule name rest



-- ====== ENCODING ======


{-| The version of the file's shape, written as its `version` field. A reader
that finds another number must not guess at the fields.
-}
version : Int
version =
    1


{-| The whole file for the given modules, sorted by module name.
-}
encode : List ( ModuleName.Raw, I.Interface ) -> E.Value
encode modules =
    E.object
        [ ( "version", E.int version )
        , ( "modules", E.list (\( name, iface ) -> encodeModule name iface) (List.sortBy Tuple.first modules) )
        ]


{-| One module: its name and its exposed values, sorted by name.
-}
encodeModule : ModuleName.Raw -> I.Interface -> E.Value
encodeModule name (I.Interface iface) =
    E.object
        [ ( "name", E.string name )
        , ( "values", E.list (\( valueName, annotation ) -> encodeValue valueName annotation) (List.sortBy Tuple.first (Dict.toList iface.values)) )
        ]


{-| One value: its name, its type in Elm syntax and its `head`.
-}
encodeValue : Name -> Can.Annotation Name -> E.Value
encodeValue name ((Can.Forall _ tipe) as annotation) =
    E.object
        [ ( "name", E.string name )
        , ( "type", DocsType.encode (Extract.fromType tipe) )
        , ( "head", E.list encodeTypeRef (head annotation) )
        ]


{-| A named type, as `{"package", "module", "name"}`.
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


{-| The chain of named types that an annotation's type is, outermost first.

Starting from the type, each alias adds itself and continues into the type it
stands for, and a custom type with no arguments adds itself and ends the chain.
Anything else ends the chain and adds nothing: a custom type with arguments, a
function, a record, a tuple, unit or a type variable. An annotation with a
type variable anywhere in it has an empty chain, so a polymorphic value is
never taken for a test.

So `suite : Test` gives the alias `Test.Test` then the custom type
`Test.Internal.Test`; an unannotated test, whose inferred type has no alias,
gives `Test.Internal.Test` alone; and `Int -> Test` and `List Test` give
nothing.

-}
head : Can.Annotation Name -> List TypeRef
head (Can.Forall freeVars tipe) =
    if Dict.isEmpty freeVars && not (hasVariable tipe) then
        headHelp tipe

    else
        []


{-| The chain of `tipe`, as `head` describes, once the annotation is known to
have no type variable.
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


{-| The type an alias stands for at one use.
-}
aliasBody : Can.AliasType Name -> Can.Type Name
aliasBody aliasType =
    case aliasType of
        Can.Holey body ->
            body

        Can.Filled body ->
            body


{-| Tells whether a type variable occurs in `tipe`. An alias is looked at
through its arguments, which are what its variables stand for at this use.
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
