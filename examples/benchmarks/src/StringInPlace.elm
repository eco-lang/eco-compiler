module StringInPlace exposing (benchEqMixed, benchSliceWalk)

{-| String operations that eco's runtime does without copying (plans/string-rope-search-in-place.md,
W0), on the text of `StringSearch`.

  - `benchSliceWalk` (string-slice-walk) consumes a 256 Ki-unit UTF-16 String as a hand-written
    parser does, `size` rounds: chunk by chunk with `String.left` and `String.dropLeft`, by
    `String.slice` windows, and unit by unit with `String.uncons`. eco answers each of these with a
    slice of the one String rather than a copy.
  - `benchEqMixed` (string-eq-mixed) compares a million-unit text held in three forms, a rope (built
    by `++`), UTF-8 (decoded from Bytes) and a slice of a UTF-16 String, with each other (equal) and
    with the same three forms of a text that differs in its last unit, by `==` and `compare`, `size`
    rounds. eco reads two Strings of different forms side by side without flattening either.

Checked against the generator: every chunk's tail is the one `StringSearch.chunkTail` gives, the
count of `|` read by `uncons` is the generator's, and the comparisons give `True`, `False`, `GT` and
`LT` as the texts were built.

-}

import StringSearch


chunkLen : Int
chunkLen =
    4096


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

        -- `|` in the first `steps` units: two per chunk.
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


benchEqMixed : Int -> Bool
benchEqMixed rounds =
    let
        x =
            StringSearch.text chunkLen 256

        len =
            String.length x

        -- `x` with its last unit, `>` (chunk 255 has a tag), replaced by `!`, which orders before it.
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
