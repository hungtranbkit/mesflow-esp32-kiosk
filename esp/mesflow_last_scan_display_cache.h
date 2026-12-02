#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mflcd {

template <size_t Capacity>
class TextPaintCache {
 public:
  bool shouldPaint(const char* text, uint16_t color) {
    if (!text) text = "";
    size_t length = 0;
    while (length < Capacity && text[length]) ++length;
    const bool fits = length < Capacity;
    if (valid_ && fits && color_ == color &&
        std::memcmp(text_, text, length + 1) == 0)
      return false;

    const size_t copyLength = length < Capacity ? length : Capacity - 1;
    std::memcpy(text_, text, copyLength);
    text_[copyLength] = '\0';
    color_ = color;
    valid_ = true;
    // An unexpectedly long value is still bounded for display, but remains
    // dirty so it cannot be mistaken for an exact cached match next tick.
    return true;
  }

  void invalidate() { valid_ = false; }

 private:
  char text_[Capacity] = {};
  uint16_t color_ = 0;
  bool valid_ = false;
};

class LastScanRenderCache {
 public:
  bool setScreenOwner(bool ownsScreen) {
    if (ownerKnown_ && ownsScreen_ == ownsScreen) return false;
    ownerKnown_ = true;
    ownsScreen_ = ownsScreen;
    invalidate();
    return true;
  }

  bool ownsScreen() const { return ownerKnown_ && ownsScreen_; }

  bool shouldPaintHeader(const char* text, uint16_t color) {
    return ownsScreen() && header_.shouldPaint(text, color);
  }
  bool shouldPaintReadyDetail(const char* text, uint16_t color) {
    return ownsScreen() && detail_.shouldPaint(text, color);
  }
  bool shouldPaintRestNotice(const char* text, uint16_t color) {
    return ownsScreen() && rest_.shouldPaint(text, color);
  }

  template <typename Painter>
  bool paintHeader(const char* text, uint16_t color, Painter painter) {
    if (!shouldPaintHeader(text, color)) return false;
    painter();
    return true;
  }
  template <typename Painter>
  bool paintReadyDetail(const char* text, uint16_t color, Painter painter) {
    if (!shouldPaintReadyDetail(text, color)) return false;
    painter();
    return true;
  }
  template <typename Painter>
  bool paintRestNotice(const char* text, uint16_t color, Painter painter) {
    if (!shouldPaintRestNotice(text, color)) return false;
    painter();
    return true;
  }

  void invalidateHeader() { header_.invalidate(); }
  void invalidate() {
    header_.invalidate();
    detail_.invalidate();
    rest_.invalidate();
  }

 private:
  TextPaintCache<64> header_;
  TextPaintCache<64> detail_;
  TextPaintCache<32> rest_;
  bool ownerKnown_ = false;
  bool ownsScreen_ = false;
};

}  // namespace mflcd
