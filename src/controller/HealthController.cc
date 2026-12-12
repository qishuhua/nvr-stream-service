#include "controller/HealthController.h"

#include "common/ApiResponse.h"
#include "controller/SnapshotController.h"
#include "sdk/HikSdk.h"
#include "task/TaskManager.h"

// GET /health
void HealthController::health(const drogon::HttpRequestPtr &, Callback &&cb) {
  Json::Value d;
  d["status"] = "ok";
  d["sdkInited"] = HikSdk::inited();
  d["activeTasks"] = static_cast<Json::UInt64>(TaskManager::instance().activeCount());
  const auto stats = SnapshotController::stats();
  auto &s = d["snapshots"];
  s["workers"] = static_cast<Json::UInt64>(stats.workers);
  s["devices"] = static_cast<Json::UInt64>(stats.devices);
  s["queued"] = static_cast<Json::UInt64>(stats.queued);
  s["executing"] = static_cast<Json::UInt64>(stats.executing);
  s["overdue"] = static_cast<Json::UInt64>(stats.overdue);
  s["sessions"] = static_cast<Json::UInt64>(stats.sessions);
  s["imageBytes"] = static_cast<Json::UInt64>(stats.imageBytes);
  s["imageLimit"] = static_cast<Json::UInt64>(stats.imageLimit);
  s["accepted"] = static_cast<Json::UInt64>(stats.accepted);
  s["rejected"] = static_cast<Json::UInt64>(stats.rejected);
  s["succeeded"] = static_cast<Json::UInt64>(stats.succeeded);
  s["failed"] = static_cast<Json::UInt64>(stats.failed);
  s["timedOut"] = static_cast<Json::UInt64>(stats.timedOut);
  cb(api::ok(d));
}
