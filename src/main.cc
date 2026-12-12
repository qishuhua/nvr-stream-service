#include <drogon/drogon.h>
#include <trantor/utils/Logger.h>

#include "common/AppConfig.h"
#include "Management.h"
#include "common/JobStore.h"
#include "controller/RecordSearchController.h"
#include "controller/HistoryController.h"
#include "controller/SnapshotController.h"
#include "sdk/HikSdk.h"
#include "task/TaskManager.h"
#include "web/WebAuth.h"

#include <filesystem>
#include <string>

#include <cctype>
#include <cstdlib>

namespace fs = std::filesystem;

namespace {

trantor::Logger::LogLevel parseLogLevel(const std::string &s) {
  std::string v;
  v.reserve(s.size());
  for (char ch : s) v.push_back(static_cast<char>(::toupper(static_cast<unsigned char>(ch))));
  if (v == "TRACE") return trantor::Logger::kTrace;
  if (v == "DEBUG") return trantor::Logger::kDebug;
  if (v == "WARN" || v == "WARNING") return trantor::Logger::kWarn;
  if (v == "ERROR") return trantor::Logger::kError;
  return trantor::Logger::kInfo;
}

// 简单解析 -c/--config 参数
std::string resolveConfigPath(int argc, char *argv[]) {
  for (int i = 1; i < argc - 1; ++i) {
    if (std::string(argv[i]) == "-c" || std::string(argv[i]) == "--config") {
      return argv[i + 1];
    }
  }
  const char *env = std::getenv("NVR_CONFIG_FILE");
  if (env && *env) return env;
  return "./config/config.json";
}

}  // namespace

int main(int argc, char *argv[]) {
  // 1. 配置加载(json + 环境变量)
  const std::string configPath = resolveConfigPath(argc, argv);
  const AppConfig cfg = AppConfig::load(configPath);
  configureWebResponses(cfg.webRoot);

  // 2. 运行目录准备
  std::error_code ec;
  fs::create_directories(cfg.outputDir, ec);
  fs::create_directories(cfg.sdkLogDir, ec);

  std::shared_ptr<JobStore> store;
  try { store = std::make_shared<JobStore>(JobStore::defaultDirectory()); }
  catch (const std::exception &e) {
    LOG_ERROR << "无法启动任务数据库: " << e.what();
    return 1;
  }

  // 3. 海康 SDK 初始化(失败则退出, 由容器重启策略拉起重试)
  std::string err;
  if (!HikSdk::init(cfg.sdkLibDir, cfg.sdkLogDir, cfg.sdkLogLevel,
                    cfg.connectTimeoutMs, cfg.reconnectIntervalMs, err, cfg.recvTimeoutMs)) {
    LOG_FATAL << "海康SDK初始化失败: " << err;
    return 1;
  }

  // 4. 任务管理器
  if (!TaskManager::instance().start(cfg, store)) {
    LOG_FATAL << "TaskManager 启动失败(输出目录不可写?)";
    return 1;
  }

  // 5. HTTP 服务(内置网页静态托管)
  SnapshotService::Config snapshots;
  snapshots.workers = cfg.snapshotWorkers;
  snapshots.maxCachedDevices = cfg.snapshotMaxCachedDevices;
  snapshots.requestTimeoutSeconds = cfg.snapshotRequestTimeoutSeconds;
  snapshots.maxQueued = cfg.snapshotMaxQueued;
  snapshots.perDeviceQueued = cfg.snapshotPerDeviceQueued;
  snapshots.idleSeconds = cfg.snapshotIdleSeconds;
  snapshots.queueTimeoutSeconds = cfg.snapshotQueueTimeoutSeconds;
  snapshots.imageMemoryBytes = static_cast<size_t>(cfg.snapshotImageMemoryMiB) * 1024 * 1024;
  snapshots.maxImageBytes = static_cast<size_t>(cfg.snapshotMaxImageMiB) * 1024 * 1024;
  if (!SnapshotController::start(snapshots)) {
    LOG_ERROR << "抓图调度服务启动失败";
    TaskManager::instance().stop();
    HikSdk::cleanup();
    return 1;
  }
  if (!HistoryController::start()) {
    LOG_ERROR << "历史截图线程池启动失败";
    SnapshotController::stop();
    TaskManager::instance().stop();
    HikSdk::cleanup();
    return 1;
  }
  if (!RecordSearchController::start(cfg.recordSearchMaxConcurrency, cfg.recordSearchMaxQueued)) {
    LOG_ERROR << "录像查询线程池启动失败";
    HistoryController::stop();
    SnapshotController::stop();
    TaskManager::instance().stop();
    HikSdk::cleanup();
    return 1;
  }
  try {
    startManagement(store);
  } catch (const std::exception& e) {
    LOG_ERROR << "管理模块启动失败: " << e.what();
    RecordSearchController::stop();
    HistoryController::stop();
    SnapshotController::stop();
    TaskManager::instance().stop();
    HikSdk::cleanup();
    return 1;
  }
  drogon::app().setLogLevel(parseLogLevel(cfg.logLevel));
  drogon::app().setThreadNum(cfg.threads);
  drogon::app().addListener(cfg.listenHost, cfg.listenPort);
  if (fs::exists(cfg.webRoot, ec)) {
    LOG_INFO << "网页已启用: http://" << cfg.listenHost << ":" << cfg.listenPort
             << "/ (" << cfg.webRoot << ")";
  } else {
    LOG_INFO << "未找到网页目录 " << cfg.webRoot << ", 仅提供 API";
  }

  LOG_INFO << "nvr-download-service 启动: http://" << cfg.listenHost << ":" << cfg.listenPort
           << " (线程=" << cfg.threads << ", 并发下载=" << cfg.maxConcurrency
           << ", 输出目录=" << cfg.outputDir << ")";

  drogon::app().run();

  stopManagement();  // 计划和管理请求先释放 SDK。

  // 6. 退出清理(请求在途任务取消, 等待工作线程退出)
  TaskManager::instance().stop();
  SnapshotController::stop();
  RecordSearchController::stop();
  HistoryController::stop();
  HikSdk::cleanup();
  LOG_INFO << "nvr-download-service 已退出";
  return 0;
}
