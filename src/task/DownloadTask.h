#pragma once

#include "HCNetSDK.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

enum class TaskStatus { kQueued, kRunning, kCompleted, kFailed, kCanceled, kInterrupted };

inline const char *taskStatusName(TaskStatus s) {
  switch (s) {
    case TaskStatus::kQueued: return "QUEUED";
    case TaskStatus::kRunning: return "RUNNING";
    case TaskStatus::kCompleted: return "COMPLETED";
    case TaskStatus::kFailed: return "FAILED";
    case TaskStatus::kCanceled: return "CANCELED";
    case TaskStatus::kInterrupted: return "INTERRUPTED";
  }
  return "UNKNOWN";
}

inline bool taskTerminal(TaskStatus s) {
  return s == TaskStatus::kCompleted || s == TaskStatus::kFailed || s == TaskStatus::kCanceled || s == TaskStatus::kInterrupted;
}

// 下载任务: 请求参数一次写定, 运行状态跨线程读写
//   - 原子字段: status / progress / downloadedBytes / cancelRequested
//   - 其余字段由 mtx 保护
struct DownloadTask {
  std::string taskId;
  std::string artifactFingerprint;  // Set before enqueue, never returned to clients.

  // ---- 请求参数(创建后只读) ----
  std::string ip;
  int port = 8000;
  std::string username;
  std::string password;
  int channel = 1;
  std::string mode = "mp4";
  int streamType = 0;
  int mediaTimeoutMs = 0;
  std::string startTime;  // 原始入参字符串
  std::string endTime;
  NET_DVR_TIME dvrStart{};
  NET_DVR_TIME dvrStop{};

  // ---- 运行状态 ----
  std::atomic<TaskStatus> status{TaskStatus::kQueued};
  std::atomic<int> progress{0};               // 0-100
  std::atomic<uint64_t> downloadedBytes{0};   // 已写入字节数
  std::atomic<bool> cancelRequested{false};   // 置 true 后任务在下一个轮询点退出

  std::mutex mtx;  // 保护以下字段
  std::string stage;         // 当前阶段: 登录设备/查询录像/下载中...
  std::string error;         // 失败原因
  std::string artifactId;   // Published only after successful database commit.
  std::string fileName;      // 产物文件名(服务端生成, 不含路径)
  std::string mediaFirstOsd, mediaLastOsd, mediaErrorCode;
  int mediaErrorStatus = 0;
  int64_t mediaDurationMs = 0, mediaElapsedMs = 0;
  uint64_t mediaFrames = 0;
  uint32_t mediaWidth = 0, mediaHeight = 0;
  std::string deviceSerial;  // 登录后回填
  int64_t createdMs = 0;
  int64_t startedMs = 0;
  int64_t finishedMs = 0;
};
