// For every fact of build A: how many output units would have to be opened if it changed (readers, and those that copied a reader's body).
// And for every home module: the same if every fact of one kind that the module owns changed at once. usage: reach A
#include "dump.h"
static void dist(const char*l,vector<int>v){if(v.empty())return;sort(v.begin(),v.end());auto p=[&](double q){return v[min(v.size()-1,(size_t)(q*v.size()))];};double s=0;int over10=0,over50=0;for(int x:v){s+=x;over10+=x>28;over50+=x>140;}
 printf("%-44s n %6zu mean %6.1f p50 %4d p75 %4d p90 %4d p95 %4d p99 %4d max %4d | >5%% of units: %.1f%%, >25%%: %.1f%%\n",l,v.size(),s/v.size(),p(.5),p(.75),p(.9),p(.95),p(.99),v.back(),100.*over10/v.size(),100.*over50/v.size());}
int main(int c,char**v){Dump d;d.load(string(getenv("DUMPS")?getenv("DUMPS"):"/tmp/ic/scale/dumps/")+v[1]);
 unordered_map<u64,vector<u32>> rd;unordered_map<u64,vector<u32>> cp;
 for(u32 i=0;i<d.s.size();i++){Spec&q=d.s[i];for(u64 x:q.copies)cp[x].push_back(i);}
 auto add=[&](u64 f,u32 i){rd[f].push_back(i);};
 for(u32 i=0;i<d.s.size();i++){Spec&q=d.s[i];for(u64 x:q.types)add(x,i);for(u64 x:q.mems)add(x,i);unordered_set<u64>r(q.refs.begin(),q.refs.end());r.insert(q.copies.begin(),q.copies.end());for(u64 x:q.frefs)r.insert(x);for(u64 x:q.noderefs)r.insert(x);for(u64 x:r)add(F(KSEEN,x),i);auto it=d.defs.find(H(q.global));if(it!=d.defs.end())for(u64 x:it->second.second)add(x,i);for(u64 x:q.prog)add(x,i);}
 auto units=[&](u64 f,set<int>&u){auto it=rd.find(f);if(it==rd.end())return;for(u32 i:it->second){u.insert(d.s[i].unit);auto k=cp.find(d.s[i].name);if(k!=cp.end())for(u32 j:k->second)u.insert(d.s[j].unit);}};
 map<string,vector<int>> by;map<string,set<int>> modT,modS,modB,modI;
 for(auto&[f,x]:d.fact){set<int>u;units(f,u);string k=kindName(kindOf(f));if(kindOf(f)==KPROG){auto&n=d.progName[f];k="program: "+n.substr(0,n.find(' '));string g=n.substr(n.find(' ')+1);string m=g.substr(0,g.rfind('.'));string p=n.substr(0,n.find(' '));if(p=="union")modT[m].insert(u.begin(),u.end());if(p=="body")modB[m].insert(u.begin(),u.end());if(p=="iface"||p=="sig")modI[m].insert(u.begin(),u.end());}by[k].push_back(u.size());}
 vector<int> own;for(auto&q:d.s)if(q.item){set<int>u;units(F(KSEEN,q.name),u);u.insert(q.unit);by["spec's own facts (summary/signature/row)"].push_back(u.size());string m=q.global.substr(0,q.global.rfind('.'));if(m.size())modS[m].insert(u.begin(),u.end());}
 for(auto&[k,x]:by)dist(k.c_str(),x);
 for(auto*m:{&modB,&modI,&modT,&modS}){vector<int>x,y;for(auto&[n,u]:*m){(n.rfind("eco/compiler/",0)==0?x:y).push_back(u.size());}string l=m==&modB?"all bodies":m==&modI?"all interfaces+signatures":m==&modT?"all declared types":"all specs' facts";dist(("MODULE eco/compiler, "+l).c_str(),x);dist(("MODULE packages, "+l).c_str(),y);}
}
