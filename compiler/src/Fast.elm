module Fast exposing
    ( Decoder, Step(..), decode, ok, bad
    , unsignedInt8, unsignedInt16, unsignedInt32, signedInt32, float64, bytes, string
    , succeed, fail, failAs, map, map2, map3, map4, map5, andThen, loop
    , failIf, list
    )

{-| A decoder library in direct style, with the names of `Bytes.Decode`.

A decoder is a plain function from the bytes and an offset to the next offset and the value. Nothing is hidden in a
closure that the compiler cannot see through: `map`, `andThen` and the rest are ordinary Elm functions, the pair comes
back in registers, and a decoder that calls itself is a loop or a direct call.

The only primitive is a read at an offset through `Bytes.Decode.decode`, with the decoder written out at the call, which
the compiler turns into a bounds check and a load (bytes fusion).

**Failure.** A read that fails gives the offset `bad`. It is beyond any file and stays so when added to, so every
later read fails as well, and `decode` checks the last offset once. The value beside a bad offset is one that nobody
looks at: 0, the empty string, or whatever `fail` or `failAs` was given. Two rules follow for the writer of a decoder:
a decoder that calls itself must not do so on the value of a failed read forever (make tag 0, the value of a failed
read, a case that does not recurse), and a loop over a count must stop at a bad offset (`loop` does).

@docs Decoder, Step, decode, ok, bad
@docs unsignedInt8, unsignedInt16, unsignedInt32, signedInt32, float64, bytes, string
@docs succeed, fail, failAs, map, map2, map3, map4, map5, andThen, loop

-}

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D


type alias Decoder a =
    Bytes -> Int -> ( Int, a )


type Step state a
    = Loop state
    | Done a


bad : Int
bad =
    4503599627370496


ok : Bytes -> Int -> Bool
ok b off =
    off <= Bytes.width b


decode : Decoder a -> Bytes -> Maybe a
decode d b =
    let
        ( off, a ) =
            d b 0
    in
    if off <= Bytes.width b then
        Just a

    else
        Nothing



-- ====== READS ======


unsignedInt8 : Decoder Int
unsignedInt8 b off =
    case D.decode (D.bytes off |> D.andThen (\_ -> D.unsignedInt8)) b of
        Just v ->
            ( off + 1, v )

        Nothing ->
            ( bad, 0 )


unsignedInt16 : Endianness -> Decoder Int
unsignedInt16 e b off =
    case e of
        BE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.unsignedInt16 BE)) b of
                Just v ->
                    ( off + 2, v )

                Nothing ->
                    ( bad, 0 )

        LE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.unsignedInt16 LE)) b of
                Just v ->
                    ( off + 2, v )

                Nothing ->
                    ( bad, 0 )


unsignedInt32 : Endianness -> Decoder Int
unsignedInt32 e b off =
    case e of
        BE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.unsignedInt32 BE)) b of
                Just v ->
                    ( off + 4, v )

                Nothing ->
                    ( bad, 0 )

        LE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.unsignedInt32 LE)) b of
                Just v ->
                    ( off + 4, v )

                Nothing ->
                    ( bad, 0 )


signedInt32 : Endianness -> Decoder Int
signedInt32 e b off =
    case e of
        BE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.signedInt32 BE)) b of
                Just v ->
                    ( off + 4, v )

                Nothing ->
                    ( bad, 0 )

        LE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.signedInt32 LE)) b of
                Just v ->
                    ( off + 4, v )

                Nothing ->
                    ( bad, 0 )


float64 : Endianness -> Decoder Float
float64 e b off =
    case e of
        BE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.float64 BE)) b of
                Just v ->
                    ( off + 8, v )

                Nothing ->
                    ( bad, 0 )

        LE ->
            case D.decode (D.bytes off |> D.andThen (\_ -> D.float64 LE)) b of
                Just v ->
                    ( off + 8, v )

                Nothing ->
                    ( bad, 0 )


{-| The next `n` bytes. A negative `n` fails.
-}
bytes : Int -> Decoder Bytes
bytes n b off =
    case D.decode (D.bytes off |> D.andThen (\_ -> D.bytes n)) b of
        Just v ->
            ( off + n, v )

        Nothing ->
            ( bad, b )


{-| The next `n` bytes as a string. A negative `n` and bytes that are not UTF-8 fail.
-}
string : Int -> Decoder String
string n b off =
    case D.decode (D.bytes off |> D.andThen (\_ -> D.string n)) b of
        Just v ->
            ( off + n, v )

        Nothing ->
            ( bad, "" )



-- ====== COMBINATORS ======


succeed : a -> Decoder a
succeed a _ off =
    ( off, a )


{-| Fails. The value is never looked at.
-}
fail : a -> Decoder a
fail a _ _ =
    ( bad, a )


{-| Fails, with the value that `d` gives when all its reads fail: `d` is run at the bad offset, and a decoder run there
ends at a bad offset. `d` must not call itself on the value of a failed read.
-}
failAs : Decoder a -> Decoder a
failAs d b _ =
    d b bad


{-| Fails if the condition holds, and is `d` otherwise.
-}
failIf : Bool -> Decoder a -> Decoder a
failIf condition d b off =
    d b
        (if condition then
            bad

         else
            off
        )


map : (a -> b) -> Decoder a -> Decoder b
map f d b off =
    let
        ( o, a ) =
            d b off
    in
    ( o, f a )


map2 : (a -> b -> c) -> Decoder a -> Decoder b -> Decoder c
map2 f da db b off =
    let
        ( o1, x ) =
            da b off

        ( o2, y ) =
            db b o1
    in
    ( o2, f x y )


map3 : (a -> b -> c -> d) -> Decoder a -> Decoder b -> Decoder c -> Decoder d
map3 f da db dc b off =
    let
        ( o1, x ) =
            da b off

        ( o2, y ) =
            db b o1

        ( o3, z ) =
            dc b o2
    in
    ( o3, f x y z )


map4 : (a -> b -> c -> d -> e) -> Decoder a -> Decoder b -> Decoder c -> Decoder d -> Decoder e
map4 f da db dc dd b off =
    let
        ( o1, x ) =
            da b off

        ( o2, y ) =
            db b o1

        ( o3, z ) =
            dc b o2

        ( o4, w ) =
            dd b o3
    in
    ( o4, f x y z w )


map5 : (a -> b -> c -> d -> e -> g) -> Decoder a -> Decoder b -> Decoder c -> Decoder d -> Decoder e -> Decoder g
map5 f da db dc dd de b off =
    let
        ( o1, x ) =
            da b off

        ( o2, y ) =
            db b o1

        ( o3, z ) =
            dc b o2

        ( o4, w ) =
            dd b o3

        ( o5, v ) =
            de b o4
    in
    ( o5, f x y z w v )


andThen : (a -> Decoder b) -> Decoder a -> Decoder b
andThen f d b off =
    let
        ( o, a ) =
            d b off
    in
    f a b o


{-| A list of `count` items, one after the other. It stops at a failed read.
-}
list : Int -> Decoder a -> Decoder (List a)
list count item b off =
    if count <= 32 then
        listShort item count b off

    else
        listGo item count [] b off


{-| A short list read by plain recursion: the list is built in order, so nothing is reversed. The depth of the
recursion is the count, which `list` keeps to 32.
-}
listShort : Decoder a -> Int -> Bytes -> Int -> ( Int, List a )
listShort item left b off =
    if left <= 0 then
        ( off, [] )

    else
        let
            ( o1, x ) =
                item b off
        in
        if o1 >= bad then
            ( bad, [] )

        else
            let
                ( o2, rest ) =
                    listShort item (left - 1) b o1
            in
            ( o2, x :: rest )


listGo : Decoder a -> Int -> List a -> Bytes -> Int -> ( Int, List a )
listGo item left acc b off =
    if left <= 0 then
        ( off, List.reverse acc )

    else
        let
            ( next, a ) =
                item b off
        in
        if next >= bad then
            ( bad, [] )

        else
            listGo item (left - 1) (a :: acc) b next


{-| Repeats `step` until it is `Done`. At a failed read it stops with `dummy`, which is never looked at: so a count that
damaged bytes made large costs no more than the reads that are there.
-}
loop : a -> state -> (state -> Decoder (Step state a)) -> Decoder a
loop dummy state step b off =
    let
        ( next, s ) =
            step state b off
    in
    if next >= bad then
        ( bad, dummy )

    else
        case s of
            Loop st ->
                loop dummy st step b next

            Done a ->
                ( next, a )
