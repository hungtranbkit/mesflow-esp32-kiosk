#include <cstdio>
#include <cstdlib>
#include <string>
#include "mesflow_scanner_ab.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); std::exit(77); } } while(0)
using mfscanab::Capture;
void feed(Capture& c, const std::string& bytes, uint32_t now=100) {
  for (uint8_t b:bytes) CHECK(c.byte(b,now));
}
void finish(Capture& c,uint32_t at=150) { c.tick(at,true,true); CHECK(!c.active()); }
int main() {
  Capture c;
  CHECK(!c.arm(100,false)); CHECK(!c.byte('W',100));
  CHECK(c.arm(100,true)); CHECK(!c.arm(101,true));
  feed(c,"WF|EMP|TEST001\r\n"); c.tick(149,true,true); CHECK(c.active()); finish(c);
  CHECK(c.report().status==mfscanab::Status::COMPLETE);
  CHECK(c.report().quiet.frames==1 && c.report().current.frames==1);
  CHECK(c.report().quiet.recognized==1 && c.report().current.recognized==1);
  CHECK(c.report().quiet.normalizedBytes==14 && c.report().current.normalizedBytes==14);
  // Dropping UTF8 high bytes would turn this 14-byte fixture into a recognized prefix.
  CHECK(c.arm(200,true)); feed(c,std::string("\xEF\xBB\xBF")+"WF|EMP|Z000",200);finish(c,250);
  CHECK(c.report().bytes==14 && c.report().bom);
  CHECK(c.report().quiet.recognized==0 && c.report().current.recognized==0);
  CHECK(c.report().quiet.normalizedBytes==14);
  CHECK(c.arm(300,true));feed(c,"WF|\rEMP|Z000",300);finish(c,350);
  CHECK(c.report().quiet.frames==1 && c.report().quiet.recognized==1);
  CHECK(c.report().current.frames==2 && c.report().current.recognized==0);
  CHECK(c.arm(400,true));feed(c,"WF|\r\nEMP|Z000\r",400);finish(c,450);
  CHECK(c.report().bytes==14);
  CHECK(c.report().quiet.recognized==1 && c.report().current.recognized==0);
  CHECK(c.arm(500,true));feed(c,"WF|EMP|Z000\rWF|EMP|Z001\r",500);finish(c,550);
  CHECK(c.report().quiet.frames==1 && c.report().quiet.normalizedBytes==22);
  CHECK(c.report().current.frames==2 && c.report().current.recognized==2);
  CHECK(c.arm(600,true));feed(c,"WF|OP|SYN-\xC3\xA9-OP1",600);finish(c,650);
  CHECK(c.report().quiet.normalizedBytes==16 && c.report().current.normalizedBytes==16);
  CHECK(c.report().quiet.kinds==2 && c.report().highBytes==2);
  CHECK(c.arm(700,true));feed(c,"  WF|OPID|123 \r",700);finish(c,750);
  CHECK(c.report().quiet.kinds==4 && c.report().current.kinds==4);
  CHECK(c.arm(800,true));feed(c,"]Q3WF|EMP|Z000",800);finish(c,850);
  CHECK(c.report().quiet.recognized==0 && c.report().current.recognized==0);
  for(const char* input : {"wf|EMP|Z000", "XWF|EMP|Z000", "WF:EMP|Z000"}) {
    CHECK(c.arm(860,true));feed(c,input,860);finish(c,910);
    CHECK(c.report().quiet.recognized==0 && c.report().current.recognized==0);
  }
  // Overflow never yields a positive/truncated prefix classification.
  CHECK(c.arm(900,true));feed(c,"WF|EMP|"+std::string(249,'X')+"\r",900);finish(c,950);
  CHECK(c.report().quiet.overflows==1 && c.report().current.overflows==1);
  CHECK(c.report().quiet.recognized==0 && c.report().current.recognized==0);
  CHECK(c.arm(1000,true));feed(c,"WF|EMP|Z000",1000);c.tick(1010,false,true);
  CHECK(!c.active() && c.report().status==mfscanab::Status::ABORTED);
  CHECK(c.report().quiet.frames==0 && c.report().current.frames==0);
  // No-data/continuous-data deadlines are absolute, including millis wrap.
  CHECK(c.arm(0xfffffff0U,true));c.tick(uint32_t(0xfffffff0U+30000U),true,true);
  CHECK(!c.active() && c.report().status==mfscanab::Status::TIMEOUT);
  CHECK(c.arm(2000,true));feed(c,"WF|EMP|Z000",31999);c.tick(32000,true,false);
  CHECK(!c.active() && c.report().status==mfscanab::Status::TIMEOUT);
  CHECK(c.arm(33000,true));for(unsigned i=0;i<1024;++i)CHECK(c.byte('X',33000));
  CHECK(!c.active() && c.report().status==mfscanab::Status::LIMIT);
  CHECK(!c.byte('Y',33001));c.clear();CHECK(c.report().status==mfscanab::Status::NONE);
  CHECK(c.arm(40000,true));feed(c,"WF|EMP|Z000",40000);finish(c,40050);
  c.tick(70050,true,true);CHECK(c.report().status==mfscanab::Status::NONE);
  std::puts("Scanner A/B framing, UTF8, prefix, overflow, abort, deadline, expiry: PASS");
}
