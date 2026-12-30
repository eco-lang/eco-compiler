from bugs2 import *
HD='module Main exposing (main)\n\nimport Platform\n%s\n\nmain : Program () () ()\nmain =\n    Platform.worker { init = \\_ -> let _ = Debug.log "r" (%s) in ( (), Cmd.none ), update = \\_ m -> ( m, Cmd.none ), subscriptions = \\_ -> Sub.none }\n'
P0='''

power : number -> Int -> number
power b n =
    let
        v =
            if n <= 0 then
                1

            else
                b * power b (n - 1)
    in
    v
'''
P1=P0.replace('\n    let\n        v =\n            if n <= 0 then\n                1\n\n            else\n                b * power b (n - 1)\n    in\n    v\n','\n    if n <= 0 then\n        1\n\n    else\n        b * power b (n - 1)\n')
P2='''

pick : number -> Int -> number
pick b n =
    let
        v =
            if n <= 0 then
                1

            else
                b
    in
    v
'''
P3='''

one : number -> number
one b =
    let
        v =
            1
    in
    v
'''
ST=open(H+'/zoo/src/State.elm').read().split('\n\n\n',1)[1]
SL=ST.replace('succeed a =\n    State (\\s -> ( a, s ))','succeed a =\n    let\n        v =\n            State (\\s -> ( a, s ))\n    in\n    v')
SU='\n\n'+'%s'+'\n\n\ntag : String -> State Int String\ntag s =\n    map (\\n -> s ++ String.fromInt n) (get |> andThen (\\n -> map (always n) (put (n + 1))))\n'
cases={'power let Float':(P0,'power 1.5 3'),'power plain Float':(P1,'power 1.5 3'),'power let Int':(P0,'power 2 3'),'pick let Float':(P2,'pick 1.5 3'),'one let Float':(P3,'one 1.5'),
 'state plain':(SU%ST,'run 4 (traverse tag [ "a", "b" ])'),'state let':(SU%SL,'run 4 (traverse tag [ "a", "b" ])'),
 'succ let Int state':(SU%SL,'run 4 (succeed "x")'),'succ let map':(SU%SL,'run 4 (map String.fromInt get)')}
if __name__=='__main__':
    for n,(d,x) in cases.items():
        m={'Main':HD%(d,x)}; r=go(m,'y'); e=elm(f'{H}/wk/bug-elm',m)
        print(n,'->',('CRASH '+str(msg(f'{H}/wk/bug-y'))) if r.startswith('COMP') else r[:110].replace('\n',' | '),'  ELM:',e[-80:].replace('\n',' | '))
