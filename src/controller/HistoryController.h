#pragma once
#include <drogon/drogon.h>
#include <functional>

class HistoryController : public drogon::HttpController<HistoryController> {
 public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(HistoryController::capture, "/nvr/snapshots/history", drogon::Post);
  ADD_METHOD_TO(HistoryController::capture, "/snapshots/history", drogon::Post);
  METHOD_LIST_END
  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;
  static bool start();
  static void stop();
  void capture(const drogon::HttpRequestPtr &request, Callback &&callback);
};
