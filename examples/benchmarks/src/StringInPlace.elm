module StringInPlace exposing (benchEqMixed, benchSliceWalk)

{-| Times String operations that a runtime can do without copying the text: cutting a String into
pieces, and comparing Strings that were made in different ways. The text is the one
that `StringSearch.text` makes, in chunks of 4,096 UTF-16 units.

  - `benchSliceWalk` (string-slice-walk) goes through a text of 64 chunks in pieces, as a
    handwritten parser might.
  - `benchEqMixed` (string-eq-mixed) compares equal and unequal texts of 256 chunks with `==`, `/=`
    and `compare`. The two sides of a comparison were made in different ways.

A workload takes a number of rounds and returns whether its checks passed in all of them. What the
checks expect follows from how the text is built.

-}

import StringSearch


{-| The length of a chunk of the text, in UTF-16 units.
-}
chunkLen : Int
chunkLen =
    4096


{-| Goes through a text of 64 chunks, as `StringSearch.forceUtf16` returns it, in pieces, and returns
whether the pieces were right in every round.

A round first takes the text apart chunk by chunk with `String.left` and `String.dropLeft`, and
compares the last 16 units of each chunk with `StringSearch.chunkTail`. It then takes the first four
chunks apart one character at a time with `String.uncons`, and counts the `|` among them.

The same 16 units of each chunk are also cut out with `String.slice` and compared. That is written
outside the round, as one test whose answer the rounds share.

-}
benchSliceWalk : Int -> Bool
benchSliceWalk rounds =
    let
        count =
            64

        hay =
            StringSearch.forceUtf16 (StringSearch.text chunkLen count)

        is =
            List.range 0 (count - 1)

        byLeftDrop rest i ok =
            if i == count then
                ok

            else
                byLeftDrop (String.dropLeft chunkLen rest)
                    (i + 1)
                    (ok && String.right 16 (String.left chunkLen rest) == StringSearch.chunkTail i)

        bySlice =
            List.all (\i -> String.slice (i * chunkLen + chunkLen - 16) ((i + 1) * chunkLen) hay == StringSearch.chunkTail i) is

        -- The number of units to read: four chunks, with two `|` in each.
        steps =
            4 * chunkLen

        pipes s left acc =
            if left == 0 then
                acc

            else
                case String.uncons s of
                    Just ( c, rest ) ->
                        pipes rest
                            (left - 1)
                            (if c == '|' then
                                acc + 1

                             else
                                acc
                            )

                    Nothing ->
                        acc

        round () =
            byLeftDrop hay 0 True && bySlice && pipes hay steps 0 == 8
    in
    List.foldl
        (\_ c ->
            if round () then
                c + 1

            else
                c
        )
        0
        (List.range 1 rounds)
        == rounds


{-| Compares two texts of 256 chunks, each made in three ways, and returns whether the eight
comparisons of a round gave the expected answers in every round.

The second text differs from the first only in its last unit, where `!` replaces a `>`, so it orders
before the first. The three ways are the text as `++` built it, the text decoded from Bytes, and a
slice of a longer String. The two sides of a comparison were made in different ways.

-}
benchEqMixed : Int -> Bool
benchEqMixed rounds =
    let
        x =
            StringSearch.text chunkLen 256

        len =
            String.length x

        -- The last unit of `x` is `>`, because chunk 255 has a tag, and `!` orders before `>`.
        y =
            String.left (len - 1) x ++ "!"

        forms s =
            ( s
            , StringSearch.decodeAscii s
            , String.slice 1 (len + 1) (StringSearch.forceUtf16 ("é" ++ s))
            )

        ( ropeX, utf8X, sliceX ) =
            forms x

        ( ropeY, utf8Y, sliceY ) =
            forms y

        round () =
            [ ropeX == utf8X
            , ropeX == sliceX
            , utf8X == sliceX
            , ropeX /= utf8Y
            , sliceX /= ropeY
            , utf8X /= sliceY
            , compare ropeX utf8Y == GT
            , compare sliceY utf8X == LT
            ]
                |> List.all identity
    in
    List.foldl
        (\_ c ->
            if round () then
                c + 1

            else
                c
        )
        0
        (List.range 1 rounds)
        == rounds
