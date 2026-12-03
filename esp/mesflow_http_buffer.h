#pragma once

#include <stddef.h>
#include <esp_heap_caps.h>

namespace mfhttp {

constexpr size_t kPostUrlCapacity = 384;
constexpr size_t kPostBodyCapacity = 2048;
constexpr size_t kHeartbeatUrlCapacity = 256;
// Worst case with every string field at its buffer cap: base heartbeat ~1.92 KB
// + device details v1 ~0.46 KB (tools/test_heartbeat_device_details.py).
constexpr size_t kHeartbeatBodyCapacity = 2560;

// Bounded internal-RAM scratch for serialized HTTP calls. The caller owns one
// instance for the request lifetime; failure is explicit and never drops a
// queued business record or ACKs a request whose body could not be prepared.
class InternalBuffer {
 public:
  explicit InternalBuffer(size_t capacity)
      : data_(static_cast<char*>(heap_caps_malloc(
            capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))),
        capacity_(data_ ? capacity : 0) {}

  ~InternalBuffer() { if (data_) heap_caps_free(data_); }

  InternalBuffer(const InternalBuffer&) = delete;
  InternalBuffer& operator=(const InternalBuffer&) = delete;
  InternalBuffer(InternalBuffer&&) = delete;
  InternalBuffer& operator=(InternalBuffer&&) = delete;

  explicit operator bool() const { return data_ != nullptr; }
  char* data() { return data_; }
  size_t capacity() const { return capacity_; }

 private:
  char* data_;
  size_t capacity_;
};

}  // namespace mfhttp
