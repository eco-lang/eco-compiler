module ReviewConfig exposing (config)

{-| Tells `elm-review` which rules the compiler's sources must obey.

Do not rename the ReviewConfig module or the config function, because
`elm-review` will look for these.

Most of the rules come from published packages. Two are defined beside this
module and hold the compiler to its architecture. `EnforceBoundaries` puts the
modules into layers, lowest first, and reports an import of a module in a higher
layer. `NoCrossBranchImports` keeps two branches of the compiler from importing
each other. The layers and the branches themselves are given here, as
`moduleLayerRule` and `branchSeparation`.

To add a package that contains rules, run `elm install author/packagename` in
the folder that holds this review project's `elm.json`.

-}

import Docs.ReviewAtDocs
import EnforceBoundaries exposing (Layer(..), Stack(..))
import NoConfusingPrefixOperator
import NoCrossBranchImports
import NoDebug.Log
import NoDebug.TodoOrToString
import NoExposingEverything
import NoImportingEverything
import NoInconsistentAliases
import NoMissingTypeAnnotation
import NoMissingTypeAnnotationInLetIn
import NoMissingTypeExpose
import NoPrematureLetComputation
import NoSimpleLetBody
import NoUnused.CustomTypeConstructorArgs
import NoUnused.CustomTypeConstructors
import NoUnused.Dependencies
import NoUnused.Exports
import NoUnused.Parameters
import NoUnused.Patterns
import NoUnused.Variables
import Review.Rule as Rule exposing (Rule)
import Simplify


{-| The rules `elm-review` runs, which are `rules` with errors in `src-stage1/`
ignored. The modules there are generated from the sources of eco/system and
eco/kernel by `compiler/scripts/make-stage1-kernels.js`, so a fix belongs in
those sources.
-}
config : List Rule
config =
    List.map (Rule.ignoreErrorsForDirectories [ "src-stage1/" ]) rules


{-| The rules in force, some with folders or files whose errors are ignored.
Those paths are relative to the `compiler/` folder.
-}
rules : List Rule
rules =
    [ NoConfusingPrefixOperator.rule
    , NoDebug.Log.rule
    , NoDebug.TodoOrToString.rule
        |> Rule.ignoreErrorsForDirectories [ "tests/" ]
        |> Rule.ignoreErrorsForFiles [ "src/System/Crash.elm" ]
    , NoExposingEverything.rule
    , NoImportingEverything.rule []
    , NoMissingTypeAnnotation.rule
    , NoMissingTypeExpose.rule
    , NoSimpleLetBody.rule
    , NoUnused.Dependencies.rule
    , NoUnused.Variables.rule
    , NoUnused.Patterns.rule
    , NoUnused.Exports.rule

    -- , Simplify.rule Simplify.defaults
    , NoUnused.CustomTypeConstructors.rule []
        |> Rule.ignoreErrorsForFiles [ "src/Compiler/IR/Mono.elm" ]
    , Docs.ReviewAtDocs.rule

    --, NoUnused.CustomTypeConstructorArgs.rule
    , NoUnused.Parameters.rule
        |> Rule.ignoreErrorsForFiles [ "src/System/Crash.elm" ]
    , EnforceBoundaries.rule moduleLayerRule
        |> Rule.ignoreErrorsForDirectories [ "tests/" ]
    , NoCrossBranchImports.rule branchSeparation
        |> Rule.ignoreErrorsForDirectories [ "tests/" ]

    --, NoInconsistentAliases.config
    --    [ ( "Builder.Deps.Diff", "Diff" )
    --    , ( "Compiler.IR.DecisionTree.Path", "Path" )
    --    , ( "Compiler.IR.DecisionTree.Test", "Test" )
    --    , ( "Compiler.IR.DecisionTree.TypedPath", "TypedPath" )
    --    , ( "Compiler.Core.Name", "Name" )
    --    , ( "Compiler.Docs.Type", "CompType" )
    --    , ( "Compiler.Elm.Constraint", "Con" )
    --    , ( "Compiler.Parse.Kernel", "Kernel" )
    --    , ( "Compiler.GenerateJs.Name", "JsName" )
    --    , ( "Compiler.GenerateMlir.Context", "Ctx" )
    --    , ( "Compiler.Json.Decode", "Decode" )
    --    , ( "Compiler.Json.Encode", "Encode" )
    --    , ( "Compiler.Nitpick.PatternMatches", "PatMatch" )
    --    , ( "Compiler.Parse.Declaration", "Decl" )
    --    , ( "Compiler.Parse.Expression", "Expr" )
    --    , ( "Compiler.Lexer.Keyword", "Keyword" )
    --    , ( "Compiler.Parse.Module", "Module" )
    --    , ( "Compiler.Parse.Space", "Space" )
    --    , ( "Compiler.Parse.Type", "Type" )
    --    , ( "Compiler.Parse.Variable", "Var" )
    --    , ( "Compiler.Reporting.Doc", "Doc" )
    --    , ( "Compiler.Error", "Error" )
    --    , ( "Compiler.Canonicalize.Error", "ErrorCanonicalize" )
    --    , ( "Compiler.Docs.Error", "ErrorDocs" )
    --    , ( "Compiler.LocalOpt.Error", "ErrorMain" )
    --    , ( "Compiler.Parse.Error", "Syntax" )
    --    , ( "Compiler.Type.Error", "ErrorType" )
    --    , ( "Compiler.Reporting.Render.Type", "RenderType" )
    --    , ( "Compiler.Reporting.Render.Type.Localizer", "Localizer" )
    --    , ( "Compiler.Reporting.Warning", "Warning" )
    --    , ( "Compiler.Type.ErrorType", "TypeError" )
    --    , ( "Data.Map", "AnyDict" )
    --    , ( "Dict", "Dict" )
    --    , ( "List.Extra", "List" )
    --    , ( "System.IO", "IO" )
    --    , ( "Compiler.Type.State.IO", "IO" )
    --    , ( "Utils.Task.Extra", "TaskExtra" )
    --    ]
    --    |> NoInconsistentAliases.rule
    ]


{-| The layers of the compiler's modules, lowest first. A module may import from
its own layer and the ones before it. A module that matches no layer is not
checked, and importing one is not reported.
-}
moduleLayerRule : Stack
moduleLayerRule =
    LayerStack
        [ libraries
        , compilerLayer "Core"
        , compilerLayer "Lexer"
        , compilerLayer "Json"
        , compilerLayer "Config"
        , compilerLayer "Elm"
        , compilerLayer "IR"
        , compilerLayer "Reporting"
        , compilerLayer "Parse"
        , compilerLayer "Docs"
        , compilerLayer "Canonicalize"
        , compilerLayer "Type"
        , compilerLayer "Nitpick"
        , compilerLayer "LocalOpt"
        , compilerLayer "GenerateJs"
        , compilerLayer "PreMono"
        , compilerLayer "Monomorphize"
        , compilerLayer "MonoOpt"
        , compilerLayer "GenerateMlir"
        , compilerLayer "Error"
        , compilerLayer "Compile"
        , compilerLayer "Pipeline"
        , driver
        ]


{-| The generic libraries. As the lowest layer they may import nothing from the
compiler or the driver.
-}
libraries : Layer
libraries =
    PrefixLayer
        [ [ "Data" ]
        , [ "Utils" ]
        , [ "System" ]
        , [ "Text" ]
        , [ "Control" ]
        , [ "Prelude" ]
        , [ "Codec" ]
        , [ "Mlir" ]
        ]


{-| Returns the layer of the module `Compiler.<folder>` and every module below it.
-}
compilerLayer : String -> Layer
compilerLayer folder =
    PrefixLayer
        [ [ "Compiler", folder ] ]


{-| The build driver, the command line, the source formatter (`Common.Format`)
and the `API` modules. As the highest layer they may import any part of the
compiler.
-}
driver : Layer
driver =
    PrefixLayer
        [ [ "Builder" ]
        , [ "API" ]
        , [ "Terminal" ]
        , [ "Common" ]
        ]


{-| The two branches of the compiler that follow `Compiler.LocalOpt`, neither of
which may import the other: the JavaScript back end, and the typed branch of
pre-mono, monomorphization, mono-opt and MLIR generation. The layers forbid only
one direction. They place `Compiler.GenerateJs` below the typed branch, and so
would let the typed branch import it.
-}
branchSeparation : NoCrossBranchImports.Branches
branchSeparation =
    NoCrossBranchImports.Branches
        [ [ "Compiler", "GenerateJs" ] ]
        [ [ "Compiler", "PreMono" ]
        , [ "Compiler", "Monomorphize" ]
        , [ "Compiler", "MonoOpt" ]
        , [ "Compiler", "GenerateMlir" ]
        ]
