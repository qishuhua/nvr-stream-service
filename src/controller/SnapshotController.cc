#include "controller/SnapshotController.h"

#include "common/ApiResponse.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace {

// 抓图服务实例: 固定工作线程 + 设备公平调度, 由 main 启动/停止
SnapshotService snapshotService;

}  // namespace

bool SnapshotController::start(const SnapshotService::Config &config) {
  return snapshotService.start(config);
}

void SnapshotController::stop() {
  snapshotService.stop();
}

SnapshotService::Stats SnapshotController::stats() {
  return snapshotService.stats();
}

// POST /snapshots: 只接受 JSON，连接信息与录像接口一致，无时间参数。
void SnapshotController::snapshot(const drogon::HttpRequestPtr &req, Callback &&cb) {
  const auto j = req->getJsonObject();
  if (!j || !j->isObject()) {
    cb(api::fail(400, "请求体必须是 JSON 对象"));
    return;
  }
  auto validString = [&](const char *key, size_t limit, bool required) {
    const auto &v = (*j)[key];
    if (v.isNull()) return !required;
    if (!v.isString()) return false;
    const auto s = v.asString();
    return (!required || !s.empty()) && s.size() < limit &&
           s.find('\0') == std::string::npos;
  };
  if (!validString("ip", NET_DVR_DEV_ADDRESS_MAX_LEN, true) ||
      !validString("username", NET_DVR_LOGIN_USERNAME_MAX_LEN, true) ||
      !validString("password", NET_DVR_LOGIN_PASSWD_MAX_LEN, false)) {
    cb(api::fail(400, "ip、username 必须为非空字符串，连接字段不得超长或包含空字符"));
    return;
  }
  const auto &portValue = (*j)["port"];
  const auto &channelValue = (*j)["channel"];
  if ((!portValue.isNull() && (!portValue.isInt() || portValue.asInt() < 1 || portValue.asInt() > 65535)) ||
      !channelValue.isInt() || channelValue.asInt() < 1) {
    cb(api::fail(400, "port 必须为 1-65535 的整数，channel 必须为正整数"));
    return;
  }
  auto option = [&](const char *key, int fallback, int min, int max, int &value) {
    const auto &v = (*j)[key];
    if (v.isNull()) { value = fallback; return true; }
    if (!v.isInt() || v.asInt() < min || v.asInt() > max) return false;
    value = v.asInt(); return true;
  };
  int quality, pictureSize, timeoutMs;
  if (!option("jpeg_quality", 0, 0, 2, quality) || !option("picture_size", 255, 0, 255, pictureSize) ||
      !option("timeout_ms", 0, 1000, 60000, timeoutMs)) {
    cb(api::fail(400, "jpeg_quality、picture_size 或 timeout_ms 无效")); return;
  }
  const int port = portValue.isNull() ? 8000 : portValue.asInt();
  const int channel = channelValue.asInt();
  const std::string ip = (*j)["ip"].asString();
  const std::string username = (*j)["username"].asString();
  const std::string password = (*j)["password"].isNull() ? "" : (*j)["password"].asString();
  const auto started = std::chrono::steady_clock::now();
  try {
    const bool accepted = snapshotService.submit({ip, username, password, port, channel,
      [channel, cb, started](SnapshotService::Result result) {
      drogon::HttpResponsePtr response;
        if (result.status != 200) {
          Json::Value data;
          data["sdkError"] = result.sdkError;
          response = api::fail(result.status, result.error, data);
          if (result.status == 503) response->addHeader("Retry-After", "1");
        } else {
          struct Stream {
            std::shared_ptr<SnapshotService::Result> image;
            size_t offset = 0;
          };
          const size_t length = result.jpeg.size();
          auto stream = std::make_shared<Stream>();
          stream->image = std::make_shared<SnapshotService::Result>(std::move(result));
          response = drogon::HttpResponse::newStreamResponse([stream](char *out, size_t capacity) -> size_t {
            if (!out) { stream->image.reset(); return 0; }
            if (!stream->image) return 0;
            const auto &jpeg = stream->image->jpeg;
            const size_t count = std::min(capacity, jpeg.size() - stream->offset);
            std::memcpy(out, jpeg.data() + stream->offset, count);
            stream->offset += count;
            return count;
          });
          response->addHeader("Content-Length", std::to_string(length));
          response->setContentTypeString("image/jpeg");
          response->addHeader("X-Capture-Mode", "realtime");
          response->addHeader("X-Capture-Elapsed-Ms", std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()));
          response->addHeader("Content-Disposition", "attachment; filename=\"snapshot_ch" +
              std::to_string(channel) + "_" + std::to_string(
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch()).count()) + ".jpg\"");
        }
      response->addHeader("Cache-Control", "no-store");
      cb(response);
    }, quality, pictureSize, timeoutMs});
    if (!accepted) {
      auto response = api::fail(503, "抓图等待队列已满或服务正在关闭，请稍后重试");
      response->addHeader("Retry-After", "1");
      response->addHeader("Cache-Control", "no-store");
      cb(response);
    }
  } catch (const std::exception &) {
    cb(api::fail(503, "无法启动抓图，请稍后重试"));
  }
}
