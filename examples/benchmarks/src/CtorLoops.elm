module CtorLoops exposing (benchKnown, benchMaybe, benchSret, benchStep, benchTokens, benchWrapper)

{-| Times the building and matching of custom type values in small loops that do little else.

A custom type value need not become an object in memory. A compiler can choose a cheaper form when
the shape of the type, or the way the value is used, allows it. Each workload has one such shape:

  - `benchWrapper` uses types with one constructor and one field. The field alone could stand for
    the value.
  - `benchMaybe` uses a `Maybe` of a record. The record itself could stand for `Just`.
  - `benchStep` runs a loop whose step function returns `Continue` with a record or `Finish` with a
    result. The record, marked with the constructor, could stand for `Continue`.
  - `benchTokens` uses a type of four constructors, three of which have one field. That field,
    marked with the constructor, could stand for the value.
  - `benchSret` uses a recursive function that returns a pair of Ints. The two Ints could be
    returned without an object to hold them.
  - `benchKnown` matches on values that are built right where they are used. The `case` could be
    decided when the program is compiled.

Whether any of this is done depends on the compiler, its settings and its target.

A workload takes a number of iterations and returns whether its check passed. The check compares its
result with the same figure computed by a loop that builds none of these custom types.

-}


-- ctor-wrapper


{-| A running total.
-}
type Total
    = Total Int


{-| A piece of text that is only measured.
-}
type Label
    = Label String


{-| Returns the total with `i` modulo 7 added.
-}
addTotal : Total -> Int -> Total
addTotal (Total t) i =
    Total (t + modBy 7 i)


{-| Returns a label saying whether `i` is even or odd.
-}
labelFor : Int -> Label
labelFor i =
    if modBy 2 i == 0 then
        Label "even"

    else
        Label "odd"


{-| Returns the number of characters in a label.
-}
labelLength : Label -> Int
labelLength (Label s) =
    String.length s


{-| Returns the final total plus the summed label lengths, for the iterations from `i` up to but not
including `n`. `total` and `lengths` are the figures so far.
-}
wrapperLoop : Int -> Int -> Total -> Int -> Int
wrapperLoop n i total lengths =
    if i >= n then
        let
            (Total t) =
                total
        in
        t + lengths

    else
        wrapperLoop n (i + 1) (addTotal total i) (lengths + labelLength (labelFor i))


{-| Returns the figure `wrapperLoop` should reach, computed without `Total` or `Label`. `acc` is the
figure so far.
-}
wrapperExpected : Int -> Int -> Int -> Int
wrapperExpected n i acc =
    if i >= n then
        acc

    else
        wrapperExpected n
            (i + 1)
            (acc
                + modBy 7 i
                + (if modBy 2 i == 0 then
                    4

                   else
                    3
                  )
            )


{-| Runs `n` iterations that each build and match a `Total Int` and a `Label String`, and checks the
sum of the two figures they give.
-}
benchWrapper : Int -> Bool
benchWrapper n =
    wrapperLoop n 0 (Total 0) 0 == wrapperExpected n 0 0



-- ctor-maybe


{-| The record that `benchMaybe` wraps in a `Maybe`.
-}
type alias Cell =
    { weight : Int, name : String }


{-| The cell that `heavier` rejects.
-}
light : Cell
light =
    { weight = 2, name = "light" }


{-| The cell that `heavier` keeps.
-}
heavy : Cell
heavy =
    { weight = 5, name = "heavy" }


{-| Returns `Nothing`, the light cell or the heavy cell, in turn as `i` goes up.
-}
pick : Int -> Maybe Cell
pick i =
    case modBy 3 i of
        0 ->
            Nothing

        1 ->
            Just light

        _ ->
            Just heavy


{-| Returns the cell if its weight is above 2.
-}
heavier : Cell -> Maybe Cell
heavier c =
    if c.weight > 2 then
        Just c

    else
        Nothing


{-| Returns `acc` plus one figure for each iteration from `i` up to but not including `n`: the
weight of the cell that `pick` and `heavier` leave, or 1 if they leave none.
-}
maybeLoop : Int -> Int -> Int -> Int
maybeLoop n i acc =
    if i >= n then
        acc

    else
        case Maybe.andThen heavier (pick i) of
            Nothing ->
                maybeLoop n (i + 1) (acc + 1)

            Just c ->
                maybeLoop n (i + 1) (acc + c.weight)


{-| Returns the figure `maybeLoop` should reach, computed without a `Maybe`.
-}
maybeExpected : Int -> Int -> Int -> Int
maybeExpected n i acc =
    if i >= n then
        acc

    else
        maybeExpected n
            (i + 1)
            (acc
                + (if modBy 3 i == 2 then
                    5

                   else
                    1
                  )
            )


{-| Runs `n` iterations that each get a `Maybe Cell`, pass it through `Maybe.andThen` and match the
result, and checks the sum of the figures they give.
-}
benchMaybe : Int -> Bool
benchMaybe n =
    maybeLoop n 0 0 == maybeExpected n 0 0



-- ctor-step


{-| What one step of a loop decides.

`Continue` carries the state for the next step.

`Finish` carries the result of the whole loop.

-}
type Step s a
    = Continue s
    | Finish a


{-| Applies `f` to the state `s`, and again to each state it continues with, until it finishes.
Returns the result. It does not return if `f` never finishes.
-}
iterate : (s -> Step s a) -> s -> a
iterate f s =
    case f s of
        Continue next ->
            iterate f next

        Finish a ->
            a


{-| The state of the loop in `benchStep`: the next iteration `i`, the number of iterations `n` and
the sum so far.
-}
type alias StepState =
    { i : Int, n : Int, acc : Int }


{-| Adds `i` modulo 11 to the sum and moves on to the next iteration, or finishes with the sum when
all `n` are done.
-}
step : StepState -> Step StepState Int
step st =
    if st.i >= st.n then
        Finish st.acc

    else
        Continue { st | i = st.i + 1, acc = st.acc + modBy 11 st.i }


{-| Returns the sum that `iterate step` should reach, computed without a `Step`. `acc` is the sum so
far.
-}
stepExpected : Int -> Int -> Int -> Int
stepExpected n i acc =
    if i >= n then
        acc

    else
        stepExpected n (i + 1) (acc + modBy 11 i)


{-| Runs a loop whose step function returns a `Continue` holding a new record `n` times and then a
`Finish`, and checks the sum it finishes with.
-}
benchStep : Int -> Bool
benchStep n =
    iterate step { i = 0, n = n, acc = 0 } == stepExpected n 0 0



-- ctor-tokens


{-| A piece of a made-up text.

`Word` carries the text of a word.

`Sym` carries the text of a symbol.

`Group` carries the tokens inside a group.

`Gap` is an empty space.

-}
type Token
    = Word String
    | Sym String
    | Group (List Token)
    | Gap


{-| Returns a token whose constructor depends on `i` modulo 4. A word is long or short in turn.
-}
tokenFor : Int -> Token
tokenFor i =
    case modBy 4 i of
        0 ->
            Word
                (if modBy 8 i == 0 then
                    "alpha"

                 else
                    "be"
                )

        1 ->
            Sym "+"

        2 ->
            Group [ Word "a", Gap ]

        _ ->
            Gap


{-| Returns a figure for a token: the length of a word, 1 for a symbol, 0 for a gap, and 10 plus the
number of tokens directly inside a group.
-}
score : Token -> Int
score t =
    case t of
        Word s ->
            String.length s

        Sym _ ->
            1

        Group ts ->
            10 + List.length ts

        Gap ->
            0


{-| Returns `acc` plus the scores of the tokens for `i` up to but not including `n`, computed
without a `Token`.
-}
tokensExpected : Int -> Int -> Int -> Int
tokensExpected n i acc =
    if i >= n then
        acc

    else
        tokensExpected n
            (i + 1)
            (acc
                + (case modBy 4 i of
                    0 ->
                        if modBy 8 i == 0 then
                            5

                        else
                            2

                    1 ->
                        1

                    2 ->
                        12

                    _ ->
                        0
                  )
            )


{-| Maps the numbers below `n` to a list of tokens, adds up the scores of the tokens, and checks the
sum.
-}
benchTokens : Int -> Bool
benchTokens n =
    (List.range 0 (n - 1) |> List.map tokenFor |> List.foldl (\t acc -> acc + score t) 0)
        == tokensExpected n 0 0



-- ctor-sret


{-| The number of decimal digits of a number, and their sum, in that order.
-}
type Pair
    = Pair Int Int


{-| Returns the count and the sum of the decimal digits of `x`, which must not be negative.

The recursive call is not a tail call: the `Pair` it returns is taken apart and a new one is built.

-}
digitStats : Int -> Pair
digitStats x =
    if x < 10 then
        Pair 1 x

    else
        let
            (Pair count sum) =
                digitStats (x // 10)
        in
        Pair (count + 1) (sum + modBy 10 x)


{-| Returns `acc` plus one figure for each number from `i` up to but not including `n`: 100 times
its digit count, plus its digit sum.
-}
sretLoop : Int -> Int -> Int -> Int
sretLoop n i acc =
    if i >= n then
        acc

    else
        let
            (Pair count sum) =
                digitStats i
        in
        sretLoop n (i + 1) (acc + count * 100 + sum)


{-| Returns `c` plus the number of decimal digits of `x`, which must not be negative.
-}
digitCount : Int -> Int -> Int
digitCount x c =
    if x < 10 then
        c + 1

    else
        digitCount (x // 10) (c + 1)


{-| Returns `s` plus the sum of the decimal digits of `x`, which must not be negative.
-}
digitSum : Int -> Int -> Int
digitSum x s =
    if x < 10 then
        s + x

    else
        digitSum (x // 10) (s + modBy 10 x)


{-| Returns the figure `sretLoop` should reach, computed without a `Pair`.
-}
sretExpected : Int -> Int -> Int -> Int
sretExpected n i acc =
    if i >= n then
        acc

    else
        sretExpected n (i + 1) (acc + digitCount i 0 * 100 + digitSum i 0)


{-| Finds the digit count and digit sum of each number below `n` with a recursive function that
returns both as a `Pair`, and checks the combined total.
-}
benchSret : Int -> Bool
benchSret n =
    sretLoop n 0 0 == sretExpected n 0 0



-- ctor-known


{-| A shape on a plane.

`Rect` carries its width and its height.

`Square` carries the length of its side.

-}
type Shape
    = Rect Int Int
    | Square Int


{-| Returns the area of a shape.
-}
area : Shape -> Int
area s =
    case s of
        Rect w h ->
            w * h

        Square side ->
            side * side


{-| Returns `acc` plus the areas of one `Rect` and one `Square` for each iteration from `i` up to
but not including `n`. Both shapes are built in the call to `area`.
-}
knownLoop : Int -> Int -> Int -> Int
knownLoop n i acc =
    if i >= n then
        acc

    else
        knownLoop n (i + 1) (acc + area (Rect (modBy 100 i) 3) + area (Square (modBy 13 i)))


{-| Returns the figure `knownLoop` should reach, computed without a `Shape`.
-}
knownExpected : Int -> Int -> Int -> Int
knownExpected n i acc =
    if i >= n then
        acc

    else
        knownExpected n (i + 1) (acc + modBy 100 i * 3 + modBy 13 i * modBy 13 i)


{-| Runs `n` iterations that each build a `Rect` and a `Square` as arguments of `area`, and checks
the sum of the areas.
-}
benchKnown : Int -> Bool
benchKnown n =
    knownLoop n 0 0 == knownExpected n 0 0
