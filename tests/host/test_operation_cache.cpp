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
  for (const char* bad : {"WF|OPID|", "WF|OPID|0", "WF|OPID|-1", "WF|OPID|+83001", "WF|OPID|83001x", "WF|OPID|83001 ", "WF|OPID|2147483648", "WF|OPID|99999", "OP01", "WF|OP|6391 - GH KHNG TAY"})
    assert(mfoc::resolve(cache,3,"CUT",bad)<0);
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
  std::strcpy(old.qr,"WF|OPID|83001");
  assert(mfoc::migrate(old).operationId==83001);
  char small[4]; assert(!mfoc::copyIdentity(small,"LONG")); assert(small[0]=='\0');
  std::puts("operation cache identity and migration: PASS");
}
