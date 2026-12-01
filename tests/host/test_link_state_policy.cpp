#include "mesflow_link_state_policy.h"
#include <cassert>

int main() {
  using namespace mflink;

  // A connected kiosk with one durable business event should still schedule
  // its due authenticated heartbeat while the same main loop owns networking.
  HeartbeatScheduleInputs queued{};
  queued.wifiConnected = true;
  queued.bound = true;
  queued.heartbeatDue = true;
  queued.businessSyncPending = true;
  assert(shouldScheduleHeartbeat(queued));

  // Heartbeat proves transport, but must not promote operational-online while
  // a business event is still waiting for its durable server ACK.
  assert(!mayPromoteOperationalLink(true, true, false));
  assert(mayPromoteOperationalLink(true, false, false));
  assert(!mayPromoteOperationalLink(true, false, true));

  // A fresh authenticated heartbeat may be newer than a stale offline/link
  // latch. Let an operation scan attempt the normal authenticated lookup when
  // no durable business work is pending; the lookup itself remains authoritative.
  OperationLookupInputs freshHeartbeat{};
  freshHeartbeat.wifiConnected = true;
  freshHeartbeat.bound = true;
  freshHeartbeat.recentAuthenticatedHeartbeat = true;
  freshHeartbeat.offlineMode = true;
  freshHeartbeat.linkUnreachable = true;
  assert(!shouldUseOfflineOperationLookup(freshHeartbeat));

  auto blockedOperation = freshHeartbeat;
  blockedOperation.recentAuthenticatedHeartbeat = false;
  assert(shouldUseOfflineOperationLookup(blockedOperation));
  blockedOperation = freshHeartbeat; blockedOperation.safeMode = true;
  assert(shouldUseOfflineOperationLookup(blockedOperation));
  blockedOperation = freshHeartbeat; blockedOperation.businessSyncPending = true;
  assert(shouldUseOfflineOperationLookup(blockedOperation));
  blockedOperation = freshHeartbeat; blockedOperation.wifiConnected = false;
  assert(shouldUseOfflineOperationLookup(blockedOperation));
  blockedOperation = freshHeartbeat; blockedOperation.bound = false;
  assert(shouldUseOfflineOperationLookup(blockedOperation));

  const auto pending = classifyHealth(true, false, true, true, false);
  assert(pending.transportReachable);
  assert(!pending.serverOnline);
  assert(pending.operational == OperationalStatus::SYNC_PENDING);
  const auto pendingAfterHeartbeat = classifyHealth(true, false, true, true, true);
  assert(pendingAfterHeartbeat.transportReachable);
  assert(!pendingAfterHeartbeat.serverOnline);
  assert(pendingAfterHeartbeat.operational == OperationalStatus::SYNC_PENDING);

  // Do not overlap requests or interrupt foreground scans, OTA, Wi-Fi loss,
  // or the persisted watchdog safe mode.
  auto blocked = queued;
  blocked.httpInFlight = true;
  assert(!shouldScheduleHeartbeat(blocked));
  blocked = queued; blocked.scannerBusy = true;
  assert(!shouldScheduleHeartbeat(blocked));
  blocked = queued; blocked.otaBusy = true;
  assert(!shouldScheduleHeartbeat(blocked));
  blocked = queued; blocked.safeMode = true;
  assert(!shouldScheduleHeartbeat(blocked));
  blocked = queued; blocked.wifiConnected = false;
  assert(!shouldScheduleHeartbeat(blocked));

  assert(classifyHealth(true, true, true, true, false).operational == OperationalStatus::SAFE_MODE);
  assert(classifyHealth(false, false, true, false, false).operational == OperationalStatus::WIFI_DOWN);
  assert(classifyHealth(true, false, false, false, false).operational == OperationalStatus::API_OFFLINE);
  assert(classifyHealth(true, false, false, true, false).operational == OperationalStatus::API_OFFLINE);
  assert(classifyHealth(true, false, false, true, true).operational == OperationalStatus::ONLINE);
}
