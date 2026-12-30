import subprocess,os,time,statistics as st,glob
R='/tmp/fix/d/tree/build-native/runtime/src/codegen/eco-run'; C='47,47b,48,49s,50l,55,56'; V={'none':'','all but 49u':C,'all':C+',49u'}
P=sorted(glob.glob('/tmp/fix/e2e/cur/elm-*/o.mlir'))[::60]; B='/tmp/ic/base/cold.mlir'
def go(v,p,c,a=[]):
    t=time.time(); r=subprocess.run([R,'--optimize',f'--cache-dir={c}',p,*a],env=dict(os.environ,ECO_CURES=V[v]),stdin=subprocess.DEVNULL,capture_output=True,timeout=100,cwd='/tmp/fix/me'); return time.time()-t,r
T={v:([],[]) for v in V}
for k in range(3):
    for v in (list(V) if k%2 else list(V)[::-1]):
        for i,p in enumerate(P):
            c=f'/tmp/fix/me/rc2/{k}-{list(V).index(v)}-{i}'; os.makedirs(c,exist_ok=True); os.chmod(c,0o700); T[v][0].append(go(v,p,c)[0]); T[v][1].append(min(go(v,p,c)[0] for _ in range(2)))
for v in V: print(f'{v:12} small ({len(P)} x 3): first {1000*st.mean(T[v][0]):.0f} ms, later {1000*st.mean(T[v][1]):.0f} ms',flush=True)
for v in V:
    c=f'/tmp/fix/me/rc2/big-{list(V).index(v)}'; os.makedirs(c,exist_ok=True); os.chmod(c,0o700); a,r=go(v,B,c,['--','--version']); l=[go(v,B,c,['--','--version'])[0] for _ in range(3)]; print(f'{v:12} compiler --version: first {a:.1f} s, later {[round(x,2) for x in l]} rc {r.returncode}',(r.stdout.decode(errors="replace")[:60]).strip(),flush=True)
