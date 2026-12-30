module Compiler.Core.StableHash exposing
    ( State, init, string, strings, int, finish
    , typeKeyBase
    , Lane2, init2, string2, finish2
    , Wide, initW, wordW, intW, stringW, pairW, finishW
    )

{-| Names and keys that the compiler writes into its output must be the same
whichever host runs the compiler: JavaScript, native code or the JVM. This
module provides hashes for them whose arithmetic gives the same number on every
host.

It does so by using only `*`, `+` and `remainderBy` on non-negative whole
numbers and keeping every intermediate result below 2^53. Such numbers are exact
both as JavaScript's floating-point numbers and as 64-bit integers.

A _part_ is a number `x` below a prime `p` just under 2^26. Hashing a number `w`
into it replaces `x` by `(x * m + w) mod p`, where `m` is the part's multiplier.
A _lane_ is two parts with different primes and multipliers, and its hash packs
them into one number, `a * 2^26 + b`, in [0, 2^52).

There are two lanes. Each has primes and multipliers of its own, not only its
own starting state: with the same primes and multipliers, two strings of equal
length that collide from one starting state would collide from every other.

`State` is the first lane alone, and `Lane2` the second. Both take strings,
one character code at a time, and end each string with the character U+0001, so
that `"ab"` then `"c"` is not the same input as `"a"` then `"bc"`. A string that
itself contains U+0001 can still be the same input as two strings.

@docs State, init, string, strings, int, finish
@docs typeKeyBase
@docs Lane2, init2, string2, finish2

`Wide` runs both lanes at once and takes whole numbers as well as strings. A
structure can so be hashed node by node, with a child written as its own
finished hash (`pairW`). It ends a string with 2^21 + 1, which is above every
character code, where `State` and `Lane2` use U+0001.

The numbers it takes may be as large as 2^52 - 1. That is the tightest case of
the bound above: the largest multiplier is 16777619, just over 2^24, so `x * m`
is below 2^51, and the sum with `w` is below 2^53.

@docs Wide, initW, wordW, intW, stringW, pairW, finishW

-}


{-| The running state of a hash in the first lane. It starts as `init`, takes
strings with `string` and `strings` and an integer with `int`, and gives its
hash with `finish`.
-}
type State
    = State Int Int


{-| The prime of the first part of the first lane, 5 below 2^26.
-}
p1 : Int
p1 =
    67108859


{-| The prime of the second part of the first lane, 27 below 2^26.
-}
p2 : Int
p2 =
    67108837


{-| The multiplier of the first part of the first lane. It is just above 2^24,
and its product with a number below `p1` is below 2^51.
-}
m1 : Int
m1 =
    16777619


{-| The multiplier of the second part of the first lane.
-}
m2 : Int
m2 =
    40503


{-| The state before anything is hashed. Neither part starts at 0.
-}
init : State
init =
    State 1 7


{-| Hashes the code of one character into both parts, with no separator.
-}
char : Char -> State -> State
char c (State a b) =
    let
        code : Int
        code =
            Char.toCode c
    in
    -- Both operands are non-negative, so `remainderBy` gives what `modBy` would.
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


{-| Hashes `n` written in decimal, as `string` does, so it is the same input as
that string.
-}
int : Int -> State -> State
int n st =
    string (String.fromInt n) st


{-| Returns the hash of everything hashed into the state, a number in
[0, 2^52).
-}
finish : State -> Int
finish (State a b) =
    a * 67108864 + b


{-| The number, 2^32, to add to a hash that serves as the key of a type. It puts
the key above every type id below 2^32, such as one counted up from 0.
-}
typeKeyBase : Int
typeKeyBase =
    4294967296



-- ====== SECOND LANE ======


{-| The running state of a hash in the second lane. It starts as `init2`, takes
strings with `string2`, and gives its hash with `finish2`.
-}
type Lane2
    = Lane2 Int Int


{-| The second lane before anything is hashed.
-}
init2 : Lane2
init2 =
    Lane2 3 11


{-| Hashes the code of one character into both parts of the second lane, with no
separator.
-}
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


{-| Returns the hash of everything hashed into the second lane, a number in
[0, 2^52).
-}
finish2 : Lane2 -> Int
finish2 (Lane2 a b) =
    a * 67108864 + b



-- ====== BOTH LANES, WITH NUMBERS ======


{-| The running state of a hash in both lanes at once. It starts as `initW`,
takes numbers and strings with the functions below, and gives its pair of hashes
with `finishW`.
-}
type Wide
    = Wide Int Int Int Int


{-| Both lanes before anything is hashed, starting as `init` and `init2` do.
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


{-| Folds any `Int` into both lanes: a number in [0, 2^50) as itself, and any
other as the marker 2^51 followed by the number written in decimal, as `stringW`
folds it.
-}
intW : Int -> Wide -> Wide
intW n h =
    if n >= 0 && n < 1125899906842624 then
        wordW n h

    else
        stringW (String.fromInt n) (wordW 2251799813685248 h)


{-| Folds the character codes of `s` into both lanes, then the separator
2^21 + 1.
-}
stringW : String -> Wide -> Wide
stringW s h =
    wordW 2097153 (String.foldl (\ch acc -> wordW (Char.toCode ch) acc) h s)


{-| Folds a hash that `finishW` gave into both lanes, as its two numbers.
-}
pairW : ( Int, Int ) -> Wide -> Wide
pairW ( x, y ) h =
    wordW y (wordW x h)


{-| Returns the hash of everything folded in, as one number in [0, 2^52) for
each lane, the first lane first.
-}
finishW : Wide -> ( Int, Int )
finishW (Wide a b c d) =
    ( a * 67108864 + b, c * 67108864 + d )
