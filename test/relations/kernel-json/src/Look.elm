module Look exposing (run)
import Json.Decode as D
import Json.Encode as E


run : Int -> String
run n =
    name (find n 0) n


find : Int -> Int -> Result D.Error String
find n k =
    if n <= 0 then
        Err (D.Failure "no" E.null)

    else if n < 100 then
        Ok (String.fromInt k)

    else
        find (n - 100) (k + 1)


name : Result D.Error String -> Int -> String
name m n =
    if n > 100 then
        name m (n - 100)

    else
        case m of
            Ok x ->
                x

            Err _ ->
                "none"
