#pragma once

#include <cstdint>

namespace mfmem {

// Background HTTPS/OTA work needs its own 24 KiB task stack plus TLS/JSON
// allocations. Keep a 32 KiB contiguous-block floor and 56 KiB total-heap
// floor; resume only after an 8 KiB hysteresis margin.
constexpr uint32_t BACKGROUND_HEAP_DEFER_KB = 56;
constexpr uint32_t BACKGROUND_HEAP_RESUME_KB = 64;
constexpr uint32_t BACKGROUND_BLOCK_DEFER_KB = 32;
constexpr uint32_t BACKGROUND_BLOCK_RESUME_KB = 40;

class BackgroundMemoryGuard {
 public:
  bool allow(uint32_t freeHeapBytes, uint32_t largestBlockBytes) {
    if (!deferred_ &&
        (freeHeapBytes < BACKGROUND_HEAP_DEFER_KB * 1024U ||
         largestBlockBytes < BACKGROUND_BLOCK_DEFER_KB * 1024U)) {
      deferred_ = true;
    } else if (deferred_ &&
               freeHeapBytes >= BACKGROUND_HEAP_RESUME_KB * 1024U &&
               largestBlockBytes >= BACKGROUND_BLOCK_RESUME_KB * 1024U) {
      deferred_ = false;
    }
    return !deferred_;
  }

  bool deferred() const { return deferred_; }

 private:
  bool deferred_ = false;
};

}  // namespace mfmem
