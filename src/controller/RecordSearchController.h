#pragma once

#include <drogon/drogon.h>

#include <functional>

// 录像查询 HTTP 接口(不下载)
//
//   POST /records/search  查询时间段内的录像文件列表
//
// 使用独立有界 FIFO 线程池, 与下载、抓图互不占用工作线程;
// 线程池实例由本类持有, start/stop 供 main 在启动/退出时调用。
class RecordSearchController : public drogon::HttpController<RecordSearchController> {
 public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(RecordSearchController::searchRecords, "/nvr/records/search", drogon::Post);
  ADD_METHOD_TO(RecordSearchController::searchRecords, "/records/search", drogon::Post);
  METHOD_LIST_END

  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  // 启动/停止查询线程池(workers: 线程数, maxQueued: 等待队列上限, 不含执行中)
  static bool start(int workers, int maxQueued);
  static void stop();

  void searchRecords(const drogon::HttpRequestPtr &req, Callback &&cb);
};
