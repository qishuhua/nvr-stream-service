#include "controller/DownloadController.h"

#include "common/ApiResponse.h"
#include "common/PublicPath.h"
#include "controller/RequestParsers.h"
#include "task/TaskManager.h"

#include <mutex>

using nvr::DownloadReq;
using nvr::parseDownloadReq;
using nvr::taskToJson;

namespace {
bool prefixedRoute(const drogon::HttpRequestPtr &req) { return req->path().rfind("/nvr/", 0) == 0; }
Json::Value taskView(const std::shared_ptr<DownloadTask> &task, const std::string &prefix, bool prefixed) {
  auto j=taskToJson(task,prefix,prefixed);
  if (j.isMember("artifactId")) {
    auto catalog=TaskManager::instance().artifacts();
    j["artifactAvailable"]=catalog && catalog->taskFor(j["artifactId"].asString())!=nullptr;
  }
  return j;
}
Json::Value artifactView(const std::shared_ptr<DownloadTask> &task) {
  auto j=taskToJson(task,"",true);
  j["fileUrl"]="/nvr/artifacts/"+j["artifactId"].asString()+"/file";
  j["artifactAvailable"]=true;
  return j;
}
drogon::HttpResponsePtr fileResponse(const std::string &id, bool reused=false) {
  auto catalog=TaskManager::instance().artifacts();
  auto lease=catalog ? catalog->acquire(id) : nullptr;
  if (!lease) return {};
  auto task=lease->task();
  const auto length=lease->remaining();
  auto response=drogon::HttpResponse::newStreamResponse(
      [lease=std::move(lease)](char *buffer,size_t size) mutable -> size_t {
        if (!buffer) { lease.reset(); return 0; }
        return lease ? lease->read(buffer,size) : 0;
      });
  response->addHeader("Content-Length",std::to_string(length));
  response->addHeader("Content-Disposition","attachment; filename=\""+task->fileName+"\"");
  response->setContentTypeString("video/mp4");
  response->addHeader("X-Artifact-Id",task->artifactId);
  if (reused) response->addHeader("X-Artifact-Reused","true");
  if (task->mode == "mp4" && !task->mediaFirstOsd.empty()) {
    response->addHeader("X-Download-First-Osd", task->mediaFirstOsd);
    response->addHeader("X-Download-Last-Osd", task->mediaLastOsd);
    response->addHeader("X-Download-Duration-Ms", std::to_string(task->mediaDurationMs));
    response->addHeader("X-Download-Frames", std::to_string(task->mediaFrames));
    response->addHeader("X-Download-Elapsed-Ms", std::to_string(task->mediaElapsedMs));
    if (task->mediaWidth && task->mediaHeight)
      response->addHeader("X-Download-Resolution", std::to_string(task->mediaWidth) + "x" + std::to_string(task->mediaHeight));
  }
  return response;
}
}


// POST /download
void DownloadController::createTask(const drogon::HttpRequestPtr &req, Callback &&cb) {
  const DownloadReq r = parseDownloadReq(req, false);
  if (!r.valid) {
    cb(api::fail(400, r.error));
    return;
  }
  auto res = TaskManager::instance().submit(r.ip, r.port, r.username, r.password,
                                            r.channel, r.startTime, r.endTime, r.mode, r.streamType, r.mediaTimeoutMs);
  if (!res.task) {
    cb(api::fail(res.httpStatus, res.error));
    return;
  }
  Json::Value data = taskView(res.task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req));
  if (res.reused) data["reused"] = true;  // 已有落盘产物
  if (res.duplicate) data["duplicate"] = true;  // 合并进行中的任务
  cb(api::ok(data));
}

// GET /nvr/download
void DownloadController::listTasks(const drogon::HttpRequestPtr &req, Callback &&cb) {
  Json::Value list(Json::arrayValue);
  const auto prefix = nvr::publicPrefix(req->getHeader("X-Forwarded-Prefix"));
  for (const auto &task : TaskManager::instance().recent(50))
    list.append(taskView(task, prefix, prefixedRoute(req)));
  cb(api::ok(list));
}

// POST /download/sync
// HTTP 保持等待，完成通知直接回传文件；超时返回任务信息，可继续轮询。
void DownloadController::createTaskSync(const drogon::HttpRequestPtr &req, Callback &&cb) {
  const DownloadReq r = parseDownloadReq(req, true);
  if (!r.valid) {
    cb(api::fail(400, r.error));
    return;
  }
  auto res = TaskManager::instance().submit(r.ip, r.port, r.username, r.password,
                                            r.channel, r.startTime, r.endTime, r.mode, r.streamType, r.mediaTimeoutMs);
  if (!res.task) {
    cb(api::fail(res.httpStatus, res.error));
    return;
  }
  // 共享通知线程负责终态/截止时间，无每请求线程；持有任务避免清理竞争。
  TaskManager::instance().waitTerminalAsync(res.task, r.waitSeconds * 1000,
    [task = res.task, reused=res.reused, prefix = nvr::publicPrefix(req->getHeader("X-Forwarded-Prefix")), prefixed = prefixedRoute(req), cb = std::move(cb)](TaskManager::WaitResult result) {
    if (result == TaskManager::WaitResult::kStopped) {
      cb(api::fail(503, "服务正在关闭", taskToJson(task, prefix, prefixed)));
      return;
    }
    const auto st = task->status.load();
    if (st == TaskStatus::kCompleted) {
      std::string artifactId;
      {
        std::lock_guard<std::mutex> guard(task->mtx);
        artifactId=task->artifactId;
      }
      if (auto response=fileResponse(artifactId,reused)) cb(response);
      else cb(api::fail(410, "产物文件已被清理", taskView(task, prefix, prefixed)));
      return;
    }
    if (st == TaskStatus::kQueued || st == TaskStatus::kRunning) {
      Json::Value d = taskToJson(task, prefix, prefixed);
      d["timedOut"] = true;
      cb(api::fail(202, "等待超时, 任务仍在执行, 可通过 taskId 轮询任务状态", d));
      return;
    }
    const std::string msg = st == TaskStatus::kCanceled
                                ? "任务已取消"
                                : ("下载失败: " + [&task] {
                                    std::lock_guard<std::mutex> lk(task->mtx);
                                    return task->error;
                                  }());
    cb(api::fail(500, msg, taskToJson(task, prefix, prefixed)));
  });
}

// GET /download/{taskId}
void DownloadController::getTask(const drogon::HttpRequestPtr &req, Callback &&cb,
                                 const std::string &taskId) {
  auto task = TaskManager::instance().get(taskId);
  if (!task) {
    cb(api::fail(404, "任务不存在"));
    return;
  }
  cb(api::ok(taskView(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req))));
}

// DELETE /download/{taskId}
void DownloadController::cancelTask(const drogon::HttpRequestPtr &req, Callback &&cb,
                                    const std::string &taskId) {
  auto &mgr = TaskManager::instance();
  // 先持有 shared_ptr, 防止取消与清理线程之间任务对象被回收
  auto task = mgr.get(taskId);
  if (!task) {
    cb(api::fail(404, "任务不存在"));
    return;
  }
  switch (mgr.cancel(taskId)) {
    case TaskManager::CancelResult::kNotFound: {
      cb(api::fail(404, "任务不存在"));
      return;
    }
    case TaskManager::CancelResult::kCanceled: {
      cb(api::ok(taskView(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req))));
      return;
    }
    case TaskManager::CancelResult::kCancelRequested: {
      Json::Value d = taskToJson(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req));
      d["cancelRequested"] = true;
      cb(api::ok(d));
      return;
    }
    case TaskManager::CancelResult::kStorageUnavailable: {
      cb(api::fail(503, "任务数据库暂不可用"));
      return;
    }
    case TaskManager::CancelResult::kAlreadyFinished: {
      cb(api::fail(409, "任务已结束, 无法取消", taskToJson(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req))));
      return;
    }
  }
  cb(api::fail(500, "未知错误"));
}

// GET /download/{taskId}/file
void DownloadController::downloadFile(const drogon::HttpRequestPtr &req, Callback &&cb,
                                      const std::string &taskId) {
  auto task = TaskManager::instance().get(taskId);
  if (!task) {
    cb(api::fail(404, "任务不存在"));
    return;
  }
  if (task->status.load() != TaskStatus::kCompleted) {
    cb(api::fail(409, "任务未完成, 当前状态: " + std::string(taskStatusName(task->status.load())),
                 taskToJson(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req))));
    return;
  }
  std::string artifactId;
  {
    std::lock_guard<std::mutex> guard(task->mtx);
    artifactId=task->artifactId;
  }
  if (auto response=fileResponse(artifactId)) cb(response);
  else cb(api::fail(410, "产物文件不存在或已被清理", taskView(task, req->getHeader("X-Forwarded-Prefix"), prefixedRoute(req))));
}

void DownloadController::listArtifacts(const drogon::HttpRequestPtr &req, Callback &&cb) {
  const auto limit=nvr::pickInt(req,nullptr,{"limit"},50);
  const auto offset=nvr::pickInt(req,nullptr,{"offset"},0);
  if(limit<1 || limit>200 || offset<0 || offset>1000000) {
    cb(api::fail(400,"limit 取值 1–200，offset 取值 0–1000000"));
    return;
  }
  Json::Value rows(Json::arrayValue);
  if (auto catalog=TaskManager::instance().artifacts())
    for (const auto &entry:catalog->list(static_cast<size_t>(limit),static_cast<size_t>(offset))) {
      auto row=artifactView(entry->task);
      row["expiresAt"]=timeutil::msToDatetime(entry->expiresMs);
      rows.append(std::move(row));
    }
  cb(api::ok(rows));
}

void DownloadController::getArtifact(const drogon::HttpRequestPtr &, Callback &&cb, const std::string &id) {
  auto catalog=TaskManager::instance().artifacts();
  int64_t expiresMs=0;
  auto task=catalog ? catalog->taskFor(id,&expiresMs) : nullptr;
  if (task) {
    auto row=artifactView(task);
    row["expiresAt"]=timeutil::msToDatetime(expiresMs);
    cb(api::ok(row));
  } else cb(api::fail(404,"录像文件不存在或已被清理"));
}

void DownloadController::artifactFile(const drogon::HttpRequestPtr &, Callback &&cb, const std::string &id) {
  if (auto response=fileResponse(id)) cb(response);
  else cb(api::fail(404,"录像文件不存在或已被清理"));
}

void DownloadController::deleteArtifact(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &id) {
  const auto &site=req->getHeader("Sec-Fetch-Site");
  if (site=="cross-site" || site=="same-site") {
    cb(api::fail(403,"不允许跨站删除文件"));
    return;
  }
  try {
    auto catalog=TaskManager::instance().artifacts();
    if (!catalog) { cb(api::fail(503,"录像产物目录暂不可用")); return; }
    // Idempotent. Existing readers hold a lease; new downloads are rejected immediately.
    catalog->remove(id);
    auto response=drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    cb(response);
  } catch (const std::exception &) {
    cb(api::fail(503,"暂时无法清理录像文件，请重试"));
  }
}
