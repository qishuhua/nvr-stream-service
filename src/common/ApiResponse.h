#pragma once

#include <cstdint>
#include <string>

// 统一 JSON 响应: {"code":0,"msg":"ok","data":{...}}, code!=0 表示业务失败
namespace api {

inline drogon::HttpResponsePtr ok(const Json::Value &data = Json::Value()) {
  Json::Value body;
  body["code"] = 0;
  body["msg"] = "ok";
  if (!data.isNull()) body["data"] = data;
  return drogon::HttpResponse::newHttpJsonResponse(body);
}

// 失败响应: HTTP 状态码与业务 code 均使用 status, 可携带 data(如任务详情)
inline drogon::HttpResponsePtr fail(int status,
                                    const std::string &msg,
                                    const Json::Value &data = Json::Value()) {
  Json::Value body;
  body["code"] = status;
  body["msg"] = msg;
  if (!data.isNull()) body["data"] = data;
  auto resp = drogon::HttpResponse::newHttpJsonResponse(body);
  resp->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
  return resp;
}

}  // namespace api
