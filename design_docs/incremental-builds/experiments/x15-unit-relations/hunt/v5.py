from var import *; from vd import vd; import cases as c
DB='''module B exposing (b)


type Dec a
    = Dec (Int -> a) Int


andThen : (a -> Dec b) -> Dec a -> Dec b
andThen cb (Dec f w) =
    Dec
        (\\i ->
            let
                (Dec g _) =
                    cb (f i)
            in
            g (i + 1)
        )
        (w + 1)


succeed : a -> Dec a
succeed a =
    Dec (\\_ -> a) 0


run : Int -> Dec a -> a
run n (Dec f w) =
    if n > 100 then
        run (n - 1) (Dec f (w + 1))

    else
        f (n + w)


d : Dec Int
d =
    succeed 5 |> andThen (\\k -> Dec (\\i -> i * k) 3)


b : Int -> String
b n =
    String.fromInt (run n d)
'''
a=dict(A=c.MA,B=DB,C=c.KC); C2=c.CASES['known']['edit'][0]; e=dict(a,C=c.KC.replace(C2[1],C2[2]))
if __name__=='__main__':
    show([('case known',a),('no known case',e)],'B_'); vd(a,e,'B_',200,40)
