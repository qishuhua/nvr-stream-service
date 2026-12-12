#pragma once

#include <string>

// 海康 SDK 全局生命周期管理: 进程内初始化一次, 所有下载任务共享
// 参考 third_party/动态库加载说明.txt:
//   HCNetSDKCom/ 组件目录与 openssl 动态库路径通过 NET_DVR_SetSDKInitCfg 指定,
//   同时建议运行环境设置 LD_LIBRARY_PATH 指向 SDK 库目录
class HikSdk {
 public:
  // 初始化 SDK: 设置组件/openssl 路径 -> NET_DVR_Init -> 连接超时/重连/日志
  // 失败时 err 携带原因(此时服务不应启动)
  static bool init(const std::string &sdkLibDir,
                   const std::string &sdkLogDir,
                   int sdkLogLevel,
                   int connectTimeoutMs,
                   int reconnectIntervalMs,
                   std::string &err, int recvTimeoutMs = 10000);

  static void cleanup();
  static bool inited();

  // 最近一次 SDK 错误的可读描述: "SDK错误(<code>): <说明>"
  static std::string lastError();

  // 常见错误码 -> 中文描述; 完整错误码表见 third_party/doc/设备网络SDK使用手册.chm
  static std::string errorMessage(unsigned int code);

 private:
  static bool doInit(const std::string &sdkLibDir,
                     const std::string &sdkLogDir,
                     int sdkLogLevel,
                     int connectTimeoutMs,
                     int reconnectIntervalMs,
                     std::string &err, int recvTimeoutMs);
};
