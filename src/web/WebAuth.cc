#include "web/WebAuth.h"
#include <drogon/drogon.h>
#include <filesystem>
#include <string_view>

void configureWebResponses(const std::string &webRoot) {
  const auto dashboard = std::filesystem::absolute(webRoot) / "dashboard";
  auto &app = drogon::app();
  // Only the explicitly mapped page and assets are public.
  app.setImplicitPageEnable(false).setFileTypes({});
  app.registerSyncAdvice([dashboard](const drogon::HttpRequestPtr &req) -> drogon::HttpResponsePtr {
    if (req->method() != drogon::Get) return nullptr;
    std::string_view path = req->path();
    if (path == "/nvr") return drogon::HttpResponse::newRedirectionResponse("/nvr/");
    if (path.compare(0, 5, "/nvr/") == 0) path.remove_prefix(4);
    if (path == "/")
      return drogon::HttpResponse::newFileResponse((dashboard / "index.html").string());
    if (path == "/assets/dashboard.css" || path == "/assets/dashboard.js" ||
        path == "/assets/time-picker.js" || path == "/assets/downloads.js" ||
        path == "/assets/range-picker.js")
      return drogon::HttpResponse::newFileResponse((dashboard / path.substr(8)).string());
    return nullptr;
  });
  app.registerPreSendingAdvice([](const drogon::HttpRequestPtr &, const drogon::HttpResponsePtr &response) {
    response->addHeader("Cache-Control", "no-store");
  });
}
