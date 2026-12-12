#pragma once
#include "plan/http_routes.hpp"
#include "common/JobStore.h"
#include <nlohmann/json.hpp>
#include <functional>
#include <filesystem>
#include "model/download_types.hpp"
#include "capture/history_capture.hpp"
namespace hkmedia::plan {
using Json = nlohmann::json;
using Parser = std::function<CaptureRequest(const Json&)>;
using Capture = std::function<CaptureResult(const CaptureRequest&)>;
using Playback = std::function<void(const CaptureRequest&,const std::vector<int64_t>&,
                                    const HistoryCapture::Emit&,const std::function<bool()>&)>;
using Video = std::function<DownloadResult(const CaptureRequest&,bool,int64_t,int,const std::filesystem::path&,const std::function<bool()>&)>;
using Discover = std::function<Json(const CaptureRequest&,bool describe)>;
class Manager {
public:
    Manager(HttpRoutes&, Parser, Capture, Playback, Discover, Video, std::shared_ptr<JobStore>);
    Json device(const std::string& id);
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace hkmedia::plan
