// Exercise actual task JSON serialization without contacting an NVR or SDK.
#include "controller/RequestParsers.h"
#include <iostream>

int main() {
  auto task = std::make_shared<DownloadTask>();
  task->taskId = "prefix-test";
  task->status = TaskStatus::kCompleted;
  for (const std::string prefix : {"", "/nvr", "//evil.example", "/nvr/../other", "/nvr, /other", "/nvr\r\nInjected: yes"}) {
    const auto expected = prefix == "/nvr" ? "/nvr/download/prefix-test/file" : "/download/prefix-test/file";
    if (nvr::taskToJson(task, prefix)["fileUrl"].asString() != expected) return 1;
    const auto expectedPrefixed = "/nvr/download/prefix-test/file";
    if (nvr::taskToJson(task, prefix, true)["fileUrl"].asString() != expectedPrefixed) return 7;
    if (nvr::publicPath(prefix, "/") != (prefix == "/nvr" ? "/nvr/" : "/")) return 2;
  }
  task->mode = "mp4"; task->streamType = 2;
  task->mediaFirstOsd = "2026-11-19T10:00:00"; task->mediaLastOsd = "2026-11-19T10:01:00";
  task->mediaDurationMs = 60000; task->mediaFrames = 1500;
  const auto media = nvr::taskToJson(task, "");
  if (media["stream_type"].asInt() != 2 || media["media"]["durationMs"].asInt64() != 60000 || media["media"]["frames"].asUInt64() != 1500) return 4;
  auto request = drogon::HttpRequest::newHttpRequest();
  request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
  request->setBody(R"({"ip":"127.0.0.1","username":"test","startTime":"2026-11-19 10:00:00","endTime":"2026-11-19 10:01:00","mode":"mp4","stream_type":2,"timeout_ms":3000})");
  const auto parsed = nvr::parseDownloadReq(request, false);
  if (!parsed.valid || parsed.mode != "mp4" || parsed.streamType != 2 || parsed.mediaTimeoutMs != 3000) return 5;
  auto defaultRequest = drogon::HttpRequest::newHttpRequest();
  defaultRequest->setContentTypeCode(drogon::CT_APPLICATION_JSON);
  defaultRequest->setBody(R"({"ip":"127.0.0.1","username":"test","startTime":"2026-11-19 10:00:00","endTime":"2026-11-19 12:00:00"})");
  if (nvr::parseDownloadReq(defaultRequest, false).mode != "mp4") return 6;
  task->status = TaskStatus::kRunning;
  if (nvr::taskToJson(task, "/nvr").isMember("fileUrl")) return 3;
  std::cout << "PASS: direct/proxy fileUrl, cookie scope, invalid prefixes, unfinished task\n";
}
