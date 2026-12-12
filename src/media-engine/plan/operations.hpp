#pragma once
#include <algorithm>
#include <iconv.h>
#include <cstddef>
#include <limits>
#include <memory>
#include <regex>
#include <nlohmann/json.hpp>
#include "common/error.hpp"
#include "capture/history_capture.hpp"
#include "capture/realtime_capture.hpp"
namespace hkmedia::plan {
using json = nlohmann::json;
// 读取字符串字段：必填，类型错误/缺失返回 false。
inline bool require_string(const json& body, const char* key, std::string& out) {
    const auto it = body.find(key);
    if (it == body.end() || it->is_null()) return false;
    if (!it->is_string()) return false;
    out = it->get<std::string>();
    if (out.empty() || std::any_of(out.begin(),out.end(),[](unsigned char c){return c<32 || c==127;})) return false;
    return true;
}

inline bool optional_int(const json& body, const char* key, int& out) {
    const auto it = body.find(key);
    if (it == body.end() || it->is_null()) return true;
    if (!it->is_number_integer()) return false;
    if (*it < std::numeric_limits<int>::min() || *it > std::numeric_limits<int>::max()) return false;
    out = it->get<int>();
    return true;
}

// 解析并校验请求体。非法输入抛 CaptureError(400)。
inline CaptureRequest parse_request(const json& body, const Config& cfg) {
    if (!body.is_object())
        throw CaptureError(400, "invalid_param", "请求体必须是 JSON 对象");
    CaptureRequest req;
    if (!require_string(body, "host", req.host))
        throw CaptureError(400, "invalid_param", "缺少必填字段 host（非空字符串）");
    if (!require_string(body, "username", req.username))
        throw CaptureError(400, "invalid_param", "缺少必填字段 username");
    if (!require_string(body, "password", req.password))
        throw CaptureError(400, "invalid_param", "缺少必填字段 password");

    if(const auto it=body.find("brand");it!=body.end() && *it!="hikvision")
        throw CaptureError(400,"unsupported_brand","此服务仅支持海康 HCNetSDK 设备");
    static const std::regex host_re(R"([A-Za-z0-9._:-]{1,128})");
    if(!std::regex_match(req.host,host_re))
        throw CaptureError(400,"invalid_param","host 应为主机名或 IP，不应包含 URL 路径");
    int port = 8000;
    if (!optional_int(body, "port", port) || port <= 0 || port > 65535)
        throw CaptureError(400, "invalid_param", "port 取值非法（1-65535）");
    req.port = port;

    int channel = 1;
    if (!optional_int(body, "channel", channel) || channel < 1 || channel > 1024)
        throw CaptureError(400, "invalid_param", "channel 取值非法（1-1024，IP 通道按设备实际编号）");
    req.channel = channel;

    int stream_type = 0;
    if (!optional_int(body, "stream_type", stream_type) || stream_type < 0 || stream_type > 2)
        throw CaptureError(400, "invalid_param", "stream_type 取值非法（0 主码流 1 子码流 2 三码流）");
    req.stream_type = stream_type;

    int quality = cfg.jpeg_quality;
    if (!optional_int(body, "jpeg_quality", quality) || quality < 0 || quality > 2)
        throw CaptureError(400, "invalid_param", "jpeg_quality 取值非法（0 最好 1 较好 2 一般）");
    req.jpeg_quality = quality;

    int picture_size = cfg.picture_size;
    if (!optional_int(body, "picture_size", picture_size) || picture_size < 0 || picture_size > 255)
        throw CaptureError(400, "invalid_param", "picture_size 取值非法（0-255，255=跟随码流）");
    req.picture_size = picture_size;

    int timeout_ms = cfg.default_timeout_ms;
    if (!optional_int(body, "timeout_ms", timeout_ms) || timeout_ms < 1000 || timeout_ms > 60000)
        throw CaptureError(400, "invalid_param", "timeout_ms 取值非法（1000-60000）");
    req.timeout_ms = timeout_ms;

    // time：缺省/空 = 实时截图；否则为 NVR 本地时间（历史截图）。
    std::string time_text;
    const auto it = body.find("time");
    if (it != body.end() && !it->is_null()) {
        if (!it->is_string() || it->get<std::string>().empty())
            throw CaptureError(400, "invalid_param", "time 必须是非空字符串（YYYY-MM-DD HH:MM:SS）或 null");
        time_text = it->get<std::string>();
    }
    if (!time_text.empty()) {
        try {
            req.query_time = parse_nvr_time(time_text);
        } catch (const std::exception& e) {
            throw CaptureError(400, "invalid_param", std::string("time 非法: ") + e.what());
        }
        req.query_ms = nvr_time_to_ms(req.query_time);
        req.history = true;
    }
    return req;
}

inline bool config_read(LONG user,DWORD command,LONG channel,void* output,DWORD size,DWORD* returned=nullptr) {
    DWORD bytes=0;
    const bool ok=NET_DVR_GetDVRConfig(user,command,channel,output,size,&bytes)!=FALSE;
    if(returned) *returned=ok?bytes:0;
    return ok;
}
template<size_t N>
inline std::string sdk_text(const BYTE (&raw)[N],BYTE encoding) {
    const auto end=std::find(raw,raw+N,0);
    const std::string input(reinterpret_cast<const char*>(raw),static_cast<size_t>(end-raw));
    if(input.empty()) return {};
    auto convert=[&](const char* charset)->std::string {
        iconv_t cd=iconv_open("UTF-8",charset);
        if(cd==(iconv_t)-1) return {};
        std::string output(4*input.size()+4,'\0');
        char* src=const_cast<char*>(input.data());
        char* dst=output.data();
        size_t srcSize=input.size(),outSize=output.size();
        const bool ok=iconv(cd,&src,&srcSize,&dst,&outSize)!=static_cast<size_t>(-1)&&srcSize==0;
        iconv_close(cd);
        if(!ok) return {};
        output.resize(output.size()-outSize);
        while(!output.empty()&&static_cast<unsigned char>(output.back())<=32) output.pop_back();
        return output;
    };
    if(encoding==1||encoding==2) return convert("GB18030");
    if(encoding==3) return convert("BIG5");
    if(encoding==4) return convert("SHIFT_JIS");
    if(encoding==5) return convert("EUC-KR");
    if(encoding>=7&&encoding<=21) {
        const auto charset="ISO-8859-"+std::to_string(encoding-6);
        return convert(charset.c_str());
    }
    if(encoding==22) return convert("ISO-8859-8");
    auto decoded=convert("UTF-8");
    return decoded.empty()&&encoding==0 ? convert("GB18030") : decoded;
}
inline std::string channel_name(const LoginSession& session,unsigned channel) {
    NET_DVR_PICCFG_V40 picture{};
    picture.dwSize=sizeof(picture);
    auto& sdk=session;
    if(config_read(sdk.user_id(),NET_DVR_GET_PICCFG_V40,static_cast<LONG>(channel),&picture,sizeof(picture))) {
        return sdk_text(picture.sChanName,sdk.text_encoding());
    }
    NET_DVR_PICCFG_V30 fallback{};
    fallback.dwSize=sizeof(fallback);
    return config_read(sdk.user_id(),NET_DVR_GET_PICCFG_V30,static_cast<LONG>(channel),&fallback,sizeof(fallback)) ?
        sdk_text(fallback.sChanName,sdk.text_encoding()) : std::string();
}
inline json discover_channels(const LoginSession& session,bool read_names) {
    const auto& info=session.device_info();
    const unsigned digital=static_cast<unsigned>(info.byIPChanNum)+(static_cast<unsigned>(info.byHighDChanNum)<<8);
    json out=json::array();
    auto config=std::make_unique<NET_DVR_IPPARACFG_V40>();
    const unsigned page_size=MAX_CHANNUM_V30;
    const auto read=[&](unsigned group) {
        *config={};
        config->dwSize=sizeof(*config);
        return config_read(session.user_id(),NET_DVR_GET_IPPARACFG_V40,static_cast<LONG>(group),config.get(),sizeof(*config));
    };
    const bool has_config=digital&&read(0);
    if(digital&&!has_config) throw CaptureError(502,"discover_failed","无法从设备读取 IP 通道配置");

    NET_DVR_DIGITAL_CHANNEL_STATE states{};
    states.dwSize=sizeof(states);
    DWORD state_bytes=0;
    const bool has_state=(digital||info.byChanNum)&&
        config_read(session.user_id(),NET_DVR_GET_DIGITAL_CHANNEL_STATE,-1,&states,sizeof(states),&state_bytes);
    const auto append=[&](unsigned channel,const char* kind,bool configured,
                          const char* status,bool online,unsigned code) {
        auto name=configured&&read_names?channel_name(session,channel):std::string();
        const auto source=name.empty()?"generated":"device";
        if(name.empty()) name="通道 "+std::to_string(channel);
        json row={{"channel",channel},{"name",name},{"name_source",source},
                  {"configured",configured},{"online",online},{"status",status},{"kind",kind}};
        if(code) row["status_code"]=code;
        out.push_back(std::move(row));
    };
    for(unsigned i=0;i<info.byChanNum;++i) {
        const unsigned channel=info.byStartChan+i;
        if(!channel||channel>1024) continue;
        const bool enabled=has_state && i<sizeof(states.byAnalogChanState) &&
            state_bytes>offsetof(NET_DVR_DIGITAL_CHANNEL_STATE,byAnalogChanState)+i ? states.byAnalogChanState[i]!=0 :
                           !has_config||i>=sizeof(config->byAnalogChanEnable)||config->byAnalogChanEnable[i]!=0;
        // Enabled analog input does not prove a video signal.
        append(channel,"analog",enabled,enabled?"unknown":"disabled",false,0);
    }
    const unsigned first=has_config&&config->dwStartDChan ? config->dwStartDChan : info.byStartDChan;
    for(unsigned i=0;i<digital&&i<1024;++i) {
        if(i&&i%page_size==0&&!read(i/page_size))
            throw CaptureError(502,"discover_failed","无法读取全部 IP 通道组");
        const auto& mode=config->struStreamMode[i%page_size];
        const unsigned channel=first+i;
        if(!channel||channel>1024) continue;
        unsigned code=0;
        if(has_state) {
            if(i<sizeof(states.byDigitalChanState)) code=states.byDigitalChanState[i];
            else if(i-sizeof(states.byDigitalChanState)<sizeof(states.byDigitalChanStateEx))
                code=states.byDigitalChanStateEx[i-sizeof(states.byDigitalChanState)];
        }
        bool configured=true,online=false,known=false;
        if(mode.byGetStreamType==0) {
            const auto& c=mode.uGetStream.struChanInfo;
            online=c.byEnable!=0;
            configured=online||c.byIPID!=0||c.byIPIDHigh!=0;
            known=true;
        } else if(mode.byGetStreamType==6) {
            const auto& c=mode.uGetStream.struIPChan;
            online=c.byEnable!=0;configured=online||c.wIPID!=0;known=true;
        }
        if(code!=0&&code!=255) {
            configured=configured||code==NET_SDK_DC_STATUS_CONNECTED||code==NET_SDK_DC_STATUS_CONNECTING;
            online=code==NET_SDK_DC_STATUS_CONNECTED;
            known=true;
        }
        const char* status=!configured?"unconfigured":online?"online":
            code==NET_SDK_DC_STATUS_CONNECTING?"connecting":known?"offline":"unknown";
        append(channel,"ip",configured,status,online,code!=255?code:0);
    }
    return out;
}

inline json inspect_device(const CaptureRequest& req,bool describe) {
    LoginSession session(req.host,req.port,req.username,req.password,req.endpoint());
    if(!describe) return {{"channels",discover_channels(session,false)}};
    NET_DVR_DEVICECFG_V40 device{};
    device.dwSize=sizeof(device);
    std::string name,model;
    unsigned type=session.device_info().wDevType,device_class=0;
    if(config_read(session.user_id(),NET_DVR_GET_DEVICECFG_V40,-1,&device,sizeof(device))) {
        name=sdk_text(device.sDVRName,session.text_encoding());
        model=sdk_text(device.byDevTypeName,session.text_encoding());
        if(device.wDevType) type=device.wDevType;
        device_class=device.wDevClass;
    } else {
        NET_DVR_DEVICECFG legacy{};
        legacy.dwSize=sizeof(legacy);
        if(config_read(session.user_id(),NET_DVR_GET_DEVICECFG,-1,&legacy,sizeof(legacy))) {
            name=sdk_text(legacy.sDVRName,session.text_encoding());
            if(!type) type=legacy.byDVRType;
        }
    }
    const auto source=name.empty()?"address":"device";
    if(name.empty()) name=req.host;
    auto channels=discover_channels(session,true);
    const char* kind=device_class==0?"unknown":device_class<=50?"dvr":device_class<=100?"dvs":
        device_class<=150?"nvr":device_class<=200?"ipc":device_class==65534?"other":"unknown";
    return {{"name",name},{"name_source",source},{"model",model},{"device_type",kind},{"device_type_code",type},
            {"device_class",device_class},{"channels",std::move(channels)}};
}

inline CaptureResult capture_one(const CaptureRequest& req,const Config& cfg) {
    if(!req.history) return realtime_capture(req,cfg);
    LoginSession session(req.host,req.port,req.username,req.password,req.endpoint());
    return HistoryCapture(session,req,cfg).run();
}
} // namespace hkmedia::plan
