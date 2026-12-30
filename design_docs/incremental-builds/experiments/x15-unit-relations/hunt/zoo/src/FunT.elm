module FunT exposing (..)


type Step a
    = Pure (a -> a)
    | Choice (a -> Bool) (Step a) (Step a)
    | Seq (List (Step a))


type alias Handler =
    { name : String, run : Int -> Int }


run : Step a -> a -> a
run step x =
    case step of
        Pure f ->
            f x

        Choice p a b ->
            if p x then
                run a x

            else
                run b x

        Seq steps ->
            List.foldl run x steps


twice : (a -> a) -> a -> a
twice f =
    f >> f
