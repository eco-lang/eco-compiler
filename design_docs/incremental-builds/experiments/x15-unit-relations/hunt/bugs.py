import json,sys,re,os; sys.path.insert(0,'/tmp/rel/hunt'); from hunt import *
def go(mods,tag):
    d=f'{H}/wk/bug-{tag}'; clear(d); write(d,mods); rc,t=build(d,'o')
    if rc: return 'COMPILER rc=%s '%rc+re.sub(r'\n\S*\(\+0x\S*','',t)[:500]
    return run(d+'/o.mlir')
if __name__=='__main__':
    for k in ('s1-28','s1-586'):
        j=json.load(open(f'{H}/keep/{k}/mods.json')); b,e=j['base'],j['edit']
        for q in e:
            if b.get(q)!=e[q]: print('---',k,'edited',q); import difflib; print('\n'.join(list(difflib.unified_diff(b.get(q,'').split('\n'),e[q].split('\n'),lineterm='',n=1))))
        print('BASE:',go(b,'b')[-300:]); r=go(e,'e'); print('EDIT:',r[:600]); print('ELM:',elm(f'{H}/wk/bug-elm',e)[-300:])
