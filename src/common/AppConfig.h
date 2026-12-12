#pragma once

#include <cstdint>
#include <string>

// 服务配置: config.json 为基础, 环境变量(NVR_*)覆盖, 均未提供时使用默认值
struct AppConfig {
  // ---- HTTP 服务 ----
  std::string listenHost = "127.0.0.1";
  uint16_t listenPort = 8300;
  int threads = 4;               // drogon IO 线程数
  std::string logLevel = "INFO"; // TRACE/DEBUG/INFO/WARN/ERROR
  std::string webRoot = "./web"; // 内置网页静态目录(GET / 返回 index.html)

  // ---- 海康 SDK ----
  std::string sdkLibDir = "./sdklib"; // libhcnetsdk.so 与 HCNetSDKCom/ 所在目录
  std::string sdkLogDir = "./log/sdk";
  int sdkLogLevel = 3;           // SDK 自身日志级别: 0-关闭 1-error 2-error+debug 3-全部
  int connectTimeoutMs = 5000;   // SDK 连接设备超时(NET_DVR_SetConnectTime)
  int reconnectIntervalMs = 10000;
  int recvTimeoutMs = 10000;     // SDK 接收超时，不等同于整个业务请求的硬截止时间

  // ---- 实时抓图 ----
  int snapshotWorkers = 32;
  int snapshotMaxCachedDevices = 128;
  int snapshotRequestTimeoutSeconds = 240;
  int snapshotMaxQueued = 1024; // 全局等待数，不含执行中
  int snapshotPerDeviceQueued = 64;
  int snapshotIdleSeconds = 300;
  int snapshotQueueTimeoutSeconds = 180;
  int snapshotImageMemoryMiB = 512;
  int snapshotMaxImageMiB = 16;

  // ---- 录像查询（独立于下载和抓图） ----
  int recordSearchMaxConcurrency = 4;
  int recordSearchMaxQueued = 64;

  // ---- 下载任务 ----
  std::string outputDir = "./download"; // 录像产物保存目录
  int maxConcurrency = 2;        // 最大并发下载数(工作线程数)
  int maxPendingTasks = 100;     // 排队+执行中的任务总数上限
  int pollIntervalMs = 1000;     // 下载进度轮询间隔
  int precheck = 1;              // 下载前先查询该时段是否有录像, 便于给出精确错误
  int taskTtlSeconds = 86400;    // 已完结任务记录及其产物文件的保留时长(秒)
  int maxDownloadSeconds = 14400; // 单任务下载时长上限, 0=不限制
  int mediaMaxDownloadSeconds = 7200; // MP4 回放窗口上限
  int maxRangeHours = 0;         // 单次下载时间跨度上限(小时), 0=不限制
  int taskHistoryMax = 500;      // 内存中保留的最大任务记录条数

  // path: 配置文件路径, 文件不存在时直接使用默认值+环境变量
  static AppConfig load(const std::string &path);
};
