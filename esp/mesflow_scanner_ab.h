#pragma once
#include <cstdint>
namespace mfscanab {
// Diagnostic reference ONLY: ad37cba01cdce9797fa6aa54b87217eb9b36172b,
// 50 ms quiet framing + isDataByte/trim. NOT the recovered .utf8 image source.
// Overflow rejection is retained deliberately; old truncated dispatch is unsafe.
constexpr const char* REFERENCE = "ad37cba-quiet-utf8-reference";
enum class Status : uint8_t { NONE, COMPLETE, ABORTED, TIMEOUT, LIMIT };
struct View { uint16_t frames=0,recognized=0,overflows=0,normalizedBytes=0; uint8_t kinds=0; };
struct Report { Status status=Status::NONE; View quiet,current; uint16_t bytes=0,highBytes=0; bool bom=false; };

// Streaming scalar classifier: no payload buffer, identifier, hash or preview.
// Only known protocol-prefix matches survive; UTF8 bytes count as data exactly
// as in the pinned reference. This does not validate UTF8 or a business ID.
struct Frame {
  uint16_t raw=0, retained=0, trailingSpaces=0;
  uint8_t offset=0, candidates=7;
  void byte(uint8_t value) {
    if (raw<257) ++raw;
    if (raw>256 || value<0x20 || value==0x7f) return;
    if (!retained && value==' ') return;
    ++retained;
    trailingSpaces=value==' '?trailingSpaces+1:0;
    constexpr const char* prefixes[]={"WF|EMP|","WF|OP|","WF|OPID|"};
    constexpr uint8_t lengths[]={7,6,8};
    for (unsigned i=0;i<3;++i)
      if (offset<lengths[i] && value!=uint8_t(prefixes[i][offset])) candidates&=uint8_t(~(1U<<i));
    if (offset<8) ++offset;
  }
  void finish(View& out) {
    if (raw) {
      ++out.frames;
      if (raw>256) ++out.overflows;
      else {
        out.normalizedBytes+=retained-trailingSpaces;
        uint8_t match=candidates;
        if (offset<7) match&=uint8_t(~1U);
        if (offset<6) match&=uint8_t(~2U);
        if (offset<8) match&=uint8_t(~4U);
        if (match) ++out.recognized;
        out.kinds|=match?match:8;
      }
    }
    *this={};
  }
};
class Capture {
 public:
  bool arm(uint32_t now,bool eligible) {
    if (!eligible || active_) return false;
    clear(); active_=true; started_=lastByte_=now; return true;
  }
  bool byte(uint8_t value,uint32_t now) {
    if (!active_) return false;
    // Even an expiry-byte belongs to quarantine, never the normal dispatcher.
    if (uint32_t(now-started_)>=30000) { end(Status::TIMEOUT,now); return true; }
    lastByte_=now;
    constexpr uint8_t bom[]={0xef,0xbb,0xbf};
    if (report_.bytes<3) bomMatch_=bomMatch_ && value==bom[report_.bytes];
    ++report_.bytes;
    report_.bom=report_.bytes>=3 && bomMatch_;
    if (value>=0x80) ++report_.highBytes;
    quiet_.byte(value); current_.byte(value);
    if (value=='\r' || value=='\n') {
      if (current_.raw>1) current_.finish(report_.current);
      else current_={}; // lone delimiter / second byte of CRLF
    }
    if (report_.bytes>=1024) end(Status::LIMIT,now);
    return true;
  }
  void tick(uint32_t now,bool eligible,bool inputEmpty) {
    if (!active_) {
      if (report_.status!=Status::NONE && uint32_t(now-ended_)>=30000) clear();
      return;
    }
    if (!eligible) { end(Status::ABORTED,now); return; }
    if (uint32_t(now-started_)>=30000) { end(Status::TIMEOUT,now); return; }
    // Match the reader's service-observed quiet gap: queued bytes win over gap.
    if (report_.bytes && inputEmpty && uint32_t(now-lastByte_)>=50) {
      quiet_.finish(report_.quiet); current_.finish(report_.current);
      end(Status::COMPLETE,now);
    }
  }
  bool active() const { return active_; }
  const Report& report() const { return report_; }
  void clear() { report_={}; quiet_={}; current_={}; active_=false; bomMatch_=true; started_=lastByte_=ended_=0; }
 private:
  void end(Status status,uint32_t now) {
    active_=false; quiet_={}; current_={};
    if (status!=Status::COMPLETE) report_={};
    report_.status=status; ended_=now;
  }
  Report report_;
  Frame quiet_,current_;
  bool active_=false,bomMatch_=true;
  uint32_t started_=0,lastByte_=0,ended_=0;
};
}
