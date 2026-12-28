# extra cases of track c
import sys; sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
def add(n,what,edit,mods,**k): CASES[n]=dict(what=what,mods=mods,edit=edit,**k)
# R76: functions that pass themselves on, in a list with others / to a higher-order function
SELF='''module C exposing (f, g, h)


f : Int -> Int
f n =
    if n <= 0 then
        1

    else
        List.foldl (\\k a -> a + k (n // 3)) n [ f, g, \\q -> q + n ]


g : Int -> Int
g n =
    if n <= 1 then
        n

    else
        app g (n - 2) + app f (n // 2)


h : Int -> Int -> Int
h a b =
    if a <= 0 then
        b

    else
        List.foldl (\\k acc -> k acc 1) a [ h (a - 1), \\x y -> x - y, h (a - 2) ] |> modBy 1000


app : (Int -> Int) -> Int -> Int
app k x =
    if x > 100 then
        k (x // 2)

    else
        k x
'''
SELF=SELF.replace('k acc 1) a [ h (a - 1), \\x y -> x - y, h (a - 2) ]','k acc) a [ h (a - 1), \\x -> x - 1, h (a - 2) ]')
SB='''module B exposing (f, h)


f : Int -> Int
f n =
    if n <= 0 then
        3

    else
        f (n - 1) + 2


h : Int -> Int -> Int
h a b =
    if a > b then
        h b a

    else
        a * 2 + b
'''
SA=main(['B','C'],'''
fns : List (Int -> Int)
fns =
    [ B.f, C.f, C.g, \\n -> n ]


two : List (Int -> Int -> Int)
two =
    [ B.h, C.h, \\a b -> a - b ]


results : Int -> List String
results n =
    List.map (\\g -> String.fromInt (g (n + 7))) fns ++ List.map (\\g -> String.fromInt (g 3 n)) two
''')
add('self','a function that passes itself on, listed with others; B.f is renamed',[('B','(f, h)','(ff, h)'),('B','\nf :','\nff :'),('B','\nf n','\nff n'),('B',' f (n',' ff (n'),('A','B.f','B.ff')],{'A':SA,'B':SB,'C':SELF})
add('selfswap','the same; the order is changed',[('A','B.f, C.f, C.g, \\n -> n','C.g, C.f, B.f, \\n -> n'),('A','B.h, C.h,','C.h, B.h,')],{'A':SA,'B':SB,'C':SELF})
# functions whose result holds lambdas: does the neighbour's lambda reach the key?
def RL(m,op): return f'''module {m} exposing (r)


r : Int -> List (Int -> Int)
r n =
    if n <= 0 then
        []

    else
        (\\x -> x {op} n) :: r (n - 1)
'''
RA=main(['B','C'],'''
fs : List (Int -> List (Int -> Int))
fs =
    [ B.r, C.r ]


results : Int -> List String
results n =
    List.concatMap (\\f -> List.map (\\g -> String.fromInt (g 5)) (f (n + 2))) fs
''')
add('resneigh','B.r and C.r return lists of lambdas and are listed together; B.r is renamed',[('B','(r)','(rr)'),('B','\nr :','\nrr :'),('B','\nr n','\nrr n'),('B',':: r (',':: rr ('),('A','B.r','B.rr')],{'A':RA,'B':RL('B','+'),'C':RL('C','*')})
# if / case / record contexts
IFA=main(['B','C'],'''
pick : Int -> Int -> Int
pick n =
    case modBy 3 n of
        0 ->
            B.f

        1 ->
            C.f

        _ ->
            C.g


results : Int -> List String
results n =
    [ String.fromInt (pick n (n + 4)), String.fromInt (pick (n + 1) 5) ]
''')
add('selfcase','a case that gives one of three functions; B.f is renamed',[('B','(f, h)','(ff, h)'),('B','\nf :','\nff :'),('B','\nf n','\nff n'),('B',' f (n',' ff (n'),('A','B.f','B.ff')],{'A':IFA,'B':SB,'C':SELF})
# R51 variants: first variable is comparable / appendable / compappend
S51='''module B exposing (b)


size : List a -> Int
size xs =
    case xs of
        [] ->
            0

        _ :: rest ->
            1 + size rest


b : Int -> List Int -> List Int
b n xs =
    size [] :: size (List.repeat n Nothing) :: xs
'''
A51=main(['B'],'''
results : Int -> List String
results n =
    List.map String.fromInt (B.b n [ 1, 2, n ])
''')
for k,t in (('num','number'),('cmp','comparable'),('app','appendable'),('cap','compappend')):
    body={'num':'x + 1','cmp':'max x x','app':'x ++ x','cap':'max (x ++ x) x'}[k]
    add('first_'+k,f'an unused first function on {t}',[('A','\nresults :',f'\naa : {t} -> {t}\naa x =\n    {body}\n\n\nresults :')],{'A':A51,'B':S51})
