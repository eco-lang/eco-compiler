module StreamCodecGzipMultiMemberTest exposing (main)

{-| A gzip file may be several complete gzip streams, called members, one after another, which is
what `gzip -c a; gzip -c b` writes and what `zcat` and node's `zlib.gunzipSync` accept.
`Stream.Transformation.gunzip` deliberately does not: it takes one member, as the WHATWG
`DecompressionStream` does, and fails on what follows. Without this test a backend could accept the
second member, or drop it without a word.

On JavaScript that takes care, because node's Gunzip would decode both members (`hello world`). The
codec in Eco/Kernel/Stream.js therefore reads the gzip framing itself, around node's InflateRaw.

The input is the texts "hello " and "world" as two members. It is fed as one chunk, split exactly
where the second member starts, and in chunks of one byte, so that the two bytes that open the
second member come in different chunks. Each way must fail with the same message.

-}

-- CHECK: one chunk: err Failed: Junk found after end of compressed data.
-- CHECK: boundary split: err Failed: Junk found after end of compressed data.
-- CHECK: byte chunks: err Failed: Junk found after end of compressed data.
-- EXIT: 0

import Bytes exposing (Bytes)
import Stream
import Stream.Transformation
import StreamCodecHelp exposing (base64ToBytes, bytesToString, concatBytes, readAll, splitBytes)
import StreamTestHelp
import System
import Task exposing (Task)


{-| Two gzip members, the texts "hello " and "world", one after the other. Made in node, with
`z` as `require('zlib')`, by
`Buffer.concat([z.gzipSync('hello '), z.gzipSync('world')]).toString('base64')`.
-}
twoMembers : Bytes
twoMembers =
    base64ToBytes "H4sIAAAAAAAAA8tIzcnJVwAA9vmB7QYAAAAfiwgAAAAAAAADK88vykkBAEMRdzoFAAAA"


{-| The number of bytes in the first member; the second has 25.
-}
firstMemberLength : Int
firstMemberLength =
    26


{-| Returns the text that `gunzip` makes of `chunks`, or `err` and the reason it failed.
-}
gunzipChunks : List Bytes -> Task x String
gunzipChunks chunks =
    Stream.fromList chunks
        |> Task.andThen (Stream.awaitAndPipeThrough Stream.Transformation.gunzip)
        |> Task.andThen readAll
        |> Task.map (\out -> bytesToString (concatBytes out))
        |> Task.onError (\err -> Task.succeed ("err " ++ Stream.errorToString err))


main : Platform.Program System.Environment () ()
main =
    StreamTestHelp.program
        (\_ ->
            Task.sequence
                [ gunzipChunks [ twoMembers ] |> Task.map (\r -> "one chunk: " ++ r)
                , gunzipChunks (splitBytes firstMemberLength twoMembers) |> Task.map (\r -> "boundary split: " ++ r)
                , gunzipChunks (splitBytes 1 twoMembers) |> Task.map (\r -> "byte chunks: " ++ r)
                ]
        )
