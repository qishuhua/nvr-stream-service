#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>
#include "sdk/NvrClient.h"

// Bounded workers, fair per-device queues, exclusive use of each SDK session.
class SnapshotService {
 public:
  struct Config {
    size_t maxQueued = 1024;
    size_t perDeviceQueued = 64;
    int idleSeconds = 300;
    int queueTimeoutSeconds = 180;
    size_t imageMemoryBytes = 512ULL * 1024 * 1024;
    size_t maxImageBytes = 16ULL * 1024 * 1024;
    int workers = 32;
    size_t maxCachedDevices = 128;
    int requestTimeoutSeconds = 240;
  };
  struct Result {
    int status = 200;
    unsigned int sdkError = 0;
    std::string error;
    // 必须与 JPEG 一起保留到网络发送完成/中断，不能在 HTTP 回调后立即释放。
    std::shared_ptr<void> memoryLease;
    std::string jpeg; // 先析构图片存储，再释放额度
  };
  using Callback = std::function<void(Result)>;
  struct Request {
    std::string ip, username, password;
    int port = 8000;
    int channel = 1;
    Callback callback;
    int jpegQuality = 0;
    int pictureSize = 255;
    int timeoutMs = 0;
  };
  ~SnapshotService();
  bool start(const Config &config);
  bool submit(Request request); // false: 未接收，不会调用 callback
  void stop();
  size_t deviceCount();
  struct Stats {
    size_t workers = 0, devices = 0, queued = 0, executing = 0, overdue = 0, sessions = 0;
    size_t imageBytes = 0, imageLimit = 0;
    uint64_t accepted = 0, rejected = 0, succeeded = 0, failed = 0, timedOut = 0;
  };
  Stats stats();

 private:
  struct Job {
    Request request;
    std::chrono::steady_clock::time_point deadline;
    std::chrono::steady_clock::time_point queueDeadline;
  };
  struct Device {
    std::pair<std::string, int> key;
    std::deque<std::shared_ptr<Job>> jobs;
    std::shared_ptr<Job> running;
    bool busy = false, ready = false;
    std::chrono::steady_clock::time_point lastUsed = std::chrono::steady_clock::now();
    // SDK/session fields are accessed only by the worker holding busy ownership.
    std::unique_ptr<NvrClient> client;
    std::string username, password, lastMessage;
    unsigned int lastError = 0;
    std::chrono::steady_clock::time_point retryAfter{};
  };
  struct MemoryBudget;
  struct MemoryLease;
  void run();
  void enqueueLocked(const std::shared_ptr<Device> &device);
  void resetClient(Device &device);
  Result capture(Device &device, const std::shared_ptr<Job> &job);
  bool expired(const std::shared_ptr<Job> &job);
  Callback finishLocked(const std::shared_ptr<Job> &job, int status);
  static void deliver(Callback callback, Result result);
  void expireLoop();
  std::condition_variable deadlinesChanged_;
  std::thread expiryThread_;
  std::condition_variable workReady_;
  std::vector<std::thread> workers_;
  std::deque<std::shared_ptr<Device>> ready_;
  Config config_;
  std::shared_ptr<MemoryBudget> memory_;
  std::mutex mutex_;
  std::map<std::pair<std::string, int>, std::shared_ptr<Device>> devices_;
  size_t queued_ = 0;
  size_t sessions_ = 0;
  Stats counters_;
  bool stopping_ = true;
  bool draining_ = false;
};
