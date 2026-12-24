module StreamCodecGzipTest exposing (main)

{-| The compression codecs of `Stream.Transformation` must understand data that others compressed,
work on data that comes in pieces, and report bad data. A codec that only read its own output could
be wrong in both directions and still pass a round trip.

The data is 1 MiB of text. `StreamCodecFixture`, which
`system-kernel/scripts/gen-stream-codec-fixture.js` writes, holds node's zlib output for it in three
formats: gzip, deflate and raw deflate.

  - `gzip fixture`, `deflate fixture`, `raw fixture`: node's output, fed in chunks of 1,000 bytes,
    decompresses to the text.
  - `gzip round trip`, `deflate round trip`, `raw round trip`: the text, written as one chunk, comes
    back from each compressor and its decompressor, in more than one chunk.
  - `gzip compresses`: the gzip output is not empty and is less than 100,000 bytes.
  - `corrupt`, `truncated`: text that is not gzip data, and the first 1,000 bytes of the gzip
    fixture, make the stream fail with `Stream.Failed`.

-}

-- CHECK: gzip fixture: True
-- CHECK: deflate fixture: True
-- CHECK: raw fixture: True
-- CHECK: gzip round trip: True
-- CHECK: deflate round trip: True
-- CHECK: raw round trip: True
-- CHECK: gzip compresses: True
-- CHECK: corrupt: err Failed: incorrect header check
-- CHECK: truncated: err Failed: Unexpected end of compressed data.
-- EXIT: 0

import Bytes exposing (Bytes)
import Bytes.Encode
import Stream
import Stream.Transformation
import StreamCodecFixture
import StreamCodecHelp exposing (base64ToBytes, bytesToString, concatBytes, readAll, splitBytes)
import StreamTestHelp
import System
import Task exposing (Task)


{-| The text that the fixtures hold in compressed form.
-}
data : String
data =
    StreamCodecHelp.codecData StreamCodecFixture.dataSize


{-| Returns "True" if `base64`, fed in small chunks, decompresses to `data`.
-}
decompressFixture : Task Stream.Error (Stream.Transformation Bytes Bytes) -> String -> Task Stream.Error String
decompressFixture decompressor base64 =
    Stream.fromList (splitBytes 1000 (base64ToBytes base64))
        |> Task.andThen (Stream.awaitAndPipeThrough decompressor)
        |> Task.andThen readAll
        |> Task.map (\chunks -> bool (bytesToString (concatBytes chunks) == data))


{-| Returns "True" if `data` survives the compressor and then the decompressor, and comes out in
more than one chunk.
-}
roundTrip : Task Stream.Error (Stream.Transformation Bytes Bytes) -> Task Stream.Error (Stream.Transformation Bytes Bytes) -> Task Stream.Error String
roundTrip compressor decompressor =
    Stream.fromList [ Bytes.Encode.encode (Bytes.Encode.string data) ]
        |> Task.andThen (Stream.awaitAndPipeThrough compressor)
        |> Task.andThen (Stream.awaitAndPipeThrough decompressor)
        |> Task.andThen readAll
        |> Task.map (\chunks -> bool (List.length chunks > 1 && bytesToString (concatBytes chunks) == data))


{-| The number of bytes that `gzip` makes of `data`.
-}
compressedSize : Task Stream.Error Int
compressedSize =
    Stream.fromList [ Bytes.Encode.encode (Bytes.Encode.string data) ]
        |> Task.andThen (Stream.awaitAndPipeThrough Stream.Transformation.gzip)
        |> Task.andThen readAll
        |> Task.map (\chunks -> List.sum (List.map Bytes.width chunks))


{-| Returns "ok" if `gunzip` accepts `input`, or `err` and the reason it failed.
-}
failure : List Bytes -> Task x String
failure input =
    Stream.fromList input
        |> Task.andThen (Stream.awaitAndPipeThrough Stream.Transformation.gunzip)
        |> Task.andThen readAll
        |> StreamTestHelp.describe


{-| Returns the name of a Bool.
-}
bool : Bool -> String
bool b =
    if b then
        "True"

    else
        "False"


main : Platform.Program System.Environment () ()
main =
    StreamTestHelp.program
        (\_ ->
            Task.sequence
                [ decompressFixture Stream.Transformation.gunzip StreamCodecFixture.gzipBase64 |> Task.map (\r -> "gzip fixture: " ++ r)
                , decompressFixture Stream.Transformation.inflate StreamCodecFixture.deflateBase64 |> Task.map (\r -> "deflate fixture: " ++ r)
                , decompressFixture Stream.Transformation.inflateRaw StreamCodecFixture.deflateRawBase64 |> Task.map (\r -> "raw fixture: " ++ r)
                , roundTrip Stream.Transformation.gzip Stream.Transformation.gunzip |> Task.map (\r -> "gzip round trip: " ++ r)
                , roundTrip Stream.Transformation.deflate Stream.Transformation.inflate |> Task.map (\r -> "deflate round trip: " ++ r)
                , roundTrip Stream.Transformation.deflateRaw Stream.Transformation.inflateRaw |> Task.map (\r -> "raw round trip: " ++ r)
                , compressedSize |> Task.map (\n -> "gzip compresses: " ++ bool (n > 0 && n < 100000))
                , failure [ Bytes.Encode.encode (Bytes.Encode.string "this is not gzip data") ] |> Task.map (\r -> "corrupt: " ++ r)
                , failure (List.take 1 (splitBytes 1000 (base64ToBytes StreamCodecFixture.gzipBase64))) |> Task.map (\r -> "truncated: " ++ r)
                ]
        )
