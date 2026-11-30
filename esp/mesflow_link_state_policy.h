#pragma once

namespace mflink {

struct HeartbeatScheduleInputs {
  bool wifiConnected;
  bool bound;
  bool safeMode;
  bool heartbeatDue;
  bool businessSyncPending;
  bool scannerBusy;
  bool foregroundBusy;
  bool otaBusy;
  bool httpInFlight;
};

inline bool shouldScheduleHeartbeat(const HeartbeatScheduleInputs& in) {
  return in.wifiConnected && in.bound && !in.safeMode && in.heartbeatDue &&
         !in.scannerBusy && !in.foregroundBusy && !in.otaBusy && !in.httpInFlight;
}

inline bool mayPromoteOperationalLink(bool heartbeatSucceeded, bool businessSyncPending,
                                      bool safeMode) {
  return heartbeatSucceeded && !businessSyncPending && !safeMode;
}

enum class OperationalStatus {
  SAFE_MODE,
  WIFI_DOWN,
  SYNC_PENDING,
  ONLINE,
  API_OFFLINE,
};

struct HealthStatus {
  bool transportReachable;
  bool serverOnline;
  OperationalStatus operational;
};

inline HealthStatus classifyHealth(bool wifiConnected, bool safeMode, bool businessSyncPending,
                                   bool transportReachable, bool operationalOnline) {
  HealthStatus result{};
  result.transportReachable = wifiConnected && transportReachable;
  result.serverOnline = result.transportReachable && operationalOnline && !safeMode && !businessSyncPending;
  if (safeMode) result.operational = OperationalStatus::SAFE_MODE;
  else if (!wifiConnected) result.operational = OperationalStatus::WIFI_DOWN;
  else if (businessSyncPending) result.operational = OperationalStatus::SYNC_PENDING;
  else if (result.serverOnline) result.operational = OperationalStatus::ONLINE;
  else result.operational = OperationalStatus::API_OFFLINE;
  return result;
}

inline const char* operationalStatusName(OperationalStatus status) {
  switch (status) {
    case OperationalStatus::SAFE_MODE: return "SAFE_MODE";
    case OperationalStatus::WIFI_DOWN: return "WIFI_DOWN";
    case OperationalStatus::SYNC_PENDING: return "SYNC_PENDING";
    case OperationalStatus::ONLINE: return "ONLINE";
    case OperationalStatus::API_OFFLINE: return "API_OFFLINE";
  }
  return "API_OFFLINE";
}

}  // namespace mflink
