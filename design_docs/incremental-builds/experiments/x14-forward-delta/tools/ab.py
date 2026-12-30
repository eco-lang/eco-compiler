# Alternating A/B of eco-cur and the stage 0 prototype. One lock per PAIR. Records busy CPUs before and foreign CPU during.
import os,sys,time,subprocess,hashlib,re,shutil,fcntl
H="/tmp/ic/review-cost"; T="/tmp/ic/tree"; SRC="/tmp/ic/alternatives/opt-ab"
EC={"old":"/tmp/ic/bin/eco-cur","new":"/tmp/ic/alternatives/opt/my-eco"}
def rd():
    v=list(map(int,open("/proc/stat").readline().split()[1:9])); return sum(v),v[3]+v[4]
def sha(p): return hashlib.sha256(open(p,"rb").read()).hexdigest()[:16]
def build(k,tag):
    p=f"{H}/ab/{k}"; out=f"{H}/ab/{k}-{tag}.mlir"; log=f"{H}/ab/{k}-{tag}.log"
    a,ai=rd(); time.sleep(5); b,bi=rd(); busy=(1-(bi-ai)/(b-a))*12
    c=[EC[k],"make","--optimize","--stats","--kernel-package","eco/compiler","--local-package",f"eco/kernel={T}/eco-kernel","--local-package",f"eco/system={T}/system-kernel",f"--output={out}","src/Terminal/Main.elm"]
    a,ai=rd(); t=time.time()
    with open(log,"wb") as f: rc=subprocess.run(["/usr/bin/time","-v"]+c,cwd=p,stdout=f,stderr=subprocess.STDOUT,env={**os.environ,"ECO_HOME":"/tmp/ic/eco-home"},timeout=180).returncode
    w=time.time()-t; b,bi=rd(); s=open(log,errors="replace").read()
    g=lambda r:float(re.search(r,s)[1]); own=g(r"User time \(seconds\): ([\d.]+)")+g(r"System time \(seconds\): ([\d.]+)")
    foreign=((b-a)-(bi-ai))/100-own
    ph=lambda n:(re.search(r"^\s+"+re.escape(n)+r"\s*([\d.]+ m?s)",s,re.M) or [0,"?"])[1]
    print(tag,k,"rc",rc,"wall %.2f"%w,"busy-before %.2f"%busy,"own-cpu %.1f"%own,"foreign-cpu-s %.1f"%foreign,"rssGB %.2f"%(g(r"Maximum resident set size \(kbytes\): (\d+)")/1e6),"contrib",ph("contributions"),"globalopt",ph("global optimization"),"prune",ph("prune"),sha(out),flush=True)
    return out
os.makedirs(H+"/ab",exist_ok=True)
for k in EC:
    if not os.path.exists(f"{H}/ab/{k}"): shutil.copytree(f"{SRC}/{k}",f"{H}/ab/{k}",symlinks=True)
L=open("/tmp/ic/heavy.lock","w")
def pair(tag,order,pre=None):
    fcntl.flock(L,fcntl.LOCK_EX)
    try:
        for k in order:
            if pre: pre(k)
            build(k,tag)
    finally: fcntl.flock(L,fcntl.LOCK_UN)
pair("warm",["old","new"])
for i in range(5): pair(f"none{i}",["old","new"] if i%2==0 else ["new","old"])
def patch(k,rev):
    r=subprocess.run(["patch","-p1","-s","-f","--no-backup-if-mismatch","-r","-"]+(["-R"] if rev else []),cwd=f"{H}/ab/{k}/src",stdin=open("/work/test/incremental/edits/nl-e1.patch","rb")); assert r.returncode==0
for i in range(4): pair(f"e1-{'rev' if i%2 else 'fwd'}{i}",["old","new"] if i%2==0 else ["new","old"],lambda k,i=i:patch(k,i%2==1))
print("ref",sha("/tmp/ic/base/nochange.mlir"),sha("/tmp/ic/base/nl-e1.mlir"),flush=True)
