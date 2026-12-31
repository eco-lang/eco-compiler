module U exposing (count, show)

import N


show : List N.Name -> List String
show names =
    List.map (N.toChars >> String.fromList) names


count : N.Name -> Int
count name =
    if String.isEmpty name then
        0

    else
        List.length (N.toChars name) + List.length (List.filter (\c -> c /= 'a') (N.chars name))
