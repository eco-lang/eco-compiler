module Compiler.Elm.Version_Build exposing (userFacing)

{-| Holds the version string that Eco shows its users, in a module and a source directory of
its own so that a build can swap in another copy without editing a checked-in file.

This copy is the baseline, which plain compiles of `compiler/elm.json` use. CMake builds of the
compiler use a stamped copy instead, generated into `compiler/version/` of the build tree from
`compiler/cmake/Version_Build.elm.in`. The stamp is the value of `-DECO_VERSION_OVERRIDE=...`
when that is given. Otherwise it is the text of `version.txt`, followed in a git checkout by
`-dev-<commit hash>`, and by `-dirty` when tracked files differ from the commit.

The CMake configure step reads this file and stops with an error unless `userFacing` equals
`version.txt`, so change the two together. It finds the string by its place straight after
`userFacing` and the equals sign, with only whitespace between.

@docs userFacing

-}


{-| The version string shown to users, in a compile that uses this copy.
-}
userFacing : String
userFacing =
    "0.3.0"
