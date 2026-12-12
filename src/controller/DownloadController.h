#pragma once

#include <drogon/drogon.h>

#include <functional>
#include <string>

// 录像下载任务 HTTP 接口
//
//   POST   /download               提交异步下载任务, 立即返回 taskId
//   POST   /download/sync          同步下载, 等待完成直接回传文件
//   GET    /download/{taskId}      查询任务状态与进度
//   DELETE /download/{taskId}      取消任务
//   GET    /download/{taskId}/file 下载已完成的产物文件
//
// 请求体(JSON 或表单)字段:
//   ip / port(默认8000) / username / password / channel /
//   startTime / endTime(格式见 TimeUtils), sync 接口额外支持 timeoutSeconds
class DownloadController : public drogon::HttpController<DownloadController> {
 public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(DownloadController::createTask, "/nvr/download", drogon::Post);
  ADD_METHOD_TO(DownloadController::listTasks, "/nvr/download", drogon::Get);
  ADD_METHOD_TO(DownloadController::createTask, "/download", drogon::Post);
  ADD_METHOD_TO(DownloadController::createTaskSync, "/nvr/download/sync", drogon::Post);
  ADD_METHOD_TO(DownloadController::createTaskSync, "/download/sync", drogon::Post);
  ADD_METHOD_TO(DownloadController::getTask, "/nvr/download/{taskId}", drogon::Get);
  ADD_METHOD_TO(DownloadController::getTask, "/download/{taskId}", drogon::Get);
  ADD_METHOD_TO(DownloadController::cancelTask, "/nvr/download/{taskId}", drogon::Delete);
  ADD_METHOD_TO(DownloadController::cancelTask, "/download/{taskId}", drogon::Delete);
  ADD_METHOD_TO(DownloadController::downloadFile, "/nvr/download/{taskId}/file", drogon::Get);
  ADD_METHOD_TO(DownloadController::downloadFile, "/download/{taskId}/file", drogon::Get);
  ADD_METHOD_TO(DownloadController::listArtifacts, "/nvr/artifacts", drogon::Get);
  ADD_METHOD_TO(DownloadController::getArtifact, "/nvr/artifacts/{id}", drogon::Get);
  ADD_METHOD_TO(DownloadController::artifactFile, "/nvr/artifacts/{id}/file", drogon::Get);
  ADD_METHOD_TO(DownloadController::deleteArtifact, "/nvr/artifacts/{id}", drogon::Delete);
  METHOD_LIST_END

  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  void createTask(const drogon::HttpRequestPtr &req, Callback &&cb);
  void listArtifacts(const drogon::HttpRequestPtr &req, Callback &&cb);
  void getArtifact(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &id);
  void artifactFile(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &id);
  void deleteArtifact(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &id);
  void listTasks(const drogon::HttpRequestPtr &req, Callback &&cb);
  void createTaskSync(const drogon::HttpRequestPtr &req, Callback &&cb);
  void getTask(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &taskId);
  void cancelTask(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &taskId);
  void downloadFile(const drogon::HttpRequestPtr &req, Callback &&cb, const std::string &taskId);
};
