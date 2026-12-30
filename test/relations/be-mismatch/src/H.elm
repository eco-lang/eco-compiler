module H exposing (mk)
mk : String -> Int -> { u : Int, v : String, w : Int }
mk s n =
    let
        p = if n > 10 then modBy 7 (n * 3) + 4 else if n > 5 then n * 9 - 2 else n * 5 + 11
        q = if p > 10 then modBy 9 (p * 3) + n else if p > 3 then p * 9 - n else p * 5 + n
        r = if q > 12 then modBy 5 (q * 3 + p) else if q > 6 then q * 2 - n else q * 7 + p
    in
    { u = p * q + r, v = s, w = r - q }
