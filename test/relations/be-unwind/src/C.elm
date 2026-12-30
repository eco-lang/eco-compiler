module C exposing (y)
import H
y : Int -> List String
y n =
    List.map String.fromInt (H.b 4 n ++ List.concatMap (\f -> f 4 n) [ \p q -> [ q, p ], \p q -> [ p, q ] ])
