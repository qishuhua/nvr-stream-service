#include "common/AppConfig.h"

#include <drogon/drogon.h>
#include <json/json.h>

#include <cstdlib>
#include <fstream>
#include <type_traits>
#include <algorithm>

namespace {

std::string envOr(const char *name, const std::string &def) {
  const char *v = std::getenv(name);
  return (v && *v) ? std::string(v) : def;
}

int envIntOr(const char *name, int def) {
  const char *v = std::getenv(name);
  if (!v || !*v) return def;
  try {
    return std::stoi(v);
  } catch (...) {
    return def;
  }
}

// 若 json 对象中存在 key 且类型匹配, 则覆盖 out
template <typename T>
void applyIf(const Json::Value &obj, const char *key, T &out) {
  if (!obj.isObject() || !obj.isMember(key)) return;
  const Json::Value &v = obj[key];
  if constexpr (std::is_same_v<T, std::string>) {
    if (v.isString()) out = v.asString();
  } else if constexpr (std::is_same_v<T, bool>) {
    if (v.isBool()) out = v.asBool();
  } else {
    // 数值配置项兼容布尔写法(如 "precheck": true)
    if (v.isNumeric()) out = static_cast<T>(v.asInt());
    else if (v.isBool()) out = static_cast<T>(v.asBool() ? 1 : 0);
  }
}

}  // namespace

AppConfig AppConfig::load(const std::string &path) {
  AppConfig c;

  // 1. 配置文件(可选)
  Json::Value root;
  bool loaded = false;
  {
    std::ifstream in(path, std::ios::binary);
    if (in) {
      std::string errs;
      Json::CharReaderBuilder builder;
      loaded = Json::parseFromStream(builder, in, &root, &errs);
      if (!loaded) {
        LOG_WARN << "配置文件解析失败(" << path << "): " << errs << ", 使用默认配置";
      }
    } else {
      LOG_INFO << "未找到配置文件 " << path << ", 使用默认配置(可被环境变量覆盖)";
    }
  }
  if (loaded) {
    applyIf(root["http"], "host", c.listenHost);
    applyIf(root["http"], "port", c.listenPort);
    applyIf(root["http"], "threads", c.threads);
    applyIf(root["http"], "logLevel", c.logLevel);
    applyIf(root["http"], "webRoot", c.webRoot);

    applyIf(root["sdk"], "libDir", c.sdkLibDir);
    applyIf(root["sdk"], "logDir", c.sdkLogDir);
    applyIf(root["sdk"], "logLevel", c.sdkLogLevel);
    applyIf(root["sdk"], "connectTimeoutMs", c.connectTimeoutMs);
    applyIf(root["sdk"], "recvTimeoutMs", c.recvTimeoutMs);
    applyIf(root["sdk"], "reconnectIntervalMs", c.reconnectIntervalMs);

    applyIf(root["download"], "outputDir", c.outputDir);
    applyIf(root["snapshot"], "maxQueued", c.snapshotMaxQueued);
    applyIf(root["snapshot"], "workers", c.snapshotWorkers);
    applyIf(root["snapshot"], "maxCachedDevices", c.snapshotMaxCachedDevices);
    applyIf(root["snapshot"], "requestTimeoutSeconds", c.snapshotRequestTimeoutSeconds);
    applyIf(root["snapshot"], "perDeviceQueued", c.snapshotPerDeviceQueued);
    applyIf(root["snapshot"], "idleSeconds", c.snapshotIdleSeconds);
    applyIf(root["snapshot"], "queueTimeoutSeconds", c.snapshotQueueTimeoutSeconds);
    applyIf(root["snapshot"], "imageMemoryMiB", c.snapshotImageMemoryMiB);
    applyIf(root["recordSearch"], "maxConcurrency", c.recordSearchMaxConcurrency);
    applyIf(root["recordSearch"], "maxQueued", c.recordSearchMaxQueued);
    applyIf(root["download"], "maxConcurrency", c.maxConcurrency);
    applyIf(root["download"], "maxPendingTasks", c.maxPendingTasks);
    applyIf(root["download"], "pollIntervalMs", c.pollIntervalMs);
    applyIf(root["download"], "precheck", c.precheck);
    applyIf(root["download"], "taskTtlSeconds", c.taskTtlSeconds);
    applyIf(root["download"], "maxDownloadSeconds", c.maxDownloadSeconds);
    applyIf(root["download"], "maxRangeHours", c.maxRangeHours);
    applyIf(root["download"], "taskHistoryMax", c.taskHistoryMax);
  }

  // 2. 环境变量覆盖(容器部署友好)
  c.listenHost = envOr("NVR_LISTEN_HOST", c.listenHost);
  c.listenPort = static_cast<uint16_t>(envIntOr("NVR_LISTEN_PORT", c.listenPort));
  c.threads = envIntOr("NVR_THREADS", c.threads);
  c.logLevel = envOr("NVR_LOG_LEVEL", c.logLevel);
  c.webRoot = envOr("NVR_WEB_ROOT", c.webRoot);

  c.sdkLibDir = envOr("NVR_SDK_LIB_DIR", c.sdkLibDir);
  c.sdkLogDir = envOr("NVR_SDK_LOG_DIR", c.sdkLogDir);
  c.sdkLogLevel = envIntOr("NVR_SDK_LOG_LEVEL", c.sdkLogLevel);
  c.connectTimeoutMs = envIntOr("NVR_CONNECT_TIMEOUT_MS", c.connectTimeoutMs);
  c.recvTimeoutMs = envIntOr("NVR_RECV_TIMEOUT_MS", c.recvTimeoutMs);

  c.outputDir = envOr("NVR_OUTPUT_DIR", c.outputDir);
  c.snapshotMaxQueued = envIntOr("NVR_SNAPSHOT_MAX_QUEUED", c.snapshotMaxQueued);
  c.snapshotWorkers = envIntOr("NVR_SNAPSHOT_WORKERS", c.snapshotWorkers);
  c.snapshotMaxCachedDevices = envIntOr("NVR_SNAPSHOT_MAX_CACHED_DEVICES", c.snapshotMaxCachedDevices);
  c.snapshotRequestTimeoutSeconds = envIntOr("NVR_SNAPSHOT_REQUEST_TIMEOUT_SECONDS", c.snapshotRequestTimeoutSeconds);
  c.snapshotPerDeviceQueued = envIntOr("NVR_SNAPSHOT_PER_DEVICE_QUEUED", c.snapshotPerDeviceQueued);
  c.snapshotIdleSeconds = envIntOr("NVR_SNAPSHOT_IDLE_SECONDS", c.snapshotIdleSeconds);
  c.snapshotQueueTimeoutSeconds = envIntOr("NVR_SNAPSHOT_QUEUE_TIMEOUT_SECONDS", c.snapshotQueueTimeoutSeconds);
  c.snapshotImageMemoryMiB = envIntOr("NVR_SNAPSHOT_IMAGE_MEMORY_MIB", c.snapshotImageMemoryMiB);
  c.recordSearchMaxConcurrency = envIntOr("NVR_RECORD_SEARCH_MAX_CONCURRENCY", c.recordSearchMaxConcurrency);
  c.recordSearchMaxQueued = envIntOr("NVR_RECORD_SEARCH_MAX_QUEUED", c.recordSearchMaxQueued);
  c.maxConcurrency = envIntOr("NVR_MAX_CONCURRENCY", c.maxConcurrency);
  c.maxPendingTasks = envIntOr("NVR_MAX_PENDING_TASKS", c.maxPendingTasks);
  c.pollIntervalMs = envIntOr("NVR_POLL_INTERVAL_MS", c.pollIntervalMs);
  c.taskTtlSeconds = envIntOr("NVR_TASK_TTL_SECONDS", c.taskTtlSeconds);
  c.maxDownloadSeconds = envIntOr("NVR_MAX_DOWNLOAD_SECONDS", c.maxDownloadSeconds);
  c.maxRangeHours = envIntOr("NVR_MAX_RANGE_HOURS", c.maxRangeHours);
  c.snapshotMaxImageMiB = std::clamp(envIntOr("NVR_SNAPSHOT_MAX_IMAGE_MIB", c.snapshotMaxImageMiB), 1, 64);
  c.mediaMaxDownloadSeconds = 7200;

  // 3. 边界规整
  c.recvTimeoutMs = std::clamp(c.recvTimeoutMs, 3000, 60000);
  if (c.threads < 1) c.threads = 1;
  c.snapshotMaxQueued = std::clamp(c.snapshotMaxQueued, 1, 65536);
  c.snapshotWorkers = std::clamp(c.snapshotWorkers, 1, 128);
  c.snapshotMaxCachedDevices = std::clamp(c.snapshotMaxCachedDevices, 1, 1024);
  c.snapshotRequestTimeoutSeconds = std::clamp(c.snapshotRequestTimeoutSeconds, 1, 3600);
  c.snapshotPerDeviceQueued = std::clamp(c.snapshotPerDeviceQueued, 1, 1024);
  c.snapshotIdleSeconds = std::clamp(c.snapshotIdleSeconds, 1, 86400);
  c.snapshotQueueTimeoutSeconds = std::clamp(c.snapshotQueueTimeoutSeconds, 1, 3600);
  c.snapshotImageMemoryMiB = std::clamp(c.snapshotImageMemoryMiB, 16, 8192);
  if (c.recordSearchMaxConcurrency < 1) c.recordSearchMaxConcurrency = 1;
  if (c.recordSearchMaxConcurrency > 64) c.recordSearchMaxConcurrency = 64;
  if (c.recordSearchMaxQueued < 1) c.recordSearchMaxQueued = 1;
  if (c.recordSearchMaxQueued > 1024) c.recordSearchMaxQueued = 1024;
  if (c.maxConcurrency < 1) c.maxConcurrency = 1;
  if (c.maxPendingTasks < c.maxConcurrency) c.maxPendingTasks = c.maxConcurrency;
  if (c.pollIntervalMs < 100) c.pollIntervalMs = 100;
  if (c.taskTtlSeconds < 60) c.taskTtlSeconds = 60;
  if (c.taskHistoryMax < 10) c.taskHistoryMax = 10;
  return c;
}
