#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <random>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "mesflow_operation_cache.h"

static mfoc::Operation row(int id, const char* qr, const char* code="OP01", const char* station="CUT") {
  mfoc::Operation o{};
  o.operationId=id;
  mfoc::copyIdentity(o.qr, qr);
  mfoc::copyIdentity(o.code, code);
  mfoc::copyIdentity(o.station, station);
  return o;
}

// Independent reference of the server resolver (qr_identity), written with
// std::string so it shares no code with mfoc. Returns the candidate ids.
// Reference upper(): ASCII folds; every non-ASCII letter the tests use maps
// through `serverMap`, re-drawn at random per round (into ASCII, longer,
// other non-ASCII; never empty -- no letter uppercases to nothing), i.e. ANY
// locale whose upper() keeps ASCII in ASCII.
static const char* kLetters[]={"Ã","Ê","ã","ê","ı","ſ","ɐ","Ɐ"};
static const char* kImages[]={"Ã","Ê","I","S","SS","J\xcc\x8c","Ɐ","X","ÊÊ"};
static std::map<std::string,std::string> serverMap={{"ã","Ã"},{"ê","Ê"},{"ı","I"},{"ſ","S"},{"ɐ","Ɐ"}};
static void drawServerMap(std::mt19937& rng){
  serverMap.clear();
  for(const char* l:kLetters) serverMap[l]=kImages[rng()%9];
}
static std::string up(const std::string& in){
  std::string out;
  for(size_t i=0;i<in.size();){
    bool hit=false;
    for(const auto& [lo,hi]:serverMap) if(in.compare(i,lo.size(),lo)==0){ out+=hi; i+=lo.size(); hit=true; break; }
    if(hit) continue;
    char c=in[i++]; if(c>='a'&&c<='z') c-=32; out+=c;
  }
  return out;}
static std::string proj(const std::string& s){std::string o; for(unsigned char c:s) if(c>=0x20&&c<=0x7e) o+=char(c); return o;}
static bool ascii(const std::string& s){for(unsigned char c:s) if(c<0x20||c>0x7e) return false; return true;}
static bool allAscii(const std::vector<mfoc::Operation>& v){
  for(const auto& o:v) if(!ascii(o.qr)||!ascii(o.code)) return false;
  return true;}
static std::set<int> serverResolve(const std::vector<mfoc::Operation>& all, const std::string& text){
  std::set<int> ids; const std::string t=up(text);
  const bool op=t.rfind("WF|OP|",0)==0 && t.size()>6;
  for(const auto& o:all){
    const std::string q=o.qr, c=o.code;
    if(!q.empty() && up(q)==t) ids.insert(o.operationId);
    if(op && !c.empty() && up(c)==t.substr(6)) ids.insert(o.operationId);
    if(op && ascii(text) && up(q).rfind("WF|OP|",0)==0 && !ascii(q) && up(proj(q))==t) ids.insert(o.operationId);
  }
  return ids;
}
int main() {
  auto a=row(83001,"WF|OP|6391 - GHẾ KHÔNG TAY");
  mfoc::Operation cache[]={a,row(83002,"WF|OPID|83002","OP02"),row(83001,a.qr,"OP01","WELD")};
  assert(mfoc::resolve(cache,3,"CUT",a.qr)==0);
  assert(mfoc::resolve(cache,3,"CUT","WF|OP|OP01")==0);
  assert(mfoc::resolve(cache,3,"CUT","WF|OPID|83001")==0);
  assert(mfoc::resolve(cache,3,"WELD",a.qr)==2);
  assert(mfoc::resolve(cache,3,"MISSING",a.qr)<0);
  assert(mfoc::resolve(cache,3,"CUT","WF|OP|OP02")==1);
  for (const char* bad : {"WF|OPID|", "WF|OPID|0", "WF|OPID|-1", "WF|OPID|+83001", "WF|OPID|83001x", "WF|OPID|83001 ", "WF|OPID|2147483648", "WF|OPID|99999", "OP01"})
    assert(mfoc::resolve(cache,3,"CUT",bad)<0);
  // Server parity (MESFlow qr_identity, migration 0059): a GM65 that turns each
  // UTF-8 multibyte character into control bytes delivers the printable-ASCII
  // projection of the stored label. It resolves to the same row, case-folded,
  // and only for the stored non-ASCII QR. Incident 2026-12-05 (-44 after an
  // online lookup HTTP 200 on a damaged legacy label): exactly this frame missed the cache.
  assert(mfoc::resolve(cache,3,"CUT","WF|OP|6391 - GH KHNG TAY")==0);
  assert(mfoc::resolve(cache,3,"CUT","WF|OP|6391 - gh khng tay")==0);
  assert(mfoc::resolve(cache,3,"WELD","WF|OP|6391 - GH KHNG TAY")==2);
  for (const char* near : {"WF|OP|6391 - GH KHNG TA", "WF|OP|6391 - GH KHNG TAYX", "WF|OP|6391 -GH KHNG TAY",
                           "WF|OP|6391 - GH KH\x01NG TAY", "WF|OPID|6391 - GH KHNG TAY", "6391 - GH KHNG TAY"})
    assert(mfoc::resolve(cache,3,"CUT",near)<0);
  {
    // A stored ASCII label never gains a projection alias (no fuzzy matching),
    // but it IS matched case-insensitively, exactly like the server's upper().
    mfoc::Operation plain[]={row(83010,"WF|OP|PLAIN-01","P01")};
    assert(mfoc::resolve(plain,1,"CUT","WF|OP|plain-01")==0);
    assert(mfoc::resolve(plain,1,"CUT","WF|OP|p01")==0);
    assert(mfoc::resolve(plain,1,"CUT","WF|OP|PLAIN-0")<0 && mfoc::resolve(plain,1,"CUT","WF|OP|PLAIN 01")<0);
    // Two damaged labels with one projection: both refused, even when the
    // partner fell outside the bounded RAM cache (noteCollisions on overflow).
    auto x=row(83011,"WF|OP|BÀN 70X70","B1"), y=row(83012,"WF|OP|BẢN 70X70","B2");
    mfoc::Operation two[]={x,y};
    assert(mfoc::resolve(two,2,"CUT","WF|OP|BN 70X70")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(two,2,"CUT",x.qr)==0);  // exact UTF-8 label stays unique
    mfoc::noteCollisions(two[0],y); assert(two[0].ambiguousAliases & 4);
    assert(mfoc::resolve(two,1,"CUT","WF|OP|BN 70X70")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(two,1,"CUT","WF|OPID|83011")==0);
    // Exact ASCII label of another row equal to the projection: server fails
    // closed on the union, so does the cache -- in both retention directions.
    auto d=row(83013,"WF|OP|GHẾ A1","G1"), e=row(83014,"WF|OP|GH A1","G2");
    mfoc::noteCollisions(d,e); mfoc::noteCollisions(e,d);
    assert(mfoc::resolve(&d,1,"CUT","WF|OP|GH A1")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(&e,1,"CUT","WF|OP|GH A1")==mfoc::AMBIGUOUS);
    // Projection equal to another row's code alias is ambiguous as well.
    auto f=row(83015,"WF|OP|MÃ X9","F1"), g=row(83016,"WF|OPID|83016","M X9");
    mfoc::noteCollisions(f,g);
    assert(mfoc::resolve(&f,1,"CUT","WF|OP|M X9")==mfoc::AMBIGUOUS);
    // Review #74 (P1): REVERSE direction -- retained row is the plain code
    // alias, the damaged label fell outside RAM. Server: ambiguous.
    auto g2=row(83016,"WF|OPID|83016","M X9"), f2=row(83015,"WF|OP|MÃ X9","F1");
    mfoc::noteCollisions(g2,f2);
    assert(g2.ambiguousAliases & 2);
    assert(mfoc::resolve(&g2,1,"CUT","WF|OP|M X9")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(&g2,1,"CUT","WF|OPID|83016")==0);
    // Case-folded (server compares upper()): code vs damaged projection,
    // exact ASCII QR vs QR, code vs code -- all fail closed.
    auto g3=row(83017,"WF|OPID|83017","m x9"); mfoc::noteCollisions(g3,f2); assert(g3.ambiguousAliases & 2);
    auto a1=row(83018,"WF|OP|abc-1","A1"), a2=row(83019,"WF|OP|ABC-1","A2");
    mfoc::noteCollisions(a1,a2); assert(a1.ambiguousAliases & 1);
    assert(mfoc::resolve(&a1,1,"CUT","WF|OP|abc-1")==mfoc::AMBIGUOUS);
    auto c1=row(83020,"WF|OPID|83020","op-7"), c2=row(83021,"WF|OPID|83021","OP-7");
    mfoc::noteCollisions(c1,c2); assert(c1.ambiguousAliases & 2);
    // Exact ASCII retained vs damaged overflow, lower-case scan form.
    auto e2=row(83022,"WF|OP|gh a1","G2"), d2=row(83023,"WF|OP|GHẾ A1","G1");
    mfoc::noteCollisions(e2,d2); assert(e2.ambiguousAliases & 1);
    assert(mfoc::resolve(&e2,1,"CUT","WF|OP|gh a1")==mfoc::AMBIGUOUS);
    // Same immutable row seen twice is not a collision.
    auto h=x; mfoc::noteCollisions(h,x); assert(!(h.ambiguousAliases & 4));
  }
  cache[2]=row(83003,a.qr);
  assert(mfoc::resolve(cache,3,"CUT",a.qr)==mfoc::AMBIGUOUS);
  assert(mfoc::resolve(cache,3,"CUT","WF|OP|OP01")==mfoc::AMBIGUOUS);
  assert(mfoc::resolve(cache,3,"CUT","WF|OPID|83001")==0);
  // Even a collision outside the bounded retained cache must poison its alias.
  mfoc::noteCollisions(cache[0],cache[2]);
  assert(mfoc::resolve(cache,1,"CUT",a.qr)==mfoc::AMBIGUOUS);
  assert(mfoc::resolve(cache,1,"CUT","WF|OPID|83001")==0);
  // Duplicate evidence for the SAME immutable row is not an ambiguous operation.
  cache[0]=a; cache[1]=a;
  assert(mfoc::resolve(cache,2,"CUT",a.qr)==0);
  // Old binary records migrate without inventing an ID; OPID records are recoverable.
  mfoc::LegacyOperation old{};
  std::strcpy(old.qr,a.qr); std::strcpy(old.station,"CUT"); old.cachedEpoch=123;
  auto migrated=mfoc::migrate(old);
  assert(migrated.operationId==0 && migrated.cachedEpoch==123);
  assert(!std::strcmp(migrated.qr,old.qr));
  assert(mfoc::resolve(&migrated,1,"CUT",a.qr)==0);
  assert(mfoc::resolve(&migrated,1,"CUT","WF|OPID|83001")==mfoc::NOT_FOUND);
  assert(mfoc::resolve(&migrated,1,"CUT","WF|OP|6391 - GH KHNG TAY")==0);
  std::strcpy(old.qr,"WF|OPID|83001");
  assert(mfoc::migrate(old).operationId==83001);
  {
    // Randomized parity: for every retained row R and every other row O kept
    // OUTSIDE RAM, the flags from noteCollisions must make each scannable
    // form of R ambiguous exactly when the server would see >1 candidate.
    const char* parts[]={"M","m","Ã","Ê"," ","X","x","9","-","ã","ê","ı","I","ſ","s","ɐ","Ɐ"};
    std::mt19937 rng(20261205);
    for(int round=0; round<3000; ++round){
      drawServerMap(rng);
      std::vector<mfoc::Operation> all;
      const int n=2+rng()%5;
      for(int i=0;i<n;++i){
        std::string a="WF|OP|", c;
        for(int k=0,len=1+rng()%4;k<len;++k) a+=parts[rng()%17];
        for(int k=0,len=1+rng()%4;k<len;++k) c+=parts[rng()%17];
        const bool idLabel=rng()%3==0;
        const std::string q=idLabel? "WF|OPID|"+std::to_string(90000+i) : a;
        all.push_back(row(90000+i,q.c_str(),c.c_str()));
      }
      for(size_t r=0;r<all.size();++r){
        auto retained=all[r];
        for(size_t o=0;o<all.size();++o) if(o!=r) mfoc::noteCollisions(retained,all[o]);
        std::vector<std::pair<std::string,uint32_t>> forms;
        if(mfoc::legacyQr(retained.qr)) forms.push_back({retained.qr,1});
        if(retained.code[0]) forms.push_back({std::string("WF|OP|")+retained.code,2});
        if(mfoc::damagedLegacyQr(retained.qr)) forms.push_back({proj(retained.qr),4});
        for(const auto& [form,bit]:forms){
          const bool serverAmbiguous=serverResolve(all,form).size()>1;
          const bool flagged=retained.ambiguousAliases & bit;
          assert(!serverAmbiguous || flagged);                // never misses server ambiguity
          if(allAscii(all)) assert(serverAmbiguous==flagged); // exact when no UTF-8 is involved
        }
      }
    }
  }
  {
    // Randomized RESOLVE parity: every row in RAM with collision evidence as
    // the cache builds it; for random WF|OP| scans resolve() must give the
    // server's answer -- the unique row, AMBIGUOUS, or NOT_FOUND.
    const char* parts[]={"M","m","Ã","Ê"," ","X","x","9","ã","ê","ı","I","ſ","ɐ","Ɐ"};
    std::mt19937 rng(5);
    for(int round=0; round<3000; ++round){
      drawServerMap(rng);
      std::vector<mfoc::Operation> all;
      const int n=1+rng()%5;
      for(int i=0;i<n;++i){
        std::string a="WF|OP|", c;
        for(int k=0,len=1+rng()%3;k<len;++k) a+=parts[rng()%15];
        for(int k=0,len=1+rng()%3;k<len;++k) c+=parts[rng()%15];
        all.push_back(row(91000+i,(rng()%4? a : "WF|OPID|"+std::to_string(91000+i)).c_str(),c.c_str()));
      }
      for(auto& r:all) for(const auto& o:all) mfoc::noteCollisions(r,o);
      for(int q=0;q<6;++q){
        std::string scan="WF|OP|";
        for(int k=0,len=1+rng()%3;k<len;++k) scan+=parts[rng()%15];
        if(q==0) scan=all[0].qr; else if(q==1) scan=std::string("WF|OP|")+all[0].code;
        else if(q==2) scan=proj(all[0].qr);
        if(!mfoc::legacyQr(scan.c_str())) continue;
        const auto ids=serverResolve(all,scan);
        const int got=mfoc::resolve(all.data(),all.size(),"CUT",scan.c_str());
        // Safety: a row is returned only if the server returns exactly it.
        if(got>=0) assert(ids.size()==1 && all[got].operationId==*ids.begin());
        // Exact parity when no UTF-8 is involved (otherwise the device may
        // defer to the server with NOT_FOUND/AMBIGUOUS -- fail closed).
        if(allAscii(all) && ascii(scan)){
          if(ids.empty()) assert(got==mfoc::NOT_FOUND);
          else if(ids.size()>1) assert(got==mfoc::AMBIGUOUS);
          else assert(got>=0);
        }
      }
    }
  }
  {
    // Review r2: Unicode case variants. Server upper() makes these equal; the
    // device cannot fold UTF-8, so it must FAIL CLOSED, never pick a row.
    mfoc::Operation u[]={row(83030,"WF|OP|GHẾ A1","U1"),row(83031,"WF|OP|ghế a1","U2")};
    for(auto& r:u) for(const auto& o:u) mfoc::noteCollisions(r,o);
    assert((u[0].ambiguousAliases & 1) && (u[1].ambiguousAliases & 1));
    assert(mfoc::resolve(u,2,"CUT","WF|OP|GHẾ A1")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(u,2,"CUT","WF|OP|ghế a1")==mfoc::AMBIGUOUS);
    mfoc::Operation one[]={row(83032,"WF|OP|GHẾ A1","U3")};
    assert(mfoc::resolve(one,1,"CUT","WF|OP|ghế a1")==mfoc::NOT_FOUND);  // miss -> online lookup
    assert(mfoc::resolve(one,1,"CUT","WF|OP|ghé a1")==mfoc::NOT_FOUND);  // other accent: never matched
    // Review r3: upper() mapping into ASCII (ı->I) or changing UTF-8 length (ɐ->Ɐ).
    mfoc::Operation t[]={row(83033,"WF|OP|ıX","T1"),row(83034,"WF|OP|IX","T2"),
                         row(83035,"WF|OP|ɐ1","T3"),row(83036,"WF|OP|Ɐ1","T4")};
    for(auto& r:t) for(const auto& o:t) mfoc::noteCollisions(r,o);
    for(const auto& r:t) assert(r.ambiguousAliases & 1);
    assert(mfoc::resolve(t,4,"CUT","WF|OP|IX")==mfoc::AMBIGUOUS);
    assert(mfoc::resolve(t,4,"CUT","WF|OP|ɐ1")==mfoc::AMBIGUOUS);
  }
  char small[4]; assert(!mfoc::copyIdentity(small,"LONG")); assert(small[0]=='\0');
  std::puts("operation cache identity and migration: PASS");
}
