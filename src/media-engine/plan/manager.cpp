#include "plan/manager.hpp"
#include "plan/storage.hpp"
#include "plan/timing.hpp"
#include "common/error.hpp"
#include "common/app_log.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <deque>
#include <fcntl.h>
#include <unistd.h>

namespace hkmedia::plan {
namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
constexpr size_t max_records = 200, max_jpeg = 16 * 1024 * 1024;
constexpr uint64_t max_video_disk=4ULL*1024*1024*1024;
constexpr size_t max_video_clips=64;
constexpr size_t max_pending = 32, max_channels = 256, max_targets_per_run = 1200;
constexpr int64_t max_run_ms = 30 * 60 * 1000;
const std::string id_pattern = "([0-9]+-[0-9]+)";
int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string stamp(int64_t ms) { return ms_to_nvr_time(ms).iso_text(); }
std::string new_id() {
    static std::atomic<uint64_t> seq{0};
    return std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
        "-" + std::to_string(seq.fetch_add(1));
}
[[noreturn]] void invalid(const std::string& msg) { throw CaptureError(400,"invalid_param",msg); }
[[noreturn]] void missing(const std::string& msg) { throw CaptureError(404,"not_found",msg); }
std::string string_field(const Json& j,const char* key,size_t cap = 256) {
    auto s = j.value(key, std::string());
    if (s.size()>cap || std::any_of(s.begin(),s.end(),[](unsigned char c){return c<32 || c==127;}))
        invalid(std::string(key)+" 长度超限或含控制字符");
    return s;
}
int int_field(const Json& j,const char* key,int fallback,int lo,int hi) {
    if (!j.contains(key)) return fallback;
    if (!j[key].is_number_integer() || j[key]<lo || j[key]>hi)
        invalid(std::string(key)+" 超出允许范围");
    return j[key].get<int>();
}
bool supported_device(const Json& device) {
    const auto brand=device.find("brand");
    return device.is_object()&&(brand==device.end()||*brand=="hikvision");
}
void require_hikvision(const Json& device) {
    if(!supported_device(device))
        throw CaptureError(400,"unsupported_brand","此服务仅支持海康 HCNetSDK 设备");
}
Json clean_device(Json j) {
    j.erase("password");
    j["supported"]=supported_device(j);
    return j;
}
Json clean_storage(Json j) {
    j["has_secret"] = !j.value("secret_access_key",std::string()).empty();
    j["has_token"] = !j.value("session_token",std::string()).empty();
    j.erase("secret_access_key"); j.erase("session_token");
    return j;
}
void send(HttpResponse& res,const Json& j,int status=200) {
    res.status=status;
    res.set_content(j.dump(-1,' ',false,Json::error_handler_t::replace),"application/json; charset=utf-8");
}
Json object_body(const HttpRequest& r) {
    if (r.get_header_value("Content-Type").find("application/json") != 0)
        throw CaptureError(415,"content_type","请发送 application/json");
    auto j=Json::parse(r.body,nullptr,false);
    if(!j.is_object()) invalid("请求体必须为 JSON 对象");
    return j;
}
void write_atomic(const fs::path& file,const char* ptr,size_t len) {
    const auto tmp=file.string()+".tmp";
    int fd=::open(tmp.c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) throw std::runtime_error("无法写入计划数据目录");
    while(len) {
        const auto n=::write(fd,ptr,len);
        if(n<0 && errno==EINTR) continue;
        if(n<=0){::close(fd); ::unlink(tmp.c_str()); throw std::runtime_error("写入计划数据失败");}
        ptr+=n; len-=static_cast<size_t>(n);
    }
    const int synced=::fsync(fd);
    const int closed=::close(fd);
    if(synced!=0 || closed!=0 || ::rename(tmp.c_str(),file.c_str())!=0) {
        ::unlink(tmp.c_str());
        throw std::runtime_error("提交计划数据失败");
    }
}
std::string folder(std::string s) {
    for(char& c : s) if(c=='/'||c=='\\'||static_cast<unsigned char>(c)<32) c='_';
    if(s.empty()||s=="."||s=="..") return "_";
    return s;
}
LiveRule live_rule(const Json& j) {
    LiveRule r;
    const auto kind = j.value("kind",std::string("interval"));
    if(kind=="interval") {
        r.interval=int_field(j,"interval_seconds",300,10,86400);
        const auto a=string_field(j,"daily_start"), b=string_field(j,"daily_end");
        if(a.empty()!=b.empty()) invalid("每日生效时段必须填写开始和结束");
        if(!a.empty()){r.start=seconds_of_day(a);r.end=seconds_of_day(b);}
    } else if(kind=="daily") {
        const auto ts=j.value("times",Json::array());
        if(!ts.is_array()||ts.empty()||ts.size()>100) invalid("指定 1–100 个每日时刻");
        for(const auto& t:ts) r.times.push_back(seconds_of_day(t.get<std::string>()));
        std::sort(r.times.begin(),r.times.end());
        for(size_t i=1;i<r.times.size();++i)
            if(r.times[i]-r.times[i-1]<10) invalid("每日时刻至少相隔 10 秒");
    } else invalid("实时计划类型无效");
    r.first=string_field(j,"start_date"); r.last=string_field(j,"end_date");
    for(const auto& d:{r.first,r.last}) if(!d.empty()) parse_local(d+"T00:00:00");
    if(!r.first.empty()&&!r.last.empty()&&r.first>r.last) invalid("计划日期范围无效");
    return r;
}
std::vector<int64_t> points(const Json& j) {
    const auto kind=j.value("history_kind",std::string("interval"));
    std::vector<int64_t> out;
    if(kind=="interval") {
        out=history_points(parse_local(string_field(j,"history_start")),
                           parse_local(string_field(j,"history_end")),
                           int_field(j,"history_interval_seconds",60,1,86400));
    } else if(kind=="times") {
        const auto ts=j.value("history_times",Json::array());
        if(!ts.is_array()||ts.empty()||ts.size()>max_points) invalid("指定 1–300 个历史时间点");
        for(const auto& t:ts) out.push_back(parse_local(t.get<std::string>()));
        std::sort(out.begin(),out.end());
        out.erase(std::unique(out.begin(),out.end()),out.end());
        if(out.back()-out.front()>max_history_span) invalid("单个历史计划的跨度不能超过 24 小时");
    } else invalid("历史计划类型无效");
    // 历史时间以 NVR 时钟解释，本服务不把设备日历强制转换成北京时间。
    return out;
}
std::vector<int64_t> clip_points(const Json& p) {
    const auto start=parse_local(string_field(p,"history_start")),end=parse_local(string_field(p,"history_end"));
    const int64_t interval=1000LL*int_field(p,"history_interval_seconds",300,10,86400);
    const int64_t duration=1000LL*int_field(p,"duration_seconds",30,1,300);
    if(start%1000||end%1000||duration>interval||end-start<duration||end-start>max_history_span)
        invalid("视频按秒排程，时长不能大于间隔，历史范围须容纳完整片段并且不超过 24 小时");
    std::vector<int64_t> out;
    for(auto t=start;t<=end-duration;t+=interval) {
        if(out.size()==max_video_clips)invalid("每次最多保存 64 段视频，请缩短历史范围");
        out.push_back(t);
    }
    return out;
}
} // namespace

struct Manager::Impl {
    struct Work { Json plan, devices, storage; std::string run_id; int64_t scheduled_slot=-1; };
    Parser parse; Capture capture; Playback playback; Discover discover; Video video;
    std::shared_ptr<JobStore> store;
    fs::path root;
    Json db = {{"devices",Json::object()},{"plans",Json::object()},
               {"records",Json::array()},{"runs",Json::array()},{"storage",Json::object()}};
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Work> pending;
    std::set<std::string> active;
    struct Outcome { std::string run_id,status,finished,error; int ok,failed; };
    std::map<std::string,Outcome> completions;
    void flush_completions() {
        for(auto it=completions.begin();it!=completions.end();) {
            const auto& id=it->first;
            const auto& o=it->second;
            auto next=db;
            auto& p=next["plans"].at(id);
            p["status"]=o.status; p["last_run"]=o.finished;
            p["last_success"]=o.ok; p["last_failed"]=o.failed; p["last_error"]=o.error;
            if(auto* run=find_run(next,o.run_id)) {
                (*run)["status"]=o.status; (*run)["finished_at"]=o.finished; (*run)["error"]=o.error;
            }
            commit(std::move(next));
            active.erase(id);
            it=completions.erase(it);
        }
    }
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    bool curl_ready=false;

    Impl(Parser parser,Capture capt,Playback play,Discover disc,Video vid,std::shared_ptr<JobStore> db_store)
        :parse(std::move(parser)),capture(std::move(capt)),playback(std::move(play)),
         discover(std::move(disc)),video(std::move(vid)),store(std::move(db_store)),root(store->directory()) {
        fs::create_directories(root/"images");
        fs::create_directories(root/"videos");
        fs::permissions(root/"images",fs::perms::owner_all,fs::perm_options::replace);
        fs::permissions(root/"videos",fs::perms::owner_all,fs::perm_options::replace);
        auto loaded=db;
        const auto settings=store->read("plan_config");
        if(!settings.empty()) {
            const auto config=Json::parse(settings.at(0).second);
            for(const auto key:{"devices","plans","storage"}) loaded[key]=config.at(key);
            for(const auto& item:store->read("plan_record")) loaded["records"].push_back(Json::parse(item.second));
            for(const auto& item:store->read("plan_run")) loaded["runs"].push_back(Json::parse(item.second));
        } else if(const auto state=root/"state.json";fs::exists(state)) {
            std::ifstream in(state);
            loaded=Json::parse(in);
            loaded["runs"]=Json::array();
            fs::permissions(state,fs::perms::owner_read|fs::perms::owner_write,fs::perm_options::replace);
        }
        if(!loaded.at("devices").is_object()||!loaded.at("plans").is_object()||
           !loaded.at("records").is_array()||!loaded.at("storage").is_object()||!loaded.at("runs").is_array())
            throw std::runtime_error("计划数据格式无效");
        const std::regex stored_id(id_pattern);
        for(const auto& group:{"devices","plans"}) for(auto it=loaded[group].begin();it!=loaded[group].end();++it)
            if(!std::regex_match(it.key(),stored_id) || it.value().at("id")!=it.key())
                throw std::runtime_error("计划数据 ID 无效");
        for(const auto group:{"records","runs"}) for(const auto& r:loaded[group])
            if(!std::regex_match(r.at("id").get<std::string>(),stored_id))
                throw std::runtime_error("计划数据记录 ID 无效");

        if(!settings.empty()) db=loaded;
        for(auto& device:loaded["devices"]) device.erase("channel");
        const auto stopped_at=stamp(wall_ms()+beijing_ms);
        const char* restart_error="服务已重启，任务未自动重跑";
        for(auto& p:loaded["plans"]) if(p.value("status","")=="running"||p.value("status","")=="queued"){
            p["status"]="interrupted"; p["last_error"]=restart_error;
        }
        for(auto& run:loaded["runs"]) if(run.at("status")=="running"||run.at("status")=="queued"){
            run["status"]="interrupted"; run["finished_at"]=stopped_at; run["error"]=restart_error;
        }
        if(settings.empty()||loaded!=db) commit(std::move(loaded),settings.empty());
        std::set<std::string> retained;
        for(const auto& r:db["records"]) if(r.value("has_image",false)) retained.insert(r.at("id").get<std::string>()+".jpg");
        std::set<std::string> videos;
        for(const auto& r:db["records"]) if(r.value("has_video",false)) videos.insert(r.at("id").get<std::string>()+".mp4");
        for(const auto& f:fs::directory_iterator(root/"videos"))
            if(f.is_regular_file() && !videos.count(f.path().filename().string())) fs::remove(f.path());
        for(const auto& f:fs::directory_iterator(root))
            if(f.is_directory() && f.path().filename().string().rfind("work-",0)==0) fs::remove_all(f.path());
        for(const auto& f:fs::directory_iterator(root/"images"))
            if(f.is_regular_file() && !retained.count(f.path().filename().string())) fs::remove(f.path());
    }
    ~Impl() { stop.store(true); changed.notify_all(); for(auto& t:threads) t.join(); if(curl_ready)curl_global_cleanup(); }
    void start() {
        if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK) throw std::runtime_error("curl 初始化失败");
        curl_ready=true;
        threads.emplace_back([this]{ schedule(); });
        threads.emplace_back([this]{ worker(); });
        threads.emplace_back([this]{ worker(); });
    }
    static std::string payload(const Json& value) {
        return value.dump(-1,' ',false,Json::error_handler_t::replace);
    }
    static Json config_only(const Json& state) {
        return {{"devices",state.at("devices")},{"plans",state.at("plans")},{"storage",state.at("storage")}};
    }
    void commit(Json updated,bool initialize=false) {
        std::vector<JobStore::Change> changes;
        if(initialize || updated.at("devices")!=db.at("devices") ||
           updated.at("plans")!=db.at("plans") || updated.at("storage")!=db.at("storage"))
            changes.push_back({"plan_config","config",payload(config_only(updated))});
        auto diff=[&](const char* collection,const char* table){
            std::map<std::string,const Json*> before;
            for(const auto& row:db.at(collection)) before.emplace(row.at("id").get<std::string>(),&row);
            for(const auto& row:updated.at(collection)) {
                const auto id=row.at("id").get<std::string>();
                auto it=before.find(id);
                if(it==before.end()||row!=*it->second) changes.push_back({table,id,payload(row)});
                if(it!=before.end()) before.erase(it);
            }
            for(const auto& item:before) changes.push_back({table,item.first,std::nullopt});
        };
        diff("records","plan_record");
        diff("runs","plan_run");
        store->apply(changes);
        db.swap(updated);
    }
    static Json* find_run(Json& state,const std::string& id) {
        for(auto& run:state["runs"]) if(run.at("id")==id) return &run;
        return nullptr;
    }
    static const Json* find_run(const Json& state,const std::string& id) {
        for(const auto& run:state.at("runs")) if(run.at("id")==id) return &run;
        return nullptr;
    }
    static void prune_runs(Json& state) {
        auto& runs=state["runs"];
        while(runs.size()>max_records) {
            const auto terminal=std::find_if(runs.begin(),runs.end(),[](const auto& run){
                return run.at("status")!="queued" && run.at("status")!="running";
            });
            if(terminal==runs.end()) break;
            runs.erase(terminal);
        }
    }
    bool supported_plan(const Json& plan) const {
        for(const auto& target:plan.at("targets")) {
            const auto id=target.at("device_id").get<std::string>();
            const auto& devices=db.at("devices");
            const auto it=devices.find(id);
            if(it==devices.end()||!supported_device(*it)) return false;
        }
        return true;
    }
    void claim(const std::string& id,int64_t slot,bool automatic=false) {
        if(active.count(id)) throw CaptureError(409,"busy","计划已排队或执行中");
        if(pending.size()>=max_pending) throw CaptureError(429,"queue_full","计划执行队列已满");
        if(!supported_plan(db["plans"].at(id)))
            throw CaptureError(400,"unsupported_brand","请将计划中的设备更换为海康设备");
        Json next=db;
        auto& p=next["plans"].at(id);
        if(slot>=0) p["last_slot"]=slot;
        const auto rid=new_id();
        p["run_id"]=rid; p["status"]="queued"; p["last_error"]="";
        next["runs"].push_back({{"id",rid},{"plan_id",id},{"name",p.at("name")},
                                {"media_type",p.value("media_type","snapshot")},{"mode",p.at("mode")},
                                {"status","queued"},{"success",0},{"failed",0},
                                {"created_at",stamp(wall_ms()+beijing_ms)}});
        prune_runs(next);
        pending.push_back({p,next["devices"],next["storage"],rid,automatic?slot:-1});
        try { active.insert(id); commit(std::move(next)); }
        catch (...) { active.erase(id); pending.pop_back(); throw; }
        changed.notify_all();
    }
    void schedule() {
        std::unique_lock<std::mutex> l(mutex);
        while(!stop.load()) {
            try {
                flush_completions();
                const auto wall=wall_ms()+beijing_ms;
                std::vector<std::pair<std::string,int64_t>> due;
                for(auto it=db["plans"].begin();it!=db["plans"].end();++it) {
                    const auto& p=it.value();
                    if(!p.value("enabled",true)||!supported_plan(p)) continue;
                    const auto id=it.key();
                    if(p.value("mode","live")=="history") {
                        if(!active.count(id)&&p.value("status","idle")=="idle") due.emplace_back(id,-1);
                        continue;
                    }
                    const auto rule=live_rule(p);
                    auto slot=rule.slot(wall);
                    if(p.value("last_slot",int64_t(-1))==-1 && rule.eligible(wall) && slot<0)
                        slot=wall;
                    if(slot<0||slot<=p.value("last_slot",int64_t(-1))) continue;
                    // 在遍历结束后持久化领取或跳过的时间槽。
                    due.emplace_back(id,slot);
                }
                for(const auto& d:due) {
                    if(active.count(d.first)) {
                        auto next=db; next["plans"][d.first]["last_slot"]=d.second;
                        commit(std::move(next));
                    } else if(pending.size()<max_pending) claim(d.first,d.second,true);
                }
            } catch(const std::exception&) { log_warn("plans","调度失败，检查计划数据与可写目录"); }
            changed.wait_for(l,1s,[this]{return stop.load();});
        }
    }
    Json inspect(Json j) {
        j.erase("channel");  // Connection inspection does not require an already-known channel.
        j.erase("time");
        return discover(parse(j),true);
    }
    Json channel_list(Json j,bool describe=true) {
        j.erase("channel");j.erase("time");
        return discover(parse(j),describe).at("channels");
    }
    void add_record(Json record,const std::vector<uint8_t>& jpeg) {
        std::lock_guard<std::mutex> guard(mutex);
        auto next=db;
        auto& records=next["records"];
        const auto id=record.at("id").get<std::string>();
        record["has_image"]=!jpeg.empty() && jpeg.size()<=max_jpeg;
        const auto image=root/"images"/(id+".jpg");
        if(record["has_image"].get<bool>())
            write_atomic(image,reinterpret_cast<const char*>(jpeg.data()),jpeg.size());
        if(const auto rid=record.value("run_id",std::string());!rid.empty())
            if(auto* run=find_run(next,rid)) {
                const char* counter=record.at("status")=="success"?"success":"failed";
                (*run)[counter]=run->value(counter,0)+1;
            }
        records.push_back(record);
        std::vector<fs::path> pruned;
        while(records.size()>max_records) {
            const auto old_id=records.at(0).at("id").get<std::string>();
            pruned.push_back(root/"images"/(old_id+".jpg"));
            pruned.push_back(root/"videos"/(old_id+".mp4"));
            records.erase(records.begin());
        }
        uint64_t used=0;
        for(const auto& r:records) if(r.value("has_video",false))used+=r.value("bytes",uint64_t{0});
        for(auto& r:records) if(used>max_video_disk&&r.value("has_video",false)){
            used-=r.value("bytes",uint64_t{0});
            r["has_video"]=false;
            pruned.push_back(root/"videos"/(r.at("id").get<std::string>()+".mp4"));
        }
        try { commit(std::move(next)); }
        catch (...) { std::error_code ec; fs::remove(image,ec); fs::remove(root/"videos"/(id+".mp4"),ec); throw; }
        for(const auto& f:pruned){std::error_code ec; fs::remove(f,ec);}
    }
    Json make_record(const Work& w,const Json& d,int channel,int64_t target) const {
        return {{"id",new_id()},{"schedule_id",w.plan.at("id")},{"plan",w.plan.at("name")},
                {"run_id",w.run_id},{"camera",d.at("name")},{"channel",channel},
                {"mode",w.plan.at("mode")},{"time",stamp(wall_ms()+beijing_ms)},
                {"target",target ? stamp(target) : ""}};
    }
    bool save_result(Json record,const CaptureResult& r,const Json& cfg,bool upload,
                     const std::string& failure={}) {
        record["bytes"]=r.jpeg.size();
        record["osd"]=r.history&&!r.jpeg.empty()?r.matched_osd.iso_text():"";
        record["error"]=failure;
        record["status"]=r.jpeg.empty()||!failure.empty()?"failed":"success";
        record["duration_ms"]=r.elapsed_ms;
        if(r.jpeg.size()>max_jpeg){record["status"]="failed"; record["error"]="JPEG 超过 16 MiB";}
        if(!r.jpeg.empty()&&r.jpeg.size()<=max_jpeg&&upload) {
            auto prefix=cfg.value("prefix",std::string());
            if(!prefix.empty() && prefix.back()!='/') prefix+='/';
            const auto date=record.at("time").get<std::string>().substr(0,10);
            const auto key=prefix+folder(record.at("plan").get<std::string>())+"/"+date+
                "/"+folder(record.at("camera").get<std::string>())+"/ch"+
                std::to_string(record.at("channel").get<int>())+"/"+record.at("id").get<std::string>()+".jpg";
            try { put_object(cfg,key,r.jpeg); record["object_key"]=key; }
            catch(const std::exception& e){record["status"]="failed";record["error"]=e.what();}
        }
        add_record(record,r.jpeg);
        return record["status"]=="success";
    }
    void execute_video(const Work& w,int& ok,int& failed) {
        const auto& p=w.plan;
        const auto& target=p.at("targets").at(0);
        const auto& d=w.devices.at(target.at("device_id").get<std::string>());
        const int channel=target.at("channels").at(0).get<int>();
        const bool historical=p.at("mode")=="history";
        const int duration=p.at("duration_seconds").get<int>();
        const auto times=historical?clip_points(p):std::vector<int64_t>{w.scheduled_slot<0?0:w.scheduled_slot};
        auto c=parse(d); c.channel=channel;c.stream_type=p.value("stream_type",0);
        for(auto t:times) {
            if(stop.load())break;
            auto record=make_record(w,d,channel,t);
            const auto id=record.at("id").get<std::string>();
            const auto tmp=root/"videos"/(id+".mp4.part");
            const auto file=root/"videos"/(id+".mp4");
            record["media_type"]="video";record["has_video"]=false;
            record["planned_duration_seconds"]=duration;
            try {
                if(!historical && w.scheduled_slot>=0 && wall_ms()+beijing_ms-w.scheduled_slot>8000)
                    throw CaptureError(409,"slot_missed","计划时刻已过，跳过录像以免保存错误时段");
                const auto result=video(c,historical,t,duration,tmp,[this]{return stop.load();});
                fs::rename(tmp,file);
                record["has_video"]=true; record["bytes"]=result.mp4_bytes;
                record["osd"]=result.first_osd.iso_text();record["end_osd"]=result.last_osd.iso_text();
                record["duration_ms"]=result.duration_ms;record["codec"]=result.codec;
                if(p.value("upload",false)) {
                    auto prefix=w.storage.value("prefix",std::string());
                    if(!prefix.empty()&&prefix.back()!='/')prefix+='/';
                    const auto key=prefix+folder(p.at("name").get<std::string>())+"/"+
                         record.at("time").get<std::string>().substr(0,10)+"/"+
                         folder(d.at("name").get<std::string>())+"/ch"+std::to_string(channel)+"/"+id+".mp4";
                    put_mp4(w.storage,key,file);
                    record["object_key"]=key;
                }
                record["status"]="success";++ok;
            } catch(const std::exception& e) {
                std::error_code ec;fs::remove(tmp,ec);
                record["status"]="failed";record["error"]=e.what();++failed;
            }
            add_record(std::move(record),{});
        }
    }
    void execute(const Work& w,int& ok,int& failed) {
        if(w.plan.value("media_type","snapshot")=="video"){execute_video(w,ok,failed);return;}
        const auto& p=w.plan;
        const bool historical=p.at("mode")=="history";
        const bool upload=p.value("upload",false);
        const auto times=historical ? points(p) : std::vector<int64_t>{};
        size_t total_targets=0;
        for(const auto& target:p.at("targets")) {
            if(stop.load()) break;
            const auto& device=w.devices.at(target.at("device_id").get<std::string>());
            std::vector<int> channels;
            try {
                if(target.at("channels")=="all") {
                    for(const auto& c:channel_list(device,false))
                        if(c.value("configured",false))
                            channels.push_back(c.at("channel").get<int>());
                    if(channels.empty()) throw std::runtime_error("没有符合条件的通道");
                } else channels=target.at("channels").get<std::vector<int>>();
                if(channels.size()>max_channels) throw std::runtime_error("全选通道超过 256，请拆分计划");
            } catch(const std::exception& e) {
                save_result(make_record(w,device,0,0),{},w.storage,false,e.what());++failed;continue;
            }
            for(int channel:channels) {
                const auto points_this_channel=historical?times.size():1;
                if(total_targets+points_this_channel>max_targets_per_run)
                    throw CaptureError(400,"too_many_targets","单次任务最多 1200 张图，请拆分计划");
                total_targets+=points_this_channel;
                if(stop.load()) break;
                auto req=parse(device);
                req.channel=channel;
                req.jpeg_quality=p.value("jpeg_quality",req.jpeg_quality);
                req.picture_size=p.value("picture_size",req.picture_size);
                req.stream_type=p.value("stream_type",req.stream_type);
                if(!historical) {
                    try {
                        if(save_result(make_record(w,device,channel,0),capture(req),w.storage,upload)) ++ok;
                        else ++failed;
                    } catch(const std::exception& e) {
                        save_result(make_record(w,device,channel,0),{},w.storage,false,e.what()); ++failed;
                    }
                    continue;
                }
                req.history=true;
                // 每通道相近时间点共用回放；相隔 2 分钟以上分段，避免解码长空档。
                for(size_t begin=0;begin<times.size()&&!stop.load();) {
                    size_t end=begin+1;
                    while(end<times.size() && end-begin<32 && times[end]-times[end-1]<=120000 &&
                          times[end]-times[begin]<=600000) ++end;
                    const std::vector<int64_t> batch(times.begin()+begin,times.begin()+end);
                    req.query_ms=batch.front(); req.query_time=ms_to_nvr_time(req.query_ms);
                    req.timeout_ms=static_cast<int>(std::min(max_run_ms,
                        std::max<int64_t>(60000,batch.back()-batch.front()+30000)));
                    // 有界临时图片：边解码边落盘，停止回放后再执行 OSS PUT。
                    const auto tmp=root/("work-"+new_id());
                    fs::create_directory(tmp);
                    struct Cleanup { fs::path dir; ~Cleanup(){std::error_code ec;fs::remove_all(dir,ec);} } cleanup{tmp};
                    std::vector<std::pair<int64_t,CaptureResult>> results;
                    std::string error;
                    try {
                        playback(req,batch,[&](int64_t t,CaptureResult&& r) {
                            if(r.jpeg.size()>max_jpeg) throw std::runtime_error("JPEG 超过 16 MiB");
                            if(!r.jpeg.empty()) {
                                write_atomic(tmp/std::to_string(t),reinterpret_cast<const char*>(r.jpeg.data()),r.jpeg.size());
                                std::vector<uint8_t>{}.swap(r.jpeg);
                            }
                            results.emplace_back(t,std::move(r));
                        },[this]{return stop.load();});
                    } catch(const std::exception& e) { error=e.what(); }
                    for(size_t n=0;n<batch.size()&&!stop.load();++n) {
                        CaptureResult r;
                        const auto t=batch[n];
                        if(n<results.size()) {
                            r=std::move(results[n].second);
                            const auto f=tmp/std::to_string(t);
                            if(fs::exists(f)) {
                                std::ifstream in(f,std::ios::binary);
                                r.jpeg.assign(std::istreambuf_iterator<char>(in),{});
                                fs::remove(f);
                            }
                        }
                        const auto why=r.jpeg.empty()?(n<results.size()?"目标附近无可匹配的录像帧":
                                                        error.empty()?"回放未返回目标结果":error):"";
                        if(save_result(make_record(w,device,channel,t),r,w.storage,upload,why)) ++ok;
                        else ++failed;
                    }
                    begin=end;
                }
            }
        }
    }
    void worker() {
        for(;;) {
            Work w;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock,[this]{return stop.load()||!pending.empty();});
                if(stop.load()) return;
                w=std::move(pending.front());pending.pop_front();
                const auto id=w.plan.at("id").get<std::string>();
                try {
                    auto next=db;
                    next["plans"][id]["status"]="running";
                    if(auto* run=find_run(next,w.run_id)) {
                        (*run)["status"]="running";
                        (*run)["started_at"]=stamp(wall_ms()+beijing_ms);
                    }
                    commit(std::move(next));
                } catch(const std::exception&) {
                    // Do not start device work when its running state cannot be written.
                    pending.push_front(std::move(w));
                    log_warn("plans","任务数据库暂不可用，稍后重试领取");
                    changed.wait_for(lock,1s,[this]{return stop.load();});
                    continue;
                }
            }
            int ok=0, failed=0;
            std::string error;
            try { execute(w,ok,failed); }
            catch(const CaptureError& e) { error=e.what(); }
            catch(const std::exception&) { error="任务执行中断，检查设备参数、磁盘和服务日志"; }
            {
                std::lock_guard<std::mutex> guard(mutex);
                const auto id=w.plan.at("id").get<std::string>();
                completions.emplace(id,Outcome{w.run_id,
                    stop.load() ? "interrupted" : (!error.empty()||failed) ? (ok?"partial":"failed") : "success",
                    stamp(wall_ms()+beijing_ms),error,ok,failed});
                try { flush_completions(); }
                catch(const std::exception&) { log_warn("plans","无法保存任务终态，稍后重试"); }
            }
        }
    }

    Json validate_plan(const Json& j) const {
        const auto name = string_field(j,"name",128);
        const auto mode=string_field(j,"mode");
        if(name.empty() || (mode!="live" && mode!="history")) invalid("填写计划名称并选择实时或历史");
        const auto media=j.value("media_type",std::string("snapshot"));
        if(media!="video"&&media!="snapshot")invalid("计划类型无效");
        const auto targets=j.value("targets",Json::array());
        if(!targets.is_array()||targets.empty()||targets.size()>16) invalid("每个计划选择 1–16 台设备");
        Json clean=Json::array();std::set<std::string> devices;
        size_t count=0;
        for(const auto& t:targets) {
            const auto id=string_field(t,"device_id");
            if(!db["devices"].contains(id)||!devices.insert(id).second) invalid("设备不存在或重复选择");
            require_hikvision(db["devices"].at(id));
            const auto channels=t.value("channels",Json::array());
            if(channels=="all") ++count;
            else {
                if(!channels.is_array()||channels.empty()||channels.size()>max_channels) invalid("请选择抓图通道");
                std::set<int> seen;
                for(const auto& c:channels) {
                    if(!c.is_number_integer()||c<1||c>1024||!seen.insert(c.get<int>()).second)
                        invalid("通道号不合法或重复");
                }
                count+=channels.size();
            }
            clean.push_back({{"device_id",id},{"channels",channels}});
        }
        if(count>max_channels) invalid("每个计划最多 256 个显式通道");
        if(media=="video"&&(clean.size()!=1||!clean.at(0).at("channels").is_array()||count!=1))
            invalid("每个视频保存计划请选择一个海康通道");
        Json p={{"name",name},{"mode",mode},{"targets",clean},{"enabled",j.value("enabled",true)},
                {"upload",j.value("upload",false)},{"picture_size",int_field(j,"picture_size",255,0,255)},
                {"jpeg_quality",int_field(j,"jpeg_quality",1,0,2)},{"stream_type",int_field(j,"stream_type",0,0,2)},
                {"media_type",media},{"status","idle"},{"last_slot",-1}};
        if(media=="video")p["duration_seconds"]=int_field(j,"duration_seconds",30,1,300);
        if(mode=="live") {
            for(const auto& k:{"kind","interval_seconds","daily_start","daily_end","times","start_date","end_date"})
                if(j.contains(k)) p[k]=j[k];
            const auto rule=live_rule(p);
            if(media=="video" && (p.value("kind","interval")!="interval"||p["duration_seconds"].get<int>()>rule.interval))
                invalid("实时视频须使用固定间隔，且保存时长不能超过间隔");
        } else {
            for(const auto& k:{"history_kind","history_start","history_end","history_times","history_interval_seconds"})
                if(j.contains(k)) p[k]=j[k];
            if(media=="video") {
                if(p.value("history_kind","interval")!="interval")invalid("历史视频须指定范围和固定间隔");
                clip_points(p);
            } else if(points(p).size()*count>max_targets_per_run) invalid("单次任务最多 1200 张图，请拆分计划");
        }
        return p;
    }
    void routes(HttpRoutes& server) {
        using H = std::function<void(const HttpRequest&,HttpResponse&)>;
        const auto safe=[](H handler) -> H { return [handler=std::move(handler)](const auto& req,auto& res) {
            res.set_header("Cache-Control","no-store");
            res.set_header("X-Content-Type-Options","nosniff");
            try {
                if(req.method!="GET" && req.get_header_value("Sec-Fetch-Site")=="cross-site")
                    throw CaptureError(403,"cross_site","不允许跨站修改");
                handler(req,res);
            } catch(const CaptureError& e) { send(res,{{"error",{{"code",e.code},{"message",e.what()}}}},e.http_status); }
              catch(const Json::exception&) { send(res,{{"error",{{"message","请求字段类型不正确"}}}},400); }
              catch(const std::invalid_argument& e) { send(res,{{"error",{{"message",e.what()}}}},400); }
              catch(const std::exception&) {
                  log_warn("plans","管理请求失败，检查计划数据目录");
                  send(res,{{"error",{{"message","服务内部错误，请检查服务日志"}}}},500);
              }
        };};
        server.Get("/manage/devices",safe([this](const auto&,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            auto out=Json::array();
            for(const auto& d:db["devices"]) out.push_back(clean_device(d));
            send(res,out);
        }));
        auto change_device=safe([this](const auto& req,auto& res){
            auto j=object_body(req);
            const auto id=req.method=="POST"?new_id():req.matches[1];
            Json old=Json::object();
            {
                std::lock_guard<std::mutex> guard(mutex);
                if(req.method=="PUT") {
                    if(!db["devices"].contains(id)) missing("设备不存在");
                    old=db["devices"].at(id);
                    require_hikvision(old);
                }
            }
            const auto has_old=!old.empty();
            if(j.value("password",std::string()).empty()&&has_old) {
                if(j.value("host",std::string())!=old.at("host") ||
                   j.value("username",std::string())!=old.at("username") ||
                   j.value("port",8000)!=old.at("port"))
                    invalid("修改连接地址、端口或账号时请重新输入密码");
                j["password"]=old.at("password");
            }
            j.erase("channel");j.erase("time");
            const auto model=parse(j);
            const auto info=discover(model,true);  // SDK calls run outside the state lock.
            auto d=Json{{"id",id},{"name",info.at("name")},{"name_source",info.at("name_source")},
                        {"model",info.at("model")},{"device_type",info.at("device_type")},{"device_type_code",info.at("device_type_code")},
                        {"device_class",info.at("device_class")},{"host",model.host},{"port",model.port},
                        {"username",model.username},{"password",model.password},
                        {"brand","hikvision"}};
            std::lock_guard<std::mutex> guard(mutex);
            if(has_old && (!db["devices"].contains(id)||db["devices"].at(id)!=old))
                throw CaptureError(409,"device_changed","设备已更新，请刷新后重试");
            auto next=db;next["devices"][id]=d;commit(std::move(next));
            auto result=clean_device(std::move(d));result["channels"]=info.at("channels");
            send(res,result);
        });
        server.Post("/manage/devices",change_device);
        server.Put("/manage/devices/"+id_pattern,change_device);
        server.Delete("/manage/devices/"+id_pattern,safe([this](const auto& req,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            const auto id=req.matches[1];
            if(!db["devices"].contains(id)) missing("设备不存在");
            for(const auto& p:db["plans"]) for(const auto& t:p.at("targets"))
                if(t.at("device_id")==id) throw CaptureError(409,"in_use","先从抓图计划移除此设备");
            auto next=db; next["devices"].erase(id);commit(std::move(next));send(res,{{"ok",true}});
        }));
        server.Post("/manage/discover",safe([this](const auto& req,auto& res){
            send(res,channel_list(object_body(req)));
        }));
        server.Post("/manage/inspect",safe([this](const auto& req,auto& res){
            send(res,inspect(object_body(req)));
        }));
        server.Get("/manage/devices/"+id_pattern+"/info",safe([this](const auto& req,auto& res){
            Json d;
            { std::lock_guard<std::mutex> guard(mutex); const auto id=req.matches[1];
              if(!db["devices"].contains(id)) missing("设备不存在");
              d=db["devices"].at(id); }
            send(res,inspect(std::move(d)));
        }));
        server.Get("/manage/devices/"+id_pattern+"/channels",safe([this](const auto& req,auto& res){
            Json d;
            { std::lock_guard<std::mutex> guard(mutex); const auto id=req.matches[1];
              if(!db["devices"].contains(id)) missing("设备不存在");
              d=db["devices"].at(id); }
            send(res,channel_list(d));
        }));
        server.Post("/manage/capture",safe([this](const auto& req,auto& res){
            auto j=object_body(req);
            require_hikvision(j);
            Json cfg;
            const auto id=string_field(j,"device_id");
            {
                std::lock_guard<std::mutex> guard(mutex);
                cfg=db["storage"];
                if(!id.empty()){
                    if(!db["devices"].contains(id)) missing("设备不存在");
                    require_hikvision(db["devices"].at(id));
                    for(const auto& key:{"host","port","username","password","brand"})
                        if(db["devices"].at(id).contains(key)) j[key]=db["devices"].at(id).at(key);
                    j["name"]=db["devices"].at(id).at("name");
                }
            }
            if(!j.contains("channel")||!j.at("channel").is_number_integer())
                invalid("请选择设备返回的通道");
            const auto c=parse(j);
            auto r=capture(c);
            if(r.jpeg.empty()||r.jpeg.size()>max_jpeg)
                throw CaptureError(502,"jpeg_size","截图为空或超过 16 MiB");
            auto record=Json{{"id",new_id()},{"plan","手动抓图"},{"camera",j.value("name",c.host)},
                {"channel",c.channel},{"mode",c.history?"history":"live"},{"time",stamp(wall_ms()+beijing_ms)},
                {"target",c.history?c.query_time.iso_text():""}};
            const auto key_id=record.at("id").get<std::string>();
            if(!save_result(record,r,cfg,j.value("upload",false)))
                throw CaptureError(502,"storage_error","已截图并保存到执行记录，OSS 上传失败");
            res.set_header("X-Capture-Record",key_id);
            if(c.history) res.set_header("X-Capture-Osd-Time",r.matched_osd.iso_text());
            res.set_content(reinterpret_cast<const char*>(r.jpeg.data()),r.jpeg.size(),"image/jpeg");
        }));
        server.Get("/manage/plans",safe([this](const auto&,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            auto out=Json::array();
            for(const auto& p:db["plans"]) {
                auto row=p;
                row["supported"]=supported_plan(p);
                if(const auto* run=find_run(std::as_const(db),p.value("run_id",std::string()));run) row["run"]=*run;
                out.push_back(std::move(row));
            }
            send(res,out);
        }));
        auto change_plan=safe([this](const auto& req,auto& res){
            const auto j=object_body(req);
            std::lock_guard<std::mutex> guard(mutex);
            const auto id=req.method=="POST"?new_id():req.matches[1];
            if(req.method=="PUT"&&!db["plans"].contains(id)) missing("计划不存在");
            if(active.count(id)) throw CaptureError(409,"busy","计划执行中，不可修改");
            Json p;
            try {p=validate_plan(j);}
            catch(const CaptureError&){throw;}
            catch(const std::logic_error&){throw;}
            catch(const std::runtime_error& e){invalid(e.what());}
            p["id"]=id;
            auto next=db;next["plans"][id]=p;commit(std::move(next));send(res,p);
        });
        server.Post("/manage/plans",change_plan);
        server.Put("/manage/plans/"+id_pattern,change_plan);
        server.Delete("/manage/plans/"+id_pattern,safe([this](const auto& req,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            const auto id=req.matches[1];
            if(active.count(id)) throw CaptureError(409,"busy","计划执行中，不可删除");
            if(!db["plans"].contains(id)) missing("计划不存在");
            auto next=db;next["plans"].erase(id);commit(std::move(next));send(res,{{"ok",true}});
        }));
        server.Post("/manage/plans/"+id_pattern+"/run",safe([this](const auto& req,auto& res){
            object_body(req);
            std::lock_guard<std::mutex> guard(mutex);
            const auto id=req.matches[1];
            if(!db["plans"].contains(id)) missing("计划不存在");
            const auto& p=db["plans"].at(id);
            const auto wall=wall_ms()+beijing_ms;
            const auto slot=p.value("mode","live")=="live"?live_rule(p).slot(wall):-1;
            claim(id,slot);send(res,{{"run_id",db["plans"][id]["run_id"]}},202);
        }));
        server.Get("/manage/storage",safe([this](const auto&,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            send(res,clean_storage(db["storage"]));
        }));
        server.Put("/manage/storage",safe([this](const auto& req,auto& res){
            auto j=object_body(req);
            std::lock_guard<std::mutex> guard(mutex);
            const auto old=db["storage"];
            Json cfg=Json::object();
            for(const auto& k:{"endpoint","bucket","region","prefix","access_key_id","secret_access_key","session_token"})
                cfg[k]=string_field(j,k, k==std::string("session_token")?8192:512);
            if(!j.value("clear_secret",false)&&cfg["secret_access_key"]=="")
                cfg["secret_access_key"]=old.value("secret_access_key",std::string());
            if(!j.value("clear_token",false)&&cfg["session_token"]=="")
                cfg["session_token"]=old.value("session_token",std::string());
            cfg["force_path_style"]=j.value("force_path_style",false);
            auto endpoint=cfg["endpoint"].get<std::string>();
            while(!endpoint.empty()&&endpoint.back()=='/') endpoint.pop_back();
            static const std::regex endpoint_re(R"(https://[a-zA-Z0-9.-]+(:[0-9]{1,5})?)");
            static const std::regex bucket_re(R"([a-z0-9][a-z0-9.-]{1,61}[a-z0-9])");
            static const std::regex region_re(R"([a-z0-9-]{1,64})");
            if(!endpoint.empty() && (!std::regex_match(endpoint,endpoint_re)
                || !std::regex_match(cfg["bucket"].get<std::string>(),bucket_re)
                || !std::regex_match(cfg["region"].get<std::string>(),region_re)))
                invalid("使用 HTTPS Endpoint，并填写合法 Bucket 和 Region");
            cfg["endpoint"]=endpoint;
            auto next=db;next["storage"]=cfg;commit(std::move(next));send(res,clean_storage(cfg));
        }));
        server.Get("/manage/runs",safe([this](const auto&,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            const auto& runs=db["runs"];
            auto out=Json::array();
            for(auto it=runs.rbegin();it!=runs.rend();++it) out.push_back(*it);
            send(res,out);
        }));
        server.Get("/manage/records",safe([this](const auto& req,auto& res){
            size_t limit=max_records;
            if(req.has_param("limit")) {
                const auto value=req.get_param_value("limit");
                std::size_t end=0;
                try { const auto n=std::stoul(value,&end);
                      if(end!=value.size()||n==0||n>max_records) invalid("limit 为 1–200");
                      limit=n;
                } catch(const std::logic_error&) { invalid("limit 为 1–200"); }
            }
            std::lock_guard<std::mutex> guard(mutex);
            auto out=Json::array();
            const auto& records=db["records"];
            for(auto it=records.rbegin();it!=records.rend() && out.size()<limit;++it) out.push_back(*it);
            send(res,out);
        }));
        server.Get("/manage/records/"+id_pattern+"/video",safe([this](const auto& req,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            const auto& id=req.matches[1];
            const auto& records=db["records"];
            const auto record=std::find_if(records.begin(),records.end(),[&](const auto& r){return r.at("id")==id;});
            if(record==records.end()||!record->value("has_video",false))missing("本地 MP4 不存在或已到保留上限");
            const auto file=root/"videos"/(id+".mp4");
            if(!fs::is_regular_file(file))missing("本地 MP4 已清理");
            res.local_file=file.string();res.set_header("Content-Type","video/mp4");
        }));
        server.Get("/manage/records/"+id_pattern+"/image",safe([this](const auto& req,auto& res){
            std::lock_guard<std::mutex> guard(mutex);
            std::ifstream in(root/"images"/(req.matches[1]+".jpg"),std::ios::binary);
            if(!in) missing("本地图片不存在或已清理");
            std::string bytes{std::istreambuf_iterator<char>(in),{}};
            res.set_content(bytes,"image/jpeg");
        }));
    }
};

Manager::Manager(HttpRoutes& srv,Parser parse,Capture capture,Playback playback,Discover discover,Video video,
                 std::shared_ptr<JobStore> store)
    :impl_(std::make_unique<Impl>(std::move(parse),std::move(capture),std::move(playback),std::move(discover),std::move(video),std::move(store))) {
    impl_->routes(srv);
    impl_->start();
}
Json Manager::device(const std::string& id) {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    if(!impl_->db["devices"].contains(id)) missing("设备不存在");
    return impl_->db["devices"].at(id);
}
Manager::~Manager()=default;

} // namespace hkmedia::plan
