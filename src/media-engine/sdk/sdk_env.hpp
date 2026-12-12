#pragma once
// HCNetSDK 进程级生命周期 + 单请求登录会话 RAII。

#include <HCNetSDK.h>

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>

#include "common/app_log.hpp"
#include "common/error.hpp"
#include "config/config.hpp"

namespace hkmedia {

// SDK 初始化与清理由录像服务统一管理。
// 单请求登录会话：构造登录、析构注销。不可复制。
// 参数直接传连接四元组 + 日志标签，兼容截图（CaptureRequest）与
// 下载（DownloadRequest）两类请求，避免底层反向依赖请求类型。
class LoginSession {
public:
    LoginSession(const std::string& host, int port, const std::string& username,
                 const std::string& password, const std::string& endpoint_label) {
        const int64_t started_ms = steady_ms();
        log_info("sdk", "login.start endpoint=" + endpoint_label + " username=" + username +
                           " async=0 api=NET_DVR_Login_V40");
        NET_DVR_USER_LOGIN_INFO li{};
        NET_DVR_DEVICEINFO_V40 info{};
        copy_fixed(li.sDeviceAddress, host, "host");
        copy_fixed(li.sUserName, username, "username");
        copy_fixed(li.sPassword, password, "password");
        li.wPort = static_cast<WORD>(port);
        li.bUseAsynLogin = FALSE;
        user_id_ = NET_DVR_Login_V40(&li, &info);
        if (user_id_ < 0) {
            const DWORD err = NET_DVR_GetLastError();
            // 1 = 用户名密码错误，2 = 权限不足 → 归为认证失败；其余为设备/网络故障。
            const int status = (err == NET_DVR_PASSWORD_ERROR || err == NET_DVR_NOENOUGHPRI)
                                   ? 401 : 502;
            log_error("sdk", "login.failed endpoint=" + endpoint_label + " sdk_error=" +
                                std::to_string(err) + " elapsed_ms=" +
                                std::to_string(steady_ms() - started_ms));
            throw CaptureError(status, status == 401 ? "login_rejected" : "login_failed",
                               "登录设备失败 " + endpoint_label +
                                   "，SDK 错误码 " + std::to_string(err));
        }
        device_info_ = info.struDeviceV30;
        text_encoding_ = info.byCharEncodeType;
        const auto& device = device_info_;
        log_info("sdk", "login.complete endpoint=" + endpoint_label + " user_id=" +
                            std::to_string(user_id_) + " analog_channels=" +
                            std::to_string(device.byChanNum) + " analog_start=" +
                            std::to_string(device.byStartChan) + " digital_channels=" +
                            std::to_string(static_cast<unsigned>(device.byIPChanNum) +
                                           (static_cast<unsigned>(device.byHighDChanNum) << 8)) +
                            " digital_start=" + std::to_string(device.byStartDChan) +
                            " elapsed_ms=" + std::to_string(steady_ms() - started_ms));
    }

    ~LoginSession() {
        if (user_id_ >= 0) {
            const int64_t started_ms = steady_ms();
            const bool ok = NET_DVR_Logout(user_id_);
            const DWORD error = ok ? 0 : NET_DVR_GetLastError();
            const std::string message = "logout.complete user_id=" + std::to_string(user_id_) +
                " success=" + std::to_string(ok) + " sdk_error=" + std::to_string(error) +
                " elapsed_ms=" + std::to_string(steady_ms() - started_ms);
            if (ok) log_info("sdk", message);
            else log_warn("sdk", message);
        }
    }

    LoginSession(const LoginSession&) = delete;
    LoginSession& operator=(const LoginSession&) = delete;

    LONG user_id() const noexcept { return user_id_; }
    BYTE text_encoding() const noexcept { return text_encoding_; }
    const NET_DVR_DEVICEINFO_V30& device_info() const noexcept { return device_info_; }

private:
    // SDK 头文件中 sDeviceAddress[129] / sUserName[NAMELEN=64] / sPassword[PASSWDLEN=64]，
    // 由模板参数推导，无需硬编码长度。
    template <size_t N>
    static void copy_fixed(char (&dest)[N], const std::string& src, const char* field) {
        if (src.size() >= N)
            throw CaptureError(400, "invalid_param",
                               std::string(field) + " 长度超过 SDK 限制(" + std::to_string(N - 1) + ")");
        std::memcpy(dest, src.data(), src.size());
        dest[src.size()] = '\0';
    }

    LONG user_id_ = -1;
    BYTE text_encoding_ = 0;
    NET_DVR_DEVICEINFO_V30 device_info_{};
};

} // namespace hkmedia
