module LargeBytesHoldChurnTest exposing (main)

{-| Checks that memory stays bounded when many large `Bytes` are dropped while a major collection is
marking. While a mark cycle runs, a dead young large body is not freed but deferred to the end of
the cycle. A cycle that ran its full schedule however much it had deferred would hold a whole
cycle's worth of dropped bodies, which here can be gigabytes. The runtime instead ends the cycle
early once the deferred bytes reach a bound.

One 64 MiB `Bytes` is held for the whole run, while 2 GiB from `/dev/zero` streams through as fresh
`Bytes` of 64 KiB, each dropped after it is counted, as in LargeBytesChurnTest. The held body is
there to make a major collection start. The resident set is sampled once 64 MiB have been read and
the held body is built, and again at the end, and must grow by less than 512 MiB in between.

-}

-- CHECK: held: 67108864 bytes
-- CHECK: read: 2147483648 bytes
-- CHECK: rss growth under 512 MiB: True
-- EXIT: 0

import Bytes exposing (Bytes)
import Bytes.Encode as E
import FileTestHelp exposing (file)
import Stream
import System
import FileSystem as File
import Path
import Task exposing (Task)
import WebSocketTestHelp as W


{-| The size of the `Bytes` held for the whole run.
-}
heldBytes : Int
heldBytes =
    64 * 1024 * 1024


{-| How many bytes are read before the first sample, so that warming up is not counted as growth.
-}
warmupBytes : Int
warmupBytes =
    64 * 1024 * 1024


{-| The growth of the resident set that fails the test, in KiB.
-}
limitKiB : Int
limitKiB =
    512 * 1024


{-| Returns `heldBytes` bytes of copies of `b`, built in one allocation. Doubling would leave the
blocks of the intermediate bodies committed, and the major trigger compares the bytes in use with
the committed bytes.
-}
grow : Bytes -> Bytes
grow b =
    E.encode (E.sequence (List.repeat (heldBytes // Bytes.width b) (E.bytes b)))


{-| Reads until the stream closes. Returns the number of bytes read, the size of the held `Bytes`,
and the first sample of the resident set, in KiB.

The first chunk seeds the held `Bytes`, which is passed along so that it stays live. The sample is
taken at the first later chunk with which the count reaches `warmupBytes`.

-}
drain : Stream.Readable Bytes -> Int -> Maybe Bytes -> Maybe Int -> Task String ( Int, Int, Maybe Int )
drain r n held rss0 =
    Stream.read r
        |> Task.map Just
        |> Task.onError
            (\e ->
                case e of
                    Stream.Closed ->
                        Task.succeed Nothing

                    _ ->
                        Task.fail (Stream.errorToString e)
            )
        |> Task.andThen
            (\chunk ->
                case chunk of
                    Nothing ->
                        Task.succeed ( n, Maybe.withDefault 0 (Maybe.map Bytes.width held), rss0 )

                    Just b ->
                        let
                            n2 =
                                n + Bytes.width b
                        in
                        case held of
                            Nothing ->
                                drain r n2 (Just (grow b)) rss0

                            Just _ ->
                                if rss0 == Nothing && n2 >= warmupBytes then
                                    W.rssKiB |> Task.andThen (\rss -> drain r n2 held (Just rss))

                                else
                                    drain r n2 held rss0
            )


{-| Streams 2 GiB of zeros through `drain`, and returns the lines to print. The last one, the growth
itself, is not checked.
-}
run : a -> Task String (List String)
run _ =
    file (File.readFileStream (File.Between { start = 0, end = 2147483647 }) (Path.fromPosixString "/dev/zero"))
        |> Task.andThen (\r -> drain r 0 Nothing Nothing)
        |> Task.andThen
            (\( n, h, rss0 ) ->
                W.rssKiB
                    |> Task.map
                        (\rss1 ->
                            let
                                growth =
                                    rss1 - Maybe.withDefault rss1 rss0
                            in
                            [ "held: " ++ String.fromInt h ++ " bytes"
                            , "read: " ++ String.fromInt n ++ " bytes"
                            , "rss growth under 512 MiB: "
                                ++ (if growth < limitKiB then
                                        "True"

                                    else
                                        "False"
                                   )
                            , "rss growth KiB: " ++ String.fromInt growth
                            ]
                    )
            )


main : Platform.Program System.Environment () ()
main =
    FileTestHelp.program run
