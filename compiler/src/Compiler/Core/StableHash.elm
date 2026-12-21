module Compiler.Core.StableHash exposing
    ( State, init, string, strings, int, finish
    , typeKeyBase
    , Lane2, init2, string2, finish2
    , Wide, initW, wordW, intW, stringW, pairW, finishW
    )

{-| A string hash that gives the same number on every host the compiler runs
on: the JavaScript build, the native build and the JVM build. The stable
emitted names of NAME\_001 (`Compiler.IR.Mono.StableNames`) are built from it,
and a bootstrap compares the names that two hosts emit, so the hash must not
depend on the host.

Neither of the obvious hashes qualifies. `FNV.hash` gives other numbers on the
native kernel than on the JavaScript one, and eco's `Bitwise` works on 64 bits
where JavaScript's works on 32 (CGEN\_085). So this hash uses only `*`, `+` and
`remainderBy` (which is `modBy` on these) on non-negative values below 2^53, which are exact both as JavaScript
doubles and as 64-bit integers.

The state is two multiplicative hashes, each reduced modulo its own prime just
below 2^26:

  - `a` modulo 67108859 (2^26 - 5), with multiplier 16777619;
  - `b` modulo 67108837 (2^26 - 27), with multiplier 40503.

Each step computes `a * 16777619 + code`, which is below 2^26 \* 2^24 + 2^21
< 2^51, and `b * 40503 + code`, which is smaller still. `finish` packs the two
into `a * 2^26 + b`, in [0, 2^52).

`string` ends every string with the separator character U+0001, so that hashing
`"ab"` then `"c"` differs from hashing `"a"` then `"bc"`.

A second, independent hash of the same kind, `Lane2` (`init2`, `string2`,
`finish2`), is the second lane of a type descriptor's key (CGEN\_109,
`Compiler.IR.Mono.StableNames.typeKeyPair`). It has its own primes and
multipliers, not only its own starting state: with the same primes and
multipliers, two strings of equal length that collide from one starting state
collide from every other, so a second seed alone would not be independent. Its
`a` part is reduced modulo 67108819 with multiplier 12582917, and its `b` part
modulo 67108777 with multiplier 98317; the bounds above hold for them too.

@docs State, init, string, strings, int, finish
@docs typeKeyBase
@docs Lane2, init2, string2, finish2

A third form, `Wide` (`initW` .. `finishW`), runs both lanes at once and takes
whole numbers as well as strings: `wordW` folds a number below 2^52 in one step
per part, so a structure can be hashed node by node, a child written as its own
finished hash (`pairW`). It is the hash of the monomorphization keys
(`names.monoKeys`, NAME\_002), which are kept as the pair `finishW` gives, a
104-bit value. Each part `x` steps to `(x * m + w) mod p` with its lane's `m`
and `p`; with `x < 2^26`, `m < 2^24` and `w < 2^52` the sum is below 2^53, so it
is exact on every host. A string is its characters' codes then the separator
2^21 + 1, which no character code reaches.

@docs Wide, initW, wordW, intW, stringW, pairW, finishW

-}


{-| The running state of a hash.
-}
type State
    = State Int Int


p1 : Int
p1 =
    67108859


p2 : Int
p2 =
    67108837


m1 : Int
m1 =
    16777619


m2 : Int
m2 =
    40503


{-| The state before anything is hashed.
-}
init : State
init =
    State 1 7


char : Char -> State -> State
char c (State a b) =
    let
        code : Int
        code =
            Char.toCode c
    in
    -- Both operands are non-negative, so `remainderBy` is `modBy`, and cheaper.
    State (remainderBy p1 (a * m1 + code)) (remainderBy p2 (b * m2 + code))


{-| Hashes the characters of `s`, then the separator U+0001.
-}
string : String -> State -> State
string s st =
    char '\u{0001}' (String.foldl char st s)


{-| Hashes each string in order, as `string` does.
-}
strings : List String -> State -> State
strings ss st =
    List.foldl string st ss


{-| Hashes the decimal digits of `n`, as `string` does.
-}
int : Int -> State -> State
int n st =
    string (String.fromInt n) st


{-| The hash of everything hashed into the state: a number in [0, 2^52).
-}
finish : State -> Int
finish (State a b) =
    a * 67108864 + b


{-| 2^32: the base that a stable type key is offset from, so that a key is
never mistaken for a dense type id.
-}
typeKeyBase : Int
typeKeyBase =
    4294967296



-- ====== SECOND LANE ======


{-| The running state of the second lane, `init2` .. `finish2` (see the
module docs).
-}
type Lane2
    = Lane2 Int Int


{-| The second lane before anything is hashed.
-}
init2 : Lane2
init2 =
    Lane2 3 11


char2 : Char -> Lane2 -> Lane2
char2 c (Lane2 a b) =
    let
        code : Int
        code =
            Char.toCode c
    in
    Lane2 (remainderBy 67108819 (a * 12582917 + code)) (remainderBy 67108777 (b * 98317 + code))


{-| Hashes the characters of `s`, then the separator U+0001, into the second
lane, as `string` does into the first.
-}
string2 : String -> Lane2 -> Lane2
string2 s st =
    char2 '\u{0001}' (String.foldl char2 st s)


{-| The hash of everything hashed into the second lane: a number in [0, 2^52).
-}
finish2 : Lane2 -> Int
finish2 (Lane2 a b) =
    a * 67108864 + b



-- ====== BOTH LANES, WITH NUMBERS ======


{-| The running state of both lanes (see the module docs).
-}
type Wide
    = Wide Int Int Int Int


{-| Both lanes before anything is hashed.
-}
initW : Wide
initW =
    Wide 1 7 3 11


{-| Folds the number `w`, which must be in [0, 2^52), into both lanes.
-}
wordW : Int -> Wide -> Wide
wordW w (Wide a b c d) =
    Wide (remainderBy 67108859 (a * 16777619 + w))
        (remainderBy 67108837 (b * 40503 + w))
        (remainderBy 67108819 (c * 12582917 + w))
        (remainderBy 67108777 (d * 98317 + w))


{-| Folds any `Int`: a number in [0, 2^50) as itself, anything else as the
marker 2^51 followed by its decimal digits.
-}
intW : Int -> Wide -> Wide
intW n h =
    if n >= 0 && n < 1125899906842624 then
        wordW n h

    else
        stringW (String.fromInt n) (wordW 2251799813685248 h)


{-| Folds the characters of `s`, then the separator 2^21 + 1.
-}
stringW : String -> Wide -> Wide
stringW s h =
    wordW 2097153 (String.foldl (\ch acc -> wordW (Char.toCode ch) acc) h s)


{-| Folds a finished hash (`finishW`), as its two numbers.
-}
pairW : ( Int, Int ) -> Wide -> Wide
pairW ( x, y ) h =
    wordW y (wordW x h)


{-| The hash of everything folded in: one number in [0, 2^52) per lane.
-}
finishW : Wide -> ( Int, Int )
finishW (Wide a b c d) =
    ( a * 67108864 + b, c * 67108864 + d )
