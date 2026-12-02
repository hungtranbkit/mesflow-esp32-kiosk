#pragma once

#include <cstdint>

namespace mfrecovery {

// Cancel a held recovery key without leaving its countdown in screen-owner
// state. The caller supplies the real screen redraw callback so this exact
// production transition can be exercised by the host harness.
template <typename RestoreScreen>
bool cancelWifiSetupHold(bool& active, bool& triggered, uint32_t& startedAt,
                         int& countdownShown, bool anotherOverlayOwnsScreen,
                         RestoreScreen restoreScreen) {
  const bool restore = countdownShown >= 0 && !anotherOverlayOwnsScreen;
  countdownShown = -1;
  active = false;
  triggered = false;
  startedAt = 0;
  if (restore) restoreScreen();
  return restore;
}

}  // namespace mfrecovery
