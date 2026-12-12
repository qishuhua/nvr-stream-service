#pragma once

// HTTP 接口层公共代码: 请求参数解析(JSON 优先, 兼容表单/URL 参数)与任务 JSON 序列化。
// 供 DownloadController / RecordSearchController 及回归测试共用。

#include <drogon/drogon.h>

#include <charconv>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <string>

#include "common/PublicPath.h"
#include "common/TimeUtils.h"
#include "task/DownloadTask.h"

namespace nvr {

// ---- 请求参数提取: JSON body 优先, 其次表单/URL 参数 ----

inline std::string pickString(const drogon::HttpRequestPtr &req,
                              const Json::Value *j,
                              std::initializer_list<const char *> keys) {
  if (j && j->isObject()) {
    for (const char *k : keys) {
      if (j->isMember(k) && (*j)[k].isString()) return (*j)[k].asString();
    }
  }
  for (const char *k : keys) {
    const std::string v = req->getParameter(k);
    if (!v.empty()) return v;
  }
  return "";
}

inline int64_t pickInt(const drogon::HttpRequestPtr &req,
                       const Json::Value *j,
                       std::initializer_list<const char *> keys,
                       int64_t def) {
  constexpr auto invalid = std::numeric_limits<int64_t>::min();
  auto parse = [=](const std::string &text) -> int64_t {
    int64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size()
               ? value : invalid;
  };
  if (j && j->isObject()) {
    for (const char *k : keys) {
      if (j->isMember(k)) {
        const Json::Value &v = (*j)[k];
        if ((v.type() == Json::intValue || v.type() == Json::uintValue) && v.isInt64())
          return v.asInt64();
        if (v.isString()) return parse(v.asString());
        return invalid;
      }
    }
  }
  for (const char *k : keys) {
    const auto &params = req->getParameters();
    auto it = params.find(k);
    if (it != params.end()) return parse(it->second);
  }
  return def;
}

struct DownloadReq {
  bool valid = false;
  std::string error;
  std::string ip;
  std::string username;
  std::string password;
  std::string startTime;
  std::string endTime;
  std::string mode = "mp4";
  int port = 8000;
  int channel = 1;
  int streamType = 0;
  int mediaTimeoutMs = 0;
  int waitSeconds = 300;  // 仅 sync 接口使用
};

inline DownloadReq parseDownloadReq(const drogon::HttpRequestPtr &req, bool sync) {
  DownloadReq r;
  const auto json = req->getJsonObject();
  const Json::Value *j = json ? json.get() : nullptr;

  r.ip = pickString(req, j, {"ip", "nvrIp", "deviceIp"});
  const auto port = pickInt(req, j, {"port", "nvrPort", "sdkPort"}, 8000);
  r.username = pickString(req, j, {"username", "userName", "user"});
  r.password = pickString(req, j, {"password", "pwd"});
  const auto channel = pickInt(req, j, {"channel", "channelNo"}, 1);
  r.startTime = pickString(req, j, {"startTime", "start_time", "beginTime"});
  r.endTime = pickString(req, j, {"endTime", "end_time", "stopTime"});
  if (j && j->isMember("mode") && (!(*j)["mode"].isString() || (*j)["mode"].asString().empty())) {
    r.error = "mode 必须为 native 或 mp4"; return r;
  }
  const auto mode = pickString(req, j, {"mode"});
  if (!mode.empty()) r.mode = mode;
  const auto stream = pickInt(req, j, {"stream_type", "streamType"}, 0);
  const auto mediaTimeout = pickInt(req, j, {"timeout_ms"}, 0);
  const auto wait = sync ? pickInt(req, j, {"timeoutSeconds", "waitSeconds", "timeout"}, 300) : 300;
  if (j && j->isMember("timeout_ms") && mediaTimeout == 0) { r.error = "timeout_ms 必须为 1000-14400000"; return r; }
  if (port < 1 || port > 65535 || channel < 1 || channel > std::numeric_limits<int>::max() ||
      wait < 1 || wait > 3600 || stream < 0 || stream > 2 ||
      (mediaTimeout != 0 && (mediaTimeout < 1000 || mediaTimeout > 14400000))) {
    r.error = "port/channel/timeoutSeconds 必须为范围内的整数";
    return r;
  }
  r.port = static_cast<int>(port);
  r.channel = static_cast<int>(channel);
  r.waitSeconds = static_cast<int>(wait);
  r.streamType = static_cast<int>(stream);
  r.mediaTimeoutMs = static_cast<int>(mediaTimeout);

  if (r.ip.empty()) {
    r.error = "缺少参数: ip";
    return r;
  }
  if (r.port < 1 || r.port > 65535) {
    r.error = "参数 port 无效(1-65535), 默认 8000";
    return r;
  }
  if (r.username.empty()) {
    r.error = "缺少参数: username";
    return r;
  }
  if (r.channel < 1) {
    r.error = "参数 channel 无效(>=1)";
    return r;
  }
  NET_DVR_TIME st{}, et{};
  if (!timeutil::parseDvrTime(r.startTime, st)) {
    r.error = "参数 startTime 无效, 支持: 2026-09-28 10:00:00 / 20260928100000";
    return r;
  }
  if (!timeutil::parseDvrTime(r.endTime, et)) {
    r.error = "参数 endTime 无效, 支持: 2026-09-28 10:30:00 / 20260928103000";
    return r;
  }
  if (timeutil::dvrTimeToUnix(st) >= timeutil::dvrTimeToUnix(et)) {
    r.error = "startTime 必须早于 endTime";
    return r;
  }
  if (sync && (r.waitSeconds < 1 || r.waitSeconds > 3600)) {
    r.error = "参数 timeoutSeconds 取值范围 1-3600";
    return r;
  }
  r.valid = true;
  return r;
}

// 任务详情 JSON(不回显密码)
inline Json::Value taskToJson(const std::shared_ptr<DownloadTask> &t, const std::string &prefix, bool prefixed = false) {
  Json::Value v;
  v["taskId"] = t->taskId;
  v["status"] = taskStatusName(t->status.load());
  v["mode"] = t->mode;
  if (t->mode == "mp4") v["stream_type"] = t->streamType;
  v["progress"] = t->progress.load();
  v["downloadedBytes"] = static_cast<Json::Int64>(t->downloadedBytes.load());
  v["ip"] = t->ip;
  v["port"] = t->port;
  v["channel"] = t->channel;
  v["startTime"] = t->startTime;
  v["endTime"] = t->endTime;
  {
    std::lock_guard<std::mutex> lk(t->mtx);
    v["stage"] = t->stage;
    v["error"] = t->error;
    v["fileName"] = t->fileName;
    if (!t->artifactId.empty()) v["artifactId"] = t->artifactId;
    v["deviceSerial"] = t->deviceSerial;
    if (!t->mediaErrorCode.empty()) { v["mediaErrorCode"] = t->mediaErrorCode; v["mediaErrorStatus"] = t->mediaErrorStatus; }
    if (!t->mediaFirstOsd.empty()) {
      auto &m = v["media"]; m["firstOsd"] = t->mediaFirstOsd; m["lastOsd"] = t->mediaLastOsd;
      m["durationMs"] = Json::Int64(t->mediaDurationMs); m["elapsedMs"] = Json::Int64(t->mediaElapsedMs);
      m["frames"] = Json::UInt64(t->mediaFrames); m["width"] = t->mediaWidth; m["height"] = t->mediaHeight;
    }
    v["createdAt"] = timeutil::msToDatetime(t->createdMs);
    v["startedAt"] = timeutil::msToDatetime(t->startedMs);
    v["finishedAt"] = timeutil::msToDatetime(t->finishedMs);
  }
  if (t->status.load() == TaskStatus::kCompleted) {
    v["fileUrl"] = (prefixed ? "/nvr/download/" + t->taskId + "/file" : publicPath(prefix, "/download/" + t->taskId + "/file"));
  }
  return v;
}

}  // namespace nvr
