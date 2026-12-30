module System.IOError exposing
    ( IOError(..)
    , fromFileSystem, fromStream, fromKernel
    , toString
    )

{-| Failures of IO operations reach the compiler in several types: eco/system
has one for files and one for streams, and eco/kernel has its own. This module
gives the compiler a single type for them, `IOError`, with a conversion from
each and one short wording for messages.

@docs IOError
@docs fromFileSystem, fromStream, fromKernel
@docs toString

-}

import Eco.IO.Error
import FileSystem
import Stream


{-| A failed IO operation, classified by what went wrong. Its paths are plain
text, not eco/system's `Path`.

`FileNotFound` means that nothing exists at the path. With the path `""` it
means that an empty path was refused, or that the program could not find out a
path it needed, such as the current directory.

`PermissionDenied` covers both access permissions and a privilege the program
does not have.

`NotADirectory` means that the path, or an entry on it, had to be a directory
and is something else.

`IsADirectory` means that a directory was found where a file was needed.

`AlreadyExists` means that something is already at the path.

`NoSpaceLeft` means that the storage device is full or a quota is used up. Its
path is `Nothing` when none is known.

`TooManyOpenFiles` means that the program, or the whole system, has reached its
limit of open files.

`BrokenPipe` means that the other end of a pipe was closed. Of the conversions
here only `fromKernel` gives it. Its path is `Nothing` when none is known.

`BadFileDescriptor` means that an operation used a file handle that is not open.

`OtherIOError` is any failure that the conversion used did not classify.
`fromStream` classifies none. `message` describes it, and `path` is `Nothing`
when none is known. `tag` is the number eco/kernel gave the kind of failure, and
is 0 for a failure from eco/system. An eco/kernel failure can have the number 0
too.

-}
type IOError
    = FileNotFound String
    | PermissionDenied String
    | NotADirectory String
    | IsADirectory String
    | AlreadyExists String
    | NoSpaceLeft (Maybe String)
    | TooManyOpenFiles
    | BrokenPipe (Maybe String)
    | BadFileDescriptor
    | OtherIOError { tag : Int, path : Maybe String, message : String }


{-| Classifies a failure of an eco/system file operation on `path`.

Where the result carries a path it is `path`, not the one in `err`. A
non-recursive remove of a directory gives `IsADirectory`, and use of a closed
handle gives `BadFileDescriptor`. A kind of failure not told apart here, such as
a broken pipe, gives an `OtherIOError` with eco/system's message.

-}
fromFileSystem : String -> FileSystem.Error -> IOError
fromFileSystem path err =
    case FileSystem.errorKind err of
        FileSystem.NoSuchFileOrDirectory ->
            FileNotFound path

        FileSystem.PermissionDenied ->
            PermissionDenied path

        FileSystem.NotPermitted ->
            PermissionDenied path

        FileSystem.NotADirectory ->
            NotADirectory path

        FileSystem.DirectoryFound ->
            IsADirectory path

        FileSystem.DirectoryRemoveNotRecursive ->
            IsADirectory path

        FileSystem.FileExists ->
            AlreadyExists path

        FileSystem.NoSpace ->
            NoSpaceLeft (nonEmpty path)

        FileSystem.TooManyOpenFiles ->
            TooManyOpenFiles

        FileSystem.HandleClosed ->
            BadFileDescriptor

        _ ->
            OtherIOError { tag = 0, path = nonEmpty path, message = FileSystem.errorToString err }


{-| Converts a stream failure to an `OtherIOError` without a path, whose message
is what `Stream.errorToString` gives.
-}
fromStream : Stream.Error -> IOError
fromStream err =
    OtherIOError { tag = 0, path = Nothing, message = Stream.errorToString err }


{-| Converts a failure of an eco/kernel operation, such as those of `Eco.MVar`,
to the constructor of the same name.
-}
fromKernel : Eco.IO.Error.IOError -> IOError
fromKernel err =
    case err of
        Eco.IO.Error.FileNotFound path ->
            FileNotFound path

        Eco.IO.Error.PermissionDenied path ->
            PermissionDenied path

        Eco.IO.Error.NotADirectory path ->
            NotADirectory path

        Eco.IO.Error.IsADirectory path ->
            IsADirectory path

        Eco.IO.Error.AlreadyExists path ->
            AlreadyExists path

        Eco.IO.Error.NoSpaceLeft path ->
            NoSpaceLeft path

        Eco.IO.Error.TooManyOpenFiles ->
            TooManyOpenFiles

        Eco.IO.Error.BrokenPipe path ->
            BrokenPipe path

        Eco.IO.Error.BadFileDescriptor ->
            BadFileDescriptor

        Eco.IO.Error.OtherIOError r ->
            OtherIOError r


{-| Returns a short description of the failure, for embedding in larger messages.
-}
toString : IOError -> String
toString err =
    case err of
        FileNotFound path ->
            "file not found: " ++ path

        PermissionDenied path ->
            "permission denied: " ++ path

        NotADirectory path ->
            "not a directory: " ++ path

        IsADirectory path ->
            "is a directory: " ++ path

        AlreadyExists path ->
            "already exists: " ++ path

        NoSpaceLeft maybePath ->
            "no space left on device" ++ pathSuffix maybePath

        TooManyOpenFiles ->
            "too many open files"

        BrokenPipe maybePath ->
            "broken pipe" ++ pathSuffix maybePath

        BadFileDescriptor ->
            "bad file descriptor"

        OtherIOError r ->
            r.message ++ pathSuffix r.path


{-| Returns the path in parentheses after a space, or `""` when there is none.
-}
pathSuffix : Maybe String -> String
pathSuffix maybePath =
    case maybePath of
        Just path ->
            " (" ++ path ++ ")"

        Nothing ->
            ""


{-| Returns the string, or `Nothing` when it is empty.
-}
nonEmpty : String -> Maybe String
nonEmpty s =
    if s == "" then
        Nothing

    else
        Just s
