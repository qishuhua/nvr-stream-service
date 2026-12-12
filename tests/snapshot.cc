// Replace device calls with deterministic SDK responses; no network/device access.
#include "controller/HealthController.h"
#include "controller/RecordSearchController.h"
#include "controller/SnapshotController.h"
#include <future>
#include <iostream>
#include <cstring>
#include <cstdlib>
#include <stdexcept>

namespace {
thread_local DWORD fakeError = 0;
std::atomic<int> mode{0}, calls{0};
}
extern "C" LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO, LPNET_DVR_DEVICEINFO_V40) {
  if (mode == 3) { fakeError = 1; return -1; }
  return 1;
}
extern "C" BOOL NET_DVR_Logout_V30(LONG) { return TRUE; }
extern "C" DWORD NET_DVR_GetLastError() { return fakeError; }
extern "C" LONG NET_DVR_FindFile_V30(LONG, LPNET_DVR_FILECOND) { return 10; }
extern "C" LONG NET_DVR_FindNextFile_V30(LONG, LPNET_DVR_FINDDATA_V30) { return NET_DVR_NOMOREFILE; }
extern "C" BOOL NET_DVR_FindClose_V30(LONG) { return TRUE; }
extern "C" BOOL NET_DVR_CaptureJPEGPicture_NEW(LONG, LONG channel,
    LPNET_DVR_JPEGPARA params, char *buffer, DWORD size, LPDWORD returned) {
  ++calls;
  if (channel != 33 || params->wPicSize != (mode == 5 ? 3 : 0xff) || params->wPicQuality != (mode == 5 ? 2 : 0)) {
    fakeError = 17; return FALSE;
  }
  if (mode == 1 || (mode == 0 && size < 2 * 1024 * 1024) || (mode == 6 && size < 32 * 1024 * 1024)) {
    fakeError = NET_DVR_NOENOUGH_BUF; return FALSE;
  }
  if (mode == 2) { fakeError = 23; return FALSE; }
  const char bytes[] = {'\xff', '\xd8', '\0', '\xff', '\xd9'};
  std::memcpy(buffer, bytes, sizeof(bytes));
  *returned = mode == 4 ? size + 1 : sizeof(bytes);
  return TRUE;
}

int main() {
  SnapshotController snapshotController;
  RecordSearchController searchController;
  HealthController healthController;
  SnapshotService::Config config;
  config.maxQueued = 4;
  if (!SnapshotController::start(config)) return 9;
  auto request = [&](const std::string &body) {
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Post);
    req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    req->setBody(body);
    auto result = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
    auto future = result->get_future();
    snapshotController.snapshot(req, [result](const drogon::HttpResponsePtr &r) { result->set_value(r); });
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
      throw std::runtime_error("callback timeout");
    auto response = future.get();
    return response;
  };
  const std::string body = R"({"ip":"127.0.0.1","username":"test","channel":33})";
  for (const auto &bad : {"{}", "[]", "bad", R"({"ip":"x","username":"u","channel":1.5})",
       R"({"ip":"x","username":"u","channel":33,"port":65536})",
       R"({"ip":"x","username":"u","channel":4294967297})"}) {
    if (request(bad)->statusCode() != 400) return 1;
  }
  auto success = request(body);
  char jpeg[8]{};
  if (success->statusCode() != 200 || !success->streamCallback() ||
      success->streamCallback()(jpeg, sizeof(jpeg)) != 5 ||
      static_cast<unsigned char>(jpeg[0]) != 0xff || jpeg[2] != 0 || calls != 2 ||
      success->contentTypeString().find("image/jpeg") == std::string::npos ||
      success->getHeader("cache-control") != "no-store" ||
      success->getHeader("content-disposition").find("snapshot_ch33_") == std::string::npos) return 2;
  if (success->streamCallback()(jpeg, sizeof(jpeg)) != 0) return 13;
  success->streamCallback()(nullptr, 0);
  mode = 5;
  if (request(R"({"ip":"127.0.0.1","username":"test","channel":33,"jpeg_quality":2,"picture_size":3,"timeout_ms":10000})")->statusCode() != 200) return 14;
  if (request(R"({"ip":"127.0.0.1","username":"test","channel":33,"jpeg_quality":3})")->statusCode() != 400) return 15;
  mode = 1; calls = 0;
  if (request(body)->statusCode() != 502 || calls != 5) return 3;
  mode = 2;
  auto failure = request(body);
  if (failure->statusCode() != 502 || (*failure->getJsonObject())["data"]["sdkError"].asUInt() != 23) return 4;
  mode = 3;
  if (request(R"({"ip":"127.0.0.1","username":"new-user","channel":33})")->statusCode() != 502) return 5;
  mode = 4;
  if (request(body)->statusCode() != 502) return 6;
  SnapshotController::stop();
  drogon::HttpResponsePtr health;
  healthController.health(drogon::HttpRequest::newHttpRequest(), [&](const auto &response) { health = response; });
  const auto &stats = (*health->getJsonObject())["data"]["snapshots"];
  if (stats["workers"].asUInt64() != 0 || stats["queued"].asUInt64() != 0 ||
      stats["succeeded"].asUInt64() != 2 || stats["accepted"].asUInt64() != 6) return 13;
  if (request(body)->statusCode() != 503) return 7;
  mode = 6; calls = 0;
  NvrClient largeClient("127.0.0.1", 8000, "test", "");
  std::string largeError, largeJpeg; unsigned int sdkError = 0;
  if (!largeClient.login(largeError) || !largeClient.captureJpeg(33, largeJpeg, sdkError, largeError, {}, 0, 255, 64ULL * 1024 * 1024) || calls != 6) return 16;
  if (!RecordSearchController::start(2, 4)) return 10;
  mode = 0;
  auto searchReq = drogon::HttpRequest::newHttpRequest();
  searchReq->setContentTypeCode(drogon::CT_APPLICATION_JSON);
  searchReq->setBody(R"({"ip":"127.0.0.1","username":"test","channel":33,"startTime":"2026-10-01 01:00:00","endTime":"2026-10-01 01:01:00"})");
  auto search = [&] {
    std::promise<drogon::HttpResponsePtr> promise;
    auto future = promise.get_future();
    searchController.searchRecords(searchReq, [&](const auto &response) { promise.set_value(response); });
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready) std::abort();
    return future.get();
  };
  auto searchResult = search();
  if (searchResult->statusCode() != 200 || (*searchResult->getJsonObject())["data"]["count"].asUInt() != 0) return 11;
  RecordSearchController::stop();
  if (search()->statusCode() != 503) return 12;
  std::cout << "PASS: validation, binary response, bounded buffer retries, SDK failures, shutdown\n";
}
