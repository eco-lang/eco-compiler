#include <set>
// What changed between two clean builds: truth.  usage: truth A B
#include "dump.h"
int main(int c,char**v){Dump a,b;string R=getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/";double t0=now();a.load(R+v[1]);b.load(R+v[2]);fprintf(stderr,"load %.1f s\n",now()-t0);
 auto cnt=[&](auto f){int n=0;for(auto&q:a.s){Spec*r=b.find(q.name);if(r&&f(q,*r))n++;}return n;};
 int nw=0,gone=0,nwf=0,gonef=0;for(auto&q:b.s){Spec*r=a.find(q.name);if(q.item&&!(r&&r->item))nw++;if(q.final_&&!(r&&r->final_))nwf++;}for(auto&q:a.s){Spec*r=b.find(q.name);if(q.item&&!(r&&r->item))gone++;if(q.final_&&!(r&&r->final_))gonef++;}
 printf("%s -> %s specs %zu mono %zu final; new %d gone %d; final new %d gone %d\n",v[1],v[2],count_if(a.s.begin(),a.s.end(),[](Spec&q){return q.item;}),count_if(a.s.begin(),a.s.end(),[](Spec&q){return q.final_;}),nw,gone,nwf,gonef);
 // records by filing key
 int rc=0,rn=0,rg=0,symch=0,rh=0;for(auto&[k,h]:b.recByKey){auto it=a.recByKey.find(k);if(it==a.recByKey.end())rn++;else{if(it->second!=h)rc++;else if(a.keySym.count(k)&&b.keySym.count(k)&&a.keySym[k]!=b.keySym[k])symch++;if(a.readHash[k]!=b.readHash[k])rh++;}}for(auto&[k,h]:a.recByKey)if(!b.recByKey.count(k))rg++;
 printf(" records: changed %d new %d gone %d; same record but other symbol %d; read-set hash changed (retranslate) %d\n",rc,rn,rg,symch,rh);
 {auto mo=[](const string&g){return g.substr(0,g.rfind('.'));};set<string> mr,ms,all;for(auto&q:b.s){all.insert(mo(q.global));Spec*r=a.find(q.name);if(q.item&&(!r||!r->item||r->rec!=q.rec))mr.insert(mo(q.global));if(!r||r->slice!=q.slice||r->rec!=q.rec)ms.insert(mo(q.global));}for(auto&q:a.s)if(!b.find(q.name)){mr.insert(mo(q.global));ms.insert(mo(q.global));}
  printf(" MODULES of %zu: home of a changed, new or gone record %zu; of a changed spec at any stage %zu\n",all.size(),mr.size(),ms.size());}
 printf(" among specs in both: rec %d refs %d types %d mems %d adds %d seen %d copies %d callee %d frefs %d shallow %d inline %d slice %d unit %d\n",
  cnt([](Spec&x,Spec&y){return x.rec!=y.rec;}),cnt([](Spec&x,Spec&y){return x.refs!=y.refs;}),cnt([](Spec&x,Spec&y){return x.types!=y.types;}),cnt([](Spec&x,Spec&y){return x.mems!=y.mems;}),cnt([](Spec&x,Spec&y){return x.adds!=y.adds;}),cnt([](Spec&x,Spec&y){return x.seen!=y.seen;}),cnt([](Spec&x,Spec&y){return x.copies!=y.copies;}),cnt([](Spec&x,Spec&y){return x.callee!=y.callee;}),cnt([](Spec&x,Spec&y){return x.frefs!=y.frefs;}),cnt([](Spec&x,Spec&y){return x.shallow!=y.shallow;}),cnt([](Spec&x,Spec&y){return x.inl!=y.inl;}),cnt([](Spec&x,Spec&y){return x.slice!=y.slice;}),cnt([&](Spec&x,Spec&y){return a.units[x.unit]!=b.units[y.unit];}));
 // facts
 unordered_map<u64,array<int,4>> k;for(auto&[f,h]:a.fact){auto&q=k[kindOf(f)];q[0]++;auto it=b.fact.find(f);if(it==b.fact.end())q[3]++;else if(it->second!=h)q[1]++;}for(auto&[f,h]:b.fact)if(!a.fact.count(f))k[kindOf(f)][2]++;
 for(auto&[x,q]:k)printf(" fact %-8s total %d changed %d new %d gone %d\n",kindName(x),q[0],q[1],q[2],q[3]);
 {map<string,array<int,3>>pf;auto kd=[](const string&n){return n.substr(0,n.find(' '));};for(auto&[f,h]:b.fact)if(kindOf(f)==KPROG){auto it=a.fact.find(f);if(it==a.fact.end())pf[kd(b.progName[f])][1]++;else if(it->second!=h)pf[kd(b.progName[f])][0]++;}for(auto&[f,h]:a.fact)if(kindOf(f)==KPROG&&!b.fact.count(f))pf[kd(a.progName[f])][2]++;printf(" program facts:");for(auto&[k,q]:pf)printf(" %s changed %d new %d gone %d;",k.c_str(),q[0],q[1],q[2]);puts("");}
 {map<string,array<int,2>>uf;MapFile ma(R+v[1]+"/loop.items"),mb(R+v[2]+"/loop.items");unordered_set<string>x,y;auto rd=[&](MapFile&m,unordered_set<string>&t){lines(m,[&](vector<sv>&c){if(c[0]=="union")t.insert(string(c[1])+" "+string(c[2]));});};rd(ma,x);rd(mb,y);for(auto&s:y)if(!x.count(s))uf[s.substr(0,s.find(' '))][0]++;for(auto&s:x)if(!y.count(s))uf[s.substr(0,s.find(' '))][1]++;printf(" union by kind:");for(auto&[k,q]:uf)printf(" %s new %d gone %d;",k.c_str(),q[0],q[1]);puts("");}
 int up=0,um=0,uc=0;for(auto&[f,n]:b.unionCount){auto it=a.unionCount.find(f);if(it==a.unionCount.end())up++;else if(it->second!=n)uc++;}for(auto&[f,n]:a.unionCount)if(!b.unionCount.count(f))um++;
 printf(" union %zu: entries new %d gone %d, count changed %d\n",a.unionCount.size(),up,um,uc);
 for(int w=0;w<2;w++){auto&x=w?a.frag:a.unitKey;auto&y=w?b.frag:b.unitKey;int ch=0,n=0,g=0,td=0;for(auto&[u,h]:y){auto it=x.find(u);if(it==x.end())n++;else if(it->second!=h){if(u.substr(0,8)=="typedesc"||u=="link")td++;else ch++;}}for(auto&[u,h]:x)if(!y.count(u))g++;printf(" unit %s: changed %d new %d gone %d; typedesc/link changed %d of %zu\n",w?"fragments":"keys",ch,n,g,td,x.size());}
 set<string>*dummy=0;(void)dummy;
}
