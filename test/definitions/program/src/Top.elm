module Top exposing (result)

import Mid


result : Int -> Int
result n =
    Mid.through n + Mid.chosen n + Mid.fixed n + List.sum (Mid.partly [ n ]) + Mid.cost n 2 + Mid.colored n
