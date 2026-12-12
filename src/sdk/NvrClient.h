#pragma once

#include "HCNetSDK.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// 录像文件信息(来自 NET_DVR_FindFile_V30 查询结果)
struct RecordFileInfo {
  std::string fileName;  // 设备侧文件名(已清洗不可见字符)
  NET_DVR_TIME startTime{};
  NET_DVR_TIME stopTime{};
  uint32_t fileSize = 0;  // 字节
};

// 单台 NVR 的会话封装: 登录 -> 查询/下载 -> 析构登出
// 非线程安全: 每个下载任务独占一个实例
class NvrClient {
 public:
  enum class DownloadResult { kOk, kCanceled, kFailed };

  NvrClient(std::string ip, int port, std::string username, std::string password);
  ~NvrClient();

  NvrClient(const NvrClient &) = delete;
  NvrClient &operator=(const NvrClient &) = delete;

  // 同步登录(私有协议 byLoginMode=0)
  bool login(std::string &err);

  // 当前画面 JPEG，纯内存，缓冲上限可配置。
  bool captureJpeg(int channel, std::string &jpeg, unsigned int &sdkError,
                   std::string &err,
                   const std::function<bool(size_t)> &reserveMemory = {},
                   int jpegQuality = 0, int pictureSize = 255, size_t maxImageBytes = 16ULL * 1024 * 1024);

  // 查询时间段内该通道的录像文件列表
  bool findRecordFiles(int channel,
                       const NET_DVR_TIME &start,
                       const NET_DVR_TIME &stop,
                       std::vector<RecordFileInfo> &files,
                       std::string &err,
                       const std::function<bool()> &shouldContinue = {},
                       bool firstOnly = false);

  // 按时间下载到 savePath: SDK 内部写文件, 轮询进度并回调 onProgress(pos, 0-100)
  // onProgress 返回 false 表示请求取消; pollIntervalMs 为轮询间隔(毫秒)
  DownloadResult downloadByTime(int channel,
                                const NET_DVR_TIME &start,
                                const NET_DVR_TIME &stop,
                                const std::string &savePath,
                                int pollIntervalMs,
                                const std::function<bool(int)> &onProgress,
                                std::string &err);

  // 登录后可用: 设备序列号
  const std::string &serialNumber() const { return serial_; }

 private:
  std::string ip_;
  std::string username_;
  std::string password_;
  int port_ = 8000;
  LONG userId_ = -1;
  std::string serial_;
};
