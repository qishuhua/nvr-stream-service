#pragma once

#include <drogon/drogon.h>

#include <functional>

#include "snapshot/SnapshotService.h"

// 实时抓图 HTTP 接口与抓图服务生命周期
//
//   POST /snapshots  抓取当前画面, 直接流式返回单张 JPEG, 不落盘
//
// 请求体(JSON)字段: ip / username 必填, port 默认 8000, password 可省略, channel 必填。
// SnapshotService 实例由本类持有, start/stop 供 main 在启动/退出时调用。
class SnapshotController : public drogon::HttpController<SnapshotController> {
 public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(SnapshotController::snapshot, "/nvr/snapshots", drogon::Post);
  ADD_METHOD_TO(SnapshotController::snapshot, "/snapshots", drogon::Post);
  METHOD_LIST_END

  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  // 启动/停止抓图服务(有界工作线程池 + 按设备公平调度)
  static bool start(const SnapshotService::Config &config);
  static void stop();
  // 供 /health 聚合展示运行指标
  static SnapshotService::Stats stats();

  void snapshot(const drogon::HttpRequestPtr &req, Callback &&cb);
};
