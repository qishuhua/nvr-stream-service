#include "snapshot/SnapshotService.h"
#include "sdk/HikSdk.h"
#include <algorithm>
#include <cctype>
#include <iostream>

struct SnapshotService::MemoryBudget {
  std::mutex mutex;
  size_t used = 0, limit = 0;
};
struct SnapshotService::MemoryLease {
  explicit MemoryLease(std::shared_ptr<MemoryBudget> b) : budget(std::move(b)) {}
  bool reserve(size_t target) {
    if (target <= bytes) return true;
    std::lock_guard<std::mutex> lock(budget->mutex);
    if (target - bytes > budget->limit - budget->used) return false;
    budget->used += target - bytes;
    bytes = target;
    return true;
  }
  ~MemoryLease() { std::lock_guard<std::mutex> lock(budget->mutex); budget->used -= bytes; }
  std::shared_ptr<MemoryBudget> budget;
  size_t bytes = 0;
};

SnapshotService::~SnapshotService() { stop(); }

bool SnapshotService::start(const Config &config) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (!stopping_ || !workers_.empty() || !devices_.empty() ||
      config.workers < 1 || config.workers > 128 || !config.maxCachedDevices ||
      !config.maxQueued || !config.perDeviceQueued || config.idleSeconds < 1 ||
      config.queueTimeoutSeconds < 1 || config.requestTimeoutSeconds < 1 ||
      config.imageMemoryBytes < 1024 * 1024) return false;
  config_ = config;
  memory_ = std::make_shared<MemoryBudget>();
  memory_->limit = config.imageMemoryBytes;
  counters_ = {};
  stopping_ = false;
  draining_ = false;
  try {
    for (int i = 0; i < config.workers; ++i) workers_.emplace_back([this] { run(); });
    expiryThread_ = std::thread([this] { expireLoop(); });
  } catch (...) {
    stopping_ = true;
    draining_ = true;
    lock.unlock();
    workReady_.notify_all();
    for (auto &worker : workers_) worker.join();
    workers_.clear();
    return false;
  }
  return true;
}

void SnapshotService::enqueueLocked(const std::shared_ptr<Device> &device) {
  if (device->busy || device->ready) return;
  ready_.push_back(device);
  device->ready = true;
  workReady_.notify_one();
}

bool SnapshotService::submit(Request request) {
  std::transform(request.ip.begin(), request.ip.end(), request.ip.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const auto key = std::make_pair(request.ip, request.port);
  std::lock_guard<std::mutex> lock(mutex_);
  if (stopping_ || !request.callback || queued_ >= config_.maxQueued) { ++counters_.rejected; return false; }
  auto it = devices_.find(key);
  const bool creating = it == devices_.end();
  if (creating) {
    auto device = std::make_shared<Device>();
    device->key = key;
    it = devices_.emplace(key, std::move(device)).first;
  }
  auto &device = it->second;
  if (device->jobs.size() >= config_.perDeviceQueued) { ++counters_.rejected; return false; }
  const auto now = std::chrono::steady_clock::now();
  const auto timeout = request.timeoutMs > 0 ? std::chrono::milliseconds(request.timeoutMs) : std::chrono::milliseconds(config_.requestTimeoutSeconds * 1000LL);
  try {
    auto job = std::make_shared<Job>(Job{std::move(request),
        now + timeout,
        now + std::chrono::seconds(config_.queueTimeoutSeconds)});
    device->jobs.push_back(std::move(job));
    try { enqueueLocked(device); }
    catch (...) { device->jobs.pop_back(); throw; }
  } catch (...) {
    if (creating) devices_.erase(it);
    ++counters_.rejected;
    throw;
  }
  ++queued_;
  ++counters_.accepted;
  deadlinesChanged_.notify_one();
  return true;
}

SnapshotService::Callback SnapshotService::finishLocked(const std::shared_ptr<Job> &job, int status) {
  auto callback = std::move(job->request.callback);
  job->request.callback = {};
  if (callback) {
    if (status == 200) ++counters_.succeeded;
    else if (status == 504) ++counters_.timedOut;
    else ++counters_.failed;
  }
  return callback;
}

void SnapshotService::deliver(Callback callback, Result result) {
  if (!callback) return;
  try { callback(std::move(result)); }
  catch (...) { std::cerr << "Snapshot response callback failed\n"; }
}

void SnapshotService::stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    deadlinesChanged_.notify_all();
    workReady_.notify_all();
  }
  if (expiryThread_.joinable()) expiryThread_.join();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // HTTP callbacks are now settled. Reuse workers to retire idle sessions in
    // parallel; no extra shutdown threads and no serial logout on the main thread.
    draining_ = true;
    for (auto &entry : devices_) enqueueLocked(entry.second);
    workReady_.notify_all();
  }
  for (auto &worker : workers_) worker.join();
  // All SDK ownership has returned before session destruction. Never log out under mutex_.
  std::map<std::pair<std::string, int>, std::shared_ptr<Device>> retired;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    workers_.clear();
    ready_.clear();
    retired.swap(devices_);
    queued_ = sessions_ = 0;
  }
}

void SnapshotService::expireLoop() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    const bool closing = stopping_;
    const auto now = std::chrono::steady_clock::now();
    auto next = std::chrono::steady_clock::time_point::max();
    std::vector<std::pair<Callback, Result>> responses;
    std::vector<std::shared_ptr<Device>> idle;
    auto expire = [&](const std::shared_ptr<Job> &job, const char *message) {
      Result result;
      result.status = closing ? 503 : 504;
      result.error = closing ? "服务正在关闭" : message;
      responses.emplace_back(finishLocked(job, result.status), std::move(result));
    };
    for (auto &entry : devices_) {
      auto &device = *entry.second;
      while (!device.jobs.empty()) {
        const auto &job = device.jobs.front();
        const auto deadline = std::min(job->deadline, job->queueDeadline);
        if (!closing && deadline > now) { next = std::min(next, deadline); break; }
        expire(job, "抓图排队超时");
        device.jobs.pop_front();
        --queued_;
      }
      if (device.running && device.running->request.callback) {
        if (closing || device.running->deadline <= now) expire(device.running, "抓图请求总超时");
        else next = std::min(next, device.running->deadline);
      }
      if (!closing && !device.busy && !device.ready && device.jobs.empty()) idle.push_back(entry.second);
    }
    // Expired jobs must not leave ready tokens or device metadata behind while all
    // workers are blocked. Otherwise repeated timeout waves bypass the queue bound.
    auto disposable = [&](const std::shared_ptr<Device> &device) {
      return !device->busy && device->jobs.empty() && !device->client && device->retryAfter <= now;
    };
    ready_.erase(std::remove_if(ready_.begin(), ready_.end(), disposable), ready_.end());
    idle.erase(std::remove_if(idle.begin(), idle.end(), disposable), idle.end());
    for (auto it = devices_.begin(); it != devices_.end();) {
      if (disposable(it->second)) it = devices_.erase(it);
      else {
        if (!it->second->busy && !it->second->client && it->second->jobs.empty())
          next = std::min(next, it->second->retryAfter);
        ++it;
      }
    }
    // Bound idle metadata as well as live session retention, without a device admission cap.
    std::sort(idle.begin(), idle.end(), [](const auto &a, const auto &b) { return a->lastUsed < b->lastUsed; });
    const size_t excess = idle.size() > config_.maxCachedDevices ? idle.size() - config_.maxCachedDevices : 0;
    for (size_t i = 0; i < idle.size(); ++i) {
      const auto deadline = idle[i]->lastUsed + std::chrono::seconds(config_.idleSeconds);
      if (i < excess || deadline <= now) enqueueLocked(idle[i]);
      else next = std::min(next, deadline);
    }
    if (!responses.empty()) {
      lock.unlock();
      for (auto &response : responses) deliver(std::move(response.first), std::move(response.second));
      lock.lock();
      if (!closing) continue;
    }
    if (closing) return;
    if (next == std::chrono::steady_clock::time_point::max()) deadlinesChanged_.wait(lock);
    else deadlinesChanged_.wait_until(lock, next);
  }
}

bool SnapshotService::expired(const std::shared_ptr<Job> &job) {
  std::lock_guard<std::mutex> lock(mutex_);
  return stopping_ || !job->request.callback || std::chrono::steady_clock::now() >= job->deadline;
}

void SnapshotService::resetClient(Device &device) {
  if (!device.client) return;
  device.client.reset();
  std::lock_guard<std::mutex> lock(mutex_);
  --sessions_;
}

SnapshotService::Result SnapshotService::capture(Device &device, const std::shared_ptr<Job> &job) {
  Result result;
  auto &request = job->request;
  if (expired(job)) { result.status = 504; result.error = "抓图请求总超时"; return result; }
  if (request.username != device.username || request.password != device.password) {
    resetClient(device);
    device.username = request.username;
    device.password = request.password;
    device.retryAfter = {};
  }
  if (!device.client && std::chrono::steady_clock::now() < device.retryAfter) {
    result.status = 502;
    result.sdkError = device.lastError;
    result.error = device.lastMessage + "（设备重连退避中）";
    return result;
  }
  if (expired(job)) { result.status = 504; result.error = "抓图请求总超时"; return result; }
  if (!device.client) {
    device.client = std::make_unique<NvrClient>(request.ip, request.port, device.username, device.password);
    { std::lock_guard<std::mutex> lock(mutex_); ++sessions_; }
    if (!device.client->login(result.error)) {
      result.status = 502;
      result.sdkError = NET_DVR_GetLastError();
      resetClient(device);
    }
  }
  if (device.client && !expired(job)) {
    auto lease = std::make_shared<MemoryLease>(memory_);
    result.memoryLease = lease;
    bool memoryFull = false, canceled = false;
    if (!device.client->captureJpeg(request.channel, result.jpeg, result.sdkError, result.error,
          [&](size_t bytes) {
            // Buffer-growth retries must not start another SDK call after the
            // request has expired or the service has started shutting down.
            if (expired(job)) { canceled = true; return false; }
            if (lease->reserve(bytes)) return true;
            memoryFull = true;
            return false;
          }, request.jpegQuality, request.pictureSize, config_.maxImageBytes)) {
      result.status = canceled ? 504 : (memoryFull ? 503 : 502);
      if (canceled) result.error = "抓图请求已结束";
      if ((result.sdkError >= 7 && result.sdkError <= 11) || result.sdkError == 47) resetClient(device);
    }
  }
  if (!device.client) {
    device.lastError = result.sdkError;
    device.lastMessage = result.error;
    device.retryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  }
  return result;
}

void SnapshotService::run() {
  for (;;) {
    std::shared_ptr<Device> device;
    std::shared_ptr<Job> job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      workReady_.wait(lock, [&] { return draining_ || (!stopping_ && !ready_.empty()); });
      if (draining_ && ready_.empty()) return;
      device = std::move(ready_.front());
      ready_.pop_front();
      device->ready = false;
      device->busy = true;
      if (!device->jobs.empty()) {
        job = std::move(device->jobs.front());
        device->jobs.pop_front();
        device->running = job;
        --queued_;
      }
    }
    Result result;
    if (job) {
      try {
        if (std::chrono::steady_clock::now() >= job->queueDeadline) {
          result.status = 504; result.error = "抓图排队超时";
        } else result = capture(*device, job);
      } catch (const std::exception &) { result.status = 500; result.error = "抓图处理异常"; }
      Callback callback;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) { result.status = 503; result.error = "服务正在关闭"; }
        else if (std::chrono::steady_clock::now() >= job->deadline) { result.status = 504; result.error = "抓图请求总超时"; }
        callback = finishLocked(job, result.status);
      }
      deliver(std::move(callback), std::move(result));
    }
    bool releaseSession;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      releaseSession = !job || stopping_ || sessions_ > config_.maxCachedDevices;
    }
    if (releaseSession) resetClient(*device);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      device->running.reset();
      device->busy = false;
      device->lastUsed = std::chrono::steady_clock::now();
      if ((!job || stopping_) && device->jobs.empty()) devices_.erase(device->key);
      else if (!stopping_ && !device->jobs.empty()) enqueueLocked(device);
      deadlinesChanged_.notify_one();
    }
  }
}

size_t SnapshotService::deviceCount() { return stats().devices; }

SnapshotService::Stats SnapshotService::stats() {
  std::lock_guard<std::mutex> lock(mutex_);
  auto result = counters_;
  result.workers = workers_.size();
  result.devices = devices_.size();
  result.queued = queued_;
  result.sessions = sessions_;
  for (const auto &entry : devices_) {
    if (entry.second->busy) ++result.executing;
    if (entry.second->running && !entry.second->running->request.callback &&
        std::chrono::steady_clock::now() >= entry.second->running->deadline) ++result.overdue;
  }
  if (memory_) {
    std::lock_guard<std::mutex> memoryLock(memory_->mutex);
    result.imageBytes = memory_->used;
    result.imageLimit = memory_->limit;
  }
  return result;
}
