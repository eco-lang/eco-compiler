import sys; ms=sys.argv[1].split(','); sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
P=pool(); d=H+'/wk/two-'+ms[0]; rc,t=go(d,prog(P,ms)); print(rc)
if rc: 
    r=subprocess.run([ECO,'make',*FLAGS,'--output=o.mlir','src/Main.elm'],cwd=d,env=ENV,capture_output=True); 
    for x in (r.stdout,r.stderr):
        for l in x.decode(errors='replace').replace('\r','\n').split('\n'):
            if l.strip() and not re.match(r'.*\[0x|\s|===|\[gc|Compil|Minor|Major|Alloc|Stack|GC|UTF|Verif|Dep',l): print(l[:400])
