#include "task/TaskWaitList.h"

#include <drogon/drogon.h>

#include <utility>

bool TaskWaitList::start() {
  std::lock_guard<std::mutex> lk(mtx_);
  if (!stopping_) return true;  // 已在运行
  stopping_ = false;
  try {
    notifier_ = std::thread([this] { notificationLoop(); });
  } catch (const std::exception &e) {
    stopping_ = true;
    LOG_ERROR << "任务通知线程创建失败: " << e.what();
    return false;
  }
  return true;
}

void TaskWaitList::stop() {
  {
    std::lock_guard<std::mutex> lk(mtx_);
    if (stopping_) return;  // 幂等: 已停止或从未启动
    stopping_ = true;
    cv_.notify_all();  // 通知线程会把剩余登记全部以 kStopped 回调后退出
  }
  if (notifier_.joinable()) notifier_.join();
}

void TaskWaitList::add(const std::shared_ptr<DownloadTask> &task, int timeoutMs,
                       Callback callback) {
  {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!stopping_) {
      waiters_.push_back(
          {task, std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs),
           std::move(callback)});
      cv_.notify_all();  // 立即唤醒: 任务可能已是终态或截止时间已过
      return;
    }
  }
  // 已停止: 锁外直接回调, 与通知线程的回调语义一致
  try {
    callback(WaitResult::kStopped);
  } catch (...) {
    LOG_ERROR << "同步下载响应回调异常";
  }
}

void TaskWaitList::wake() {
  std::lock_guard<std::mutex> lk(mtx_);
  cv_.notify_all();
}

void TaskWaitList::notificationLoop() {
  std::unique_lock<std::mutex> lk(mtx_);
  for (;;) {
    const auto now = std::chrono::steady_clock::now();
    auto deadline = std::chrono::steady_clock::time_point::max();
    std::vector<std::pair<Callback, WaitResult>> ready;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
      const bool terminal = taskTerminal(it->task->status.load());
      if (stopping_ || terminal || now >= it->deadline) {
        const auto result = stopping_ ? WaitResult::kStopped :
                            terminal ? WaitResult::kTerminal : WaitResult::kTimeout;
        ready.emplace_back(std::move(it->callback), result);
        it = waiters_.erase(it);
      } else {
        deadline = std::min(deadline, it->deadline);
        ++it;
      }
    }
    if (!ready.empty()) {
      lk.unlock();
      for (auto &item : ready) {
        try { item.first(item.second); }
        catch (...) { LOG_ERROR << "同步下载响应回调异常"; }
      }
      lk.lock();
      continue;
    }
    if (stopping_) return;
    // 完成通知直接唤醒；无事件时睡眠至最近的截止时间。
    if (deadline == std::chrono::steady_clock::time_point::max()) cv_.wait(lk);
    else cv_.wait_until(lk, deadline);
  }
}
