module K.Base exposing (Op(..), applyOp, mkAdd, pick, runOps, twiceI)

{-| X7b input, lowest module. All of these are NON-generic: under rule K their
specs are home-owned only at the canonical seed key; a caller passing its own
lambda (twiceI, Op) shapes the key and makes the spec requester-owned.
-}


type Op
    = Op (Int -> Int)


twiceI : (Int -> Int) -> Int -> Int
twiceI f x =
    f (f x)


applyOp : Op -> Int -> Int
applyOp (Op f) x =
    f x


runOps : List Op -> Int -> List Int
runOps ops x =
    List.map (\op -> applyOp op x) ops


mkAdd : Int -> (Int -> Int)
mkAdd k =
    \x -> x + k


pick : Bool -> (Int -> Int)
pick b =
    if b then
        \x -> x * 2

    else
        \x -> x - 2
