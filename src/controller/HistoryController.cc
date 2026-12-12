#include "controller/HistoryController.h"
#include "common/ApiResponse.h"
#include "common/BoundedThreadPool.h"
#include "MediaBridge.h"
#include "HCNetSDK.h"
#include <exception>

namespace {
BoundedThreadPool pool;
}
bool HistoryController::start() { return pool.start(2, 16); }
void HistoryController::stop() { pool.stop(); }
void HistoryController::capture(const drogon::HttpRequestPtr &request, Callback &&callback) {
  const auto body = request->getJsonObject();
  if (!body || !body->isObject()) { callback(api::fail(400, "请求体必须是 JSON 对象")); return; }
  auto validString = [&](const char *key, size_t limit, bool required) {
    const auto &v = (*body)[key];
    if (v.isNull()) return !required;
    if (!v.isString()) return false;
    const auto s = v.asString();
    return (!required || !s.empty()) && s.size() < limit && s.find('\0') == std::string::npos;
  };
  if (!validString("ip", NET_DVR_DEV_ADDRESS_MAX_LEN, true) ||
      !validString("username", NET_DVR_LOGIN_USERNAME_MAX_LEN, true) ||
      !validString("password", NET_DVR_LOGIN_PASSWD_MAX_LEN, false) ||
      !validString("time", 40, true)) {
    callback(api::fail(400, "设备参数或时间无效")); return;
  }
  auto integer = [&](const char *key, int fallback, int minimum, int maximum, int &value) {
    const auto &v = (*body)[key];
    if (v.isNull()) { value = fallback; return true; }
    if (!v.isInt() || v.asInt() < minimum || v.asInt() > maximum) return false;
    value = v.asInt(); return true;
  };
  MediaCaptureRequest input;
  if (!integer("port", 8000, 1, 65535, input.port) ||
      !integer("channel", 1, 1, 1024, input.channel) ||
      !integer("stream_type", 0, 0, 2, input.streamType) ||
      !integer("timeout_ms", 15000, 1000, 60000, input.timeoutMs) ||
      !integer("jpeg_quality", 1, 0, 2, input.jpegQuality)) {
    callback(api::fail(400, "数值参数无效")); return;
  }
  input.host = (*body)["ip"].asString();
  input.username = (*body)["username"].asString();
  input.password = (*body)["password"].isNull() ? "" : (*body)["password"].asString();
  input.time = (*body)["time"].asString();
  if (!pool.submit([input, callback] {
    try {
      auto result = captureHistory(input);
      if (result.status != 200) {
        Json::Value data; data["errorCode"] = result.code;
        callback(api::fail(result.status, result.message, data)); return;
      }
      auto response = drogon::HttpResponse::newHttpResponse();
      response->setContentTypeString("image/jpeg");
      response->setBody(std::string(reinterpret_cast<const char *>(result.jpeg.data()), result.jpeg.size()));
      response->addHeader("X-Capture-Mode", "history");
      response->addHeader("X-Capture-Osd-Time", result.osd);
      response->addHeader("X-Capture-Frame-No", std::to_string(result.frame));
      response->addHeader("X-Capture-Resolution", std::to_string(result.width) + "x" + std::to_string(result.height));
      response->addHeader("X-Capture-Elapsed-Ms", std::to_string(result.elapsedMs));
      callback(response);
    } catch (const std::exception &) { callback(api::fail(500, "历史截图处理异常")); }
  })) { auto response = api::fail(503, "历史截图队列已满或服务正在关闭"); response->addHeader("Retry-After", "1"); callback(response); }
}
