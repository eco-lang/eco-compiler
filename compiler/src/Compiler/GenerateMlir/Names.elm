module Compiler.GenerateMlir.Names exposing (canonicalToMLIRName, sanitizeName)

{-| Elm names become parts of MLIR symbol names, and this module rewrites them
for that place: dots in module names become underscores, and fourteen
punctuation characters are spelled out as words.

An MLIR symbol is the name of a function or global. In MLIR text a reference to
one is an `@` followed by the name, and this compiler writes the name without
quotes. It therefore has to be a bare MLIR identifier, which cannot hold
punctuation such as `+` or `<`.

`canonicalToMLIRName` rewrites the name of a module, and `sanitizeName` a name
within one. Neither mapping is one to one. Underscores already in a name are
kept, so `a+b` and `a_plus_b` give the same string, and the package a module
belongs to is dropped.

Both are defined in `Compiler.IR.Mono.StableNames`, which uses them to name
specializations and must not import `Compiler.GenerateMlir`.

@docs canonicalToMLIRName, sanitizeName

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono.StableNames as StableNames


{-| Returns the module's raw name with every `.` replaced by `_`, so
`Html.Attributes` becomes `Html_Attributes`. The package is ignored.
-}
canonicalToMLIRName : ModuleName.Canonical -> String
canonicalToMLIRName =
    StableNames.canonicalToMLIRName


{-| Returns `name` with each of `+ - * / < > = & | ! ? : . $` spelled out as a
word between underscores, such as `_plus_` for `+` and `_dollar_` for `$`.

A name made only of letters, digits and `_` is returned unchanged. Any other
character is left as it is. The result contains none of the fourteen characters
above.

-}
sanitizeName : String -> String
sanitizeName =
    StableNames.sanitizeName
