#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "mesflow_operation_cache.h"

static mfoc::Operation row(int id, const char* qr, const char* code="OP01", const char* station="CUT") {
  mfoc::Operation o{};
  o.operationId=id;
  mfoc::copyIdentity(o.qr, qr);
  mfoc::copyIdentity(o.code, code);
  mfoc::copyIdentity(o.station, station);
  return o;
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
    // A stored ASCII label never gains a projection alias (no fuzzy matching).
    mfoc::Operation plain[]={row(83010,"WF|OP|PLAIN-01","P01")};
    assert(mfoc::resolve(plain,1,"CUT","WF|OP|plain-01")<0);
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
  char small[4]; assert(!mfoc::copyIdentity(small,"LONG")); assert(small[0]=='\0');
  std::puts("operation cache identity and migration: PASS");
}
