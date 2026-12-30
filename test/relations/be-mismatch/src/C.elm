module C exposing (y)
import H
y : Int -> List String
y n =
    each (\k -> H.mk (String.fromInt n) k) [ 1, n ]
each : (Int -> { u : Int, v : String, w : Int }) -> List Int -> List String
each f xs =
    case xs of
        [] -> []
        z :: zs -> (f z).v :: String.fromInt (f (z + 1)).u :: each f zs
