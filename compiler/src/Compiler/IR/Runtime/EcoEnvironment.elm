module Compiler.IR.Runtime.EcoEnvironment exposing
    ( isEnvironmentFlags
    , systemHome, environmentDecoderName, environmentInitName
    )

{-| Recognises a program whose flags are the `Environment` of eco/system's
`System` module, so that its flags can be built without the host.

An eco/system program is a plain `Platform.Program System.Environment model msg`.
`Environment` holds streams, so a host cannot give it like ordinary flags.
Instead the program's flags are built by a function of `System` that eco/system
does not expose, which ignores what the host gives and builds the environment
through a kernel call. For JavaScript output that is the flags decoder
`System.environmentDecoder`; for native and JVM output it is
`System.environmentInit`, of type `() -> Environment`, which the runtime calls
before `init`. `isEnvironmentFlags` is the test, and `systemHome`,
`environmentDecoderName` and `environmentInitName` name the functions to use.

The test works on the canonical type before deep dealiasing, because it finds
`System.Environment` by the alias's own name: once aliases are expanded the
flags are only a record, like any other with the same fields.

@docs isEnvironmentFlags
@docs systemHome, environmentDecoderName, environmentInitName

-}

import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Type


{-| The canonical name of eco/system's `System` module.
-}
systemHome : ModuleName.Canonical
systemHome =
    ModuleName.Canonical Pkg.ecoSystem "System"


{-| The name of the unexposed decoder in `System` that builds the
`Environment` in JavaScript output.
-}
environmentDecoderName : Name
environmentDecoderName =
    "environmentDecoder"


{-| The name of the unexposed function in `System` that builds the
`Environment` in native and JVM output, `environmentInit : () -> Environment`.
-}
environmentInitName : Name
environmentInitName =
    "environmentInit"


{-| Returns `True` when `tipe`, the annotation of `main` before deep
dealiasing, is a `Platform.Program` whose flags are `System.Environment`.

Aliases wrapping the whole `Program` type are looked through, and so are
aliases standing for the flags, as long as one of them expands to
`System.Environment`.

-}
isEnvironmentFlags : Can.Type Name -> Bool
isEnvironmentFlags tipe =
    case tipe of
        Can.TAlias _ _ args aliasType ->
            isEnvironmentFlags (Type.dealias args aliasType)

        Can.TType home name [ flags, _, _ ] ->
            home == ModuleName.platform && name == Name.program && isEnvironment flags

        _ ->
            False


{-| Returns `True` when `tipe` is the alias `System.Environment`, or an alias
whose expansion, followed through further aliases, reaches it.
-}
isEnvironment : Can.Type Name -> Bool
isEnvironment tipe =
    case tipe of
        Can.TAlias home name args aliasType ->
            (home == systemHome && name == "Environment")
                || isEnvironment (Type.dealias args aliasType)

        _ ->
            False
