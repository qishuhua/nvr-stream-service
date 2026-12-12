#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "task/DownloadTask.h"
#include "task/ArtifactCatalog.h"

class AppConfig;
class JobStore;

// 任务记录存储: 持有全部任务对象, 提供 ID 查找、活跃计数与原子限流插入;
// 并运行清理线程 —— TTL 过期淘汰、终态记录超量淘汰、产物文件删除与孤儿文件扫描。
// 产物文件删除失败时保留记录, 下一轮清理重试。
class TaskRegistry {
 public:
  // 提取清理相关配置(outputDir/taskTtlSeconds/taskHistoryMax), 执行启动孤儿扫描,
  // 启动清理线程; 线程创建失败返回 false。
  bool start(const AppConfig &cfg, std::shared_ptr<JobStore> store = {});
  // Caller holds task.mtx and publishes the new status only after this succeeds.
  void persistLocked(const DownloadTask &task, TaskStatus status);
  std::shared_ptr<ArtifactCatalog> artifacts() const { return std::atomic_load(&artifacts_); }
  // 停止清理线程(保留任务记录), 幂等。
  void stop();

  void add(const std::shared_ptr<DownloadTask> &task);
  // 排队+执行中达到 limit 时不插入并返回 false(检查与插入原子, 防并发提交超限)
  bool tryAdd(const std::shared_ptr<DownloadTask> &task, size_t limit);
  std::shared_ptr<DownloadTask> get(const std::string &taskId);
  std::vector<std::shared_ptr<DownloadTask>> recent(size_t limit);
  // 排队 + 执行中的任务数
  size_t activeCount();
  // 持锁遍历全部任务; fn 内不得再获取本类锁(会被 TaskManager 在其锁内调用)
  void forEach(const std::function<void(const std::shared_ptr<DownloadTask> &)> &fn);

 private:
  void cleanerLoop();

  std::mutex mtx_;
  std::condition_variable cv_;  // 唤醒清理线程(停止)
  std::unordered_map<std::string, std::shared_ptr<DownloadTask>> tasks_;
  std::thread cleaner_;
  bool stopping_ = true;

  // 清理配置(start 时从 AppConfig 提取)
  std::shared_ptr<JobStore> store_;
  std::shared_ptr<ArtifactCatalog> artifacts_;
  std::string outputDir_;
  int64_t taskTtlSeconds_ = 86400;
  size_t taskHistoryMax_ = 500;
};
