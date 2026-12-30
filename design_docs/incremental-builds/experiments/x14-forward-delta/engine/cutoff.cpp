// cutoff A B : would the "middle cutoff" have let this edit skip the whole-program decisions?  (REPORT.md section 12 A)
// The conditions were written before the first run. PRECISE=1; DECL=1 if the edit changes a type declaration.
#define main engine_main
#include "engine.cpp"
#undef main
int main(int,char**v){
  Dump A,B;string R(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/");A.load(R+v[1]);B.load(R+v[2]);
  // --- translated again: new filing keys, and keys whose read set (or record) differs
  unordered_set<u64> tr;int recNotRead=0;                       // names in B
  for(auto&q:B.s)if(q.item){auto a=A.recByKey.find(q.key);if(a==A.recByKey.end()||A.readHash[q.key]!=B.readHash[q.key]||a->second!=q.rec||!A.find(q.name)||!A.find(q.name)->item){tr.insert(q.name);if(a!=A.recByKey.end()&&a->second!=q.rec&&A.readHash[q.key]==B.readHash[q.key])recNotRead++;}}
  vector<Spec*> nw,dead;vector<pair<Spec*,Spec*>> ch;
  for(auto&q:B.s)if(q.item){Spec*a=A.find(q.name);if(!a||!a->item)nw.push_back(&q);else if(a->rec!=q.rec||a->refs!=q.refs||a->types!=q.types||a->mems!=q.mems||a->adds!=q.adds)ch.push_back({a,&q});}
  for(auto&q:A.s)if(q.item){Spec*b=B.find(q.name);if(!b||!b->item)dead.push_back(&q);}
  // --- A1
  int dRefs=0,dAdds=0,dFeeds=0,dTypes=0;for(auto&[a,b]:ch){dRefs+=a->refs!=b->refs;dAdds+=a->adds!=b->adds;dFeeds+=a->feedM!=b->feedM||a->origin!=b->origin||a->forw!=b->forw;dTypes+=a->types!=b->types;}
  bool a1=nw.empty()&&dead.empty()&&!dRefs&&!dAdds&&!dFeeds;
  // --- A2. fails: kind -> count, in the order the pipeline decides them
  vector<pair<string,int>> bad;auto fail=[&](const string&k,int n){if(n)bad.push_back({k,n});};
  bool decl=getenv("DECL")!=0;for(auto&[f,x]:B.fact)if(kindOf(f)==KPROG){auto it=A.fact.find(f);if((it==A.fact.end()||it->second!=x)&&B.progName[f].rfind("union ",0)==0)decl=true;}
  fail("declaration",decl);
  // union entries whose presence changes. An entry is key and value hashed together, so a new entry is a new key or another value of an old one.
  unordered_map<u64,string> uk;for(const string&t:{string(v[1]),string(v[2])}){MapFile m(R+t+"/loop.items");lines(m,[&](vector<sv>&c){if(c[0]=="union"){string k(c[1].substr(0,2));k+=string(c[2].substr(0,16));uk[F(KUNION,H(k))]=k;}});}
  unordered_set<string> oldTypes;{MapFile m(R+v[1]+"/loop.items");lines(m,[&](vector<sv>&c){if(c[0]=="type")oldTypes.insert(string(c[2].substr(0,16)));});}
  map<string,array<int,2>> ent;int kernelOld=0;{unordered_set<u64> t;for(auto*q:nw)t.insert(q->adds.begin(),q->adds.end());for(auto*q:dead)t.insert(q->adds.begin(),q->adds.end());for(auto&[a,b]:ch){t.insert(a->adds.begin(),a->adds.end());t.insert(b->adds.begin(),b->adds.end());}
    for(u64 f:t){bool a=A.unionCount.count(f),b=B.unionCount.count(f);if(a==b)continue;string k=uk[f];ent[k.substr(0,2)][a]++;if(!a&&k.substr(0,2)=="ke"&&oldTypes.count(k.substr(2)))kernelOld++;}}
  for(const char*k:{"cu","ct","ke","me"}){fail(string("entry gone ")+k,ent[k][1]);}
  fail("entry new kernel on an old type",kernelOld);
  int newMeetCtor=ent["me"][0]+ent["ct"][0],newTypes=ent["cu"][0];
  if(newMeetCtor&&!newTypes)fail("entry new meet/ctor with no new type",newMeetCtor);
  // decisions keyed by type, member, origin that a touched spec contributes to
  unordered_set<u64> tT,tM;auto feed=[&](Spec*q){tM.insert(q->feedM.begin(),q->feedM.end());for(u64 x:q->types)tT.insert(x);};
  for(auto*q:nw)feed(q);for(auto*q:dead)feed(q);for(auto&[a,b]:ch){feed(a);feed(b);}
  for(auto&q:B.s)if(q.item&&tr.count(q.name)){feed(&q);Spec*a=A.find(q.name);if(a)feed(a);}
  auto val=[&](Dump&d,u64 f)->u64{auto it=d.fact.find(f);return it==d.fact.end()?0:it->second;};
  // who reads what, in the old build, among the specs not translated again (what the store holds for them)
  unordered_map<u64,int> rdr;for(auto&q:A.s){if(!q.item&&!q.final_)continue;if(tr.count(q.name)||!B.find(q.name))continue;Rec r=recOf(A,q);reads(r,[&](u64 x){rdr[x]++;});}
  // closures per member: the member's digest holds the text of each closure's code, but the compiler only compares those texts with each other, so with one closure the text decides nothing
  auto inst=[&](const char*t){unordered_map<long,u64> h;unordered_map<long,int> n;MapFile m(R+t+"/loop.results2");lines(m,[&](vector<sv>&c){if(c[0]=="member"&&c[4]!="-")h[num(c[1])]=H(c[4]);else if(c[0]=="feeds")items(c[2],',',[&](sv x){n[num(x)]++;});});unordered_map<u64,int> o;for(auto&[k,x]:n)if(h.count(k))o[F(KM,h[k])]+=x;return o;};
  auto ia=inst(v[1]),ib=inst(v[2]);int multi=0,multiRead=0,sole=0;for(u64 f:tM)if(kindOf(f)==KM){u64 a=val(A,f),b=val(B,f);if(!a||!b||a==b)continue;if(ia[f]<=1&&ib[f]<=1)sole++;else{multi++;multiRead+=rdr.count(f);}}
  map<string,array<int,4>> dec; // changed, gone, of these read by an unchanged spec: changed, gone
  auto look=[&](const char*n,u64 f,u64 a,u64 b){if(!a||a==b)return;auto&d=dec[n];int g=!b;d[g]++;if(rdr.count(f))d[2+g]++;};
  for(u64 f:tT)look(kindOf(f)==KT?"type":"layout",f,val(A,f),val(B,f));for(u64 f:tM)look(kindOf(f)==KM?"member":"origin",f,val(A,f),val(B,f));
  auto spec=[&](Spec*a,Spec*b){u64 n=a?a->name:b->name;look("summary",F(KSEEN,n),a?a->seen:0,b?b->seen:0);look("signature",F(KCALLEE,n),a?a->callee:0,b?b->callee:0);look("row",F(KSHALLOW,n),a?a->shallow:0,b?b->shallow:0);look("inline body",F(KINLINE,n),a?a->inl:0,b?b->inl:0);};
  for(auto&q:B.s)if(tr.count(q.name))spec(A.find(q.name),&q);for(auto*q:dead)spec(q,B.find(q->name));
  for(const char*k:{"type","layout"})fail(string(k)+" changed",dec[k][0]),fail(string(k)+" gone",dec[k][1]);
  auto cyc=[&](Dump&d){unordered_set<u64> o;auto c=cyclic(d.s.size(),[&](u32 i,auto g){for(u64 x:d.s[i].refs){auto it=d.by.find(x);if(it!=d.by.end())g(it->second);}});for(size_t i=0;i<c.size();i++)if(c[i])o.insert(d.s[i].name);return o;};
  auto ca=cyc(A),cb=cyc(B);int flips=0,flipsOwn=0;for(auto&q:B.s){Spec*a=A.find(q.name);if(q.item&&a&&a->item&&ca.count(q.name)!=cb.count(q.name))(tr.count(q.name)?flipsOwn:flips)++;}
  auto both=bad;auto fail2=[&](const char*k){auto&d=dec[k];if(d[2]+d[3])both.push_back({string(k)+" read by an unchanged spec",d[2]+d[3]});};
  // letter of the proposal: member/origin keys unchanged or new; summary, signature, row only where an unchanged spec reads them
  fail2("summary");{auto x=both.size()>bad.size()?both.back():pair<string,int>{"",0};fail(x.first,x.second);}
  fail("call-cycle flip",flips+flipsOwn);if(flips+flipsOwn)both.push_back({"call-cycle flip",flips+flipsOwn});
  size_t n0=both.size();fail2("signature");if(both.size()>n0)bad.push_back(both.back());
  fail("member changed",dec["member"][0]);fail("member gone",dec["member"][1]);fail("origin changed",dec["origin"][0]);fail("origin gone",dec["origin"][1]);
  fail2("member");fail2("origin");
  for(const char*k:{"row","inline body"}){n0=both.size();fail2(k);if(both.size()>n0)bad.push_back(both.back());}
  // reader-aware reading: as A2, but a member, origin or vanished key counts only where an unchanged spec reads it. Gone union entries are then no failure.
  vector<pair<string,int>> bad2;for(auto&x:both)if(x.first.rfind("entry gone",0)!=0&&x.first!="type gone"&&x.first!="layout gone")bad2.push_back(x);fail2("type");fail2("layout");
  // --- the truth: a spec whose slice differs, or that is generated only now, must be one translated again, or a constant split from one
  unordered_set<u64> own(tr);for(auto&q:B.s)if(tr.count(q.name)){own.insert(H(cafOf(q.sym)));for(u64 z:q.noderefs){Spec*w=B.find(z);if(w&&!w->item)own.insert(z);}}
  int changed=0,foreign=0,lost=0,uF=0;string ex;unordered_set<int> ownU,allU;
  for(auto&q:B.s)if(q.final_){Spec*a=A.find(q.name);if(!a||!a->final_||a->slice!=q.slice){changed++;allU.insert(q.unit);if(!own.count(q.name)){foreign++;if(foreign<4)ex+=" "+q.sym;}else ownU.insert(q.unit);}}
  unordered_set<u64> dn;for(auto*q:dead)dn.insert(q->name);for(auto&q:A.s)if(q.final_){Spec*b=B.find(q.name);if(!b||!b->final_){if(q.item&&!dn.count(q.name)&&!tr.count(q.name))lost++;}}
  for(int u:allU)if(!ownU.count(u))uF++;
  auto relax=[&](vector<pair<string,int>> b,const char*k,int n){vector<pair<string,int>> o;for(auto&x:b)if(x.first!=k)o.push_back(x);else if(n)o.push_back({string(k)+" (several closures)",n});return o;};
  auto badS=relax(bad,"member changed",multi),bad2S=relax(bad2,"member read by an unchanged spec",multiRead);
  auto show=[](vector<pair<string,int>>&b){string s;for(auto&[k,n]:b)s+=(s.empty()?"":"; ")+k+" "+to_string(n);return s.empty()?string("-"):s;};
  printf("CUT\t%s>%s\t%s\t%s\t%s\ttr %zu new %zu dead %zu chg %zu\tfirst: %s\tA2: %s\tA2r: %s\tslices changed %d foreign %d units-foreign-only %d lost %d%s\tA1 diffs: refs %d adds %d feeds %d types %d; entries new cl %d cu %d ct %d ke %d me %d; rec without read change %d\t%s\t%s\tA2s: %s\tA2rs: %s\tsole %d multi %d\n",v[1],v[2],a1?"A1":"-",bad.empty()?"A2":"-",bad2.empty()?"A2r":"-",tr.size(),nw.size(),dead.size(),ch.size(),bad.empty()?"-":bad[0].first.c_str(),show(bad).c_str(),show(bad2).c_str(),changed,foreign,uF,lost,ex.c_str(),dRefs,dAdds,dFeeds,dTypes,ent["cl"][0],ent["cu"][0],ent["ct"][0],ent["ke"][0],ent["me"][0],recNotRead,badS.empty()?"A2s":"-",bad2S.empty()?"A2rs":"-",show(badS).c_str(),show(bad2S).c_str(),sole,multi);
}
