module System.OsPath exposing (toPath, fromPath)

{-| The compiler names files with plain text (`System.IO.FilePath`), and
eco/system names them with parsed records (`Path`). This module converts between
the two.

Parsing is lexical, as the `Path` module describes, and two results of that
matter here. `..` cancels the entry before it without looking at the disk, so a
path that goes through a symbolic link can come to name something else. And `""`
parses to the current directory, so code that means an empty path to be an error
must check for it before converting.

The `fp` functions of `Utils.Main`, which take path text apart, split it on `/`
only. On Windows a path that eco/system gives back may hold `\`, so `fromPath`
turns each `\` into `/` there.

@docs toPath, fromPath

-}

import Path exposing (Path)
import System


{-| Parses the text as a path in POSIX syntax, on every platform.
-}
toPath : String -> Path
toPath =
    Path.fromPosixString


{-| Prints `path` with `/` between its entries. When `platform` is Windows, each
`\` in the text becomes `/` too. Elsewhere a `\` is kept.
-}
fromPath : System.Platform -> Path -> String
fromPath platform path =
    let
        text : String
        text =
            Path.toPosixString path
    in
    case platform of
        System.Win32 ->
            String.replace "\\" "/" text

        _ ->
            text
