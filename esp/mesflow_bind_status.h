// Why the last /api/kiosk/connect was refused, so the kiosk can SHOW it.
//
// Production answers a refused bind with HTTP 403 {error, message}. Before this
// header only KIOSK_ENROLLMENT_PENDING was recognised; every other refusal
// (an ACTIVE identity whose local token is gone, a DISABLED identity, an
// unregistered device) was swallowed: the READY screen stayed unchanged and a
// scanned badge only beeped. Pure logic, host-tested.
#pragma once
#include <cstring>

namespace mfbind {

enum class Block : unsigned char {
  NONE = 0,            // bound, or the last failure was transport/5xx (retry silently)
  REAPPROVAL,          // identity ACTIVE on the server, but this board lacks its current token
  LOCKED,              // identity DISABLED (or PENDING without a usable secret)
  NOT_REGISTERED,      // server does not know this device and autobind is off
  REFUSED_OTHER,       // any other 401/403 from connect
};

// The server's identity guard answers 403 FORBIDDEN with exactly these texts
// (mesflow web/execution.py, PermissionDeniedError / connect):
//   "Kiosk '<device>' đang ở trạng thái <STATUS> -- liên hệ quản trị viên ..."
//   "Kiosk '<device>' chưa được đăng ký. Đăng ký và duyệt ..."
//   "Kiosk '<device>' đã kích hoạt -- cần đúng kiosk token hiện tại ..."
// Only these exact shapes count. Many unrelated 403/409 texts also contain
// "trạng thái" (status): a loose match could unbind a working kiosk.
inline bool kioskMessageHas(const char* m, const char* afterDeviceQuote) {
  static const char kPrefix[] = "Kiosk '";
  if (std::strncmp(m, kPrefix, sizeof(kPrefix) - 1) != 0) return false;
  const char* close = std::strchr(m + sizeof(kPrefix) - 1, '\'');
  return close && std::strncmp(close + 1, afterDeviceQuote, std::strlen(afterDeviceQuote)) == 0;
}

// `error` / `message` are the JSON fields of the refusal (may be null).
// Explicit codes win; otherwise only the exact production texts above.
inline Block classify(int httpStatus, const char* error, const char* message) {
  if (httpStatus != 401 && httpStatus != 403) return Block::NONE;
  const char* e = error ? error : "";
  const char* m = message ? message : "";
  if (std::strcmp(e, "KIOSK_ENROLLMENT_PENDING") == 0) return Block::NONE;  // has its own screen
  if (std::strcmp(e, "KIOSK_REAPPROVAL_REQUIRED") == 0) return Block::REAPPROVAL;
  if (std::strcmp(e, "KIOSK_DISABLED") == 0) return Block::LOCKED;
  if (std::strcmp(e, "KIOSK_NOT_REGISTERED") == 0 || std::strcmp(e, "KIOSK_NOT_FOUND") == 0 ||
      std::strcmp(e, "KIOSK_UNKNOWN") == 0) return Block::NOT_REGISTERED;
  if (kioskMessageHas(m, " đã kích hoạt")) return Block::REAPPROVAL;
  if (kioskMessageHas(m, " chưa được đăng ký")) return Block::NOT_REGISTERED;
  if (kioskMessageHas(m, " đang ở trạng thái ")) return Block::LOCKED;
  return Block::REFUSED_OTHER;
}

inline const char* name(Block b) {
  switch (b) {
    case Block::REAPPROVAL: return "REAPPROVAL_REQUIRED";
    case Block::LOCKED: return "LOCKED";
    case Block::NOT_REGISTERED: return "NOT_REGISTERED";
    case Block::REFUSED_OTHER: return "REFUSED";
    default: return "NONE";
  }
}

// LCD title + admin instruction (UTF-8, fits the 216 px READY area).
inline const char* title(Block b) {
  switch (b) {
    case Block::REAPPROVAL: return "CẦN DUYỆT LẠI";
    case Block::LOCKED: return "KIOSK ĐÃ KHÓA";
    case Block::NOT_REGISTERED: return "CHƯA ĐĂNG KÝ";
    case Block::REFUSED_OTHER: return "MÁY CHỦ TỪ CHỐI";
    default: return "";
  }
}

inline const char* instruction(Block b) {
  switch (b) {
    case Block::REAPPROVAL:
      return "QL: Thu hồi & ĐK lại, duyệt mã";
    case Block::LOCKED:
      return "QL: Trạm kiosk > mở khóa";
    case Block::NOT_REGISTERED:
      return "QL: Trạm kiosk > đăng ký";
    case Block::REFUSED_OTHER:
      return "Báo quản lý kiosk";
    default: return "";
  }
}

// A heartbeat 403 that names the identity state (PENDING/DISABLED/unknown/needs re-approval)
// means the stored token no longer works: drop the in-RAM bound flag so the
// background bind runs and shows the enrollment code or the block screen.
// A generic 403 (or one that cannot be classified) never unbinds a kiosk.
inline bool heartbeatRevokesBinding(int httpStatus, Block b) {
  // REAPPROVAL too (review #81 round 2): the server says the stored token is no
  // longer accepted; keeping rt.bound would leave the kiosk silently unusable.
  // Classification is exact (codes / exact server texts), so a generic 403
  // still never unbinds.
  return httpStatus == 403 && (b == Block::LOCKED || b == Block::NOT_REGISTERED || b == Block::REAPPROVAL);
}

// A scan while blocked must never be silently dropped: it is answered by the
// block screen. Transport failures keep the existing retry behaviour.
inline bool scanAnsweredByBlockScreen(bool bound, Block b) { return !bound && b != Block::NONE; }

}  // namespace mfbind
