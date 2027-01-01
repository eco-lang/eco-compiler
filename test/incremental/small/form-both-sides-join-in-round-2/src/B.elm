module B exposing (differ)

import T


differ : T.T -> T.T -> List T.T -> Int
differ a b seen =
    case seen of
        [] ->
            if a /= b then
                T.size 1

            else
                2

        c :: rest ->
            differ c b rest
