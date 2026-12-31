#!/usr/bin/env python3
"""debugcase.py <eco>: programs with Debug.log, Debug.toString, Debug.todo and a bare alias of a Debug kernel, --debug, check mode; chain edit, back, edit; then with comments."""
import os,sys,json,shutil
os.environ['DEBUG']='1'; os.environ['CHECK']='1'
import runs
E=sys.argv[1]; d=runs.D+'/small/debugcase'; shutil.rmtree(d,ignore_errors=True); os.makedirs(d+'/src')
shutil.copy('/work/test/relations/hashed-lost/elm.json',d)
F={'L.elm':'''module L exposing (..)

import Debug


tell : String -> a -> a
tell =
    Debug.log


show : a -> String
show =
    Debug.toString


twice : (a -> a) -> a -> a
twice f =
    f << f
''','M.elm':'''module M exposing (..)

import L


type T
    = P Int
    | Q String


name : T -> String
name =
    L.show << L.tell "t"


bad : Int -> Int
bad n =
    if n > 100 then
        Debug.todo "big"

    else
        L.twice (\\x -> x + n) n
''','A.elm':'''port module A exposing (main)

import L
import M
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \\n -> ( n, out (M.name (M.P (M.bad n)) ++ M.name (M.Q (L.show [ n ])) ++ Debug.toString (L.tell "n" n)) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''}
ED=[('M.elm','x + n','x * n'),('L.elm','f << f','f << f << f'),('L.elm','tell =\n    Debug.log','tell s =\n    Debug.log ("> " ++ s)'),('M.elm','L.show << L.tell "t"','Debug.toString'),('M.elm','P Int','P Int\n    | R'),('L.elm','show =\n    Debug.toString','show a =\n    Debug.toString a')]
def put(f): [open(f'{d}/src/{k}','w').write(v) for k,v in f.items()]
put(F); b=runs.build(E,d,'base','base'); assert b[0]==0,b[2][-800:]; shutil.copytree(d+'/eco-stuff',d+'/stuff0'); bad=0
for i,(f,x,y) in enumerate(ED):
    assert F[f].count(x)==1; G=dict(F); G[f]=F[f].replace(x,y); shutil.rmtree(d+'/eco-stuff'); shutil.copytree(d+'/stuff0',d+'/eco-stuff'); o=[]
    for st,s in (('e',G),('b',F),('e2',G),('cm',{k:v.replace('\n\n\n','\n\n\n-- c\n\n\n',1) for k,v in G.items()})):
        put(s); w=runs.build(E,d,st,'wb'); shutil.move(d+'/eco-stuff',d+'/w'); shutil.copytree(d+'/stuff0',d+'/eco-stuff')
        r=runs.build(E,d,'f','full'); shutil.rmtree(d+'/eco-stuff'); shutil.move(d+'/w',d+'/eco-stuff'); o.append(st+':'+(runs.judge(w,r[1]) if r[0]==0 else 'FULLFAIL'))
    print(i,f,*o,flush=True)
