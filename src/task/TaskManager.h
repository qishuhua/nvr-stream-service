#pragma once

#include "common/AppConfig.h"
#include "task/DownloadTask.h"
#include "task/TaskRegistry.h"
#include "task/TaskWaitList.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

// 下载任务管理器: 参数校验/提交 -> 队列 + 固定工作线程池执行 -> 进度查询/取消。
//
// 职责拆分:
//   - 任务记录存储与 TTL/超量/孤儿清理由 TaskRegistry 承担(含清理线程);
//   - 同步下载的终态/超时/关闭等待通知由 TaskWaitList 承担(单通知线程);
//   - 本类只保留队列调度、工作线程与下载执行、取消协调。
class TaskManager {
 public:
  struct SubmitResult {
    std::shared_ptr<DownloadTask> task;  // 成功时非空
    std::string error;
    int httpStatus = 500;  // 失败时建议的 HTTP 状态码
    // true 表示命中仍在排队/执行中的相同任务(同设备+通道+时间段+mode+码流),
    // 未新建任务而是复用原任务, 供调用方在响应中标注
    bool duplicate = false;
    bool reused = false;
  };

  enum class CancelResult { kNotFound, kCanceled, kCancelRequested, kAlreadyFinished, kStorageUnavailable };

  static TaskManager &instance();

  // 固定下载工作线程(执行下载) + TaskRegistry 清理线程 + TaskWaitList 通知线程
  bool start(const AppConfig &cfg, std::shared_ptr<JobStore> store = {});
  // 停止: 标记取消所有进行中任务, 通知等待方, 回收线程(等待在途任务退出)
  void stop();

  // 提交下载任务(含参数校验); startTime/endTime 格式见 TimeUtils
  SubmitResult submit(const std::string &ip,
                      int port,
                      const std::string &username,
                      const std::string &password,
                      int channel,
                      const std::string &startTime,
                      const std::string &endTime,
                      const std::string &mode = "mp4",
                      int streamType = 0, int mediaTimeoutMs = 0);

  std::shared_ptr<DownloadTask> get(const std::string &taskId);

  std::vector<std::shared_ptr<DownloadTask>> recent(size_t limit) { return registry_.recent(limit); }

  // 请求取消: QUEUED 直接取消; RUNNING 在 SDK 调用返回后及查询/下载轮询中检查。
  CancelResult cancel(const std::string &taskId);

  using WaitResult = TaskWaitList::WaitResult;
  // 等待终态/超时/关闭; 由 TaskWaitList 单通知线程回调, 每次登记仅回调一次,
  // 回调在任何管理器锁外执行。
  void waitTerminalAsync(const std::shared_ptr<DownloadTask> &task, int timeoutMs,
                         std::function<void(WaitResult)> callback);

  // 排队 + 执行中的任务数
  size_t activeCount();

  std::shared_ptr<ArtifactCatalog> artifacts() const { return registry_.artifacts(); }

  const std::string &outputDir() const { return cfg_.outputDir; }

 private:
  void workerLoop();
  void runTask(const std::shared_ptr<DownloadTask> &task);
  void finishTask(const std::shared_ptr<DownloadTask> &task, TaskStatus st, const std::string &err);
  std::string buildFileName(const DownloadTask &t) const;

  AppConfig cfg_;
  std::mutex mtx_;                // 保护 queue_ 与启动/停止握手(嵌套获取 registry/waitlist 锁)
  std::condition_variable cvQueue_;  // 唤醒工作线程取任务
  std::queue<std::string> queue_;
  std::vector<std::thread> workers_;
  TaskRegistry registry_;         // 任务记录存储 + 清理线程
  TaskWaitList waitList_;         // 同步等待通知线程
  std::atomic<bool> stopping_{false};
  bool started_ = false;
};
