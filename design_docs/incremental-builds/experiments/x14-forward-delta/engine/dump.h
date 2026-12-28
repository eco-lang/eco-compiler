// Reads the dumps of one build into tables keyed by build-independent 64-bit names.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
#include <array>
#include <set>
#include <map>
using namespace std;
typedef uint64_t u64; typedef uint32_t u32; typedef uint16_t u16; typedef string_view sv;
static inline u64 mix(u64 h){h^=h>>32;h*=0xd6e8feb86659fd93ull;h^=h>>32;h*=0xd6e8feb86659fd93ull;h^=h>>32;return h;}
static inline u64 H(sv s,u64 seed=0){u64 h=seed*0x9E3779B97F4A7C15ull+s.size()+0x1234567;size_t i=0;for(;i+8<=s.size();i+=8){u64 w;memcpy(&w,s.data()+i,8);h=mix(h^w)+0x9E3779B97F4A7C15ull;}u64 w=0;if(i<s.size())memcpy(&w,s.data()+i,s.size()-i);return mix(h^w)|1;}
enum Kind:u64{KT=11,KM,KO,KSEEN,KCALLEE,KSHALLOW,KINLINE,KPROG,KUNION,KDEF,KLAY};
static const char*kindName(u64 k){static const char*n[]={"type","member","origin","summary","signature","tablerow","inlinebody","program","union","copiedbody","layout"};return n[k-11];}
static inline u64 F(Kind k,u64 name){return (mix(name^(u64)k*0x9E3779B97F4A7C15ull)&~15ull)|(k-11);}
static inline u64 kindOf(u64 f){return (f&15)+11;}
struct MapFile{const char*p=0;size_t n=0;MapFile(const string&f){int fd=open(f.c_str(),O_RDONLY);if(fd<0){fprintf(stderr,"no %s\n",f.c_str());exit(2);}struct stat s;fstat(fd,&s);n=s.st_size;p=(const char*)mmap(0,n,PROT_READ,MAP_PRIVATE|MAP_POPULATE,fd,0);close(fd);}~MapFile(){munmap((void*)p,n);}};
template<class G>void lines(const MapFile&m,G g){const char*p=m.p,*e=p+m.n;vector<sv>c;while(p<e){const char*q=(const char*)memchr(p,'\n',e-p);if(!q)q=e;c.clear();const char*a=p;while(true){const char*t=(const char*)memchr(a,'\t',q-a);if(!t){c.push_back(sv(a,q-a));break;}c.push_back(sv(a,t-a));a=t+1;}g(c);p=q+1;}}
template<class G>void items(sv s,char d,G g){size_t i=0;if(s.empty())return;while(true){size_t j=s.find(d,i);if(j==sv::npos){g(s.substr(i));break;}g(s.substr(i,j-i));i=j+1;}}
static inline long num(sv s){long v=0;bool neg=false;size_t i=0;if(!s.empty()&&s[0]=='-'){neg=true;i=1;}for(;i<s.size();i++)v=v*10+(s[i]-'0');return neg?-v:v;}
static double now(){return chrono::duration<double>(chrono::steady_clock::now().time_since_epoch()).count();}
template<class T>void uniq(vector<T>&v){sort(v.begin(),v.end());v.erase(unique(v.begin(),v.end()),v.end());}

struct Spec{
  string sym;u64 name=0;u64 key=0,rec=0;       // stable symbol; filing key; hash of the record (monomorphized node)
  string global;                                // package/Module.name
  vector<u64> refs;                             // specs named by the monomorphized node
  vector<u64> frefs;                            // specs named at the prune before global optimization
  vector<u64> types;                            // F(KT)
  vector<u64> mems;                             // F(KM), F(KO)
  vector<u64> adds;                             // F(KUNION)
  vector<u64> copies;                           // names of the specs whose bodies were copied in
  vector<u64> feedM; u64 origin=0,forw=0;       // decisions on members / origins it contributes to
  vector<u64> prog;                             // F(KPROG) facts its translation read beyond the definition's
  vector<u64> letCalls,sites; int wfacts=0;
  u64 seen=0,callee=0,shallow=0,inl=0,slice=0;
  vector<u64> shrefs,inlrefs,noderefs,bodies;   // of the slice entry
  int unit=-1; bool item=false,kept=false,final_=false;
};
struct Dump{
  vector<Spec> s; unordered_map<u64,u32> by;           // name -> index
  unordered_map<u64,u64> fact;                         // every decision/program fact -> value
  unordered_map<u64,pair<u64,vector<u64>>> defs;       // global -> hash, program facts of the definition
  unordered_map<u64,u64> unionCount;
  unordered_map<u64,vector<u64>> memOrigin;            // member fact -> origin name hash
  vector<string> units; unordered_map<string,int> unitBy; unordered_map<string,string> unitKey,frag;
  unordered_map<u64,string> progName; unordered_map<u64,u64> recByKey; unordered_map<u64,u64> keySym; unordered_map<u64,string> keyGlobal;
  unordered_map<u64,u64> readHash; unordered_map<u64,u64> originSpecs; u64 nrec=0;
  unordered_map<u64,vector<u64>> readByKey;
  int unitOf(const string&l){auto it=unitBy.find(l);if(it!=unitBy.end())return it->second;int i=units.size();units.push_back(l);unitBy[l]=i;return i;}
  u32 get(u64 n,sv sym){auto it=by.find(n);if(it!=by.end())return it->second;u32 i=s.size();s.emplace_back();s[i].sym=string(sym);s[i].name=n;by[n]=i;return i;}
  Spec*find(u64 n){auto it=by.find(n);return it==by.end()?0:&s[it->second];}

  // PRECISE=1: a type is two facts, its constructors (read where the type is mentioned itself) and how its values are represented (read by any mention)
  void load(const string&dir){
    bool precise=getenv("PRECISE")!=0;
    s.reserve(64000);
    unordered_map<long,u64> idKey; unordered_map<long,u64> idName;
    {MapFile m(dir+"/loop");lines(m,[&](vector<sv>&c){
      if(c[0]=="key")idKey[num(c[1])]=H(c[2]);
      else if(c[0]=="fact"){u64 f=F(KPROG,H(c[1]));fact[f]=H(c[2]);progName[f]=string(c[1]);}
      else if(c[0]=="def"){vector<u64>v;items(c[3],',',[&](sv x){v.push_back(F(KPROG,H(x)));});defs[H(c[1])]={H(c[2]),v};}
      else if(c[0]=="read"){vector<u64>v;items(c[4],',',[&](sv x){v.push_back(F(KPROG,H(x)));});readByKey[H(c[2])]=v;readHash[H(c[2])]=H(c[3]);}
      else if(c[0]=="rec"){u64 k=H(c[2]);recByKey[k]=H(c[3])^mix(H(c[4]));keyGlobal[k]=string(c[1]);nrec++;}
    });}
    unordered_map<long,u64> memH,typH,arrH; vector<pair<long,sv>> dummy;
    // first pass: numbers -> stable names
    MapFile mi(dir+"/loop.items"),mr(dir+(precise?"/loop.results2":"/loop.results"));
    lines(mi,[&](vector<sv>&c){
      if(c[0]=="mem")memH[num(c[1])]=H(c[2]);
      else if(c[0]=="type"){typH[num(c[1])]=H(c[2]);fact[F(KT,H(c[2]))]=H(precise?c[4]:c[3]);if(precise)fact[F(KLAY,H(c[2]))]=H(c[5]);}
      else if(c[0]=="arrow")arrH[num(c[1])]=H(c[2]);
      else if(c[0]=="sym"){u64 n=H(c[2]);long id=num(c[1]);idName[id]=n;u32 i=get(n,c[2]);Spec&q=s[i];q.item=true;q.key=idKey[id];q.rec=recByKey[q.key];q.global=keyGlobal[q.key];keySym[q.key]=n;}
      else if(c[0]=="union"){string k(c[1].substr(0,2));k+=string(c[2].substr(0,16));unionCount[F(KUNION,H(k))]=num(c[3]);}
    });
    unordered_map<long,u64> memOri;
    lines(mr,[&](vector<sv>&c){
      if(c[0]=="member"){long m=num(c[1]);if(c.size()>4&&c[4]!="-")memH[m]=H(c[4]);u64 f=F(KM,memH.count(m)?memH[m]:H(c[1],99));fact[f]=H(c[2]);
        memOri[m]=H(c[3]); sv o=c[3].substr(0,c[3].rfind('/')); memOrigin[f].push_back(H(o));}
      else if(c[0]=="origin"){sv o=c[1].substr(0,c[1].rfind('/'));u64 f=F(KO,mix(H(c[1]))^H(c[2]));fact[f]=H(c[3]);oriName[f]=H(o);oriAt[H(c[1])].push_back(f);}
    });
    {MapFile sl(dir+"/slices");
     lines(sl,[&](vector<sv>&c){if(c[0]=="entry"){u64 n=H(c[2]);idName[num(c[1])]=n;Spec&q=s[get(n,c[2])];q.final_=true;q.shallow=H(c[3]);q.inl=c[5]=="-"?0:H(c[5]);}
       else if(c[0]=="unit"){unitKey[string(c[1])]=string(c[2]);}
       else if(c[0]=="frag"){frag[string(c[1])]=string(c[2]);}});
     auto nm=[&](sv x){auto it=idName.find(num(x));return it==idName.end()?(u64)0:it->second;};
     lines(sl,[&](vector<sv>&c){
       if(c[0]=="entry"){Spec&q=*find(H(c[2]));items(c[4],',',[&](sv x){q.shrefs.push_back(nm(x));});items(c[6],',',[&](sv x){q.inlrefs.push_back(nm(x));});items(c[7],',',[&](sv x){q.noderefs.push_back(nm(x));});}
       else if(c[0]=="spec"){Spec&q=s[get(H(c[2]),c[2])];q.unit=unitOf(string(c[1]));q.slice=H(c[3]);items(c[10],',',[&](sv x){q.bodies.push_back(H(x));});}
       else if(c[0]=="workers"){Spec*q=find(idName[num(c[1])]);int w=0;for(int i=2;i<8;i++)if(i!=7&&c[i]!="0")w=1;q->wfacts=w;items(c[10],',',[&](sv x){q->letCalls.push_back(nm(x));});items(c[11],',',[&](sv x){q->sites.push_back(nm(x));});}
     });
     lines(mi,[&](vector<sv>&c){
       if(c[0]=="item"){Spec&q=*find(idName[num(c[1])]);items(c[2],',',[&](sv x){u64 n=nm(x);if(n)q.refs.push_back(n);});items(c[3],',',[&](sv x){q.types.push_back(F(KT,typH[num(x)]));});
         if(precise)items(c[5],',',[&](sv x){q.types.push_back(F(KLAY,typH[num(x)]));});items(c[4],',',[&](sv x){size_t k=x.find(':');long m=num(x.substr(0,k)),a=num(x.substr(k+1));q.mems.push_back(F(KM,memH[m]));if(a>=0&&memOri.count(m)){u64 f=F(KO,mix(memOri[m])^arrH[a]);q.mems.push_back(f);}});uniq(q.mems);}
       else if(c[0]=="adds"){Spec&q=*find(idName[num(c[1])]);items(c[3],',',[&](sv x){q.adds.push_back(F(KUNION,H(x)));});}
     });
     lines(mr,[&](vector<sv>&c){
       if(c[0]=="callee"){Spec&q=*find(idName[num(c[1])]);q.callee=H(c[2]);q.kept=true;}
       else if(c[0]=="refs"){Spec&q=*find(idName[num(c[1])]);items(c[2],',',[&](sv x){u64 n=nm(x);if(n)q.frefs.push_back(n);});}
       else if(c[0]=="feeds"){Spec&q=*find(idName[num(c[1])]);items(c[2],',',[&](sv x){q.feedM.push_back(F(KM,memH.count(num(x))?memH[num(x)]:H(x,99)));});items(c[3],',',[&](sv x){long m=num(x.substr(0,x.find(':')));q.feedM.push_back(F(KM,memH.count(m)?memH[m]:H(x,99)));});uniq(q.feedM);if(c[4]!="-")q.origin=H(c[4]);if(c[5]!="-")q.forw=H(c[5]);int h=0;sv last;items(c[6],',',[&](sv x){for(int k=4;k<6;k++)if(c[k]!="-"){string n(c[k]);n+="/"+to_string(h);u64 f=F(KO,mix(H(n))^H(x));if(fact.count(f))q.feedM.push_back(f);}h++;last=x;});if(h==9){for(int k=4;k<6;k++)if(c[k]!="-")for(int j=9;j<40;j++){auto it=oriAt.find(H(string(c[k])+"/"+to_string(j)));if(it!=oriAt.end())q.feedM.insert(q.feedM.end(),it->second.begin(),it->second.end());}}else if(h)for(;h<40;h++)for(int k=4;k<6;k++)if(c[k]!="-"){string n(c[k]);n+="/"+to_string(h);u64 f=F(KO,mix(H(n))^H(last));if(fact.count(f))q.feedM.push_back(f);}uniq(q.feedM);}
     });}
    {MapFile m(dir+"/loop.seen");lines(m,[&](vector<sv>&c){if(c[0]=="seen")find(idName[num(c[1])])->seen=H(c[2]);});}
    {MapFile m(dir+"/loop.copies");lines(m,[&](vector<sv>&c){if(c[0]=="copy"){Spec*q=find(H(c[1]));if(q)q->copies.push_back(H(c[2]));}});}
    // a unit for the specs that get no code: a bucket of their home module
    unordered_map<string,vector<int>> buckets;for(size_t i=0;i<units.size();i++){string l=units[i];buckets[l.substr(0,l.rfind('#'))].push_back(i);}
    for(auto&q:s)if(q.unit<0){string g=q.global;string home="synthetic";if(!g.empty()&&g[0]!='.'){size_t a=g.find('/');size_t b=g.find('/',a+1);size_t d=g.rfind('.');home=g.substr(0,b)+":"+g.substr(b+1,d-b-1);}
      auto it=buckets.find(home);if(it==buckets.end()){int u=unitOf(home+"#0");buckets[home]={u};it=buckets.find(home);}q.unit=it->second[q.name/7%it->second.size()];}
    for(auto&q:s){uniq(q.refs);uniq(q.frefs);uniq(q.copies);uniq(q.adds);if(q.key&&readByKey.count(q.key))q.prog=readByKey[q.key];}
  }
  unordered_map<u64,u64> oriName; unordered_map<u64,vector<u64>> oriAt; // oriAt: all facts of an origin with so many arguments held (the dump lists a spec's own keys up to 8)
};
