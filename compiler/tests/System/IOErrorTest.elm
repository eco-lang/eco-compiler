module System.IOErrorTest exposing (suite)

{-| Checks how `System.IOError` classifies and words the failures of eco/system's
file operations. A failure put in the wrong class, or reported with another path
than the one the compiler gave, would make an error report misleading without
stopping a build that works.

The failures are built by hand from an error code, about a path that differs
from the one given to `fromFileSystem`.

  - Eleven codes each give their constructor. Those that carry a path carry the
    one the compiler gave. The classes are those `Eco.IO.Error.tagFromCode` gives
    the same codes, except that it does not know `ERR_FS_EISDIR`, the code of a
    non-recursive remove of a directory.
  - A code of no known class, `EBUSY`, keeps eco/system's message, followed by
    the path the compiler gave.
  - `toString` words three errors as `Eco.IO.Error.toString` does: one with a
    path, one whose path is `Nothing` and one with an optional path.

Among what is not tested: `fromStream`, `fromKernel`, and the wording of
`PermissionDenied` and some other constructors.

-}

import Expect
import FileSystem.Internal
import Path
import System.IOError as IOErr exposing (IOError(..))
import Test exposing (Test)


{-| Converts a failure with the code `code`, given the path `src/Main.elm`. The
failure itself is about `/elsewhere`, which the conversion must not use as the
path of its result.
-}
fsError : String -> IOError
fsError code =
    IOErr.fromFileSystem "src/Main.elm"
        (FileSystem.Internal.decodeError (Path.fromPosixString "/elsewhere") ( code, code ++ ": described, open '/elsewhere'" ))


{-| The tests of `fromFileSystem` and `toString`.
-}
suite : Test
suite =
    Test.describe "System.IOError"
        [ Test.test "classifies each errno as the kernels did" <|
            \_ ->
                List.map fsError [ "ENOENT", "EACCES", "EPERM", "ENOTDIR", "EISDIR", "ERR_FS_EISDIR", "EEXIST", "ENOSPC", "EMFILE", "ENFILE", "EBADF" ]
                    |> Expect.equal
                        [ FileNotFound "src/Main.elm"
                        , PermissionDenied "src/Main.elm"
                        , PermissionDenied "src/Main.elm"
                        , NotADirectory "src/Main.elm"
                        , IsADirectory "src/Main.elm"
                        , IsADirectory "src/Main.elm"
                        , AlreadyExists "src/Main.elm"
                        , NoSpaceLeft (Just "src/Main.elm")
                        , TooManyOpenFiles
                        , TooManyOpenFiles
                        , BadFileDescriptor
                        ]
        , Test.test "keeps the message of any other failure" <|
            \_ ->
                IOErr.toString (fsError "EBUSY")
                    |> Expect.equal "EBUSY: described, open '/elsewhere' (src/Main.elm)"
        , Test.test "renders as Eco.IO.Error did" <|
            \_ ->
                List.map IOErr.toString [ FileNotFound "a", NoSpaceLeft Nothing, BrokenPipe (Just "b") ]
                    |> Expect.equal [ "file not found: a", "no space left on device", "broken pipe (b)" ]
        ]
