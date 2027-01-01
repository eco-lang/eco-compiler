module A exposing (..)

import B


shout : List String -> List String
shout items =
    over (B.getter 7) (B.rows 2) (List.map fromChars (List.reverse items))


over : (B.Row -> String) -> List B.Row -> List String -> List String
over f rows done =
    case rows of
        a :: b :: _ ->
            f a :: f b :: f a :: f b :: done

        row :: _ ->
            f row :: f row :: done

        [] ->
            done


fromChars : String -> String
fromChars =
    plain


plain : String -> String
plain s =
    s ++ "!"


normalize : String -> String
normalize s =
    s ++ "."


count : Int -> Int
count n =
    List.length (B.rows n)
