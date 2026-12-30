"""Random edits of the zoo. op(rng, mods) -> (new mods, description) or None. PRES: the op must not change behaviour."""
import re
OPS={}; PRES=set()
def op(pres=True):
    def d(f):
        OPS[f.__name__]=f
        if pres: PRES.add(f.__name__)
        return f
    return d
KEY={'if','then','else','case','of','let','in','type','module','import','exposing','as','port','alias','where'}
CL=[['ShapeT','ShapeOps','ShapeUse'],['BankT','BankOps','BankUse'],['Tree','TreeUse'],['TextLex','TextFmt','TextUse'],['JsonT','JsonCodec','JsonUse'],['FunT','FunReg','FunUse'],['NumGen','NumInt','NumFloat'],['BytEnc','BytDec','BytUse'],['Grid','GridUse'],['Phan','PhanUse'],['DupA'],['DupB'],['Pars','ParsUse'],['State','StateUse'],['Consts','ConstUse'],['Hof'],['Eqs'],['Bag','BagUse'],['Unfixed'],['Ports','Effects']]
def cluster(m):
    for c in CL:
        if m in c: return c
    return [m]
def split(s):
    """header, chunks"""
    p=s.rstrip('\n').split('\n\n\n'); return p[0],p[1:]
def join(h,cs): return '\n\n\n'.join([h]+cs)+'\n'
class D:
    def __init__(s,ch):
        s.ch=ch; s.kind='def'
        if ch.startswith('type ') or ch.startswith('port ') or ch.startswith('--') or ch.startswith('{-'): s.kind=ch.split()[0]; return
        L=ch.split('\n'); m=re.match(r'(\w+) :(.*)',L[0])
        if m and len(L)>1 and not L[1].startswith(' '): s.name=m.group(1); s.ann=m.group(2).strip(); i=1
        elif m: s.kind='odd'; return
        else: s.ann=None; i=0
        m=re.match(r'(\w+)((?: .*)?) =$',L[i])
        if not m: s.kind='odd'; return
        s.name=m.group(1); s.args=m.group(2).strip(); s.body='\n'.join(L[i+1:])
    def out(s): return (('%s : %s\n'%(s.name,s.ann)) if s.ann else '')+(s.name+(' '+s.args if s.args else '')+' =\n')+s.body
def ind(b,n=4): return '\n'.join((' '*n+l if l else l) for l in b.split('\n'))
def defs(mods,pred=lambda m,d:True,skip=('Main',)):
    r=[]
    for m in sorted(mods):
        if m in skip: continue
        h,cs=split(mods[m])
        for i,c in enumerate(cs):
            d=D(c)
            if d.kind=='def' and pred(m,d): r.append((m,i,d))
    return r
def put(mods,m,i,ch):
    h,cs=split(mods[m]); cs=list(cs)
    if isinstance(ch,str): cs[i]=ch
    else: cs[i:i+1]=ch
    n=dict(mods); n[m]=join(h,cs); return n
def exposed(mods,m,name):
    h=mods[m].split('\n')[0]; e=h[h.index('exposing'):]
    return '(..)' == e[9:].strip() or bool(re.search(r'\b%s\b'%name,e))
def ty_args(ann):
    """arrows at depth 0"""
    d=0; r=[]; c=''
    i=0
    while i<len(ann):
        x=ann[i]
        if x in '({': d+=1
        if x in ')}': d-=1
        if d==0 and ann[i:i+2]=='->': r.append(c.strip()); c=''; i+=2; continue
        c+=x; i+=1
    return r+[c.strip()]
def pats(args):
    d=0; r=[]; c=''
    for x in args+' ':
        if x in '({[': d+=1
        if x in ')}]': d-=1
        if x==' ' and d==0:
            if c: r.append(c); c=''
        else: c+=x
    return r
SUITE=r'(?:\( "\w+", \w+\.results \)|line "\w+" \(\w+\.results n\))'
def fresh(rng,p='v'): return p+rng.choice('abmqz')+str(rng.randrange(100,999))
def pick(rng,l): return rng.choice(l) if l else None
def sub_mods(mods,ms,rx,rep):
    n=dict(mods)
    for m in ms:
        if m in n: n[m]=re.sub(rx,rep,n[m])
    return n
NEWDEFS=[('int','{n} : Int -> Int\n{n} x =\n    x * 31 + {k}'),('number','{n} : number -> number\n{n} x =\n    x + {k}'),('numfn','{n} : (a -> number) -> a -> number\n{n} f x =\n    f x + f x'),
('float','{n} : Float -> Float\n{n} x =\n    x / {k}'),('str','{n} : String\n{n} =\n    "s{k}"'),('list','{n} : List Int\n{n} =\n    [ 1, 0, {k} ]'),('listpair','{n} : List ( Int, String )\n{n} =\n    [ ( 1, "one" ), ( {k}, "two" ) ]'),
('poly','{n} : a -> List a\n{n} x =\n    [ x, x ]'),('comparable','{n} : comparable -> List comparable -> Bool\n{n} x ys =\n    List.any (\\y -> y > x) ys'),('append','{n} : appendable -> appendable\n{n} x =\n    x ++ x'),
('rec','{n} : List a -> Int\n{n} xs =\n    case xs of\n        [] ->\n            {k}\n\n        _ :: r ->\n            1 + {n} r'),('lam','{n} : List (Int -> Int)\n{n} =\n    [ \\x -> x + 1, \\x -> x * {k} ]'),
('hof','{n} : (Int -> Int) -> Int\n{n} f =\n    f (f {k})'),('recd','{n} : {{ aa{k} : Int, note : String }}\n{n} =\n    {{ aa{k} = 1, note = "n" }}'),('char','{n} : Char -> Bool\n{n} c =\n    c == \'q\''),
('extrec','{n} : {{ r | owner : String }} -> String\n{n} r =\n    r.owner'),('unit','{n} : ()\n{n} =\n    ()'),('noannot','{n} x y =\n    x + y'),('noannotid','{n} x =\n    x'),('maybe','{n} : Maybe a -> List a\n{n} m =\n    case m of\n        Just x ->\n            [ x ]\n\n        Nothing ->\n            []'),
('kern','{n} : List (Float -> Float)\n{n} =\n    [ sqrt, sin ]'),('eq','{n} : a -> a -> Bool\n{n} x y =\n    x == y')]
def newdef(rng,k=None):
    kinds=[x for x in NEWDEFS if k is None or x[0]==k]; kd,t=rng.choice(kinds); n=fresh(rng,rng.choice(['aa','m','zz','un'])); return kd,n,t.format(n=n,k=rng.choice([1,2,3,7,100]))
NEWTYPES=['type {N}\n    = {N}A\n    | {N}B','type {N}\n    = {N} Int','type {N} a\n    = {N}A a\n    | {N}B ({N} a) Int','type alias {N} =\n    {{ owner : String, q : Int }}','type {N} a\n    = {N}F (a -> Int)\n    | {N}E','type {N} p\n    = {N}P']
def anymod(rng,mods,skip=()): return rng.choice([m for m in sorted(mods) if m not in skip])
def ins(rng,mods,m,ch):
    h,cs=split(mods[m]); i=rng.choice([0,len(cs),rng.randrange(len(cs)+1)]); cs=cs[:i]+[ch]+cs[i:]; n=dict(mods); n[m]=join(h,cs); return n,i
@op()
def add_unused_def(rng,mods):
    m=anymod(rng,mods); k,n,t=newdef(rng); r,i=ins(rng,mods,m,t); return r,f'{m}: unused {k} {n} at {i}'
@op()
def add_unused_type(rng,mods):
    m=anymod(rng,mods); N='T'+fresh(rng,'y'); r,i=ins(rng,mods,m,rng.choice(NEWTYPES).format(N=N)); return r,f'{m}: unused type {N} at {i}'
@op()
def rename_private(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:not exposed(mods,m,d.name)))
    if not c: return
    n=fresh(rng,rng.choice('amz')); return sub_mods(mods,[c[0]],r'(?<![\w."])%s\b(?!["])'%c[2].name,n),f'{c[0]}.{c[2].name} -> {n}'
@op()
def rename_exposed(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:exposed(mods,m,d.name) and d.name!='results'))
    if not c: return
    n=fresh(rng,rng.choice('amz')); m,nm=c[0],c[2].name
    r=sub_mods(mods,[m],r'(?<![\w."])%s\b(?!["])'%nm,n); r=sub_mods(r,[x for x in mods if x!=m],r'\b%s\.%s\b'%(m,nm),m+'.'+n)
    for x in cluster(m):
        if x!=m and x in r and re.search(r'import %s exposing'%m,r[x]): r=sub_mods(r,[x],r'(?<![\w."])%s\b(?!["])'%nm,n)
    return r,f'{m}.{nm} -> {n} everywhere'
@op()
def rename_local(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:re.search(r'(?<![\w.])[a-z]\w*',d.args or '')))
    if not c: return
    v=rng.choice(re.findall(r'(?<![\w.])[a-z]\w*',c[2].args)); n=fresh(rng,'l'); d=c[2]
    d.args=re.sub(r'\b%s\b'%v,n,d.args); d.body=re.sub(r'(?<![\w.])%s\b(?! =[^=])'%v,n,d.body); return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: local {v} -> {n}'
def types(mods,rx=r'type (?!alias)'):
    return [(m,i,ch) for m in sorted(mods) for i,ch in enumerate(split(mods[m])[1]) if re.match(rx,ch) and m!='Main']
def ctors(ch): return re.findall(r'(?m)^    [=|] (\w+)',ch)
@op()
def rename_ctor(rng,mods):
    m,i,ch=rng.choice(types(mods)); c=rng.choice(ctors(ch)); n=rng.choice('AMZ')+fresh(rng,'c')
    return sub_mods(mods,cluster(m),r'(?m)(?<!["\w.])(?<!type )(?<!: )(?<!-> )%s\b(?!["])'%c if False else r'(?<!["\w])(?<!type )%s\b(?!["])'%c,n),f'{m}: ctor {c} -> {n}'
@op()
def rename_field(rng,mods):
    c=[(m,ch) for m,i,ch in types(mods,r'type alias')]; m,ch=rng.choice(c); f=rng.choice(re.findall(r'(\w+) :',ch)); n=fresh(rng,rng.choice(['aa','m','zz']))
    r=sub_mods(mods,cluster(m),r'(?<=[{,(] )%s(?= [:=] )'%f,n); r=sub_mods(r,cluster(m),r'(?<=[\w )])\.%s\b'%f,'.'+n); r=sub_mods(r,cluster(m),r'(?<=\| )%s(?= [:=] )'%f,n); return r,f'{m}: field {f} -> {n}'
@op()
def rename_type(rng,mods):
    m,i,ch=rng.choice(types(mods,r'type ')); t=re.match(r'type (?:alias )?(\w+)',ch).group(1)
    if t in ctors(ch): return
    n=rng.choice('AMZ')+fresh(rng,'t'); return sub_mods(mods,cluster(m),r'(?<![."\w])%s\b(?!")'%t,n),f'{m}: type {t} -> {n}'
@op()
def rename_module(rng,mods):
    m=anymod(rng,mods,('Main','Ports')); n=rng.choice(['Aa','Mm','Zz'])+str(rng.randrange(100)); r=sub_mods(mods,list(mods),r'(?<!["\w.])%s(?=[. \n])(?!")'%m,n); r[n]=r.pop(m); return r,f'module {m} -> {n}'
def body_op(rng,mods,f,desc,pred=lambda m,d:True):
    c=pick(rng,defs(mods,pred))
    if not c: return
    d=c[2]; b=f(d)
    if b is None: return
    d.body=b; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: {desc}'
@op()
def let_unused(rng,mods):
    v=fresh(rng); e=rng.choice(['1','"lit"','[ 1, 2 ]','\\q -> q','( 1, 2.5 )','String.length "abc"','List.map negate [ 1 ]']); return body_op(rng,mods,lambda d:f'    let\n        {v} =\n            {e}\n    in\n{d.body}',f'let unused {e}')
@op()
def let_body(rng,mods):
    v=fresh(rng); return body_op(rng,mods,lambda d:f'    let\n        {v} =\n{ind(d.body,8)}\n    in\n    {v}','let-bind body')
@op()
def lambda_body(rng,mods): return body_op(rng,mods,lambda d:f'    (\\_ ->\n{ind(d.body)}\n    )\n        ()','lambda around body')
@op()
def bigger_body(rng,mods):
    k=rng.choice([1,1,2,3])
    def f(d):
        b=d.body
        for j in range(k): b=f'    if String.length "{j}abc" > 3 then\n{ind(b)}\n\n    else\n{ind(b)}'
        return b
    return body_op(rng,mods,f,f'body doubled {k} times')
@op()
def make_recursive(rng,mods):
    def f(d):
        if not d.args or not re.fullmatch(r'[a-z]\w*( [a-z]\w*)*',d.args): return
        return f'    if List.isEmpty [ 1 ] then\n        {d.name} {d.args}\n\n    else\n{ind(d.body)}'
    return body_op(rng,mods,f,'made recursive',lambda m,d:d.args)
@op()
def alias_def(rng,mods):
    c=pick(rng,defs(mods)); d=c[2]; n=fresh(rng,'impl'); e=D(c[2].ch); e.name=n; e.body=re.sub(r'(?<![\w.])%s\b'%d.name,n,e.body) if rng.random()<.5 else e.body
    return put(mods,c[0],c[1],[((f'{d.name} : {d.ann}\n') if d.ann else '')+f'{d.name} =\n    {n}',e.out()]),f'{c[0]}.{d.name} = {n}'
@op()
def wrapper_def(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.args and re.fullmatch(r'[a-z]\w*( [a-z]\w*)*',d.args)));
    if not c: return
    d=c[2]; n=fresh(rng,'impl'); e=D(d.ch); e.name=n
    return put(mods,c[0],c[1],[((f'{d.name} : {d.ann}\n') if d.ann else '')+f'{d.name} {d.args} =\n    {n} {d.args}',e.out()]),f'{c[0]}.{d.name} wraps {n}'
@op()
def eta_expand(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.ann and len(ty_args(d.ann))-1>len(pats(d.args))))
    if not c: return
    d=c[2]; v=fresh(rng); d.args=(d.args+' '+v).strip(); d.body=f'    (\n{ind(d.body)}\n    )\n        {v}'; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: eta-expanded'
@op()
def eta_reduce(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.args and re.fullmatch(r'(.* )?[a-z]\w*',d.args)))
    if not c: return
    d=c[2]; a=pats(d.args); d.args=' '.join(a[:-1]); d.body=f'    \\{a[-1]} ->\n{ind(d.body)}'; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: last parameter to a lambda'
@op()
def add_param(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.ann and not exposed(mods,m,d.name)))
    if not c: return
    m,i,d=c; t,v=rng.choice([('()','()'),('Int','5'),('String','"p"'),('List Int','[]'),('(Int -> Int)','negate')]); n=d.name; r=sub_mods(mods,[m],r'(?<![\w."])%s\b(?!["])(?! :)'%n,f'({n} {v})'); h,cs=split(r[m]); ch=cs[i]
    ch=re.sub(r'(?m)^\(%s [^\n]*?\)(?= |$)'%n,n+' '+fresh(rng,'_p').replace('_p','p'),ch,1); ch=ch.replace(f'{n} : ',f'{n} : {t} -> ',1); return put(r,m,i,ch),f'{m}.{n}: new parameter {t}'
@op(False)
def change_int(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:re.search(r'(?<![\w."])\d+(?![\w."])',d.body)));
    d=c[2]; x=rng.choice(list(re.finditer(r'(?<![\w."])\d+(?![\w."])',d.body))); k=rng.choice([0,1,2,3,5,13,1000,int(x.group())+1]); d.body=d.body[:x.start()]+str(k)+d.body[x.end():]; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: {x.group()} -> {k}'
@op(False)
def change_str(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:re.search(r'"\w*"(?! ->)',d.body)));
    d=c[2]; x=rng.choice(list(re.finditer(r'"\w*"(?! ->)',d.body))); k=rng.choice(['""','"a"','"nobody"','"one"','"fresh%d"'%rng.randrange(99)]); d.body=d.body[:x.start()]+k+d.body[x.end():]; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: {x.group()} -> {k}'
def add_ctor_(rng,mods,pay):
    m,i,ch=rng.choice(types(mods)); cs=ctors(ch); n=rng.choice('AMZ')+fresh(rng,'n'); L=ch.split('\n'); al=[l[6:] for l in L[1:]]; k=rng.randrange(len(al)+1); al.insert(k,n+pay)
    r=put(mods,m,i,L[0]+'\n'+'\n'.join('    '+('=' if j==0 else '|')+' '+a for j,a in enumerate(al)))
    for x in cluster(m):
        if x not in r: continue
        h,c2=split(r[x])
        for q,c in enumerate(c2):
            lines=c.split('\n'); out=[]; j=0; done=set()
            # find branches `Ctor args ->` ; group by indentation & contiguity
            br=[(a,len(l)-len(l.lstrip())) for a,l in enumerate(lines) if re.match(r'\s+(%s)\b.* ->$'%'|'.join(cs),l)]
            for ind_ in sorted({b for _,b in br}):
                g=[a for a,b in br if b==ind_]; case=[a for a in range(g[0]) if lines[a].rstrip().endswith(' of')]
                if not case: continue
                e=g[-1]+1
                while e<len(lines) and (not lines[e].strip() or len(lines[e])-len(lines[e].lstrip())>ind_): e+=1
                if e<len(lines) and re.match(r'\s+(_|[a-z]\w*) ->',lines[e]): continue
                src=[a for a in g if re.match(r'\s+\w+( _)* ->$',lines[a])]
                if not src: return None
                a=src[0]+1; z=a
                while z<len(lines) and (not lines[z].strip() or len(lines[z])-len(lines[z].lstrip())>ind_): z+=1
                body=lines[a:z]
                while body and not body[-1].strip(): body.pop()
                while not lines[e-1].strip(): e-=1
                lines[e:e]=['',' '*ind_+n+(' _' if pay else '')+' ->']+body
            c2[q]='\n'.join(lines)
        r[x]=join(h,c2)
    return r,f'{m}: new ctor {n}{pay} at {k} of {re.match("type (.*)",L[0]).group(1)}'
@op()
def add_ctor(rng,mods): return add_ctor_(rng,mods,rng.choice(['','',' Int',' String',' Float']))
@op()
def add_ctor_fn(rng,mods): return add_ctor_(rng,mods,rng.choice([' (Int -> Int)',' (List Int)',' (Maybe Int)']))
@op()
def add_field(rng,mods):
    m,i,ch=rng.choice([t for t in types(mods,r'type alias') if '=\n    { ' in t[2] and '|' not in t[2]]); f=re.findall(r'(\w+) :',ch); n=rng.choice(['aa','mm','zz','note','owner','amount']); t,v=rng.choice([('Int','0'),('String','"f"'),('Float','1.5'),('Maybe Int','Nothing'),('Int -> Int','negate')])
    r=put(mods,m,i,ch.replace('    { ',f'    {{ {n} : {t}, ',1)); r=sub_mods(r,cluster(m),r'\{(\s+)%s = '%f[0],r'{\1%s = %s, %s = '%(n,v.replace('\\','\\\\'),f[0])); return r,f'{m}: field {n} : {t} in {re.match("type alias (.*) =",ch).group(1)}'
@op()
def reorder_ctors(rng,mods):
    c=[t for t in types(mods) if len(ctors(t[2]))>1]; m,i,ch=rng.choice(c); L=ch.split('\n'); al=[l[6:] for l in L[1:]]; rng.shuffle(al); return put(mods,m,i,L[0]+'\n'+'\n'.join('    '+('=' if j==0 else '|')+' '+a for j,a in enumerate(al))),f'{m}: ctors of {L[0]} shuffled'
USES=['String.fromInt (List.length (List.map (\\u -> [ u ]) [ "p", "q" ]))','String.fromInt (List.foldl (\\u v -> u + v) 0 [ n, 9 ])','String.fromFloat (List.sum [ 0.5, toFloat n ])','String.fromInt (List.length (List.sort [ \'z\', \'b\' ]))',
'String.concat (List.reverse [ "x", String.fromInt n ])','String.fromInt (List.length (List.filter (\\u -> u == ( n, "k" )) [ ( 3, "k" ), ( 4, "k" ) ]))','Maybe.withDefault "d" (List.head (List.map String.fromInt [ n ]))','(if List.member n [ 1, 2, 3 ] then "in" else "out")','String.fromInt (List.length (List.sortBy negate [ n, 1 ]))','String.fromInt (List.length [ { owner = "z", k = n } ])','String.fromInt (List.length (List.map2 Tuple.pair [ 1, 0 ] [ 0, 1 ]))','String.fromFloat (List.foldl (*) 1 [ 1.5, toFloat n ])','String.fromInt (Maybe.withDefault 0 (List.maximum [ n, 2 ]))','String.join "" (List.repeat n "w")','(\\f -> f (f "e")) (String.append "h")','String.fromInt (List.length (List.concatMap (\\u -> [ u, u ]) [ n, 1 ]))']
MUSES={'ShapeUse':['(if Dot == ShapeT.unit then "t" else "f")','String.fromFloat (ShapeOps.area (ShapeOps.grow 1 Dot))'],'TreeUse':["String.fromInt (Tree.size (Tree.fromList [ 'a', 'b' ]))",'String.fromInt (Tree.size (Tree.map String.length (Tree.fromList words)))','String.fromFloat (Tree.foldr (+) 0.5 (Tree.fromList [ 1.5 ]))','(if Tree.fromList [ 1 ] == Leaf then "t" else "f")'],
'NumInt':['String.fromFloat (NumGen.poly 0.5 1)','String.fromInt (NumGen.sumBy String.length [ "a", "bc" ])'],'NumFloat':['String.fromInt (NumGen.clampTo 5 n)',"String.fromChar (NumGen.clampTo 'c' 'x')",'String.fromInt (NumGen.power n 2)'],'FunUse':['FunT.run (Pure String.reverse) "abc"','String.fromInt (List.length FunReg.handlers)','String.fromFloat (FunT.twice sqrt 16)'],'GridUse':['String.fromInt (Grid.count (\\u -> u > 1) (Grid.make 2 2 n))','(if Dead == Alive then "t" else "f")','String.fromInt (Set.size (Set.map String.fromInt (seen n)))'],
'BagUse':['String.fromInt (List.length (Bag.toList (Bag.add "s" Bag.empty)))','String.fromInt (List.length (Bag.toList (Bag.add ( n, 1.5 ) Bag.empty)))'],'StateUse':['String.fromInt (Tuple.second (State.run "s" (State.traverse (\\_ -> State.get) [ 1 ])) |> String.length)'],'PhanUse':['(if Id 1 == Id n then "t" else "f")'],'ConstUse':['Maybe.withDefault "x" (lookup 1 [ ( 1, "y" ) ])','String.fromInt (Maybe.withDefault 9 (lookup n [ ( 3, 4 ) ]))','String.fromInt (List.length Consts.primes)'],
'JsonUse':['E.encode 0 (E.list E.int [ n ])','(case D.decodeString (D.list D.int) "[1,2]" of\n        Ok l ->\n            String.fromInt (List.sum l)\n\n        Err _ ->\n            "bad"\n      )','String.fromInt (Dict.size (Dict.fromList [ ( n, "a" ) ]))'],'BankUse':['(if people == [] then "t" else "f")','BankT.label { owner = "q", zed = 1.5, abc = "x" }'],'Eqs':['same "a" "b"','same 1.5 (toFloat n)',"same 'a' 'b'",'same (Just None) Nothing','same () ()'],'DupA':['String.fromInt (helper [ "a" ] 0)','(if Go n == Stop then "t" else "f")'],'DupB':["String.fromInt (helper [ 'a' ] 0)",'(if Go "" == Stop then "t" else "f")'],'Hof':["String.fromList (zipWith max [ 'a' ] [ 'b' ])"],'TextUse':['String.fromInt (List.length (TextLex.lex [ \'1\' ]))','String.map Char.toUpper "abc"'],'BytUse':['String.fromInt (Bytes.width (BE.encode (BE.string "abc")))'],'ParsUse':['(if Parser.run Parser.int "12" == Ok 12 then "t" else "f")']}
RES=re.compile(r'(?m)^    \[ ')
def results_item(rng,mods,m,item,front):
    h,cs=split(mods[m]); i=[j for j,c in enumerate(cs) if c.startswith('results :')][0]; c=cs[i]
    if front: k=[x for x in RES.finditer(c)][-1]; c=c[:k.start()]+'    [ '+item+'\n    , '+c[k.end():]
    elif c.endswith('\n    ]'): c=c[:-5]+'    , '+item+'\n    ]'
    else: c=c[:-2]+', '+item+' ]'
    return put(mods,m,i,c)
@op(False)
def new_use_core(rng,mods):
    m=rng.choice([m for m in mods if 'results :' in mods[m]]); it=rng.choice(USES); f=rng.random()<.4; return results_item(rng,mods,m,it,f),f'{m}: result item {it}{" first" if f else ""}'
@op(False)
def new_use_own(rng,mods):
    m=rng.choice([m for m in MUSES if m in mods]); it=rng.choice(MUSES[m]); f=rng.random()<.4; return results_item(rng,mods,m,it,f),f'{m}: result item {it}{" first" if f else ""}'
@op(False)
def drop_item(rng,mods):
    m=rng.choice([m for m in mods if re.search(r'results n =\n    \[ ',mods[m])]); h,cs=split(mods[m]); i=[j for j,c in enumerate(cs) if c.startswith('results :')][0]; c=cs[i]; a,b=c.split('results n =\n    [ ',1)
    b=b[:-6] if b.endswith('\n    ]') else b[:-2]; its=b.split('\n    , ')
    if len(its)<2: return
    k=rng.randrange(len(its)); g=its.pop(k); return put(mods,m,i,a+'results n =\n    [ '+'\n    , '.join(its)+'\n    ]'),f'{m}: result item dropped: {g[:70]}'
@op(False)
def drop_suite(rng,mods):
    h=mods['Main']; s=re.findall(SUITE,h); g=rng.choice(s); its=[x for x in s if x!=g]; a=re.search(r'    \[ (?='+SUITE+')',h).start(); b=h.index('\n    ]',a); r=dict(mods); r['Main']=h[:a]+'    [ '+'\n    , '.join(its)+h[b:]; return r,f'Main: suite {g} dropped'
@op(False)
def swap_suites(rng,mods):
    h=mods['Main']; s=re.findall(SUITE,h); rng.shuffle(s); a=re.search(r'    \[ (?='+SUITE+')',h).start(); b=h.index('\n    ]',a); r=dict(mods); r['Main']=h[:a]+'    [ '+'\n    , '.join(s)+h[b:]; return r,'Main: suites shuffled'
@op()
def move_def(rng,mods):
    m=anymod(rng,mods); h,cs=split(mods[m]); 
    if len(cs)<2: return
    i=rng.randrange(len(cs)); c=cs.pop(i); j=rng.randrange(len(cs)+1); cs.insert(j,c); r=dict(mods); r[m]=join(h,cs); return r,f'{m}: {c.split()[0]} {c.split()[1]} moved {i} -> {j}'
@op()
def shuffle_defs(rng,mods):
    m=anymod(rng,mods); h,cs=split(mods[m]); rng.shuffle(cs); r=dict(mods); r[m]=join(h,cs); return r,f'{m}: definitions shuffled'
@op()
def shuffle_imports(rng,mods):
    m=rng.choice([m for m in sorted(mods) if mods[m].count('\nimport ')>1]); h,cs=split(mods[m]); a,*im=re.split(r'\n(?=import )',h); rng.shuffle(im); r=dict(mods); r[m]=join('\n'.join([a.rstrip('\n')+'\n']+im),cs); return r,f'{m}: imports shuffled'
def add_import(src,line):
    h,cs=split(src)
    h=h+'\n'+line if '\nimport ' in h else h+'\n\n'+line
    return join(h,cs)
@op()
def new_module_unused(rng,mods):
    n=rng.choice(['Aaa','Mmm','Zzz'])+str(rng.randrange(99)); ds=[newdef(rng)[2] for _ in range(rng.choice([1,2,4]))]; ty=rng.choice(NEWTYPES).format(N='Msg')
    ds.insert(rng.randrange(len(ds)+1),ty); r=dict(mods); r[n]=join(f'module {n} exposing (..)',ds); m=anymod(rng,mods); r[m]=add_import(r[m],'import '+n); return r,f'new module {n}, unused, imported by {m}'
@op(False)
def new_module_used(rng,mods):
    n=rng.choice(['Aaa','Mmm','Zzz'])+str(rng.randrange(99)); r=dict(mods); t=rng.choice(['DupA','DupB','Eqs','Hof','GridUse','BagUse','TreeUse','ConstUse','NumInt']); src=mods[t].replace('module '+t+' ','module '+n+' ',1); r[n]=src
    m=rng.choice([m for m in mods if 'results :' in mods[m]]); r[m]=add_import(r[m],'import '+n); return results_item(rng,r,m,f'String.concat ({n}.results n)',False),f'new module {n} = copy of {t}, used by {m}'
@op()
def new_port_unused(rng,mods):
    n=fresh(rng,rng.choice('az')); t=rng.choice(['String','List Int','( Int, Float )','Maybe Bool','{ q : Int }']); s=rng.choice([f'port {n} : {t} -> Cmd msg',f'port {n} : ({t} -> msg) -> Sub msg']); r,i=ins(rng,mods,'Ports',s); return r,f'Ports: unused {s}'
@op()
def new_port_used(rng,mods):
    n=fresh(rng,rng.choice('az')); t,v=rng.choice([('String','"s"'),('List Int','[ 1 ]'),('( Int, Float )','( 1, 2 )'),('Maybe Bool','Just True'),('{ q : Int }','{ q = 1 }')]); r,i=ins(rng,mods,'Ports',f'port {n} : {t} -> Cmd msg'); r['Effects']=r['Effects'].replace('Cmd.batch [ Ports.sendVal',f'Cmd.batch [ Ports.{n} ({v}), Ports.sendVal',1); return r,f'Ports: {n} : {t}, sent by Effects'
@op()
def drop_annotation(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.ann)); d=c[2]; d.ann=None; return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: annotation dropped'
@op()
def specialise_annotation(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.ann and re.search(r'\b(a|b|comparable|number|k|s|u|appendable)\b',d.ann))); d=c[2]; v=rng.choice(re.findall(r'\b(a|b|comparable|number|k|s|u|appendable)\b',d.ann)); t=rng.choice(['Int','String','Float']); d.ann=re.sub(r'\b%s\b'%v,t,d.ann); return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: {v} -> {t} in the annotation'
@op()
def generalise_annotation(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.ann and re.search(r'\b(Int|Float|String)\b',d.ann))); d=c[2]; v=rng.choice(re.findall(r'\b(Int|Float|String)\b',d.ann)); t=rng.choice(['number','a','comparable']); d.ann=re.sub(r'\b%s\b'%v,t,d.ann); return put(mods,c[0],c[1],d.out()),f'{c[0]}.{d.name}: {v} -> {t} in the annotation'
@op()
def exposing_all(rng,mods):
    m=anymod(rng,mods,('Main',)); h=mods[m]; l=h.split('\n')[0]; i=l.index('exposing')
    if '(..)' == l[i+9:]:
        ch=split(h)[1]; ex=[]
        for c in ch:
            d=D(c); k=re.match(r'type (alias )?(\w+)',c)
            ex.append(d.name if d.kind=='def' else (k.group(2)+('' if k.group(1) else '(..)')) if k else c.split()[1])
        n=l[:i]+'exposing ('+', '.join(ex)+')'
    else: n=l[:i]+'exposing (..)'
    r=dict(mods); r[m]=h.replace(l,n,1); return r,f'{m}: exposing list toggled'
@op()
def unused_import(rng,mods):
    m=anymod(rng,mods); p=rng.choice(['Bitwise','Process','Array','Dict','Set','Json.Decode','Bytes','Parser','Task','Ports','Consts','Tree','NumGen'])
    if re.search(r'import %s\b'%re.escape(p),mods[m]) or p in cluster(m): return
    r=dict(mods); r[m]=add_import(r[m],'import '+p+' as Unused'); return r,f'{m}: unused import {p}'
@op()
def comment(rng,mods):
    m=anymod(rng,mods); r,i=ins(rng,mods,m,'-- a comment'); return r,f'{m}: comment at {i}'
@op()
def copy_def(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.name!='results')); d=c[2]; n=fresh(rng,rng.choice(['a','z'])); r=dict(mods); h,cs=split(mods[c[0]]); e=D(d.ch); e.name=n
    use=[j for j,x in enumerate(cs) if j!=c[1] and D(x).kind=='def' and re.search(r'(?<![\w.])%s\b'%d.name,D(x).body)]
    if use:
        j=rng.choice(use); u=D(cs[j]); u.body=re.sub(r'(?<![\w.])%s\b'%d.name,n,u.body,1); cs[j]=u.out()
    cs.insert(c[1],e.out()); r[c[0]]=join(h,cs); return r,f'{c[0]}.{d.name} copied to {n}, {"one caller" if use else "no caller"} moved to it'
@op()
def move_to_new_module(rng,mods):
    c=pick(rng,defs(mods,lambda m,d:d.name!='results')); m,i,d=c; h,cs=split(mods[m]); n=rng.choice(['Aab','Mmn','Zzy'])+str(rng.randrange(99)); r=dict(mods); im=[l for l in h.split('\n') if l.startswith('import ')]
    r[n]=join(f'module {n} exposing (..)'+('\n\n'+'\n'.join(im) if im else ''),[d.out()]); r=put(r,m,i,((f'{d.name} : {d.ann}\n') if d.ann else '')+f'{d.name} =\n    {n}.{d.name}'); r[m]=add_import(r[m],'import '+n); return r,f'{m}.{d.name} moved to new module {n}, alias left'
@op()
def pipe_use(rng,mods):
    return body_op(rng,mods,lambda d:f'    identity <|\n{ind(d.body)}','body behind identity <|')
@op()
def store_in_list(rng,mods):
    def f(d): return f'    case [ \\() ->\n{ind(d.body,12)}\n         ]\n    of\n        q :: _ ->\n            q ()\n\n        [] ->\n{ind(d.body,8)}'
    return body_op(rng,mods,f,'body through a closure in a list')
@op()
def add_ctor_arg(rng,mods):
    m,i,ch=rng.choice(types(mods)); L=ch.split('\n'); k=rng.randrange(1,len(L)); c=re.match(r'    [=|] (\w+)',L[k]).group(1); t,v=rng.choice([('Int','0'),('String','"n"'),('Float','0.5'),('(Maybe Int)','Nothing')])
    if ' ' in L[k][6:].strip(): return
    L2=list(L); L2[k]+=' '+t
    n=dict(mods)
    for x in cluster(m):
        if x in n:
            s=re.sub(r'(?m)^(\s+)%s ->$'%c,r'\1%s@@ ->'%c,n[x]); s=re.sub(r'(?<!["\w])(?<!type )(?<![=|] )%s\b(?!["@@])'%c,f'({c} {v})',s) if x!=m else re.sub(r'(?<!["\w])(?<!type )%s\b(?!["@@])'%c,f'({c} {v})',s); n[x]=s.replace('@@',' _')
    h,cs=split(n[m]); cs[i]='\n'.join(L2); n[m]=join(h,cs); return n,f'{m}: ctor {c} gets an argument {t}'
@op()
def field_type(rng,mods):
    c=[('ShapeT','z : Int',[('z : Int','z : Float'),('z = n','z = toFloat n')]),('BankT','amount',[('amount : Int','amount : Float'),('amount = n,','amount = toFloat n,'),('amount = negate n,','amount = toFloat (negate n),'),('List.map .amount','List.map (.amount >> round)')]),('DupA','count',[('count : Int','count : Float'),('model.count + n','model.count + toFloat n'),('String.fromInt m.count','String.fromFloat m.count')]),('Eqs','y : Float',[('y : Float','y : Maybe Float'),('Pt 1 2','Pt 1 (Just 2)')]),('GridUse','x',[('"q"','(Just "q")'),('"-"','Nothing'),('            s\n','            Maybe.withDefault "" s\n')]),('Pars','Lit',[('Lit Int','Lit Float'),('Parser.map Lit','Parser.map (toFloat >> Lit)'),('        Lit n ->\n            n','        Lit n ->\n            round n')]),('TextLex','Num',[('Num Int','Num (List Int)'),('Num acc','Num [ acc ]'),('        Num n ->\n            "#" ++ String.fromInt n','        Num n ->\n            "#" ++ String.fromInt (List.sum n)')]),('Phan','x',[('Qty Float','Qty Float (List ())'),('Qty a)','Qty a _)'),('Qty b)','Qty b _)'),('Qty (a + b)','Qty (a + b) []'),('Qty (k * a)','Qty (k * a) []'),('Qty 100','Qty 100 []'),('Qty (Phan.toFloat_ q * 3)','Qty (Phan.toFloat_ q * 3) []')])]
    m,w,rs=rng.choice(c); r=dict(mods); n=0
    for a,b in rs:
        for x in cluster(m):
            if x in r: n+=r[x].count(a); r[x]=r[x].replace(a,b)
    return (r,f'{m}: field type {rs[0][0]} -> {rs[0][1]}') if n else None
def two(rng,mods,names):
    r=None
    for _ in range(20):
        n=rng.choice(names); r=OPS[n](rng,mods)
        if r and r[0]!=mods: return n,r[0],r[1]
