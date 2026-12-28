// The bookkeeping engine. build A STORE | replay STORE A B [-v]
//   build : writes the store of build A (unit shards, reverse index fact -> reading units, support of the joined decisions,
//           compact reference graph).
//   replay: input = the program facts that differ (what the front end knows) ; every other new fact is asked of build B only for
//           a spec that the engine has decided to rebuild, or for a decision that it has decided to solve again.
//           Then the result is compared with B in full.
#include "dump.h"
enum{KCOPY=KDEF}; // reverse index "copied body -> readers"
static u64 fC(u64 n){return F((Kind)KCOPY,n);}
static string cafOf(const string&s){size_t k=s.rfind("_$_");return k==string::npos?s+"_caf":s.substr(0,k)+"_caf"+s.substr(k);}
struct W{vector<u64>v;void u(u64 x){v.push_back(x);}void l(const vector<u64>&a){v.push_back(a.size());v.insert(v.end(),a.begin(),a.end());}};
struct R_{const u64*p;u64 u(){return *p++;}vector<u64> l(){u64 n=*p++;vector<u64>a(p,p+n);p+=n;return a;}};
struct Rec{u64 name,global,key,rec,origin,forw,seen,callee,shallow,inl,slice,flags;vector<u64>refs,frefs,noderefs,shrefs,types,mems,adds,copies,feedM,prog,letCalls,sites,shread,inread;};
static vector<u64> shClosure(Dump&d,const Spec&q,vector<u64>&inread){ // specs whose table rows (shread) and bodies (inread) the slice of q covers
  unordered_set<u64>seen;vector<u64>st(q.noderefs);st.insert(st.end(),q.shrefs.begin(),q.shrefs.end());vector<u64>out;unordered_set<u64>b(q.bodies.begin(),q.bodies.end());
  while(!st.empty()){u64 n=st.back();st.pop_back();if(!n||n==q.name||!seen.insert(n).second)continue;out.push_back(n);Spec*r=d.find(n);if(!r)continue;for(u64 x:r->shrefs)st.push_back(x);if(b.count(n)){inread.push_back(n);for(u64 x:r->inlrefs)st.push_back(x);}}
  uniq(out);uniq(inread);return out;}
static Rec recOf(Dump&d,const Spec&q){Rec r;r.name=q.name;r.global=H(q.global);r.key=q.key;r.rec=q.rec;r.origin=q.origin;r.forw=q.forw;r.seen=q.seen;r.callee=q.callee;r.shallow=q.shallow;r.inl=q.inl;r.slice=q.slice;r.flags=q.item|q.kept<<1|q.final_<<2|(q.wfacts?8:0);
  r.refs=q.refs;r.frefs=q.frefs;r.noderefs=q.noderefs;uniq(r.noderefs);r.shrefs=q.shrefs;r.types=q.types;r.mems=q.mems;r.adds=q.adds;r.copies=q.copies;r.feedM=q.feedM;r.prog=q.prog;r.letCalls=q.letCalls;r.sites=q.sites;r.shread=shClosure(d,q,r.inread);return r;}
static void put(W&w,const Rec&r){for(u64 x:{r.name,r.global,r.key,r.rec,r.origin,r.forw,r.seen,r.callee,r.shallow,r.inl,r.slice,r.flags})w.u(x);for(auto*l:{&r.refs,&r.frefs,&r.noderefs,&r.shrefs,&r.types,&r.mems,&r.adds,&r.copies,&r.feedM,&r.prog,&r.letCalls,&r.sites,&r.shread,&r.inread})w.l(*l);}
static Rec take(R_&p){Rec r;for(u64*x:{&r.name,&r.global,&r.key,&r.rec,&r.origin,&r.forw,&r.seen,&r.callee,&r.shallow,&r.inl,&r.slice,&r.flags})*x=p.u();for(auto*l:{&r.refs,&r.frefs,&r.noderefs,&r.shrefs,&r.types,&r.mems,&r.adds,&r.copies,&r.feedM,&r.prog,&r.letCalls,&r.sites,&r.shread,&r.inread})*l=p.l();return r;}
// every fact a record reads (for the reverse index)
template<class G>void reads(const Rec&r,G g){for(u64 x:r.types)g(x);for(u64 x:r.mems)g(x);for(u64 x:r.refs){g(F(KSEEN,x));g(F(KCALLEE,x));}for(u64 x:r.copies){g(F(KSEEN,x));g(F(KCALLEE,x));g(fC(x));}for(u64 x:r.frefs)g(F(KCALLEE,x));for(u64 x:r.prog)g(x);for(u64 x:r.shread)g(F(KSHALLOW,x));for(u64 x:r.inread)g(F(KINLINE,x));}
struct Ent{u64 f,val;u32 off,nunits,soff,nsup;};   // 32 bytes; readers at off (u16 each), support at soff (u32 spec indexes or u64 facts)
static const int PAGE=4096,PER=PAGE/sizeof(Ent);
struct Head{u64 magic,nspec,nunit,npage,graphOff,graphLen,dirOff,dirLen,idxOff,readOff,readLen,supOff,supLen,unitOff,unitLen,nentries;};

// Which nodes are in a call cycle: Tarjan's algorithm on integers. next(i,g) calls g(j) for each edge.
template<class N>vector<char> cyclic(u32 n,N next){vector<u32> ix(n,0),low(n,0),st;vector<char> on(n,0),cyc(n,0);u32 c=0;struct Fr{u32 v;vector<u32> e;size_t k;};vector<Fr> f;
  auto openF=[&](u32 v){ix[v]=low[v]=++c;st.push_back(v);on[v]=1;f.push_back({v,{},0});next(v,[&](u32 j){f.back().e.push_back(j);if(j==v)cyc[v]=1;});};
  for(u32 s=0;s<n;s++)if(!ix[s]){openF(s);while(!f.empty()){Fr&t=f.back();if(t.k<t.e.size()){u32 w=t.e[t.k++];if(!ix[w])openF(w);else if(on[w])low[t.v]=min(low[t.v],ix[w]);}else{u32 v=t.v;f.pop_back();if(!f.empty())low[f.back().v]=min(low[f.back().v],low[v]);if(low[v]==ix[v]){size_t z=st.size();while(st[z-1]!=v)z--;bool big=st.size()-z+1>1;while(true){u32 w=st.back();st.pop_back();on[w]=0;if(big)cyc[w]=1;if(w==v)break;}}}}}
  return cyc;}

static int build(int,char**v){
  Dump d;d.load(string(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/")+v[2]);
  FILE*o=fopen(v[3],"wb");Head h{};h.magic=0x45434f31;h.nspec=d.s.size();h.nunit=d.units.size();
  vector<vector<u32>> of(d.units.size());for(u32 i=0;i<d.s.size();i++)of[d.s[i].unit].push_back(i);
  unordered_map<u64,vector<u16>> rd;vector<W> sh(d.units.size());vector<vector<u64>> gsyn(d.s.size());
  u64 kindEdges[16]={0};
  for(size_t u=0;u<of.size();u++){W&w=sh[u];w.u(of[u].size());unordered_set<u64>f;unordered_set<u64>defs;W dw;u64 nd=0;
    for(u32 i:of[u]){Rec r=recOf(d,d.s[i]);put(w,r);reads(r,[&](u64 x){f.insert(x);});auto it=d.defs.find(r.global);if(it!=d.defs.end()&&defs.insert(r.global).second){dw.u(r.global);dw.l(it->second.second);nd++;for(u64 x:it->second.second)f.insert(x);}}
    w.u(nd);w.v.insert(w.v.end(),dw.v.begin(),dw.v.end());for(u64 x:f){rd[x].push_back(u);kindEdges[x&15]++;}}
  // supports: member -> feeding specs; origin name -> contributing specs, member facts and origin facts that depend on it
  unordered_map<u64,vector<u32>> sup;unordered_map<u64,vector<u64>> dep;
  for(u32 i=0;i<d.s.size();i++){for(u64 m:d.s[i].feedM)sup[m].push_back(i);if(d.s[i].kept){if(d.s[i].origin)sup[F(KUNION,mix(d.s[i].origin))].push_back(i);if(d.s[i].forw)sup[F(KUNION,mix(d.s[i].forw))].push_back(i);}}
  for(auto&[m,os]:d.memOrigin)for(u64 x:os)dep[F(KUNION,mix(x))].push_back(m);
  unordered_map<u64,u64> val;for(auto&[f,x]:d.fact)val[f]=x;for(auto&[f,n]:d.unionCount)val[f]=n;for(auto&q:d.s){if(q.item)val[F(KSEEN,q.name)]=q.seen;}
  for(auto&[f,x]:rd)val.emplace(f,0);for(auto&[f,x]:sup)val.emplace(f,0);for(auto&[f,x]:dep)val.emplace(f,0);
  u64 np=1;while(np*PER*7/10<val.size())np*=2;if(np*PER*35/100>val.size())np=val.size()/(PER*7/10)+1;h.npage=np;h.nentries=val.size();
  vector<Ent> tab(np*PER);vector<u16> rdv;vector<u64> supv;
  for(auto&[f,x]:val){Ent e{};e.f=f;e.val=x;auto r=rd.find(f);if(r!=rd.end()){uniq(r->second);e.off=rdv.size();e.nunits=r->second.size();rdv.insert(rdv.end(),r->second.begin(),r->second.end());}
    auto s=sup.find(f);auto p=dep.find(f);if(s!=sup.end()||p!=dep.end()){e.soff=supv.size();if(s!=sup.end())for(u32 i:s->second)supv.push_back(i);if(p!=dep.end()){uniq(p->second);supv.insert(supv.end(),p->second.begin(),p->second.end());}e.nsup=supv.size()-e.soff;}
    u64 pg=mix(f)%np;while(true){Ent*t=&tab[pg*PER];int i=0;while(i<PER&&t[i].f)i++;if(i<PER){t[i]=e;break;}pg=(pg+1)%np;}}
  // graph: names, units, flags, two lists of references
  vector<char> cyc=cyclic(d.s.size(),[&](u32 i,auto g){for(u64 x:d.s[i].refs){auto it=d.by.find(x);if(it!=d.by.end())g(it->second);}});
  W g;for(auto&q:d.s)g.u(q.name);{vector<u32>a;size_t qi=0;for(auto&q:d.s)a.push_back((cyc[qi++]?1u<<19:0)|q.unit|(q.item?1u<<16:0)|(q.kept?1u<<17:0)|(q.final_?1u<<18:0));
    for(int k=0;k<3;k++){u32 n=0;vector<u32>off,adj;for(auto&q:d.s){off.push_back(n);for(u64 x:k==0?q.refs:k==1?q.frefs:q.noderefs){auto it=d.by.find(x);if(it!=d.by.end()){adj.push_back(it->second);n++;}}}off.push_back(n);a.insert(a.end(),off.begin(),off.end());a.insert(a.end(),adj.begin(),adj.end());}
    if(a.size()&1)a.push_back(0);size_t z=g.v.size();g.v.resize(z+a.size()/2);memcpy(&g.v[z],a.data(),a.size()*4);}
  auto align=[&]{long p=ftell(o);static char z[4096];if(p%4096)fwrite(z,1,4096-p%4096,o);return (u64)ftell(o);};
  fwrite(&h,1,sizeof h,o);h.graphOff=align();h.graphLen=g.v.size()*8;fwrite(g.v.data(),8,g.v.size(),o);
  h.idxOff=align();fwrite(tab.data(),sizeof(Ent),tab.size(),o);h.readOff=align();h.readLen=rdv.size()*2;fwrite(rdv.data(),2,rdv.size(),o);h.supOff=align();h.supLen=supv.size()*8;fwrite(supv.data(),8,supv.size(),o);
  h.unitOff=align();vector<u64> dir;for(auto&w:sh){dir.push_back(ftell(o));dir.push_back(w.v.size()*8);fwrite(w.v.data(),8,w.v.size(),o);}h.unitLen=ftell(o)-h.unitOff;h.dirOff=align();h.dirLen=dir.size()*8;fwrite(dir.data(),8,dir.size(),o);
  long total=ftell(o);rewind(o);fwrite(&h,1,sizeof h,o);fclose(o);
  vector<u64> us;for(auto&w:sh)us.push_back(w.v.size()*8);sort(us.begin(),us.end());
  printf("store %.1f MB: graph %.2f, fact index %.1f (%zu facts), readers %.2f (%zu fact-unit pairs), support %.2f, unit shards %.1f MB (median %.0f KB, p90 %.0f, max %.0f KB), units %zu\n",total/1e6,h.graphLen/1e6,np*4096/1e6,val.size(),h.readLen/1e6,rdv.size(),h.supLen/1e6,h.unitLen/1e6,us[us.size()/2]/1e3,us[us.size()*9/10]/1e3,us.back()/1e3,us.size());
  for(int k=0;k<12;k++)if(kindEdges[k]){vector<u32>f;for(auto&[x,r]:rd)if((x&15)==(u64)k)f.push_back(r.size());sort(f.begin(),f.end());printf("  readers of %-10s: %8zu facts read, %8llu pairs, units per fact median %u p90 %u p99 %u max %u\n",kindName(k+11),f.size(),(unsigned long long)kindEdges[k],f[f.size()/2],f[f.size()*9/10],f[f.size()*99/100],f.back());}
  return 0;}

struct Store{int fd;Head h;u64 bytes=0,ops=0,idxPages=0;vector<char>graph;vector<u64>dir;unordered_map<u64,vector<char>> pageCache;
  void rd(void*p,size_t n,u64 off){bytes+=n;ops++;size_t k=0;while(k<n){ssize_t r=pread(fd,(char*)p+k,n-k,off+k);if(r<=0){fprintf(stderr,"short read of %zu at %llu\n",n,(unsigned long long)off);exit(3);}k+=r;}}
  Store(const char*f){fd=open(f,O_RDONLY);if(fd<0){perror(f);exit(2);}posix_fadvise(fd,0,0,POSIX_FADV_RANDOM);rd(&h,sizeof h,0);graph.resize(h.graphLen);rd(graph.data(),h.graphLen,h.graphOff);dir.resize(h.dirLen/8);rd(dir.data(),h.dirLen,h.dirOff);}
  bool look(u64 f,Ent&e){u64 pg=mix(f)%h.npage;while(true){auto it=pageCache.find(pg);if(it==pageCache.end()){vector<char>b(PAGE);rd(b.data(),PAGE,h.idxOff+pg*PAGE);idxPages++;it=pageCache.emplace(pg,move(b)).first;}const Ent*t=(const Ent*)it->second.data();for(int i=0;i<PER;i++){if(!t[i].f)return false;if(t[i].f==f){e=t[i];return true;}}pg=(pg+1)%h.npage;}}
  vector<u16> readers(const Ent&e){vector<u16>v(e.nunits);if(e.nunits)rd(v.data(),e.nunits*2,h.readOff+e.off*2ull);return v;}
  vector<u64> supportPeek(const Ent&e){vector<u64>v(e.nsup);if(e.nsup&&pread(fd,v.data(),e.nsup*8,h.supOff+e.soff*8ull)<0)exit(3);return v;}
  vector<u64> support(const Ent&e){vector<u64>v(e.nsup);if(e.nsup)rd(v.data(),e.nsup*8,h.supOff+e.soff*8ull);return v;}
};
struct Shard{vector<Rec> r;unordered_map<u64,int> by;unordered_map<u64,vector<u64>> defs;};

static int staleN=0;
// ==== a store that is updated in place (section 12 B)
struct Upd{ // what a step changes at one fact of the index
  bool set=false;u64 val=0;vector<u16> addU,delU;vector<u64> addS,delS;};
struct Writer{int fd;Head h;u64 idx=0,rd_=0,sup=0,shard=0,graph=0,dirb=0,end=0,freed=0,reused=0,inserted=0,removed=0,tomb=0,touched=0;unordered_map<u64,vector<char>> pg;unordered_set<u64> dirty;multimap<u64,u64> fr; // free extents: size -> offset
  void rd(void*p,size_t n,u64 o){if(pread(fd,p,n,o)!=(ssize_t)n){perror("pread");exit(3);}}
  void wr(const void*p,size_t n,u64 o){if(pwrite(fd,p,n,o)!=(ssize_t)n){perror("pwrite");exit(3);}}
  u64 alloc(u64 n,u64 from=0){n=(n+7)&~7ull;auto it=fr.lower_bound(n);while(it!=fr.end()&&it->second<from)++it;if(it!=fr.end()){u64 z=it->first,o=it->second;fr.erase(it);reused+=n;if(z>n)fr.insert({z-n,o+n});return o;}u64 o=(end+7)&~7ull;end=o+n;return o;}
  void release(u64 o,u64 n){n=(n+7)&~7ull;if(n){fr.insert({n,o});freed+=n;}}
  Ent*page(u64 p){auto it=pg.find(p);if(it==pg.end()){vector<char>b(PAGE);rd(b.data(),PAGE,h.idxOff+p*PAGE);it=pg.emplace(p,move(b)).first;}return (Ent*)it->second.data();}
  static int used(Ent*t){int i=0;while(i<PER&&t[i].f)i++;return i;}
  // finds an entry, or the place for a new one: a removed entry's place (f==1) or the first page with room
  Ent*at(u64 f,bool make,u64&p){p=mix(f)%h.npage;u64 fp=~0ull;int fi=0;while(true){Ent*t=page(p);int i=0;for(;i<PER&&t[i].f;i++){if(t[i].f==f)return &t[i];if(t[i].f==1&&fp==~0ull){fp=p;fi=i;}}if(i<PER){if(!make)return 0;if(fp==~0ull){fp=p;fi=i;}break;}p=(p+1)%h.npage;}p=fp;Ent*t=page(p)+fi;*t=Ent{};t->f=f;inserted++;return t;}
  void apply(u64 f,Upd&u){u64 p;if(!at(f,false,p)&&!(u.set&&u.val)&&u.addU.empty()&&u.addS.empty())return;Ent*e=at(f,true,p);vector<u16>r(e->nunits);if(e->nunits)rd(r.data(),r.size()*2,h.readOff+e->off*2ull);vector<u64>s(e->nsup);if(e->nsup)rd(s.data(),s.size()*8,h.supOff+e->soff*8ull);
    vector<u16>r1=r;vector<u64>s1=s;for(u16 x:u.addU)r1.push_back(x);uniq(r1);for(u16 x:u.delU)r1.erase(remove(r1.begin(),r1.end(),x),r1.end());
    {unordered_set<u64>d(u.delS.begin(),u.delS.end());s1.erase(remove_if(s1.begin(),s1.end(),[&](u64 x){return d.count(x)>0;}),s1.end());unordered_set<u64>has(s1.begin(),s1.end());for(u64 x:u.addS)if(has.insert(x).second)s1.push_back(x);}
    Ent o=*e;if(u.set)e->val=u.val;
    if(r1!=r){u64 at_;if(r1.size()<=r.size()){at_=h.readOff+e->off*2ull;}else{release((h.readOff+e->off*2ull+7)&~7ull,r.size()*2>=16?((r.size()*2-7)&~7ull):0);u64 a=alloc(r1.size()*2+8,h.readOff);at_=a+((a-h.readOff)&1);e->off=(at_-h.readOff)/2;}e->nunits=r1.size();if(r1.size()){wr(r1.data(),r1.size()*2,at_);rd_+=r1.size()*2;}}
    if(s1!=s){u64 at_;if(s1.size()<=s.size())at_=h.supOff+e->soff*8ull;else{release(h.supOff+e->soff*8ull,s.size()*8);at_=alloc(s1.size()*8,h.supOff);e->soff=(at_-h.supOff)/8;}e->nsup=s1.size();if(s1.size()){wr(s1.data(),s1.size()*8,at_);sup+=s1.size()*8;}}
    if(!e->val&&!e->nunits&&!e->nsup){Ent*t=page(p);int n=used(t);removed++;if(n<PER){*e=t[n-1];t[n-1]=Ent{};}else{*e=Ent{};e->f=1;tomb++;}dirty.insert(p);return;}
    if(memcmp(&o,e,sizeof o)||o.f==0)dirty.insert(p),touched++;}
};
// Compares two stores as content: records and definitions by unit, facts with value, readers and support by name, graph by name.
static int same(int,char**v){struct C{map<u64,vector<u64>> rec;map<pair<int,u64>,vector<u64>> def;unordered_map<u64,tuple<u64,vector<u16>,vector<u64>>> f;unordered_map<u64,array<vector<u64>,4>> g;u64 live=0,size=0;};
  auto load=[&](const char*p){C c;Store S(p);struct stat st;fstat(S.fd,&st);c.size=st.st_size;u64 n=S.h.nspec;const u64*nm=(const u64*)S.graph.data();const u32*at=(const u32*)(nm+n);const u32*q=at+n;for(u32 i=0;i<n;i++)if(nm[i])c.g[nm[i]][3]={at[i]};for(int k=0;k<3;k++){const u32*off=q,*adj=q+n+1;for(u32 i=0;i<n;i++)if(nm[i]){auto&l=c.g[nm[i]][k];for(u32 e=off[i];e<off[i+1];e++)l.push_back(nm[adj[e]]);uniq(l);}q=adj+off[n];}
    for(u64 u=0;u<S.h.nunit;u++){vector<u64>b(S.dir[2*u+1]/8);S.rd(b.data(),b.size()*8,S.dir[2*u]);R_ p{b.data()};u64 k=p.u();while(k--){Rec r=take(p);W w;w.u(u);put(w,r);c.rec[r.name]=w.v;}k=p.u();while(k--){u64 g=p.u();c.def[{(int)u,g}]=p.l();}}
    vector<Ent>t(S.h.npage*PER);S.rd(t.data(),t.size()*sizeof(Ent),S.h.idxOff);for(auto&e:t)if(e.f>1){auto r=S.readers(e);sort(r.begin(),r.end());auto s=S.support(e);for(u64&x:s)if(x<=0xffffffffull)x=nm[x];uniq(s);if(!e.val&&r.empty()&&s.empty())continue;c.f[e.f]={e.val,r,s};}
    return c;};
  C a=load(v[2]),b=load(v[3]);auto diff=[](auto&x,auto&y){size_t only1=0,only2=0,d=0;for(auto&[k,q]:x){auto it=y.find(k);if(it==y.end())only1++;else if(it->second!=q)d++;}for(auto&[k,q]:y)if(!x.count(k))only2++;return array<size_t,3>{only1,only2,d};};
  auto r=diff(a.rec,b.rec),d=diff(a.def,b.def),f=diff(a.f,b.f),g=diff(a.g,b.g);map<string,int> why;for(auto&[k,q]:a.f){auto it=b.f.find(k);string n=kindName(kindOf(k));if(it==b.f.end())why[n+" extra"]++;else{if(get<0>(q)!=get<0>(it->second))why[n+" value"]++;if(get<1>(q)!=get<1>(it->second))why[n+" readers"]++;if(get<2>(q)!=get<2>(it->second))why[n+" support"]++;}}for(auto&[k,q]:b.f)if(!a.f.count(k))why[string(kindName(kindOf(k)))+" lacking"]++;
  for(auto&[k,q]:a.g){auto it=b.g.find(k);if(it!=b.g.end())for(int i=0;i<4;i++)if(q[i]!=it->second[i])why["graph "+to_string(i)]++;}
  if(getenv("WHY")){int c=0;for(auto&[k,q]:b.f){auto it=a.f.find(k);if((it==a.f.end()||it->second!=q)&&c++<12)printf("   %s %llx: clean val %llx readers %zu support %zu; chain %s val %llx readers %zu support %zu\n",kindName(kindOf(k)),(unsigned long long)k,(unsigned long long)get<0>(q),get<1>(q).size(),get<2>(q).size(),it==a.f.end()?"-":"has",it==a.f.end()?0ull:(unsigned long long)get<0>(it->second),it==a.f.end()?0:get<1>(it->second).size(),it==a.f.end()?0:get<2>(it->second).size());}}
  {int k=0,o=0;for(auto&[x,q]:b.rec){auto it=a.rec.find(x);if(it==a.rec.end()||it->second==q)continue;auto y=it->second;y[3]=q[3];y[4]=q[4];(y==q?k:o)++;}if(k+o){why["records with only another filing key"]=k;if(o)why["records otherwise different"]=o;}}
  bool eq=true;for(auto*x:{&r,&d,&f,&g})for(size_t z:*x)if(z)eq=false;
  printf("SAME %s: %s vs %s | extra/lacking/different: records %zu/%zu/%zu of %zu, definitions %zu/%zu/%zu of %zu, facts %zu/%zu/%zu of %zu, graph nodes %zu/%zu/%zu of %zu | size %.2f vs %.2f MB",eq?"EQUAL":"DIFFERENT",v[2],v[3],r[0],r[1],r[2],b.rec.size(),d[0],d[1],d[2],b.def.size(),f[0],f[1],f[2],b.f.size(),g[0],g[1],g[2],b.g.size(),a.size/1e6,b.size/1e6);for(auto&[k,n]:why)printf(" | %s %d",k.c_str(),n);puts("");return eq?0:1;}
static int replay(int argc,char**v){
  bool verbose=argc>5;Dump A,B;A.load(string(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/")+v[3]);B.load(string(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/")+v[4]);
  // ---- the input: program facts that differ, and declared types that differ
  vector<u64> input;for(auto&[f,x]:B.fact)if(kindOf(f)==KPROG){auto it=A.fact.find(f);if(it==A.fact.end()||it->second!=x)input.push_back(f);}for(auto&[f,x]:A.fact)if(kindOf(f)==KPROG&&!B.fact.count(f))input.push_back(f);
  bool declChanged=getenv("DECL")!=0; // the edited module declares its custom types otherwise: known to the front end, but no fact of the dump
  for(u64 f:input){auto it=B.progName.find(f);if(it==B.progName.end())it=A.progName.find(f);if(it->second.rfind("union ",0)==0)declChanged=true;}
  // prepared outside the clock: B's records by name, as the rebuild would make them
  vector<u64> diffT;for(auto&[f,x]:A.fact)if(kindOf(f)==KT||kindOf(f)==KLAY){auto it=B.fact.find(f);if(it!=B.fact.end()&&it->second!=x)diffT.push_back(f);}
  vector<pair<Spec*,Spec*>> diffRows;for(auto&q:A.s)if(q.final_){Spec*y=B.find(q.name);if(y&&y->final_&&y->shallow!=q.shallow)diffRows.push_back({&q,y});}
  if(getenv("COLD")){int fd=open(v[2],O_RDONLY);fdatasync(fd);posix_fadvise(fd,0,0,POSIX_FADV_DONTNEED);close(fd);}
  double t0=now();
  Store S(v[2]);double tOpen=now();
  u64 n=S.h.nspec;const u64*names=(const u64*)S.graph.data();const u32*attr=(const u32*)(names+n);const u32*off[3],*adj[3];{const u32*p=attr+n;for(int k=0;k<3;k++){off[k]=p;adj[k]=p+n+1;p=adj[k]+off[k][n];}}
  unordered_map<u64,u32> idx;idx.reserve(n*2);for(u32 i=0;i<n;i++)idx[names[i]]=i;double tIdx=now();
  unordered_map<int,Shard> open;double tShard=0;
  auto unit=[&](int u)->Shard&{auto it=open.find(u);if(it!=open.end())return it->second;double t=now();vector<u64>b(S.dir[2*u+1]/8);S.rd(b.data(),b.size()*8,S.dir[2*u]);Shard&s=open[u];R_ p{b.data()};u64 k=p.u();s.r.reserve(k);for(u64 i=0;i<k;i++){s.r.push_back(take(p));s.by[s.r.back().name]=i;}k=p.u();for(u64 i=0;i<k;i++){u64 g=p.u();s.defs[g]=p.l();}tShard+=now()-t;return s;};
  auto old=[&](u64 name)->Rec*{auto it=idx.find(name);if(it==idx.end())return 0;Shard&s=unit(attr[it->second]&0xffff);return &s.r[s.by[name]];};
  unordered_map<u64,u64> asked;u64 factsLooked=0;unordered_map<u64,array<long,3>> byKind; // looked, changed, unit reach
  // readers of changed facts, with those that copied a reader's body
  auto readersOf=[&](const vector<u64>&facts,unordered_set<u64>&into){
    unordered_map<int,vector<u64>> per;for(u64 f:facts){Ent e;factsLooked++;if(!S.look(f,e))continue;auto r=S.readers(e);byKind[kindOf(f)][1]++;byKind[kindOf(f)][2]+=r.size();for(u16 u:r)per[u].push_back(f);}
    vector<u64> found;for(auto&[u,fs]:per){unordered_set<u64>w(fs.begin(),fs.end());Shard&s=unit(u);unordered_set<u64>g;for(auto&[gl,l]:s.defs)for(u64 x:l)if(w.count(x)){g.insert(gl);break;}for(auto&r:s.r){bool hit=g.count(r.global);if(!hit)reads(r,[&](u64 x){if(!hit&&w.count(x))hit=true;});if(hit&&!into.count(r.name))found.push_back(r.name);}}
    for(u64 x:found)into.insert(x);
    bool prog=!facts.empty()&&kindOf(facts[0])==KPROG;if(prog)return;
    unordered_map<int,vector<u64>> pc;for(u64 x:found){Ent e;if(!S.look(fC(x),e))continue;for(u16 u:S.readers(e))pc[u].push_back(x);}
    for(auto&[u,xs]:pc){unordered_set<u64>w(xs.begin(),xs.end());for(auto&r:unit(u).r)for(u64 c:r.copies)if(w.count(c)){into.insert(r.name);break;}}};
  // ---- stage 1: translate again what read a changed program fact
  unordered_set<u64> retr;{vector<u64>f(input);readersOf(f,retr);}
  unordered_set<u64> D,added,goneNames;vector<u64> work;
  auto sameMono=[](const Rec&a,const Spec&b){return a.rec==b.rec&&a.refs==b.refs&&a.types==b.types&&a.mems==b.mems&&a.adds==b.adds;};
  unordered_map<u64,Spec*> nw; // new contents of rebuilt specs
  auto visitNew=[&](Spec*q){vector<Spec*>st{q};while(!st.empty()){Spec*x=st.back();st.pop_back();for(u64 r:x->refs)if(!idx.count(r)&&!nw.count(r)){Spec*y=B.find(r);if(!y){fprintf(stderr,"?? ref\n");continue;}nw[r]=y;added.insert(r);D.insert(r);st.push_back(y);}}};
  int cut=0;for(u64 x:retr){Rec*r=old(x);u64 nn=x;auto ks=B.keySym.find(r->key);if(ks!=B.keySym.end())nn=ks->second;Spec*q=B.find(nn);if(!q||!q->item)continue;if(nn!=x){if(!idx.count(nn)&&!nw.count(nn)){nw[nn]=q;added.insert(nn);D.insert(nn);}visitNew(q);continue;}if(sameMono(*r,*q)){cut++;continue;}nw[x]=q;D.insert(x);visitNew(q);}
  double tMono=now();
  // ---- liveness over the references of the monomorphized nodes: a full mark on integers
  auto mark=[&](int k,unordered_set<u64>&liveNew,vector<char>&live){live.assign(n,0);vector<u32>st;vector<u64>sn;auto push=[&](u64 name){auto it=idx.find(name);if(it!=idx.end()){if(!live[it->second]){live[it->second]=1;st.push_back(it->second);}}else if(liveNew.insert(name).second)sn.push_back(name);};
    static const u64 root=H("Terminal_Main_main_$_2746822290011740");u64 rt=root;if(!idx.count(rt)){for(auto&[x,q]:nw)if(q->sym.rfind("Terminal_Main_main_$_",0)==0)rt=x;}push(rt);
    while(!st.empty()||!sn.empty()){if(!st.empty()){u32 i=st.back();st.pop_back();auto it=nw.find(names[i]);if(it!=nw.end()){for(u64 r:k==0?it->second->refs:k==1?it->second->frefs:it->second->noderefs)push(r);}else for(u32 e=off[k][i];e<off[k][i+1];e++){u32 j=adj[k][e];if(!live[j]){live[j]=1;st.push_back(j);}}}
      else{u64 x=sn.back();sn.pop_back();auto it=nw.find(x);if(it!=nw.end())for(u64 r:k==0?it->second->refs:k==1?it->second->frefs:it->second->noderefs)push(r);}}};
  unordered_set<u64> ln0;vector<char> live0;double tm0=now();mark(0,ln0,live0);double tm1=now();
  vector<u64> dead;for(u32 i=0;i<n;i++)if((attr[i]>>16&1)&&!live0[i]){dead.push_back(names[i]);goneNames.insert(names[i]);}
  // ---- the union of contributions
  unordered_map<u64,int> delta;for(u64 x:D){Rec*r=idx.count(x)?old(x):0;if(r)for(u64 a:r->adds)delta[a]--;for(u64 a:nw[x]->adds)delta[a]++;}for(u64 x:dead)for(u64 a:old(x)->adds)delta[a]--;
  int uNew=0,uGone=0,uTouched=0;for(auto&[f,k]:delta)if(k){uTouched++;factsLooked++;Ent e;bool has=S.look(f,e);long c=(has?e.val:0)+k;if(!has||e.val==0)uNew++;else if(c==0)uGone++;}
  // kinds are not in the hash, so ask the dumps which kind a new or gone entry is, for the count of solves
  bool typeSolve=declChanged;{unordered_set<u64>tk;for(auto&[f,k]:delta)if(k)tk.insert(f);extern unordered_set<u64> closureKeys;for(auto&[f,k]:delta)if(k&&!closureKeys.count(f)){Ent e;bool has=S.look(f,e);if(!has||(long)e.val+k==0)typeSolve=true;}}
  vector<u64> chT;int missT=0;for(u64 f:diffT){if(typeSolve)chT.push_back(f);else missT++;}
  byKind[KT][0]=typeSolve?S.h.nspec*0+6970:0;readersOf(chT,D);double tType=now();
  auto fresh=[&]{for(u64 x:D)if(!nw.count(x)){Spec*q=B.find(x);if(q&&!goneNames.count(x))nw[x]=q;}};fresh();
  int D2=D.size();
  // ---- stage 3: what the inliner sees of others
  {vector<u64>f;for(u64 x:D){Rec*r=idx.count(x)?old(x):0;auto it=nw.find(x);if(r&&it!=nw.end()&&r->seen!=it->second->seen)f.push_back(F(KSEEN,x));byKind[KSEEN][0]++;}for(u64 x:dead)f.push_back(F(KSEEN,x));readersOf(f,D);for(u64 x:dead)D.erase(x);fresh();}
  // Being in a call cycle is decided by the whole graph, and the inliner copies no such body: solved in full, and what flips is asked again
  int flips=0;double tc0=now();{vector<u64> extra;unordered_map<u64,u32> xi;for(auto&[x,q]:nw)if(!idx.count(x)){xi[x]=n+extra.size();extra.push_back(x);}
    auto id=[&](u64 x,auto g){auto it=idx.find(x);if(it!=idx.end())g(it->second);else{auto j=xi.find(x);if(j!=xi.end())g(j->second);}};
    auto cy=cyclic(n+extra.size(),[&](u32 i,auto g){if(i<n){if(!live0[i])return;}auto it=nw.find(i<n?names[i]:extra[i-n]);if(it!=nw.end()){for(u64 r:it->second->refs)id(r,g);}else if(i<n)for(u32 e=off[0][i];e<off[0][i+1];e++)g(adj[0][e]);});
    vector<u64> f;for(u32 i=0;i<n;i++)if((attr[i]>>16&1)&&live0[i]&&(bool)cy[i]!=(bool)(attr[i]>>19&1)&&!D.count(names[i])){flips++;D.insert(names[i]);}fresh();
    if(flips){for(u64 x:D){Rec*r=idx.count(x)?old(x):0;auto it=nw.find(x);if(r&&it!=nw.end()&&r->seen!=it->second->seen)f.push_back(F(KSEEN,x));}readersOf(f,D);for(u64 x:dead)D.erase(x);fresh();}}
  double tCyc=now()-tc0;
  int D3=D.size();
  unordered_set<u64> ln1;vector<char> live1;mark(1,ln1,live1);vector<u64> unkept,newkept;for(u32 i=0;i<n;i++)if(attr[i]>>16&1){bool was=attr[i]>>17&1;if(was&&!live1[i]&&!goneNames.count(names[i]))unkept.push_back(names[i]);if(!was&&live1[i])newkept.push_back(names[i]);}
  for(u64 x:newkept)D.insert(x);for(u64 x:unkept)D.insert(x);fresh();
  // ---- stage 4: signatures, members and origins. A joined decision is solved again if a contributor changed.
  int arCh=0;long supBytes0=S.bytes;long touchedM=0,supItems=0;vector<u64> chMO;
  {unordered_set<u64>tM,tO;vector<u64>f;auto contrib=[&](const vector<u64>&m,u64 o,u64 w){for(u64 x:m)tM.insert(x);if(o)tO.insert(F(KUNION,mix(o)));if(w)tO.insert(F(KUNION,mix(w)));};
   vector<u64> all(D.begin(),D.end());all.insert(all.end(),dead.begin(),dead.end());
   for(u64 x:all){Rec*r=idx.count(x)?old(x):0;auto it=nw.find(x);Spec*q=it==nw.end()?0:it->second;byKind[KCALLEE][0]++;u64 oc=r&&(r->flags&2)?r->callee:0,nc=q&&q->kept?q->callee:0;if(oc!=nc){f.push_back(F(KCALLEE,x));if(r)contrib({},r->origin,r->forw);if(q)contrib({},q->origin,q->forw);}
     vector<u64>om=r&&(r->flags&2)?r->feedM:vector<u64>(),nm=q&&q->kept?q->feedM:vector<u64>();if(r)contrib(om,0,0);contrib(nm,0,0);}
   for(u64 o:tO){Ent e;factsLooked++;if(!S.look(o,e))continue;supItems+=1;
     // The arities known for the origin are one small joined decision. Its members are visited only if it changed, which shows as a changed member with no other cause.
     bool ch=false;auto s=S.supportPeek(e);for(u64 x:s)if(x>0xffffffffull&&!tM.count(x)){auto a=A.fact.find(x),b=B.fact.find(x);if(a!=A.fact.end()&&b!=B.fact.end()&&a->second!=b->second)ch=true;}if(ch){S.support(e);arCh++;for(u64 x:s)if(x>0xffffffffull)tM.insert(x);}}
   for(u64 m:tM){Ent e;factsLooked++;if(S.look(m,e)&&e.nsup){supItems+=e.nsup;S.support(e);}auto a=A.fact.find(m),b=B.fact.find(m);u64 x=a==A.fact.end()?0:a->second,y=b==B.fact.end()?0:b->second;byKind[kindOf(m)][0]++;if(x!=y)chMO.push_back(m);}
   touchedM=tM.size();f.insert(f.end(),chMO.begin(),chMO.end());readersOf(f,D);for(u64 x:dead)D.erase(x);fresh();}
  long supBytes=S.bytes-supBytes0;(void)supBytes;
  int D4=D.size();double tGopt=now();
  // ---- constants split off (…_caf) and hoisted constants: they come with the specs that name them
  unordered_set<u64> E;auto withSyn=[&](u64 x,Spec*q,Rec*r){E.insert(x);if(q){u64 c=H(cafOf(q->sym));Spec*y=B.find(c);if(y||idx.count(c)){E.insert(c);if(y)nw[c]=y;}for(u64 z:q->noderefs)if(!idx.count(z)&&!nw.count(z)){Spec*w=B.find(z);if(w){nw[z]=w;E.insert(z);}}}};
  vector<u64> d4(D.begin(),D.end());for(u64 x:d4){auto it=nw.find(x);withSyn(x,it==nw.end()?0:it->second,0);}
  {vector<u64>e(E.begin(),E.end());for(u64 x:e){auto it=nw.find(x);if(it!=nw.end())for(u64 z:it->second->noderefs)if(!idx.count(z)&&!nw.count(z)){Spec*w=B.find(z);if(w){nw[z]=w;E.insert(z);}}}}
  // ---- stage 5: table rows. The choice of workers is solved again if a changed spec has or had facts for it.
  int lateRounds=0;bool wsolve=false;unordered_set<u64> wreach;{vector<u64>st;auto addl=[&](const vector<u64>&l){for(u64 x:l)st.push_back(x);};for(u64 x:d4){Rec*r=idx.count(x)?old(x):0;auto it=nw.find(x);Spec*q=it==nw.end()?0:it->second;if((r&&(r->flags&8))||(q&&q->wfacts)){wsolve=true;}if(r){addl(r->letCalls);addl(r->sites);}if(q){addl(q->letCalls);addl(q->sites);}}for(u64 x:dead){Rec*r=old(x);if(r->flags&8)wsolve=true;addl(r->letCalls);addl(r->sites);}for(u64 x:st)wreach.insert(x);}
  int wOut=0,wChanged=0,wMiss=0,wFar=0;{for(auto&[pq,y]:diffRows){Spec&q=*pq;if(!E.count(q.name)){if(wsolve){wChanged++;if(!wreach.count(q.name))wFar++;E.insert(q.name);nw[q.name]=y;}else wMiss++;}}}(void)wOut;
  {vector<u64>f;auto one=[&](u64 x){Rec*r=idx.count(x)?old(x):0;auto it=nw.find(x);Spec*q=it==nw.end()?0:it->second;byKind[KSHALLOW][0]++;u64 a=r&&(r->flags&4)?r->shallow:0,b=q&&q->final_?q->shallow:0;if(a!=b)f.push_back(F(KSHALLOW,x));a=r&&(r->flags&4)?r->inl:0,b=q&&q->final_?q->inl:0;if(a!=b)f.push_back(F(KINLINE,x));};
   unordered_set<u64> did;for(u64 x:dead)one(x);for(u64 x:unkept)if(!E.count(x))one(x);
   // to the fixpoint: a spec that becomes dirty here gets a new record, whose row or body can differ in turn
   while(true){vector<u64> todo;for(u64 x:E)if(did.insert(x).second)todo.push_back(x);if(todo.empty()&&f.empty())break;for(u64 x:todo){if(!nw.count(x)){Spec*q=B.find(x);if(q&&!goneNames.count(x))nw[x]=q;}one(x);}lateRounds++;vector<u64> g;g.swap(f);readersOf(g,E);}}
  double tTab=now();
  // ---- the output units: those of the specs to generate again, and those that lost or gained one
  unordered_set<string> dirtyU;int lostF=0;for(u64 x:E){auto it=idx.find(x);if(it!=idx.end())dirtyU.insert(A.units[attr[it->second]&0xffff]);auto q=nw.find(x);if(q!=nw.end()&&q->second->final_)dirtyU.insert(B.units[q->second->unit]);}
  for(u64 x:dead){auto it=idx.find(x);if(attr[it->second]>>18&1){dirtyU.insert(A.units[attr[it->second]&0xffff]);lostF++;}}
  {// synthetic specs whose referrers are gone
    vector<char> synLive(n,0);vector<u32>st;auto go=[&](u32 i){if(!synLive[i]){synLive[i]=1;st.push_back(i);}};for(u32 i=0;i<n;i++)if((attr[i]>>16&1)&&(attr[i]>>17&1)&&live1[i]&&!goneNames.count(names[i]))go(i);for(auto&[x,q]:nw)if(!idx.count(x))for(u64 z:q->noderefs){auto it=idx.find(z);if(it!=idx.end())go(it->second);}
    while(!st.empty()){u32 i=st.back();st.pop_back();auto it=nw.find(names[i]);if(it!=nw.end()){for(u64 r:it->second->noderefs){auto j=idx.find(r);if(j!=idx.end())go(j->second);}}else for(u32 e=off[2][i];e<off[2][i+1];e++)go(adj[2][e]);}
    for(u32 i=0;i<n;i++)if(!(attr[i]>>16&1)&&(attr[i]>>18&1)&&!synLive[i]){dirtyU.insert(A.units[attr[i]&0xffff]);lostF++;}}
  double tEnd=now();u64 bookBytes=S.bytes,bookOps=S.ops;size_t opened=open.size();
  // ---- what the rebuild itself needs: every spec of a dirty unit, and the specs they name or copied (one ring)
  unordered_set<u64> unitSpecs,ring;unordered_set<int>ringU;for(auto&u:dirtyU){auto it=A.unitBy.find(u);if(it==A.unitBy.end())continue;for(auto&r:unit(it->second).r)if(r.flags&4){unitSpecs.insert(r.name);for(u64 x:r.refs)ring.insert(x);for(u64 x:r.copies)ring.insert(x);for(u64 x:r.noderefs)ring.insert(x);}}for(u64 x:unitSpecs)ring.erase(x);for(u64 x:ring){auto it=idx.find(x);if(it!=idx.end())ringU.insert(attr[it->second]&0xffff);}
  // ---- writes: new shards of the units with a changed record, and the changed pairs of the index
  double tw0=now();u64 wbytes=0,pairs=0;unordered_set<int> chU;for(auto&[x,q]:nw){auto it=idx.find(x);if(it!=idx.end())chU.insert(attr[it->second]&0xffff);auto k=A.unitBy.find(B.units[q->unit]);if(k!=A.unitBy.end())chU.insert(k->second);}for(u64 x:dead)chU.insert(attr[idx[x]]&0xffff);
  {FILE*o=fopen("/tmp/ic/scale/engine/append.tmp","wb");for(int u:chU){Shard&s=unit(u);W w;unordered_set<u64>of,nf;w.u(s.r.size());for(auto&r:s.r){reads(r,[&](u64 x){of.insert(x);});if(goneNames.count(r.name))continue;auto it=nw.find(r.name);if(it!=nw.end()){Rec q=recOf(B,*it->second);put(w,q);reads(q,[&](u64 x){nf.insert(x);});}else{put(w,r);reads(r,[&](u64 x){nf.insert(x);});}}for(auto&[g,l]:s.defs){w.u(g);w.l(l);}for(u64 x:of)if(!nf.count(x))pairs++;for(u64 x:nf)if(!of.count(x))pairs++;wbytes+=w.v.size()*8;fwrite(w.v.data(),8,w.v.size(),o);}fclose(o);}
  double tw1=now();
  if(getenv("COMMIT")){double tc=now();if(A.units!=B.units){puts("COMMIT: the units have other numbers in the two dumps");exit(4);}
    Writer w;w.h=S.h;w.fd=::open(v[2],O_RDWR);{struct stat st;fstat(w.fd,&st);w.end=st.st_size;}string side=string(v[2])+".free";if(FILE*q=fopen(side.c_str(),"r")){unsigned long long z,o;while(fscanf(q,"%llu %llu",&z,&o)==2)w.fr.insert({z,o});fclose(q);}{map<u64,u64> by;for(auto&[z,o]:w.fr)by[o]=z;w.fr.clear();u64 o0=0,z0=0;for(auto&[o,z]:by){if(z0&&o0+z0==o)z0+=z;else{if(z0)w.fr.insert({z0,o0});o0=o;z0=z;}}if(z0)w.fr.insert({z0,o0});}u64 size0=w.end;
    // numbers for the new specs: places of dead ones first
    vector<u64> nmv(names,names+n);vector<u32> atv(attr,attr+n);vector<u64> gone(dead);for(u32 i=0;i<n;i++)if(names[i]&&!(attr[i]>>16&1)){Spec*q=B.find(names[i]);if(!q)gone.push_back(names[i]);} // split-off constants nobody names any more
    unordered_set<u64> goneS(gone.begin(),gone.end());unordered_map<u64,u32> num(idx);num.erase(0);vector<u32> places;for(u32 i=0;i<n;i++)if(!names[i])places.push_back(i);vector<u64> oldNum;map<u64,Upd> up;
    unordered_map<u64,Spec*> put_;for(auto&[x,q]:nw)if(!goneS.count(x))put_[x]=q;
    for(auto&[x,q]:put_)if(!num.count(x)){u32 i;if(places.size()){i=places.back();places.pop_back();}else{i=nmv.size();nmv.push_back(0);atv.push_back(0);}nmv[i]=x;num[x]=i;}
    // shards: records of rebuilt specs replaced, gone ones dropped; a spec that changes its unit moves
    unordered_set<int> us;for(auto&[x,q]:put_){us.insert(q->unit);auto it=idx.find(x);if(it!=idx.end())us.insert(attr[it->second]&0xffff);}for(u64 x:gone)us.insert(attr[idx[x]]&0xffff);
    // a definition whose own list of facts changed: also in the units where none of its specs came out otherwise
    unordered_set<u64> G;for(u64 x:retr){Rec*r=old(x);if(!r)continue;auto a=A.defs.find(r->global),b=B.defs.find(r->global);if(a!=A.defs.end()&&b!=B.defs.end()&&a->second.second!=b->second.second){G.insert(r->global);us.insert(attr[idx[x]]&0xffff);}}
    for(int u:us){Shard&s=unit(u);vector<Rec> nr;unordered_set<u64>of,nf;for(auto&r:s.r){reads(r,[&](u64 x){of.insert(x);});if(goneS.count(r.name)||put_.count(r.name))continue;nr.push_back(r);}for(auto&[g,l]:s.defs)for(u64 x:l)of.insert(x);for(auto&[x,q]:put_)if(q->unit==u)nr.push_back(recOf(B,*q));
      W o;o.u(nr.size());unordered_map<u64,vector<u64>> df;for(auto&r:nr){put(o,r);reads(r,[&](u64 x){nf.insert(x);});if(!df.count(r.global)){auto it=put_.count(r.name)||G.count(r.global)?B.defs.find(r.global):B.defs.end();if(it!=B.defs.end())df[r.global]=it->second.second;else if(s.defs.count(r.global)&&!put_.count(r.name))df[r.global]=s.defs[r.global];}else if(put_.count(r.name)){auto it=B.defs.find(r.global);if(it!=B.defs.end())df[r.global]=it->second.second;}}
      o.u(df.size());for(auto&[g,l]:df){o.u(g);o.l(l);for(u64 x:l)nf.insert(x);}for(u64 x:of)if(!nf.count(x))up[x].delU.push_back(u);for(u64 x:nf)if(!of.count(x))up[x].addU.push_back(u);
      u64 z=o.v.size()*8,off0=S.dir[2*u],z0=S.dir[2*u+1],at_=off0;if(z>z0){w.release(off0,z0);at_=w.alloc(z);}else if(z<z0)w.release(off0+z,z0-z);S.dir[2*u]=at_;S.dir[2*u+1]=z;w.wr(o.v.data(),z,at_);w.shard+=z;}
    w.wr(S.dir.data(),S.dir.size()*8,w.h.dirOff);w.dirb=S.dir.size()*8;
    // values
    auto setv=[&](u64 f,const unordered_map<u64,u64>&m){auto it=m.find(f);Upd&u=up[f];u.set=true;u.val=it==m.end()?0:it->second;};for(u64 f:input)setv(f,B.fact);for(u64 f:chT)setv(f,B.fact);for(u64 f:chMO)setv(f,B.fact);
    for(auto&[x,q]:put_){auto it=idx.find(x);bool isNew=it==idx.end();if(q->item){Upd&u=up[F(KSEEN,x)];u.set=true;u.val=q->seen;}(void)isNew;for(u64 f:q->types){Ent e;if(!S.look(f,e)||!e.val)setv(f,B.fact);}}for(u64 x:gone){Upd&u=up[F(KSEEN,x)];u.set=true;u.val=0;}
    for(auto&[f,k]:delta)if(k){Ent e;bool has=S.look(f,e);Upd&u=up[f];u.set=true;u.val=(has?e.val:0)+k;}
    // the solver's table of members says which are new or gone, also those that no rebuilt spec makes
    int tableM=0,tableO=0;vector<u64> moved(chMO);{unordered_set<u64> c(chMO.begin(),chMO.end());auto one=[&](const Dump&x,const Dump&y){for(auto&[f,z]:x.fact)if((kindOf(f)==KM||kindOf(f)==KO)&&!y.fact.count(f)&&c.insert(f).second){moved.push_back(f);setv(f,B.fact);(kindOf(f)==KM?tableM:tableO)++;}};one(A,B);one(B,A);}
    // support
    auto feeds=[&](u64 f0,u64 o,u64 fw,bool kept,const vector<u64>&m,u32 i,bool add){(void)f0;auto one=[&](u64 f){auto&u=up[f];(add?u.addS:u.delS).push_back(i);};for(u64 x:m)one(x);if(kept){if(o)one(F(KUNION,mix(o)));if(fw)one(F(KUNION,mix(fw)));}};
    {unordered_set<u64> al;for(auto&[x,q]:put_)al.insert(x);for(u64 x:gone)al.insert(x);for(u64 x:al){auto i=idx.find(x);if(i!=idx.end()&&x){Rec*r=old(x);if(r)feeds(0,r->origin,r->forw,r->flags&2,r->feedM,i->second,false);}}
     for(auto&[f,u]:up){(void)f;uniq(u.delS);}
     for(auto&[x,q]:put_){Rec r=recOf(B,*q);feeds(0,r.origin,r.forw,r.flags&2,r.feedM,num[x],true);}
     for(auto&[f,u]:up){(void)f;uniq(u.addS);vector<u64> d,a;set_difference(u.delS.begin(),u.delS.end(),u.addS.begin(),u.addS.end(),back_inserter(d));set_difference(u.addS.begin(),u.addS.end(),u.delS.begin(),u.delS.end(),back_inserter(a));u.delS=d;u.addS=a;}
     for(u64 m:moved){auto a=A.memOrigin.find(m),b=B.memOrigin.find(m);if(a!=A.memOrigin.end())for(u64 o:a->second)if(b==B.memOrigin.end()||!count(b->second.begin(),b->second.end(),o))up[F(KUNION,mix(o))].delS.push_back(m);if(b!=B.memOrigin.end())for(u64 o:b->second)if(a==A.memOrigin.end()||!count(a->second.begin(),a->second.end(),o))up[F(KUNION,mix(o))].addS.push_back(m);}}
    for(auto&[f,u]:up){u64 k=kindOf(f);bool typ=(k==KT||k==KLAY)&&!B.fact.count(f);if(typ){u.set=true;u.val=0;}w.apply(f,u);}
    for(u64 p:w.dirty){w.wr(w.pg[p].data(),PAGE,w.h.idxOff+p*PAGE);w.idx+=PAGE;}
    // graph: written whole
    for(u64 x:gone){u32 i=num[x];if(nmv[i]==x){nmv[i]=0;atv[i]=0;}num.erase(x);}
    {u32 n1=nmv.size();vector<vector<u32>> L[3];for(int k=0;k<3;k++){L[k].resize(n1);for(u32 i=0;i<n1;i++){if(!nmv[i])continue;auto it=put_.find(nmv[i]);auto to=[&](u64 x){auto j=num.find(x);if(j!=num.end())L[k][i].push_back(j->second);};if(it!=put_.end())for(u64 x:k==0?it->second->refs:k==1?it->second->frefs:it->second->noderefs)to(x);else if(i<n)for(u32 e=off[k][i];e<off[k][i+1];e++)to(names[adj[k][e]]);}}
     auto cy=cyclic(n1,[&](u32 i,auto g){for(u32 j:L[0][i])g(j);});for(auto&[x,q]:put_)atv[num[x]]=q->unit|(q->item?1u<<16:0)|(q->kept?1u<<17:0)|(q->final_?1u<<18:0);for(u32 i=0;i<n1;i++)atv[i]=(atv[i]&~(1u<<19))|(cy[i]?1u<<19:0);
     vector<u32>a(atv);for(int k=0;k<3;k++){u32 c=0;vector<u32>o,j;for(auto&l:L[k]){o.push_back(c);c+=l.size();j.insert(j.end(),l.begin(),l.end());}o.push_back(c);a.insert(a.end(),o.begin(),o.end());a.insert(a.end(),j.begin(),j.end());}if(a.size()&1)a.push_back(0);
     vector<u64> g(nmv);size_t z=g.size();g.resize(z+a.size()/2);memcpy(&g[z],a.data(),a.size()*4);while(g.size()%32768)g.push_back(0);u64 len=g.size()*8;if(len>w.h.graphLen){w.release(w.h.graphOff,w.h.graphLen);w.h.graphOff=w.alloc(len);}else if(len<w.h.graphLen)w.release(w.h.graphOff+len,w.h.graphLen-len);w.h.graphLen=len;w.h.nspec=n1;w.wr(g.data(),len,w.h.graphOff);w.graph=len;}
    w.wr(&w.h,sizeof w.h,0);{FILE*q=fopen(side.c_str(),"w");for(auto&[z,o]:w.fr)fprintf(q,"%llu %llu\n",(unsigned long long)z,(unsigned long long)o);fclose(q);}u64 fre=0;for(auto&[z,o]:w.fr)fre+=z;close(w.fd);
    printf("  COMMIT %s>%s index %.3f MB (%zu pages of %llu, %llu facts written, %llu new, %llu removed, %llu tombstones) readers %.3f support %.3f shards %.3f (%zu) graph %.2f dir %.3f MB | file %.3f -> %.3f MB, free inside %.3f, reused %.3f | members %d origins %d from the table only | %.0f ms\n",v[3],v[4],w.idx/1e6,w.dirty.size(),(unsigned long long)w.h.npage,(unsigned long long)w.touched,(unsigned long long)w.inserted,(unsigned long long)w.removed,(unsigned long long)w.tomb,w.rd_/1e6,w.sup/1e6,w.shard/1e6,us.size(),w.graph/1e6,w.dirb/1e6,size0/1e6,w.end/1e6,fre/1e6,w.reused/1e6,tableM,tableO,(now()-tc)*1e3);}
  // ==== the comparison with the truth
  auto unitTruth=[&](unordered_map<string,string>&x,unordered_map<string,string>&y){unordered_set<string>t;for(auto&[u,h]:y)if(u.rfind("typedesc",0)!=0&&u!="link"){auto it=x.find(u);if(it==x.end()||it->second!=h)t.insert(u);}for(auto&[u,h]:x)if(!y.count(u))t.insert(u);return t;};
  auto tk=unitTruth(A.unitKey,B.unitKey),tf=unitTruth(A.frag,B.frag);int missU=0,missF=0;for(auto&u:tk)if(!dirtyU.count(u)){missU++;if(verbose)printf("   MISSED unit %s\n",u.c_str());}for(auto&u:tf)if(!dirtyU.count(u))missF++;
  int trueS=0,missS=0,trueR=0,missR=0,elect=0;for(auto&q:A.s){Spec*y=B.find(q.name);if(q.final_&&(!y||!y->final_||y->slice!=q.slice)){trueS++;bool gone=!y||!y->final_;if(!gone&&!E.count(q.name)){missS++;if(verbose&&missS<12)printf("   MISSED spec %s rec%d refs%d types%d mems%d seen%d copies%d callee%d shallow%d inl%d\n",q.sym.c_str(),q.rec==y->rec,q.refs==y->refs,q.types==y->types,q.mems==y->mems,q.seen==y->seen,q.copies==y->copies,q.callee==y->callee,q.shallow==y->shallow,q.inl==y->inl);}}if(q.item&&y&&y->item&&!(q.rec==y->rec&&q.refs==y->refs&&q.mems==y->mems&&q.types==y->types&&q.adds==y->adds)){trueR++;if(!nw.count(q.name)&&q.key!=y->key&&q.refs==y->refs&&q.mems==y->mems&&q.types==y->types&&q.adds==y->adds)elect++;else if(!nw.count(q.name)){missR++;if(verbose&&missR<12)printf("   MISSED mono %s rec%d refs%d types%d mems%d adds%d\n",q.sym.c_str(),q.rec==y->rec,q.refs==y->refs,q.types==y->types,q.mems==y->mems,q.adds==y->adds);}}}
  int newF=0,missN=0;for(auto&q:B.s)if(q.final_){Spec*y=A.find(q.name);if(!y||!y->final_){newF++;if(!E.count(q.name)&&!dirtyU.count(B.units[q.unit])){missN++;}}}
  int missMO=0;{unordered_set<u64>c(chMO.begin(),chMO.end());for(auto&[f,x]:A.fact)if(kindOf(f)==KM||kindOf(f)==KO){auto it=B.fact.find(f);if(it!=B.fact.end()&&it->second!=x&&!c.count(f))missMO++;}}
  int deadTruth=0;for(auto&q:A.s)if(q.item){Spec*y=B.find(q.name);if(!y||!y->item)deadTruth++;}
  size_t totU=0;for(auto&[u,h]:A.unitKey)if(u.rfind("typedesc",0)!=0&&u!="link")totU++;
  printf("%s>%s input facts %zu | retranslated %zu (cut %d) new %zu dead %zu/%d | union touched %d new %d gone %d typesolve %d | dirty specs repr %d inline %d gopt %d codegen %zu (true %d+%d new) | changed T %zu MO %zu of touched %ld (support items %ld) arities changed %d cycle flips %d (%.1f ms) last-stage rounds %d worker-solve %d rows changed elsewhere %d (not direct callees %d)\n",v[3],v[4],input.size(),retr.size(),cut,added.size(),dead.size(),deadTruth,uTouched,uNew,uGone,typeSolve,D2,D3,D4,E.size(),trueS,newF,chT.size(),chMO.size(),touchedM,supItems,arCh,flips,tCyc*1e3,lateRounds,wsolve,wChanged,wFar);
  printf("  UNITS opened %zu of %llu | dirty %zu of %zu, true keys %zu, true code %zu, over %zd | bytes %.2f MB (graph %.2f) preads %llu index pages %llu | specs in dirty units %zu, ring %zu specs in %zu units | rewrite %zu shards %.2f MB, %llu index pairs\n",opened,(unsigned long long)S.h.nunit,dirtyU.size(),totU,tk.size(),tf.size(),(ssize_t)dirtyU.size()-(ssize_t)tk.size(),bookBytes/1e6,S.h.graphLen/1e6,(unsigned long long)bookOps,(unsigned long long)S.idxPages,unitSpecs.size(),ring.size(),ringU.size(),chU.size(),wbytes/1e6,(unsigned long long)pairs);
  printf("  MISSED units %d frags %d specs %d mono %d (merge class with another representative %d) new %d facts T %d MO %d rows %d | ms: open %.1f names %.1f mono %.1f mark %.2f types %.1f gopt %.1f tables %.1f end %.1f TOTAL %.1f (shard reads %.1f) write %.1f\n",missU,missF,missS,missR,elect,missN,missT,missMO,wMiss,(tOpen-t0)*1e3,(tIdx-tOpen)*1e3,(tMono-tIdx)*1e3,(tm1-tm0)*1e3,(tType-tMono)*1e3,(tGopt-tType)*1e3,(tTab-tGopt)*1e3,(tEnd-tTab)*1e3,(tEnd-t0)*1e3,tShard*1e3,(tw1-tw0)*1e3);
  // would the store after this build be that of a clean build? Each record of B that the engine did not make anew must be A's
  {map<string,int> stale;map<string,string> ex;int st=0;for(auto&q:B.s){if(nw.count(q.name))continue;Spec*a=A.find(q.name);if(!a){stale["absent"]++;st++;continue;}Rec x=recOf(A,*a),y=recOf(B,q);if(x.key!=y.key)x.key=y.key,x.rec=y.rec;bool bad=false;auto c=[&](const char*n,bool same){if(!same){stale[n]++;ex[n]=q.sym;bad=true;}};
     c("rec",x.rec==y.rec);c("prog",x.prog==y.prog);c("seen",x.seen==y.seen);c("callee",x.callee==y.callee);c("shallow",x.shallow==y.shallow);c("inl",x.inl==y.inl);c("slice",x.slice==y.slice);c("flags",x.flags==y.flags);c("refs",x.refs==y.refs);c("frefs",x.frefs==y.frefs);c("noderefs",x.noderefs==y.noderefs);c("types",x.types==y.types);c("mems",x.mems==y.mems);c("adds",x.adds==y.adds);c("copies",x.copies==y.copies);c("feedM",x.feedM==y.feedM);c("letCalls",x.letCalls==y.letCalls);c("shread",x.shread==y.shread);c("inread",x.inread==y.inread);st+=bad;}
   staleN=st;printf("  STORE AFTER: %d stale records of %zu",st,B.s.size());for(auto&[k,c]:stale)printf(" %s %d (%s)",k.c_str(),c,ex[k].c_str());puts("");}
  // two phases: A, the specs that may differ and their ring; B, all specs of the units whose key then differs, and their ring
  unordered_set<u64> pA(E),pB;for(u64 x:E){Rec*r=idx.count(x)?old(x):0;if(r)for(auto*l:{&r->refs,&r->copies,&r->noderefs})pA.insert(l->begin(),l->end());auto it=nw.find(x);if(it!=nw.end())for(auto*l:{&it->second->refs,&it->second->copies,&it->second->noderefs})pA.insert(l->begin(),l->end());}
  size_t specB=0;for(auto&q:B.s)if(q.final_&&tk.count(B.units[q.unit])){specB++;pB.insert(q.name);for(auto*l:{&q.refs,&q.copies,&q.noderefs})pB.insert(l->begin(),l->end());}
  unordered_set<int> uA;for(u64 x:pA){auto it=idx.find(x);if(it!=idx.end())uA.insert(attr[it->second]&0xffff);}unordered_set<u64> pAB(pA);pAB.insert(pB.begin(),pB.end());
  printf("  TWO PHASES: A %zu specs, with ring %zu in %zu units; B %zu specs in %zu units, with ring %zu; nodes needed in all %zu of %zu\n",E.size(),pA.size(),uA.size(),specB,tk.size(),pB.size(),pAB.size(),(size_t)n);
  printf("  FACTS");for(auto&[k,q]:byKind)printf(" %s looked %ld changed %ld reach %ld;",kindName(k),q[0],q[1],q[2]);printf(" lookups %llu\n",(unsigned long long)factsLooked);
  printf("TSV\t%s\t%s\t%zu\t%zu\t%zu\t%zu\t%d\t%d\t%d\t%d\t%zu\t%d\t%zu\t%zu\t%zu\t%zu\t%.3f\t%llu\t%zu\t%zu\t%zu\t%.2f\t%.1f\t%d\t%zu\t%zu\t%zu\t%llu\t%d\t%d\t%d\n",v[3],v[4],input.size(),retr.size(),added.size(),dead.size(),D2,D3,D4,typeSolve,E.size(),trueS+newF,opened,dirtyU.size(),tk.size(),tf.size(),bookBytes/1e6,(unsigned long long)factsLooked,unitSpecs.size(),ring.size(),chU.size(),wbytes/1e6,(tEnd-t0)*1e3,missU+missF+missS+missR+missN+missT+missMO+wMiss,pA.size(),specB,pAB.size(),(unsigned long long)S.idxPages,uNew,uGone,staleN);
  return 0;}
unordered_set<u64> closureKeys;
int main(int c,char**v){if(c<3)return 1;if(!strcmp(v[1],"same"))return same(c,v);if(!strcmp(v[1],"build"))return build(c,v);
  for(int i:{3,4}){MapFile m(string(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/")+v[i]+"/loop.items");lines(m,[&](vector<sv>&c){if(c[0]=="union"&&c[1]=="closure"){string k(c[1].substr(0,2));k+=string(c[2].substr(0,16));closureKeys.insert(F(KUNION,H(k)));}});}
  return replay(c,v);}
