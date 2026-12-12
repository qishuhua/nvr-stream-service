#include "task/TaskManager.h"

#include "common/TimeUtils.h"
#include "sdk/NvrClient.h"
#include "MediaBridge.h"
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

TaskManager &TaskManager::instance() {
  static TaskManager mgr;
  return mgr;
}

bool TaskManager::start(const AppConfig &cfg, std::shared_ptr<JobStore> store) {
  std::unique_lock<std::mutex> lk(mtx_);
  if (started_) return true;
  cfg_ = cfg;

  std::error_code ec;
  fs::create_directories(cfg_.outputDir, ec);
  if (ec) {
    LOG_ERROR << "创建录像输出目录失败: " << cfg_.outputDir << ", " << ec.message();
    return false;
  }

  const int n = std::max(1, cfg_.maxConcurrency);
  stopping_ = false;
  try {
    // 启动失败时按依赖逆序回滚
    if (!registry_.start(cfg_, std::move(store))) throw std::runtime_error("任务清理线程启动失败");
    if (!waitList_.start()) throw std::runtime_error("任务通知线程启动失败");
    for (int i = 0; i < n; ++i) {
      workers_.emplace_back([this] { workerLoop(); });
    }
  } catch (const std::exception &e) {
    LOG_ERROR << "TaskManager 启动失败: " << e.what();
    stopping_ = true;
    lk.unlock();
    cvQueue_.notify_all();
    for (auto &worker : workers_) if (worker.joinable()) worker.join();
    workers_.clear();
    waitList_.stop();
    registry_.stop();
    return false;
  }
  started_ = true;
  LOG_INFO << "TaskManager 已启动, 并发数=" << n << ", 输出目录=" << cfg_.outputDir;
  return true;
}

void TaskManager::stop() {
  {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!started_) return;
    if (stopping_.exchange(true)) return;  // 防止重复停止

    registry_.forEach([&](const std::shared_ptr<DownloadTask> &task) {
      if (task->status.load() == TaskStatus::kQueued)
        finishTask(task, TaskStatus::kCanceled, "服务停止");
      else if (task->status.load() == TaskStatus::kRunning)
        task->cancelRequested = true;
    });
    // Workers do not start new entries after shutdown has canceled the queue.
    std::queue<std::string>{}.swap(queue_);
  }  // 先释放锁, 再唤醒并 join, 避免与工作线程抢锁死锁
  cvQueue_.notify_all();
  // 必须在工作线程 join 之前停止等待通知: 工作线程可能仍阻塞在 SDK 调用中,
  // 而同步等待方应立即收到 kStopped(与原单锁实现的通知时序一致)。
  waitList_.stop();
  for (auto &t : workers_) {
    if (t.joinable()) t.join();
  }
  registry_.stop();
  {
    std::lock_guard<std::mutex> lk(mtx_);
    workers_.clear();
    started_ = false;
  }
}

TaskManager::SubmitResult TaskManager::submit(const std::string &ip,
                                              int port,
                                              const std::string &username,
                                              const std::string &password,
                                              int channel,
                                              const std::string &startTime,
                                              const std::string &endTime,
                                              const std::string &mode, int streamType, int mediaTimeoutMs) {
  SubmitResult r;
  // ---- 参数校验 ----
  if (streamType < 0 || streamType > 2 || (mediaTimeoutMs != 0 && (mediaTimeoutMs < 1000 || mediaTimeoutMs > 14400000))) {
    r.error = "stream_type 或 timeout_ms 无效"; r.httpStatus = 400; return r;
  }
  if (mode == "native" && (streamType != 0 || mediaTimeoutMs != 0)) {
    r.error = "原生下载不支持 stream_type 或 timeout_ms"; r.httpStatus = 400; return r;
  }
  if (mode != "native" && mode != "mp4") {
    r.error = "mode 仅支持 native 或 mp4"; r.httpStatus = 400; return r;
  }
  if (ip.empty()) {
    r.error = "缺少参数: ip";
    r.httpStatus = 400;
    return r;
  }
  if (port < 1 || port > 65535) {
    r.error = "参数 port 无效(1-65535), 默认 8000";
    r.httpStatus = 400;
    return r;
  }
  if (username.empty()) {
    r.error = "缺少参数: username";
    r.httpStatus = 400;
    return r;
  }
  if (channel < 1) {
    r.error = "参数 channel 无效(>=1)";
    r.httpStatus = 400;
    return r;
  }
  NET_DVR_TIME st{}, et{};
  if (!timeutil::parseDvrTime(startTime, st)) {
    r.error = "参数 startTime 无效, 支持: 2026-09-28 10:00:00 / 20260928100000";
    r.httpStatus = 400;
    return r;
  }
  if (!timeutil::parseDvrTime(endTime, et)) {
    r.error = "参数 endTime 无效, 支持: 2026-09-28 10:30:00 / 20260928103000";
    r.httpStatus = 400;
    return r;
  }
  if (timeutil::dvrTimeToUnix(st) >= timeutil::dvrTimeToUnix(et)) {
    r.error = "startTime 必须早于 endTime";
    r.httpStatus = 400;
    return r;
  }
  if (cfg_.maxRangeHours > 0) {
    const int64_t spanSec = timeutil::dvrTimeToUnix(et) - timeutil::dvrTimeToUnix(st);
    if (spanSec > static_cast<int64_t>(cfg_.maxRangeHours) * 3600) {
      r.error = "时间跨度超过限制(" + std::to_string(cfg_.maxRangeHours) + " 小时)";
      r.httpStatus = 400;
      return r;
    }
  }

  if (timeutil::dvrTimeToUnix(et) - timeutil::dvrTimeToUnix(st) > cfg_.mediaMaxDownloadSeconds) {
    r.error = "录像下载时段不能超过两小时"; r.httpStatus = 400; return r;
  }
  auto task = std::make_shared<DownloadTask>();
  task->taskId = drogon::utils::getUuid();
  task->ip = ip;
  task->port = port;
  task->username = username;
  task->password = password;
  task->channel = channel;
  task->mode = mode;
  task->streamType = streamType;
  task->mediaTimeoutMs = mediaTimeoutMs;
  task->startTime = startTime;
  task->endTime = endTime;
  task->dvrStart = st;
  task->dvrStop = et;
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    task->fileName = buildFileName(*task);
    task->stage = "排队中";
    task->createdMs = timeutil::nowMs();
  }

  // 就绪检查、限流插入与入队共用管理器锁: 与 stop() 的取消遍历互斥,
  // 保证提交要么完整入队(会被 stop 取消), 要么在停止后被拒绝。
  {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!started_ || stopping_) {
      r.error = "服务尚未就绪";
      r.httpStatus = 503;
      return r;
    }
    try {
      if (const auto catalog = registry_.artifacts()) {
        task->artifactFingerprint = catalog->fingerprint(*task);
        if (auto saved = catalog->reuse(task->artifactFingerprint)) {
          r.task = std::move(saved);
          r.reused = true;
          return r;
        }
      }
    } catch (const std::exception &e) {
      LOG_ERROR << "检查录像产物失败: " << e.what();
      r.error = "录像产物目录暂不可用";
      r.httpStatus = 503;
      return r;
    }
    // 重复提交防护: 仅复用凭证、设备、时间段、模式、码流和执行预算都相同的活跃任务
    // 时直接复用原任务, 避免快速连点或并发重复请求创建多个相同任务;
    // 终态(完成/失败/取消)任务不参与匹配, 不影响重新下载。时间段比较用解析后的
    // NET_DVR_TIME, 与入参字符串格式无关。dvrStart/dvrStop 为创建后只读字段。
    {
      std::shared_ptr<DownloadTask> dup;
      registry_.forEach([&](const std::shared_ptr<DownloadTask> &t) {
        if (dup) return;
        const auto ts = t->status.load();
        if (ts != TaskStatus::kQueued && ts != TaskStatus::kRunning) return;
        if (t->ip == ip && t->port == port && t->channel == channel &&
            t->mode == mode && t->streamType == streamType &&
            t->username == username && t->password == password && t->mediaTimeoutMs == mediaTimeoutMs &&
            std::memcmp(&t->dvrStart, &st, sizeof(st)) == 0 &&
            std::memcmp(&t->dvrStop, &et, sizeof(et)) == 0)
          dup = t;
      });
      if (dup) {
        LOG_INFO << "复用进行中的相同任务: " << dup->taskId << " (" << ip << ":" << port
                 << " ch" << channel << " " << startTime << " ~ " << endTime << ")";
        r.task = dup;
        r.duplicate = true;
        return r;
      }
    }
    // 活跃任务数(排队+执行中)限流, 检查与插入原子
    try {
      if (!registry_.tryAdd(task, static_cast<size_t>(cfg_.maxPendingTasks))) {
        r.error = "任务队列已满, 请稍后重试";
        r.httpStatus = 429;
        return r;
      }
    } catch (const std::exception &e) {
      LOG_ERROR << "无法记录下载任务: " << e.what();
      r.error = "任务数据库暂不可用";
      r.httpStatus = 503;
      return r;
    }
    queue_.push(task->taskId);
  }
  cvQueue_.notify_one();

  LOG_INFO << "任务已提交: " << task->taskId << " (" << ip << ":" << port
           << " ch" << channel << " " << startTime << " ~ " << endTime << ")";
  r.task = task;
  return r;
}

std::shared_ptr<DownloadTask> TaskManager::get(const std::string &taskId) {
  return registry_.get(taskId);
}

TaskManager::CancelResult TaskManager::cancel(const std::string &taskId) {
  const auto task = registry_.get(taskId);
  if (!task) return CancelResult::kNotFound;
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    const auto st = task->status.load();
    if (taskTerminal(st)) return CancelResult::kAlreadyFinished;
    if (st == TaskStatus::kRunning) {
      task->cancelRequested = true;
      return CancelResult::kCancelRequested;
    }
    task->stage = "已取消";
    task->finishedMs = timeutil::nowMs();
    try { registry_.persistLocked(*task, TaskStatus::kCanceled); }
    catch (const std::exception &e) {
      task->stage = "排队中";
      task->finishedMs = 0;
      LOG_ERROR << "无法记录下载取消: " << e.what();
      return CancelResult::kStorageUnavailable;
    }
    task->status = TaskStatus::kCanceled;
  }
  waitList_.wake();
  std::queue<std::string> pending;
  {
    std::lock_guard<std::mutex> lk(mtx_);
    while (!queue_.empty()) {
      if (queue_.front() != taskId) pending.push(queue_.front());
      queue_.pop();
    }
    queue_.swap(pending);
  }
  return CancelResult::kCanceled;
}

void TaskManager::waitTerminalAsync(const std::shared_ptr<DownloadTask> &task,
                                    int timeoutMs, std::function<void(WaitResult)> callback) {
  bool ready = false;
  {
    std::lock_guard<std::mutex> lk(mtx_);
    ready = started_ && !stopping_;
  }
  // 未就绪/停止中直接回调; TaskWaitList 已停止时 add 也会同步回 kStopped, 两条路径等价
  if (!ready) {
    try { callback(WaitResult::kStopped); }
    catch (...) { LOG_ERROR << "同步下载响应回调异常"; }
    return;
  }
  waitList_.add(task, timeoutMs, std::move(callback));
}

size_t TaskManager::activeCount() {
  return registry_.activeCount();
}

void TaskManager::workerLoop() {
  while (true) {
    std::shared_ptr<DownloadTask> task;
    {
      std::unique_lock<std::mutex> lk(mtx_);
      cvQueue_.wait(lk, [this] { return stopping_.load() || !queue_.empty(); });
      if (stopping_.load() && queue_.empty()) return;
      const std::string id = queue_.front();
      queue_.pop();
      task = registry_.get(id);
      if (!task) continue;
      try {
        std::lock_guard<std::mutex> tlk(task->mtx);
        if (task->status.load() != TaskStatus::kQueued) continue;
        task->startedMs = timeutil::nowMs();
        task->stage = "开始执行";
        registry_.persistLocked(*task, TaskStatus::kRunning);
        task->status = TaskStatus::kRunning;
      } catch (const std::exception &e) {
        LOG_ERROR << "无法记录下载开始: " << e.what();
        finishTask(task, TaskStatus::kFailed, "任务数据库暂不可用");
        continue;
      }
    }
    try { runTask(task); }
    catch (const std::exception &) {
      std::error_code ec;
      fs::remove(cfg_.outputDir + "/" + task->fileName + ".part", ec);
      finishTask(task, TaskStatus::kFailed, "录像下载处理异常");
    }
  }
}

void TaskManager::runTask(const std::shared_ptr<DownloadTask> &task) {
  const auto deadline = cfg_.maxDownloadSeconds > 0
      ? std::chrono::steady_clock::now() + std::chrono::seconds(cfg_.maxDownloadSeconds)
      : std::chrono::steady_clock::time_point::max();
  auto interrupted = [&] {
    if (task->cancelRequested.load()) {
      finishTask(task, TaskStatus::kCanceled, "已取消");
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      finishTask(task, TaskStatus::kFailed, "任务总耗时超过 " + std::to_string(cfg_.maxDownloadSeconds) + " 秒");
      return true;
    }
    return false;
  };
  if (interrupted()) return;
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    task->stage = "登录设备";
  }

  const std::string partPath = cfg_.outputDir + "/" + task->fileName + ".part";
  const std::string finalPath = cfg_.outputDir + "/" + task->fileName;
  std::error_code ec;
  fs::remove(partPath, ec);  // 清理可能的残留分片

  if (task->mode == "mp4") {
    MediaDownloadRequest request;
    request.host = task->ip; request.port = task->port; request.username = task->username;
    request.password = task->password; request.channel = task->channel;
    request.streamType = task->streamType;
    const auto windowMs = (timeutil::dvrTimeToUnix(task->dvrStop) - timeutil::dvrTimeToUnix(task->dvrStart)) * 1000;
    request.timeoutMs = task->mediaTimeoutMs ? task->mediaTimeoutMs : static_cast<int>(std::min<int64_t>(14400000, std::max<int64_t>(120000, windowMs * 2 + 30000)));
    request.maxDownloadSeconds = cfg_.mediaMaxDownloadSeconds;
    request.scratchDir = cfg_.outputDir;
    request.start = timeutil::formatDvrTime(task->dvrStart);
    request.end = timeutil::formatDvrTime(task->dvrStop);
    { std::lock_guard<std::mutex> lock(task->mtx); task->stage = "回放并封装 MP4"; }
    const int fd = ::open(partPath.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { finishTask(task, TaskStatus::kFailed, "创建 MP4 文件失败"); return; }
    std::FILE *output = fdopen(fd, "w+b");
    if (!output) { close(fd); fs::remove(partPath, ec); finishTask(task, TaskStatus::kFailed, "打开 MP4 文件失败"); return; }
    request.output = output;
    auto result = downloadMp4(request, [&] {
      return !task->cancelRequested.load() && std::chrono::steady_clock::now() < deadline;
    });
    const bool closeOk = std::fclose(output) == 0;
    if (interrupted()) { fs::remove(partPath, ec); return; }
    if (result.status != 200 || !closeOk || result.bytes == 0) {
      fs::remove(partPath, ec);
      { std::lock_guard<std::mutex> lock(task->mtx); task->mediaErrorCode = result.code; task->mediaErrorStatus = result.status; }
      finishTask(task, TaskStatus::kFailed, result.status != 200 ? result.message : "保存 MP4 文件失败"); return;
    }
    if (interrupted()) { fs::remove(partPath, ec); return; }
    fs::rename(partPath, finalPath, ec);
    if (ec) { fs::remove(partPath, ec); finishTask(task, TaskStatus::kFailed, "保存 MP4 失败"); return; }
    {
      std::lock_guard<std::mutex> lock(task->mtx);
      task->mediaFirstOsd = result.firstOsd; task->mediaLastOsd = result.lastOsd;
      task->mediaDurationMs = result.durationMs; task->mediaElapsedMs = result.elapsedMs;
      task->mediaFrames = result.frames; task->mediaWidth = result.width; task->mediaHeight = result.height;
    }
    task->downloadedBytes = result.bytes; task->progress = 100;
    { std::lock_guard<std::mutex> lock(task->mtx); task->stage = "已完成"; }
    finishTask(task, TaskStatus::kCompleted, ""); return;
  }

  NvrClient client(task->ip, task->port, task->username, task->password);
  std::string err;
  const bool loggedIn = client.login(err);
  if (interrupted()) return;
  if (!loggedIn) {
    finishTask(task, TaskStatus::kFailed, err);
    return;
  }
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    task->deviceSerial = client.serialNumber();
    task->stage = "查询录像";
  }

  // 下载前预检查: 该时段确有录像才发起下载, 便于给出精确错误
  if (cfg_.precheck) {
    std::vector<RecordFileInfo> files;
    const bool found = client.findRecordFiles(task->channel, task->dvrStart, task->dvrStop, files, err,
        [&] { return !task->cancelRequested.load() && std::chrono::steady_clock::now() < deadline; }, true);
    if (interrupted()) return;
    if (!found) {
      finishTask(task, TaskStatus::kFailed, err);
      return;
    }
    if (files.empty()) {
      finishTask(task, TaskStatus::kFailed,
                 "该时间段内没有录像文件(通道 " + std::to_string(task->channel) + ")");
      return;
    }
  }
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    task->stage = "下载中";
  }

  // 进度回调: 更新进度/已写字节数, 并检查取消与超时
  std::atomic<bool> timedOut{false};
  auto onProgress = [&](int pos) -> bool {
    task->progress = pos;
    std::error_code ec2;
    const auto sz = fs::file_size(partPath, ec2);
    if (!ec2) task->downloadedBytes = sz;
    if (task->cancelRequested.load()) return false;
    if (cfg_.maxDownloadSeconds > 0 && std::chrono::steady_clock::now() >= deadline) {
      timedOut = true;
      return false;
    }
    return true;
  };

  if (interrupted()) return;
  const auto result = client.downloadByTime(task->channel, task->dvrStart, task->dvrStop,
                                             partPath, cfg_.pollIntervalMs, onProgress, err);
  switch (result) {
    case NvrClient::DownloadResult::kOk: {
      std::error_code ec2;
      const auto sz = fs::file_size(partPath, ec2);
      if (ec2 || sz == 0) {
        fs::remove(partPath, ec2);
        finishTask(task, TaskStatus::kFailed, "下载结束但产物文件无效(大小为 0)");
        return;
      }
      fs::rename(partPath, finalPath, ec2);
      if (ec2) {
        fs::remove(partPath, ec2);
        finishTask(task, TaskStatus::kFailed, "保存产物文件失败: " + ec2.message());
        return;
      }
      task->downloadedBytes = sz;
      task->progress = 100;
      {
        std::lock_guard<std::mutex> tlk(task->mtx);
        task->stage = "已完成";
      }
      LOG_INFO << "任务完成: " << task->taskId << " -> " << finalPath << " (" << sz << " 字节)";
      finishTask(task, TaskStatus::kCompleted, "");
      return;
    }
    case NvrClient::DownloadResult::kCanceled: {
      fs::remove(partPath, ec);
      if (timedOut.load()) {
        finishTask(task, TaskStatus::kFailed,
                   "下载超时(超过 " + std::to_string(cfg_.maxDownloadSeconds) + " 秒)已中止");
      } else {
        finishTask(task, TaskStatus::kCanceled, "已取消");
      }
      return;
    }
    case NvrClient::DownloadResult::kFailed:
    default: {
      fs::remove(partPath, ec);
      finishTask(task, TaskStatus::kFailed, err);
      return;
    }
  }
}

void TaskManager::finishTask(const std::shared_ptr<DownloadTask> &task,
                             TaskStatus st,
                             const std::string &err) {
  if (!err.empty()) {
    LOG_WARN << "任务结束(" << taskStatusName(st) << "): " << task->taskId << ", " << err;
  }
  {
    std::lock_guard<std::mutex> tlk(task->mtx);
    if (taskTerminal(task->status.load())) return;
    task->error = err;
    task->finishedMs = timeutil::nowMs();
    if (st == TaskStatus::kCanceled) task->stage = "已取消";
    if (st == TaskStatus::kCompleted) task->artifactId = task->taskId;
    try { registry_.persistLocked(*task, st); }
    catch (const std::exception &e) {
      LOG_ERROR << "无法记录下载终态: " << e.what();
      task->artifactId.clear();
      task->error = "任务结果未能保存，请检查产物与任务数据库";
      task->stage = "状态保存失败";
      st = TaskStatus::kFailed;
    }
    task->status = st;
  }
  waitList_.wake();   // 唤醒通知线程检查终态; 登记与唤醒共用 TaskWaitList 锁, 不丢失通知
}

std::string TaskManager::buildFileName(const DownloadTask &t) const {
  // 文件名: {ip}_ch{通道}_{起}_{止}_{任务号}.mp4, 全部字符做文件名安全化
  auto sanitize = [](const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
      const bool safe = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
      out.push_back(safe ? ch : '_');
    }
    return out;
  };
  return sanitize(t.ip) + "_ch" + std::to_string(t.channel) + "_" +
         timeutil::compactDvrTime(t.dvrStart) + "_" + timeutil::compactDvrTime(t.dvrStop) +
         "_" + sanitize(t.taskId) + ".mp4";
}
