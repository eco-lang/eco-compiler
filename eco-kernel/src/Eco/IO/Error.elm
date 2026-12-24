module Eco.IO.Error exposing
    ( IOError(..)
    , RawIOError
    , fromKernel, decodeIOError, ofKernelTuple
    , tagFromCode
    , toString
    )

{-| Gives the failure of a kernel operation a type that a program can match on.

A kernel is the part of a package written outside Elm. One way for a kernel
operation to fail is with an _IO error tuple_, `( tag, path, message )`. `tag`
is a number for the kind of failure, `path` is the path it concerns or `""`, and
`message` describes it. `ofKernelTuple` turns the tuple into an `IOError`, and
`decodeIOError` says which number stands for which constructor.

In this package `read`, `take` and `put` of `Eco.MVar` fail this way. Their tag
is 0, which becomes an `OtherIOError`.

@docs IOError, RawIOError
@docs fromKernel, decodeIOError, ofKernelTuple
@docs tagFromCode
@docs toString

-}


{-| A failed IO operation, classified by what went wrong. A path held as a
`String` is `""` when the kernel gave none, and one held as a `Maybe` is then
`Nothing`.

`FileNotFound` means that nothing exists at the path.

`PermissionDenied` covers both access permissions and a privilege the program
does not have.

`NotADirectory` means that something had to be a directory and is not.

`IsADirectory` means that a directory was found where it cannot be used.

`AlreadyExists` means that something is already at the path.

`NoSpaceLeft` means that the storage device is full.

`TooManyOpenFiles` means that the process, or the whole system, has reached its
limit of open files.

`BrokenPipe` means that the reading end of a pipe or connection was closed.

`BadFileDescriptor` means that an operation used a file descriptor that is not
open, or not open for that use.

`OtherIOError` is a failure of any other kind. `tag` is the kernel's number for
it, and `message` is the kernel's description.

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


{-| An IO error tuple as a record. `tag` has the meanings listed at
`decodeIOError`, and `path` is `""` when the kernel gave none.
-}
type alias RawIOError =
    { tag : Int
    , path : String
    , message : String
    }


{-| Converts an IO error tuple, `( tag, path, message )`, to a record.
-}
fromKernel : ( Int, String, String ) -> RawIOError
fromKernel ( tag, path, message ) =
    { tag = tag, path = path, message = message }


{-| Converts a raw failure to the `IOError` its tag stands for: 1 is
`FileNotFound`, 2 `PermissionDenied`, 3 `NotADirectory`, 4 `IsADirectory`,
5 `AlreadyExists`, 6 `NoSpaceLeft`, 7 `TooManyOpenFiles`, 8 `BrokenPipe` and
9 `BadFileDescriptor`. Any other tag gives `OtherIOError`, the one constructor
that keeps the message.
-}
decodeIOError : RawIOError -> IOError
decodeIOError raw =
    case raw.tag of
        1 ->
            FileNotFound raw.path

        2 ->
            PermissionDenied raw.path

        3 ->
            NotADirectory raw.path

        4 ->
            IsADirectory raw.path

        5 ->
            AlreadyExists raw.path

        6 ->
            NoSpaceLeft (nonEmpty raw.path)

        7 ->
            TooManyOpenFiles

        8 ->
            BrokenPipe (nonEmpty raw.path)

        9 ->
            BadFileDescriptor

        _ ->
            OtherIOError
                { tag = raw.tag
                , path = nonEmpty raw.path
                , message = raw.message
                }


{-| Converts an IO error tuple, `( tag, path, message )`, to an `IOError`, by
the numbers `decodeIOError` lists.
-}
ofKernelTuple : ( Int, String, String ) -> IOError
ofKernelTuple =
    fromKernel >> decodeIOError


{-| Returns the tag for the name of a system error, such as `"ENOENT"`, or 0
for a name it does not know. The numbers are those `decodeIOError` reads.
-}
tagFromCode : String -> Int
tagFromCode code =
    case code of
        "ENOENT" ->
            1

        "EACCES" ->
            2

        "EPERM" ->
            2

        "ENOTDIR" ->
            3

        "EISDIR" ->
            4

        "EEXIST" ->
            5

        "ENOSPC" ->
            6

        "EMFILE" ->
            7

        "ENFILE" ->
            7

        "EPIPE" ->
            8

        "EBADF" ->
            9

        _ ->
            0


{-| Returns `Just s`, or `Nothing` when `s` is `""`.
-}
nonEmpty : String -> Maybe String
nonEmpty s =
    if s == "" then
        Nothing

    else
        Just s


{-| Returns a description of `err` to use within a longer message. For an
`OtherIOError` it is the kernel's message, and otherwise fixed words for the
kind of failure. The path follows when the error carries one.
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


{-| Returns the path in parentheses with a space before it, or `""` when there
is none.
-}
pathSuffix : Maybe String -> String
pathSuffix maybePath =
    case maybePath of
        Just path ->
            " (" ++ path ++ ")"

        Nothing ->
            ""
