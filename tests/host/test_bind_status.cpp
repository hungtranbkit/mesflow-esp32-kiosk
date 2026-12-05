// Host tests for esp/mesflow_bind_status.h: a refused bind must be visible.
#include "mesflow_bind_status.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace mfbind;

int main() {
  // Exact production 403 for an ACTIVE identity whose local token is gone.
  const char* active = "Kiosk 'fc0c33a9-0000' đã kích hoạt -- cần đúng kiosk token hiện tại để rebind/đổi trạm. "
                       "Nếu mất token, quản trị viên phải cấp lại qua /kiosk-management.";
  assert(classify(403, "FORBIDDEN", active) == Block::REAPPROVAL);
  assert(std::strcmp(title(Block::REAPPROVAL), "CẦN DUYỆT LẠI") == 0);
  assert(std::strstr(instruction(Block::REAPPROVAL), "Thu hồi & ĐK lại"));
  // Other production refusals of /api/kiosk/connect.
  assert(classify(403, "FORBIDDEN", "Kiosk 'x' đang ở trạng thái DISABLED -- chỉ quản trị viên mới có thể kích hoạt lại.") == Block::LOCKED);
  assert(classify(403, "FORBIDDEN", "Kiosk 'x' chưa được đăng ký. Đăng ký và duyệt qua /kiosk-management trước khi sử dụng.") == Block::NOT_REGISTERED);
  assert(classify(403, "FORBIDDEN", "something else") == Block::REFUSED_OTHER);
  assert(classify(401, nullptr, nullptr) == Block::REFUSED_OTHER);
  // Explicit codes win over message text.
  assert(classify(403, "KIOSK_REAPPROVAL_REQUIRED", "") == Block::REAPPROVAL);
  assert(classify(403, "KIOSK_DISABLED", active) == Block::LOCKED);
  // Enrollment pending has its own code screen; never a block.
  assert(classify(403, "KIOSK_ENROLLMENT_PENDING", active) == Block::NONE);
  // Offline / transport / server errors are NOT admin blocks (retry silently).
  for (int s : {-1, -11, 0, 200, 404, 409, 500, 503}) assert(classify(s, "FORBIDDEN", active) == Block::NONE);
  // A scan while blocked is answered by the block screen; a normal (bound) scan is not.
  assert(scanAnsweredByBlockScreen(false, Block::REAPPROVAL));
  assert(!scanAnsweredByBlockScreen(true, Block::REAPPROVAL));
  assert(!scanAnsweredByBlockScreen(false, Block::NONE));
  for (Block b : {Block::REAPPROVAL, Block::LOCKED, Block::NOT_REGISTERED, Block::REFUSED_OTHER}) {
    assert(title(b)[0] && instruction(b)[0] && std::strcmp(name(b), "NONE") != 0);
    assert(!std::strstr(instruction(b), "→"));  // glyph not in the LCD font
  }
  // Heartbeat 403 with an identity state unbinds (RAM) so bind can re-enroll.
  const char* pending = "Kiosk 'e5dedadc' đang ở trạng thái PENDING -- liên hệ quản trị viên.";
  assert(classify(403, "FORBIDDEN", pending) == Block::LOCKED);
  assert(heartbeatRevokesBinding(403, classify(403, "FORBIDDEN", pending)));
  assert(heartbeatRevokesBinding(403, Block::NOT_REGISTERED));
  assert(!heartbeatRevokesBinding(403, classify(403, "FORBIDDEN", "CSRF origin refused")));  // generic 403
  // Review #81 P1: unrelated 403s that merely mention "trạng thái"/"đã kích hoạt"
  // must never classify as an identity state (and so never unbind).
  for (const char* m : {"Quyền hoặc trạng thái tài khoản đã thay đổi. Đăng nhập lại.",
                        "Operation OP-12 đang ở trạng thái DONE, không thể bắt đầu",
                        "Tài khoản chưa được đăng ký quyền này", "Ca đã kích hoạt", "Kiosk chưa có khóa",
                        "Kiosk 'x", "Kiosk 'x'đang ở trạng thái DISABLED"}) {
    assert(classify(403, "FORBIDDEN", m) == Block::REFUSED_OTHER);
    assert(!heartbeatRevokesBinding(403, classify(403, "FORBIDDEN", m)));
  }
  // Review #81 round 2: an explicit re-approval refusal on heartbeat re-binds (shows the screen).
  assert(heartbeatRevokesBinding(403, classify(403, "KIOSK_REAPPROVAL_REQUIRED", "")));
  assert(heartbeatRevokesBinding(403, classify(403, "FORBIDDEN", active)));
  assert(!heartbeatRevokesBinding(401, Block::REAPPROVAL) && !heartbeatRevokesBinding(403, Block::REFUSED_OTHER));
  assert(std::strstr(instruction(Block::REAPPROVAL), "Thu hồi & ĐK lại") != nullptr);
  // Review #81 P2: explicit unknown-identity codes.
  for (const char* code : {"KIOSK_NOT_REGISTERED", "KIOSK_NOT_FOUND", "KIOSK_UNKNOWN"}) {
    assert(classify(403, code, "") == Block::NOT_REGISTERED && heartbeatRevokesBinding(403, Block::NOT_REGISTERED));
  }
  assert(!heartbeatRevokesBinding(403, Block::NONE));
  assert(!heartbeatRevokesBinding(500, Block::LOCKED));
  std::puts("test_bind_status: OK");
  return 0;
}
