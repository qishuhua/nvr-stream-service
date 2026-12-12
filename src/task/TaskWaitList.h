#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "task/DownloadTask.h"

// 任务终态等待列表: 登记等待(任务终态 / 截止时间), 由单个通知线程统一回调。
// 完成、超时、关闭三者对每个登记仅回调一次, 回调在自身锁外执行。
// 等待登记与终态唤醒共用本类锁, 不丢失完成通知。
class TaskWaitList {
 public:
  enum class WaitResult { kTerminal, kTimeout, kStopped };
  using Callback = std::function<void(WaitResult)>;

  // 启动通知线程; 已在运行时直接返回 true, 线程创建失败返回 false。
  bool start();
  // 停止: 通知线程将尚未回调的登记全部以 kStopped 回调后退出并 join;
  // 停止后的 add 同步回调 kStopped, 不会再挂起等待。
  void stop();

  // 登记等待(任务到达终态、超过 timeoutMs 或服务关闭时回调一次)
  void add(const std::shared_ptr<DownloadTask> &task, int timeoutMs, Callback callback);
  // 外部事件唤醒(任务置终态等): 通知线程重新检查全部登记
  void wake();

 private:
  struct Waiter {
    std::shared_ptr<DownloadTask> task;
    std::chrono::steady_clock::time_point deadline;
    Callback callback;
  };
  void notificationLoop();

  std::mutex mtx_;
  std::condition_variable cv_;
  std::vector<Waiter> waiters_;
  std::thread notifier_;
  bool stopping_ = true;
};
