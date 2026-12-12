#include "task/TaskRegistry.h"

#include "common/AppConfig.h"
#include "common/JobStore.h"
#include "common/TimeUtils.h"
#include "task/OrphanCleanup.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nvr_state {
std::string encodeTask(const DownloadTask &t, TaskStatus status) {
  Json::Value j;
  j["status"] = taskStatusName(status);
  if (!t.artifactId.empty()) j["artifactId"] = t.artifactId;
  j["ip"] = t.ip; j["port"] = t.port; j["channel"] = t.channel;
  j["mode"] = t.mode; j["streamType"] = t.streamType;
  j["startTime"] = t.startTime; j["endTime"] = t.endTime;
  j["progress"] = t.progress.load(); j["bytes"] = Json::UInt64(t.downloadedBytes.load());
  j["stage"] = t.stage; j["error"] = t.error; j["fileName"] = t.fileName;
  j["deviceSerial"] = t.deviceSerial;
  j["created"] = Json::Int64(t.createdMs); j["started"] = Json::Int64(t.startedMs);
  j["finished"] = Json::Int64(t.finishedMs);
  j["firstOsd"] = t.mediaFirstOsd; j["lastOsd"] = t.mediaLastOsd;
  j["mediaErrorCode"] = t.mediaErrorCode; j["mediaErrorStatus"] = t.mediaErrorStatus;
  j["duration"] = Json::Int64(t.mediaDurationMs); j["elapsed"] = Json::Int64(t.mediaElapsedMs);
  j["frames"] = Json::UInt64(t.mediaFrames); j["width"] = t.mediaWidth; j["height"] = t.mediaHeight;
  Json::StreamWriterBuilder builder;
  builder["indentation"] = "";
  return Json::writeString(builder, j);
}

std::shared_ptr<DownloadTask> decodeTask(const std::string &id, const std::string &payload) {
  Json::CharReaderBuilder builder;
  auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
  Json::Value j;
  if (!reader->parse(payload.data(), payload.data() + payload.size(), &j, nullptr) || !j.isObject())
    throw std::runtime_error("下载任务记录格式不正确");
  auto t = std::make_shared<DownloadTask>();
  t->taskId = id;
  t->artifactId = j["artifactId"].asString();
  if (!t->artifactId.empty() && t->artifactId != id) throw std::runtime_error("录像产物 ID 不正确");
  t->fileName = j["fileName"].asString();
  // Only server-generated file basenames can reach download or cleanup paths.
  if (t->fileName.empty() || fs::path(t->fileName).filename() != t->fileName ||
      fs::path(t->fileName).extension() != ".mp4" ||
      t->fileName.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
    throw std::runtime_error("下载任务产物名称不正确");
  const auto status = j["status"].asString();
  if (status == "QUEUED") t->status = TaskStatus::kQueued;
  else if (status == "RUNNING") t->status = TaskStatus::kRunning;
  else if (status == "COMPLETED") t->status = TaskStatus::kCompleted;
  else if (status == "FAILED") t->status = TaskStatus::kFailed;
  else if (status == "CANCELED") t->status = TaskStatus::kCanceled;
  else if (status == "INTERRUPTED") t->status = TaskStatus::kInterrupted;
  else throw std::runtime_error("下载任务状态不正确");
  t->ip = j["ip"].asString(); t->port = j["port"].asInt(); t->channel = j["channel"].asInt();
  t->mode = j["mode"].asString(); t->streamType = j["streamType"].asInt();
  t->startTime = j["startTime"].asString(); t->endTime = j["endTime"].asString();
  t->progress = j["progress"].asInt(); t->downloadedBytes = j["bytes"].asUInt64();
  t->stage = j["stage"].asString(); t->error = j["error"].asString();
  t->deviceSerial = j["deviceSerial"].asString();
  t->createdMs = j["created"].asInt64(); t->startedMs = j["started"].asInt64();
  t->finishedMs = j["finished"].asInt64();
  t->mediaFirstOsd = j["firstOsd"].asString(); t->mediaLastOsd = j["lastOsd"].asString();
  t->mediaErrorCode = j["mediaErrorCode"].asString(); t->mediaErrorStatus = j["mediaErrorStatus"].asInt();
  t->mediaDurationMs = j["duration"].asInt64(); t->mediaElapsedMs = j["elapsed"].asInt64();
  t->mediaFrames = j["frames"].asUInt64(); t->mediaWidth = j["width"].asUInt();
  t->mediaHeight = j["height"].asUInt();
  return t;
}
}

using nvr_state::encodeTask;
using nvr_state::decodeTask;

void TaskRegistry::persistLocked(const DownloadTask &task, TaskStatus status) {
  if (status == TaskStatus::kCompleted) {
    const auto catalog = artifacts();
    if (!catalog) throw std::runtime_error("录像产物目录不可用");
    catalog->save(task, encodeTask(task, status));
  } else if (const auto store = std::atomic_load(&store_)) {
    store->apply({{"download", task.taskId, encodeTask(task, status)}});
  }
}

bool TaskRegistry::start(const AppConfig &cfg, std::shared_ptr<JobStore> store) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (!stopping_) return true;  // 已在运行
  outputDir_ = cfg.outputDir;
  taskTtlSeconds_ = cfg.taskTtlSeconds;
  taskHistoryMax_ = static_cast<size_t>(cfg.taskHistoryMax);

  std::atomic_store(&store_, store);
  auto catalog=std::make_shared<ArtifactCatalog>(store, outputDir_, ArtifactCatalog::retentionSeconds, taskHistoryMax_);
  std::atomic_store(&artifacts_,catalog);
  if (store) {
    tasks_.clear();
    std::vector<JobStore::Change> recovery;
    std::vector<std::string> partials;
    for (const auto &[id, payload] : store->read("download")) {
      auto task = decodeTask(id, payload);
      if (!taskTerminal(task->status.load())) {
        task->status = TaskStatus::kInterrupted;
        task->stage = "已中断";
        task->error = "服务已重启，任务未自动重跑";
        task->finishedMs = timeutil::nowMs();
        recovery.push_back({"download", id, encodeTask(*task, TaskStatus::kInterrupted)});
        partials.push_back(task->fileName);
      }
      // Completed tasks written before the catalog was enabled have no matching
      // credential proof. Keep their file reachable, but do not reuse it by request.
      if (task->status.load()==TaskStatus::kCompleted && task->artifactId.empty()
          && task->finishedMs>timeutil::nowMs()-1000LL*ArtifactCatalog::retentionSeconds) {
        const auto path=fs::path(outputDir_)/task->fileName;
        std::error_code ec;
        if (fs::is_regular_file(fs::symlink_status(path,ec)) &&
            fs::file_size(path,ec)==task->downloadedBytes.load() && !ec && task->downloadedBytes>0) {
          task->artifactId=id;
          catalog->save(*task,encodeTask(*task,TaskStatus::kCompleted));
        }
      }
      tasks_.emplace(id, std::move(task));
    }
    store->apply(recovery);
    for (const auto &name : partials) {
      std::error_code ignored;
      fs::remove(fs::path(outputDir_) / (name + ".part"), ignored);
    }
  }

  // 启动扫描: 清理上次运行遗留的超期产物(现存任务文件名为保护名单)
  std::set<std::string> protectedNames;
  for (auto &[id, t] : tasks_) {
    protectedNames.insert(t->fileName);
    protectedNames.insert(t->fileName + ".part");
  }
  catalog->sweep();
  catalog->protect(protectedNames);
  cleanOrphanFiles(outputDir_, ArtifactCatalog::retentionSeconds, protectedNames,
      [](const std::string &error) { LOG_WARN << error; });

  try {
    cleaner_ = std::thread([this] { cleanerLoop(); });
  } catch (const std::exception &e) {
    LOG_ERROR << "任务清理线程创建失败: " << e.what();
    return false;
  }
  stopping_ = false;
  return true;
}

void TaskRegistry::stop() {
  {
    std::lock_guard<std::mutex> lk(mtx_);
    if (stopping_) {
      if (!cleaner_.joinable()) {
        std::atomic_store(&artifacts_, std::shared_ptr<ArtifactCatalog>{});
        std::atomic_store(&store_, std::shared_ptr<JobStore>{});
      }
      return;
    }
    stopping_ = true;
    cv_.notify_all();
  }
  if (cleaner_.joinable()) cleaner_.join();
  std::atomic_store(&artifacts_, std::shared_ptr<ArtifactCatalog>{});
  std::atomic_store(&store_, std::shared_ptr<JobStore>{});
}

void TaskRegistry::add(const std::shared_ptr<DownloadTask> &task) {
  std::lock_guard<std::mutex> lk(mtx_);
  tasks_[task->taskId] = task;
}

bool TaskRegistry::tryAdd(const std::shared_ptr<DownloadTask> &task, size_t limit) {
  std::lock_guard<std::mutex> lk(mtx_);
  size_t active = 0;
  for (auto &[id, t] : tasks_) {
    if (!taskTerminal(t->status.load())) ++active;
  }
  if (active >= limit) return false;
  persistLocked(*task, TaskStatus::kQueued);  // 未发布对象，无其他线程可见。
  tasks_[task->taskId] = task;
  return true;
}

std::shared_ptr<DownloadTask> TaskRegistry::get(const std::string &taskId) {
  std::lock_guard<std::mutex> lk(mtx_);
  auto it = tasks_.find(taskId);
  if (it != tasks_.end()) return it->second;
  const auto catalog=artifacts();
  return catalog ? catalog->taskFor(taskId) : nullptr;
}

std::vector<std::shared_ptr<DownloadTask>> TaskRegistry::recent(size_t limit) {
  std::vector<std::shared_ptr<DownloadTask>> result;
  {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto &[id, task] : tasks_) result.push_back(task);
  }
  std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {
    if (a->createdMs != b->createdMs) return a->createdMs > b->createdMs;
    return a->taskId < b->taskId;
  });
  if (result.size() > limit) result.resize(limit);
  return result;
}

size_t TaskRegistry::activeCount() {
  std::lock_guard<std::mutex> lk(mtx_);
  size_t n = 0;
  for (auto &[id, t] : tasks_) {
    if (!taskTerminal(t->status.load())) ++n;
  }
  return n;
}

void TaskRegistry::forEach(
    const std::function<void(const std::shared_ptr<DownloadTask> &)> &fn) {
  std::lock_guard<std::mutex> lk(mtx_);
  for (auto &[id, t] : tasks_) fn(t);
}

void TaskRegistry::cleanerLoop() {
  while (true) {
    std::vector<std::string> eraseIds;
    std::set<std::string> protectedNames;
    {
      std::unique_lock<std::mutex> lk(mtx_);
      cv_.wait_for(lk, std::chrono::seconds(30), [this] { return stopping_; });
      if (stopping_) return;

      const int64_t now = timeutil::nowMs();
      const int64_t ttlMs = taskTtlSeconds_ * 1000;
      for (auto &[id, t] : tasks_) {
        if (!taskTerminal(t->status.load())) continue;
        int64_t finishedMs = 0;
        {
          std::lock_guard<std::mutex> tlk(t->mtx);
          finishedMs = t->finishedMs;
        }
        if (finishedMs > 0 && now - finishedMs > ttlMs) {
          eraseIds.push_back(id);
        }
      }
      // 超量清理: 终态记录超过 taskHistoryMax 时, 淘汰最旧的终态任务
      std::vector<std::pair<int64_t, std::string>> terminalOrdered;  // (finishedMs, id)
      for (auto &[id, t] : tasks_) {
        if (!taskTerminal(t->status.load())) continue;
        std::lock_guard<std::mutex> tlk(t->mtx);
        terminalOrdered.emplace_back(t->finishedMs, id);
      }
      if (terminalOrdered.size() > taskHistoryMax_) {
        std::sort(terminalOrdered.begin(), terminalOrdered.end());
        const size_t excess = terminalOrdered.size() - taskHistoryMax_;
        for (size_t i = 0; i < excess; ++i) {
          if (std::find(eraseIds.begin(), eraseIds.end(), terminalOrdered[i].second) ==
              eraseIds.end()) {
            eraseIds.push_back(terminalOrdered[i].second);
          }
        }
      }
      for (const auto &id : eraseIds) {
        try {
          if (const auto store = std::atomic_load(&store_)) store->apply({{"download", id, std::nullopt}});
          tasks_.erase(id);
        } catch (const std::exception &e) {
          LOG_ERROR << "删除过期任务记录失败，将重试: " << e.what();
        }
      }
      for (const auto &[id, t] : tasks_) if (!taskTerminal(t->status.load())) {
        protectedNames.insert(t->fileName);
        protectedNames.insert(t->fileName + ".part");
      }
    }
    if (const auto catalog=artifacts()) {
      try { catalog->sweep(); } catch (const std::exception &e) {
        LOG_ERROR << "录像产物清理失败，将重试: " << e.what();
      }
      catalog->protect(protectedNames);
    }
    cleanOrphanFiles(outputDir_, ArtifactCatalog::retentionSeconds, protectedNames,
        [](const std::string &error) { LOG_WARN << error; });
  }
}
