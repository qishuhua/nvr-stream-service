#include "controller/RecordSearchController.h"

#include "common/ApiResponse.h"
#include "common/BoundedThreadPool.h"
#include "common/TimeUtils.h"
#include "controller/RequestParsers.h"
#include "sdk/NvrClient.h"

#include <vector>

namespace {

// 录像查询线程池: 与下载、抓图隔离，慢设备不会占用 HTTP 线程
BoundedThreadPool recordSearchPool;

}  // namespace

bool RecordSearchController::start(int workers, int maxQueued) {
  return recordSearchPool.start(workers, maxQueued);
}

void RecordSearchController::stop() {
  recordSearchPool.stop();
}

// POST /records/search
void RecordSearchController::searchRecords(const drogon::HttpRequestPtr &req, Callback &&cb) {
  const nvr::DownloadReq r = nvr::parseDownloadReq(req, false);
  if (!r.valid) {
    cb(api::fail(400, r.error));
    return;
  }
  try {
    const bool accepted = recordSearchPool.submit([r, cb]() {
      drogon::HttpResponsePtr response;
      try {
        response = [&]() -> drogon::HttpResponsePtr {
          NvrClient client(r.ip, r.port, r.username, r.password);
          std::string err;
          if (!client.login(err)) return api::fail(502, err);
          NET_DVR_TIME st{}, et{};
          timeutil::parseDvrTime(r.startTime, st);
          timeutil::parseDvrTime(r.endTime, et);
          std::vector<RecordFileInfo> files;
          if (!client.findRecordFiles(r.channel, st, et, files, err))
            return api::fail(502, err);
          Json::Value d;
          d["count"] = static_cast<Json::UInt64>(files.size());
          Json::Int64 total = 0;
          Json::Value arr(Json::arrayValue);
          for (const auto &f : files) {
            Json::Value j;
            j["fileName"] = f.fileName;
            j["startTime"] = timeutil::formatDvrTime(f.startTime);
            j["endTime"] = timeutil::formatDvrTime(f.stopTime);
            j["fileSize"] = static_cast<Json::UInt64>(f.fileSize);
            arr.append(j);
            total += f.fileSize;
          }
          d["files"] = arr;
          d["totalBytes"] = total;
          return api::ok(d);
        }();
      } catch (const std::exception &) {
        response = api::fail(500, "录像查询处理异常，请稍后重试");
      }
      cb(response);
    });
    if (!accepted) {
      auto response = api::fail(503, "录像查询等待队列已满或服务正在关闭");
      response->addHeader("Retry-After", "1");
      cb(response);
    }
  } catch (const std::exception &) {
    cb(api::fail(503, "无法提交录像查询，请稍后重试"));
  }
}
