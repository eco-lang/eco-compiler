# 04: Examples

eco/core code under the rules of 02 and 03 (with automatic widening on). All examples assume an
eco.json module with these values in scope:

```elm
i8 : Int8
i16 : Int16
i32 : Int32
w16 : Word16
w32 : Word32
n : Int        -- 64-bit
f32 : Float32
f : Float      -- 64-bit
```

Comments show what the compiler inserts (`widen`) where it helps.

## Mixed widths in arithmetic and comparison

```elm
a = i8 + i16        -- a : Int16        widen i8 + i16
b = i32 * w32       -- b : Int          Int32 ⊔ Word32 = Int; both widened
c = n - i8          -- c : Int
d = f32 * f         -- d : Float

big = i8 < w16      -- compares at Int32 (Int8 ⊔ Word16); correct by value
same = i16 == i8    -- compared at Int16
```

## Literals take the type they are used at

```elm
inc = i8 + 1        -- adds at Int8; the 1 is an Int8 literal
half = f32 / 2      -- 2 is a Float32 literal
oops = i8 + 300     -- ERROR after monomorphization: 300 does not fit in Int8
```

## Annotations, arguments and return types are flow sites

```elm
total : Int32
total = i8              -- widen i8

scale : Int32 -> Int32
scale x = x * 3

r1 = scale i16          -- scale (widen i16)
r2 = scale n            -- ERROR: Int does not fit in Int32 (no implicit narrowing)
```

## Branches and list elements meet at their join

```elm
pick : Bool -> Int32
pick flag =
    if flag then i8 else w16      -- branches join at Int32

xs = [ i8, i16, 3 ]                -- xs : List Int16

describe : Maybe Int8 -> Int16
describe m =
    case m of
        Just v ->
            v                      -- widen v

        Nothing ->
            i16
```

## Records

```elm
type alias Counter =
    { count : Int32, label : String }

mk : Counter
mk = { count = i8, label = "x" }   -- construction: widen i8

bump : Counter -> Counter
bump r = { r | count = i8 }        -- record update is a flow site (W3.6): widen i8
```

## Work happens at the inputs' width

```elm
double : Int8 -> Int32
double x = x * 2
-- The multiply happens at Int8, then the result is widened.
-- double 100 == -56   (200 wraps in Int8)

double2 : Int8 -> Int32
double2 x = toInt x * 2
-- toInt's result and the literal have no concrete lower bounds, so they take
-- their upper bound (W4 phase 3): the multiply happens at Int32.
-- double2 100 == 200
```

`double` is the main surprise of "operate at the join"; `double2` is the explicit way to choose a
wider working width.

## Ints and floats do not mix implicitly

```elm
bad1 = i16 + f32               -- ERROR: no common type for Int16 and Float32
ok1  = toFloat i16 + f32       -- toFloat's result is Float32 here
bad2 = n + f                   -- ERROR, exactly as in Elm today
```

## Widening never goes inside containers or functions

```elm
sumAll : List Int16 -> Int16
sumAll = List.foldl (+) 0

s1 = sumAll [ i8, i8 ]                -- fine: elements widen as the literal is built

small : List Int8
small = [ i8 ]

s2 = sumAll small                     -- ERROR: List Int8 is not List Int16
s3 = sumAll (List.map toInt small)    -- explicit; toInt's result is Int16 from context

apply16 : (Int16 -> Int16) -> Int16
apply16 g = g i16

neg8 : Int8 -> Int8
neg8 v = negate v

t = apply16 neg8                      -- ERROR: Int8 -> Int8 is not Int16 -> Int16
```

## A bare value given to a container's operation is fine

```elm
scores : Dict Int16 String

lookup = Dict.get i8 scores    -- k = Int16 from scores' type argument; Dict.get (widen i8) scores
```

## Polymorphic functions: widening at the call, equality inside the body

```elm
clampTo : int -> int -> int -> int
clampTo lo hi v = max lo (min hi v)

c1 = clampTo 0 i16 i8          -- instantiated at Int16; i8 widened

addMixed : int -> int2 -> int
addMixed a b = a + b           -- ERROR: int and int2 are different rigid variables;
                               -- there is no widening between unknown types
```

## Coherence

```elm
both i8 i16 =
    \a -> ( a + i8, a + i16 )
-- a is unconstrained, so phase 2 of W4 equates it with both additions' types,
-- which join at Int16: a : Int16, i8 is widened, the result is ( Int16, Int16 ).
-- The same in every solving order.

pair : Int8 -> ( Int8, Int16 )
pair v =
    let a = v in ( a + i8, a + i16 )
-- a : Int8 (an unannotated let is equality). The first addition is at Int8,
-- the second at Int16 (widen a).

pair2 =
    let a = 5 in ( a + i8, a + i16 )
-- a is a generalized number literal, instantiated separately at each use.
```

## Calling an elm/core package from eco/core code

```elm
-- In an elm.json package (Elm's rules):
--     total : List number -> number
--     total = List.foldl (+) 0

t16 = total [ i8, i16 ]        -- instantiated at Int16 (01, rule T5)

-- If the package's function used a 1000 literal, instantiating it at Int8
-- would be a range error reported here, at the eco call site.
```

## Elm code is unaffected

```elm
area : Float -> Float -> Float
area w h = w * h

count : List a -> Int
count = List.length
```

With only `Int` and `Float` there are no widening edges, so every `≤` behaves as `=`, and this
type-checks and compiles exactly as in Elm.
