#pragma once

#include <drogon/drogon.h>

#include <functional>

// 健康检查 HTTP 接口(无需登录, 供容器健康检查使用)
//
//   GET /health  汇总 SDK 状态、活跃下载数、抓图服务运行指标
class HealthController : public drogon::HttpController<HealthController> {
 public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(HealthController::health, "/nvr/health", drogon::Get);
  ADD_METHOD_TO(HealthController::health, "/health", drogon::Get);
  METHOD_LIST_END

  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  void health(const drogon::HttpRequestPtr &req, Callback &&cb);
};
