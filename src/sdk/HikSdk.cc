#include "sdk/HikSdk.h"

#include "HCNetSDK.h"

#include <drogon/drogon.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace fs = std::filesystem;

namespace {

std::atomic<bool> g_inited{false};

// 在 dir 下寻找第一个存在的候选文件, 返回绝对路径, 均不存在返回空串
std::string firstExisting(const std::string &dir, std::initializer_list<const char *> names) {
  for (const char *name : names) {
    std::error_code ec;
    fs::path p = fs::path(dir) / name;
    if (fs::exists(p, ec)) return p.string();
  }
  return "";
}

}  // namespace

bool HikSdk::init(const std::string &sdkLibDir,
                  const std::string &sdkLogDir,
                  int sdkLogLevel,
                  int connectTimeoutMs,
                  int reconnectIntervalMs,
                  std::string &err, int recvTimeoutMs) {
  // 静态初始化只执行一次(重复调用直接幂等返回)
  static std::once_flag once;
  static bool ok = false;
  static std::string initErr;
  std::call_once(once, [&] {
    ok = doInit(sdkLibDir, sdkLogDir, sdkLogLevel, connectTimeoutMs, reconnectIntervalMs, initErr, recvTimeoutMs);
  });
  err = initErr;
  return ok;
}

bool HikSdk::doInit(const std::string &sdkLibDir,
                    const std::string &sdkLogDir,
                    int sdkLogLevel,
                    int connectTimeoutMs,
                    int reconnectIntervalMs,
                    std::string &err, int recvTimeoutMs) {
  std::error_code ec;
  std::string libDir = fs::absolute(sdkLibDir, ec).string();
  if (libDir.empty()) libDir = sdkLibDir;

  const fs::path sdkSo = fs::path(libDir) / "libhcnetsdk.so";
  if (!fs::exists(sdkSo, ec)) {
    err = "未找到 libhcnetsdk.so(目录: " + libDir +
          "), 请确认海康设备网络SDK(Linux x64)已正确部署, 可通过 NVR_SDK_LIB_DIR 指定目录";
    return false;
  }

  // SDK 自身日志目录
  fs::path logDir = fs::absolute(sdkLogDir.empty() ? "./log/sdk" : sdkLogDir, ec);
  fs::create_directories(logDir, ec);

  // 1) HCNetSDKCom 组件目录(NET_DVR_LOCAL_SDK_PATH)
  NET_DVR_LOCAL_SDK_PATH comPath{};
  std::strncpy(comPath.sPath, libDir.c_str(), NET_SDK_MAX_FILE_PATH - 1);
  if (!NET_DVR_SetSDKInitCfg(NET_SDK_INIT_CFG_SDK_PATH, &comPath)) {
    LOG_WARN << "NET_DVR_SetSDKInitCfg(SDK_PATH) 返回失败, 依赖 LD_LIBRARY_PATH 兜底";
  }

  // 2) openssl 动态库路径: 优先 SDK 自带的 libcrypto/libssl(3.x 或 1.1, 取决于 SDK 版本)
  const std::string cryptoPath = firstExisting(libDir, {"libcrypto.so.3", "libcrypto.so.1.1", "libcrypto.so"});
  const std::string sslPath = firstExisting(libDir, {"libssl.so.3", "libssl.so.1.1", "libssl.so"});
  if (!cryptoPath.empty()) {
    char buf[NET_SDK_MAX_FILE_PATH] = {0};
    std::strncpy(buf, cryptoPath.c_str(), NET_SDK_MAX_FILE_PATH - 1);
    NET_DVR_SetSDKInitCfg(NET_SDK_INIT_CFG_LIBEAY_PATH, buf);
  }
  if (!sslPath.empty()) {
    char buf[NET_SDK_MAX_FILE_PATH] = {0};
    std::strncpy(buf, sslPath.c_str(), NET_SDK_MAX_FILE_PATH - 1);
    NET_DVR_SetSDKInitCfg(NET_SDK_INIT_CFG_SSLEAY_PATH, buf);
  }

  // 3) SDK 初始化与全局参数
  if (!NET_DVR_Init()) {
    err = "NET_DVR_Init 失败(请检查 SDK 库目录是否完整, 以及 LD_LIBRARY_PATH 配置)";
    return false;
  }
  NET_DVR_SetConnectTime(static_cast<DWORD>(connectTimeoutMs > 0 ? connectTimeoutMs : 5000), 3);
  NET_DVR_SetReconnect(static_cast<DWORD>(reconnectIntervalMs > 0 ? reconnectIntervalMs : 10000), TRUE);
  if (!NET_DVR_SetRecvTimeOut(static_cast<DWORD>(recvTimeoutMs))) {
    err = "设置 SDK 接收超时失败, " + lastError();
    NET_DVR_Cleanup();
    return false;
  }
  NET_DVR_SetLogToFile(static_cast<DWORD>(sdkLogLevel),
                       const_cast<char *>(logDir.string().c_str()),
                       TRUE);

  g_inited = true;
  LOG_INFO << "海康SDK初始化成功, 库目录: " << libDir << ", SDK日志目录: " << logDir.string();
  return true;
}

void HikSdk::cleanup() {
  if (g_inited.exchange(false)) {
    NET_DVR_Cleanup();
  }
}

bool HikSdk::inited() {
  return g_inited;
}

std::string HikSdk::lastError() {
  const DWORD code = NET_DVR_GetLastError();
  return "SDK错误(" + std::to_string(code) + "): " + errorMessage(code);
}

std::string HikSdk::errorMessage(unsigned int code) {
  switch (code) {
    case 0: return "成功";
    case 1: return "用户名或密码错误";
    case 2: return "权限不足";
    case 3: return "SDK未初始化";
    case 4: return "通道号不合法";
    case 5: return "设备连接数超过上限";
    case 6: return "SDK与设备版本不匹配";
    case 7: return "连接设备失败(请检查IP/端口/网络连通性)";
    case 8: return "向设备发送数据失败";
    case 9: return "从设备接收数据失败";
    case 10: return "向设备发送数据超时";
    case 12: return "调用顺序错误";
    case 14: return "设备命令执行超时";
    case 17: return "参数错误";
    case 43: return "SDK资源分配错误";
    case 44: return "缓冲区大小不足";
    default: return "未知错误, 详见SDK使用手册错误码章节";
  }
}
