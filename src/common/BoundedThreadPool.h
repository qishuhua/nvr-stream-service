#pragma once

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

// 生命周期 start/stop 由主线程管理；submit 可被多个 HTTP 线程调用。
// 关闭时拒绝新请求，完成已接收请求后 join 所有线程。
class BoundedThreadPool {
 public:
  ~BoundedThreadPool() { stop(); }
  bool start(int workers, int maxQueued) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!workers_.empty()) return false;
    stopping_ = false;
    maxQueued_ = static_cast<size_t>(std::clamp(maxQueued, 1, 1024));
    try {
      for (int i = 0; i < std::clamp(workers, 1, 64); ++i)
        workers_.emplace_back([this] { run(); });
    } catch (...) {
      stopping_ = true;
      lock.unlock();
      ready_.notify_all();
      for (auto &worker : workers_) worker.join();
      workers_.clear();
      return false;
    }
    return true;
  }

  bool submit(std::function<void()> job) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_ || queue_.size() >= maxQueued_) return false;
      queue_.push_back(std::move(job));
    }
    ready_.notify_one();
    return true;
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    ready_.notify_all();
    for (auto &worker : workers_) worker.join();
    workers_.clear();
  }

 private:
  void run() {
    for (;;) {
      std::function<void()> job;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;
        job = std::move(queue_.front());
        queue_.pop_front();
      }
      // 请求处理负责业务错误回包；回调异常也不能终止整个进程。
      try { job(); } catch (...) {}
    }
  }

  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<std::function<void()>> queue_;
  std::vector<std::thread> workers_;
  size_t maxQueued_ = 64;
  bool stopping_ = true;
};
