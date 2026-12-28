from bugs import *
def msg(d):
    r=subprocess.run([ECO,'make',*FLAGS,'--output=o2.mlir','src/Main.elm'],cwd=d,env=ENV,capture_output=True,timeout=100); t=(r.stderr+r.stdout).decode(errors='replace').replace('\r','\n')
    return [l[:300] for l in t.split('\n') if re.search(r'FATAL|rror|crash|TODO|assert|CGEN|MONO|LSS|rejected|bug|invariant|Mono',l)][:6]
def withaa(m,ty):
    x=dict(m); x['AAaa']=f'module AAaa exposing (aa)\n\n\naa : {ty}\naa x =\n    x\n'; s=x['Main']; i=s.index('import '); x['Main']=s[:i]+'import AAaa\n'+s[i:]; return x
if __name__=='__main__':
    for k in ('s1-28','s1-586'):
        j=json.load(open(f'{H}/keep/{k}/mods.json')); b,e=j['base'],j['edit']
        for n,m in (('edit',e),('edit + AAaa a->a',withaa(e,'a -> a')),('edit + AAaa number',withaa(e,'number -> number')),('base + AAaa number',withaa(b,'number -> number'))):
            r=go(m,'x'); print(k,n,'->',('CRASH '+str(msg(f'{H}/wk/bug-x'))) if r.startswith('COMP') else r[:120].replace('\n',' | '))
