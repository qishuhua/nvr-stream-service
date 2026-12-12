#include "../../Management.h"
#include "plan/manager.hpp"
#include "plan/operations.hpp"
#include "download/recording_download.hpp"
#include <fcntl.h>
#include <unistd.h>
#include "common/BoundedThreadPool.h"
#include "controller/DownloadController.h"
#include "controller/RecordSearchController.h"

#include <drogon/drogon.h>
#include "common/TimeUtils.h"
#include "task/TaskManager.h"
#include <map>
#include <optional>
#include <filesystem>

namespace {
using namespace hkmedia;
using namespace hkmedia::plan;
using Req=drogon::HttpRequestPtr;
using Callback=std::function<void(const drogon::HttpResponsePtr&)>;
drogon::HttpResponsePtr error(int code,const char* key,const char* message) {
    Json::Value body;
    body["error"]["code"]=key;
    body["error"]["message"]=message;
    auto out=drogon::HttpResponse::newHttpJsonResponse(body);
    out->setStatusCode(static_cast<drogon::HttpStatusCode>(code));
    out->addHeader("Cache-Control","no-store");
    return out;
}

struct Management {
    Config cfg;
    HttpRoutes routes;
    std::unique_ptr<Manager> plans;
    BoundedThreadPool http;
    explicit Management(std::shared_ptr<JobStore> store) {
        plans=std::make_unique<Manager>(routes,
            [this](const json& body){return parse_request(body,cfg);},
            [this](const CaptureRequest& req){return capture_one(req,cfg);},
            [this](const CaptureRequest& req,const std::vector<int64_t>& pts,
                     const HistoryCapture::Emit& emit,const std::function<bool()>& cancel){
                LoginSession s(req.host,req.port,req.username,req.password,req.endpoint());
                HistoryCapture(s,req,cfg).run_batch(pts,emit,cancel);
            },inspect_device,
            [this](const CaptureRequest& c,bool historical,int64_t start,int duration,const std::filesystem::path& output,
                   const std::function<bool()>& canceled) {
                auto stop=canceled;
                DownloadRequest req;
                req.host=c.host;req.port=c.port;req.channel=c.channel;req.username=c.username;req.password=c.password;
                req.stream_type=c.stream_type;req.live_seconds=historical?0:duration;
                req.start_ms=historical?start:0;req.end_ms=historical?start+1000LL*duration:0;
                if(historical){req.start_time=ms_to_nvr_time(req.start_ms);req.end_time=ms_to_nvr_time(req.end_ms);}
                req.clip_seconds=duration;
                req.max_es_bytes=512u*1024u*1024u;
                req.timeout_ms=(historical?2*duration:duration)*1000+20000;
                req.scratch_dir=output.parent_path().string();
                LoginSession session(req.host,req.port,req.username,req.password,req.endpoint());
                const int fd=::open(output.c_str(),O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
                if(fd<0)throw CaptureError(507,"storage_failed","创建计划录像文件失败");
                std::FILE* fp=::fdopen(fd,"w+b");
                if(!fp){::close(fd);throw CaptureError(507,"storage_failed","打开计划录像文件失败");}
                struct File { std::FILE* f; ~File(){if(f)std::fclose(f);} } file{fp};
                req.output=fp;
                RecordingDownload capture(session,req,cfg);
                capture.set_continue_check([&]{return !stop();});
                auto result=capture.run();
                const auto status=std::fclose(fp);file.f=nullptr;
                if(status||!result.mp4_bytes)throw CaptureError(507,"storage_failed","写入录像文件失败");
                return result;
            }, std::move(store));
        if(!http.start(4,24)) throw std::runtime_error("管理接口线程池启动失败");
    }
    ~Management() { http.stop(); plans.reset(); }

};
std::unique_ptr<Management> management;

using ClipKey=std::pair<std::string,std::string>;
std::optional<ClipKey> clip_key(const std::string &start,const std::string &end) {
    NET_DVR_TIME a{},b{};
    if(!timeutil::parseDvrTime(start,a)||!timeutil::parseDvrTime(end,b))return std::nullopt;
    return ClipKey{timeutil::compactDvrTime(a),timeutil::compactDvrTime(b)};
}

void attach_local_copies(const std::shared_ptr<DownloadTask> &connection,const drogon::HttpResponsePtr &response,
                         const Callback &reply) {
    if(response->statusCode()!=drogon::k200OK){reply(response);return;}
    const auto obj=response->getJsonObject();
    if(!obj||!(*obj)["data"]["files"].isArray()){reply(response);return;}
    auto catalog=TaskManager::instance().artifacts();
    if(!catalog){reply(response);return;}
    std::map<ClipKey,Json::Value> index;
    try {
        for(const auto &entry:catalog->matching(*connection)) {
            const auto &file=*entry->task;
            if(auto key=clip_key(file.startTime,file.endTime)) {
                Json::Value copy;
                copy["id"]=file.artifactId;copy["fileName"]=file.fileName;
                copy["mode"]=file.mode;copy["stream_type"]=file.streamType;
                copy["bytes"]=Json::UInt64(file.downloadedBytes.load());
                index[*key].append(std::move(copy));
            }
        }
    } catch(const std::exception &) {reply(response);return;}
    auto result=*obj;
    for(auto &row:result["data"]["files"]) {
        if(auto key=clip_key(row["startTime"].asString(),row["endTime"].asString())) {
            const auto it=index.find(*key);
            if(it!=index.end()) row["localArtifacts"]=it->second;
        }
    }
    reply(drogon::HttpResponse::newHttpJsonResponse(result));
}

void dispatch(const Req& req,Callback&& cb) {
    auto* app=management.get();
    if(!app) { cb(error(503,"service_unavailable","管理服务不可用"));return; }
    const auto& site=req->getHeader("Sec-Fetch-Site");
    if(site=="cross-site" || (req->method()!=drogon::Get && site=="same-site")) {
        cb(error(403,"cross_site","不允许跨站请求管理接口"));return;
    }
    if(req->body().size()>64*1024) {cb(error(413,"too_large","请求体超过上限"));return;}
    auto path=req->path();
    if(path.rfind("/nvr/",0)==0) path.erase(0,4);
    // Saved device operations reuse the original recording controllers.
    static const std::regex saved_recording(R"(^/manage/devices/([0-9]+-[0-9]+)(?:/channels/([0-9]{1,4}))?/(records/search|download)$)");
    std::smatch match;
    if(req->method()==drogon::Post && std::regex_match(path,match,saved_recording)) {
        try {
            auto device=app->plans->device(match[1].str());
            if(device.value("brand","hikvision")!="hikvision"){
                cb(error(400,"unsupported","录像功能仅支持海康设备"));return;
            }
            const auto parsed=req->getJsonObject();
            if(!parsed || !parsed->isObject()) {cb(error(400,"invalid_json","请求必须为 JSON 对象"));return;}
            Json::Value input;
            for(const auto* field:{"channel","startTime","endTime","stream_type"}) if(parsed->isMember(field))
                input[field]=(*parsed)[field];
            if(match[2].matched) {
                const auto channel=std::stoi(match[2].str());
                if(channel<1||channel>1024) {
                    cb(error(400,"invalid_channel","通道号必须在 1–1024 之间"));return;
                }
                if(input.isMember("channel") && (!input["channel"].isInt()||input["channel"].asInt()!=channel)) {
                    cb(error(400,"channel_mismatch","请求中的通道与 URL 不一致"));return;
                }
                input["channel"]=channel;
            }
            if(!input.isMember("channel")) {
                cb(error(400,"channel_required","请选择设备返回的通道"));return;
            }
            input["ip"]=device.at("host").get<std::string>();
            input["port"]=device.at("port").get<int>();
            input["username"]=device.at("username").get<std::string>();
            input["password"]=device.at("password").get<std::string>();
            auto message=drogon::HttpRequest::newHttpJsonRequest(input);
            if(match[3].str()=="download") {
                message->setPath("/nvr/download");
                DownloadController().createTask(message,std::move(cb));
            } else {
                message->setPath("/nvr/records/search");
                if(!match[2].matched) RecordSearchController().searchRecords(message,std::move(cb));
                else {
                    auto connection=std::make_shared<DownloadTask>();
                    connection->ip=input["ip"].asString();connection->port=input["port"].asInt();
                    connection->username=input["username"].asString();connection->password=input["password"].asString();
                    connection->channel=input["channel"].asInt();
                    RecordSearchController().searchRecords(message,[connection,cb=std::move(cb)](
                        const drogon::HttpResponsePtr &response){attach_local_copies(connection,response,cb);});
                }
            }
        } catch(const CaptureError& e){cb(error(e.http_status,e.code.c_str(),e.what()));}
          catch(const std::exception&){cb(error(500,"internal","录像请求失败"));}
        return;
    }
    HttpRequest converted;
    converted.method=req->methodString();
    converted.body.assign(req->body());
    for(const auto* key:{"Content-Type","Sec-Fetch-Site"})converted.headers.emplace(key,req->getHeader(key));
    if(const auto it=req->getParameters().find("limit");it!=req->getParameters().end())
        converted.query.emplace("limit",it->second);
    auto shared=std::make_shared<Callback>(std::move(cb));
    if(!app->http.submit([app,path=std::move(path),converted=std::move(converted),shared]() mutable {
        try {
            auto result=app->routes.dispatch(path,std::move(converted));
            auto response=result.local_file.empty()?drogon::HttpResponse::newHttpResponse():
                drogon::HttpResponse::newFileResponse(result.local_file,std::filesystem::path(result.local_file).filename().string());
            if(!result.local_file.empty() && response->statusCode()!=200) {
                (*shared)(error(404,"not_found","本地录像已清理"));return;
            }
            response->setStatusCode(static_cast<drogon::HttpStatusCode>(result.status));
            for(const auto& [k,v]:result.headers)response->addHeader(k,v);
            if(result.local_file.empty()) response->setBody(std::move(result.body));
            (*shared)(response);
        } catch(const std::exception&) {(*shared)(error(500,"internal","管理请求失败"));}
    })) (*shared)(error(503,"queue_full","管理接口繁忙，请稍后重试"));
}
}

void startManagement(std::shared_ptr<JobStore> store) {
    management=std::make_unique<Management>(std::move(store));
    auto& app=drogon::app();
    app.registerHandlerViaRegex(R"(^/(?:nvr/)?manage(?:/.*)?$)", [](const Req& req,Callback&& cb){dispatch(req,std::move(cb));},
        {drogon::Get,drogon::Post,drogon::Put,drogon::Delete});
}
void stopManagement(){management.reset();}
