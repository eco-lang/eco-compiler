module Stream.Internal exposing
    ( Readable(..), Transformation(..), Writable(..)
    , Failure(..), Reason(..), decodeReason, encodeFailure, failure
    )

{-| The stream handle types, defined here so that every module of this package can build
and unwrap them, while users see them only through the aliases `Stream` exposes, which
hide the constructors. The failures of streams are here for the same reason, with the text form
in which the kernels report them.

A stream in this package lives in the kernel, not in Elm. The kernel keeps a stream table
whose entries are _stream pairs_: a pair has a writable side, into which values go, and a
readable side, from which values come out, though some kinds of stream use only one of
them. Elm holds only the pair's _stream-table id_, an integer it passes to kernel
functions.

One id names both sides of its pair. Which side a handle means follows from its type and
the kernel function it is given, so rewrapping an id as another of these types moves
between the sides of one pair: `Stream.fromList` writes into a `Writable` and hands back
the same id as a `Readable`, and a `Transformation`'s readable and writable are its own id
wrapped as a `Readable` and a `Writable`. Nothing in the types says whether a particular
`Readable` and `Writable` belong to one pair or to two.

The type parameters are phantom: a handle holds only the id. Nothing checks that the values
on a stream are of the type a handle names; that is up to the code that wraps the id.

When a stream operation fails and the kernel does not simply report the stream closed or locked,
it says why with a string, the _reason_. It may be the text given when the stream was cancelled,
or a _marked_ reason, made by the kernel, which starts with U+0001 or U+0002.
[`decodeReason`](#decodeReason) goes by that first character alone.

-}


{-| The readable side of a stream pair, from which values of type `value` are read.
-}
type Readable value
    = Readable Int


{-| The writable side of a stream pair, into which values of type `value` are written.
-}
type Writable value
    = Writable Int


{-| A stream pair whose writable side takes `input` values and whose readable side gives
`output` values, held as the pair rather than as one of its sides.
-}
type Transformation input output
    = Transformation Int


{-| The failure of the resource behind a stream, as `Stream.Failed` carries it.

`origin` names the kind of resource that failed. The `fromStreamFailure` functions look at it to
tell whether they can read the failure back as their module's own error: `Socket` reads
`"socket"`, `Socket.Tls` reads `"tls"` and `"socket"`, `WebSocket` reads `"websocket"`, `"tls"`
and `"socket"`, `FileSystem` reads `"file"` and `Http.Stream` reads `"http"`. None of them reads
`"pipe"`, `"stdio"`, `"codec"` or `"stream"`, the origin given when the kernel knows no other.

`code` is a code for the failure, such as an errno name (`"ECONNRESET"`), or empty when there is
none. `message` is the text `Stream.failureToString` gives.

-}
type Failure
    = Failure { origin : String, code : String, message : String }


{-| Makes a failure from its origin, code and message.
-}
failure : String -> String -> String -> Failure
failure origin code message =
    Failure { origin = origin, code = code, message = message }


{-| What the reason a kernel gives for a failed stream operation means.

`FailureReason` is a failure of the resource behind the stream.

`EndedReason` means that the stream had already ended.

`ProgramReason` carries an unmarked reason, read as the text a program gave when it cancelled the
stream. A program's text that itself starts with U+0001 or U+0002 is taken for a marked reason.

-}
type Reason
    = FailureReason Failure
    | EndedReason
    | ProgramReason String


{-| Reads a reason as the kernels write it. After U+0001 come the `origin`, `code` and `message`
of a failure, separated by U+001F; without a separator, the whole text is the message and the
other two are empty. A reason starting with U+0002 is an `EndedReason`, whatever follows, and
any other is a `ProgramReason`.
-}
decodeReason : String -> Reason
decodeReason reason =
    if String.startsWith "\u{0001}" reason then
        case String.split "\u{001F}" (String.dropLeft 1 reason) of
            origin :: code :: rest ->
                FailureReason (failure origin code (String.join "\u{001F}" rest))

            _ ->
                FailureReason (failure "" "" (String.dropLeft 1 reason))

    else if String.startsWith "\u{0002}" reason then
        EndedReason

    else
        ProgramReason reason


{-| Writes a failure as a marked reason, which `decodeReason` reads back as the same failure
provided that neither the origin nor the code contains U+001F.
-}
encodeFailure : Failure -> String
encodeFailure (Failure f) =
    "\u{0001}" ++ f.origin ++ "\u{001F}" ++ f.code ++ "\u{001F}" ++ f.message

