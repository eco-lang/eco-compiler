module Tree exposing (Tree(..), foldr, fromList, insert, map, size)


type Tree a
    = Leaf
    | Node (Tree a) a (Tree a)


insert : comparable -> Tree comparable -> Tree comparable
insert x t =
    case t of
        Leaf ->
            Node Leaf x Leaf

        Node l y r ->
            case compare x y of
                LT ->
                    Node (insert x l) y r

                GT ->
                    Node l y (insert x r)

                EQ ->
                    t


fromList : List comparable -> Tree comparable
fromList xs =
    List.foldl insert Leaf xs


map : (a -> b) -> Tree a -> Tree b
map f t =
    case t of
        Leaf ->
            Leaf

        Node l x r ->
            Node (map f l) (f x) (map f r)


foldr : (a -> b -> b) -> b -> Tree a -> b
foldr f acc t =
    case t of
        Leaf ->
            acc

        Node l x r ->
            foldr f (f x (foldr f acc r)) l


size : Tree a -> Int
size t =
    foldr (\_ n -> n + 1) 0 t
