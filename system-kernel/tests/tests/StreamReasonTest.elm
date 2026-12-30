module StreamReasonTest exposing (suite)

{-| The reason a kernel gives for a failed stream operation is one string, and a marker character
at the start tells a failed resource, a stream that had ended and a program's own cancellation text
apart. Read wrongly, a socket error could reach the program as if it had cancelled the stream
itself. These tests check how `Stream.Internal.decodeReason` reads that string and that
`Stream.Internal.encodeFailure` writes the same form.

What the tests establish:

  - `"\u{0001}origin\u{001F}code\u{001F}message"` is a failure with those three parts, and a
    message may itself contain U+001F.
  - A reason starting with U+0002 means the stream had ended; the text after it is dropped.
  - A reason without a marker, the empty one, and one with U+0001 after its first character are a
    program's own reason, kept as they are.
  - `decodeReason` reads back a failure that `encodeFailure` wrote.

Among what is not tested: a reason that starts with U+0001 but has no separator.

-}

import Expect
import Stream.Internal as Internal exposing (Reason(..))
import Test exposing (Test, describe, test)


{-| The tests of `decodeReason`, and one of `encodeFailure` through it.
-}
suite : Test
suite =
    describe "Stream.Internal reasons"
        [ test "a marked failure has its origin, code and message" <|
            \_ ->
                Internal.decodeReason "\u{0001}socket\u{001F}ECONNRESET\u{001F}read ECONNRESET"
                    |> Expect.equal (FailureReason (Internal.failure "socket" "ECONNRESET" "read ECONNRESET"))
        , test "a failure's message may contain the separator" <|
            \_ ->
                Internal.decodeReason "\u{0001}codec\u{001F}\u{001F}a\u{001F}b"
                    |> Expect.equal (FailureReason (Internal.failure "codec" "" "a\u{001F}b"))
        , test "U+0002 means the stream had ended" <|
            \_ ->
                Internal.decodeReason "\u{0002}WritableStream is closed"
                    |> Expect.equal EndedReason
        , test "a program's reason is kept as it is" <|
            \_ ->
                Internal.decodeReason "stop now"
                    |> Expect.equal (ProgramReason "stop now")
        , test "the empty reason is a program's" <|
            \_ ->
                Internal.decodeReason ""
                    |> Expect.equal (ProgramReason "")
        , test "a marker later in the text does not count" <|
            \_ ->
                Internal.decodeReason "x\u{0001}socket"
                    |> Expect.equal (ProgramReason "x\u{0001}socket")
        , test "encodeFailure round-trips through decodeReason" <|
            \_ ->
                let
                    f =
                        Internal.failure "websocket" "ERR_WS_PROTOCOL" "ERR_WS_PROTOCOL: bad frame"
                in
                Internal.decodeReason (Internal.encodeFailure f)
                    |> Expect.equal (FailureReason f)
        ]
