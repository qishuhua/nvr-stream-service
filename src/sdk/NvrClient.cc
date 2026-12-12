#include "sdk/NvrClient.h"

#include "sdk/HikSdk.h"

#include <chrono>
#include <cstring>
#include <thread>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

namespace {

// 字符串清洗: 不可见字符替换为 '.', 用于设备文件名/序列号展示
std::string printable(std::string s) {
  for (char &ch : s) {
    if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) > 0x7e) ch = '.';
  }
  return s;
}

std::string takeString(const char *buf, size_t cap) {
  return std::string(buf ? buf : "", buf ? strnlen(buf, cap) : 0);
}

}  // namespace

NvrClient::NvrClient(std::string ip, int port, std::string username, std::string password)
    : ip_(std::move(ip)),
      username_(std::move(username)),
      password_(std::move(password)),
      port_(port) {}

NvrClient::~NvrClient() {
  if (userId_ >= 0) {
    NET_DVR_Logout_V30(userId_);
    userId_ = -1;
  }
}

bool NvrClient::login(std::string &err) {
  if (userId_ >= 0) return true;  // 已登录

  NET_DVR_USER_LOGIN_INFO loginInfo{};
  NET_DVR_DEVICEINFO_V40 deviceInfo{};

  loginInfo.bUseAsynLogin = FALSE;  // 同步登录
  loginInfo.byLoginMode = 0;        // 0-私有协议
  loginInfo.byHttps = 0;
  loginInfo.wPort = static_cast<WORD>(port_);
  std::strncpy(loginInfo.sDeviceAddress, ip_.c_str(), NET_DVR_DEV_ADDRESS_MAX_LEN - 1);
  std::strncpy(loginInfo.sUserName, username_.c_str(), NET_DVR_LOGIN_USERNAME_MAX_LEN - 1);
  std::strncpy(loginInfo.sPassword, password_.c_str(), NET_DVR_LOGIN_PASSWD_MAX_LEN - 1);

  const LONG userId = NET_DVR_Login_V40(&loginInfo, &deviceInfo);
  if (userId < 0) {
    err = "登录设备失败(" + ip_ + ":" + std::to_string(port_) + "), " + HikSdk::lastError();
    return false;
  }
  userId_ = userId;
  serial_ = printable(takeString(reinterpret_cast<const char *>(deviceInfo.struDeviceV30.sSerialNumber),
                                  sizeof(deviceInfo.struDeviceV30.sSerialNumber)));
  return true;
}

bool NvrClient::captureJpeg(int channel, std::string &jpeg,
                            unsigned int &sdkError, std::string &err,
                            const std::function<bool(size_t)> &reserveMemory,
                            int jpegQuality, int pictureSize, size_t maxImageBytes) {
  jpeg.clear();
  sdkError = 0;
  NET_DVR_JPEGPARA params{};
  params.wPicSize = static_cast<WORD>(pictureSize);
  params.wPicQuality = static_cast<WORD>(jpegQuality);
  for (DWORD capacity = 1024 * 1024; capacity <= maxImageBytes; capacity *= 2) {
    // 覆盖 string 扩容时新旧存储短暂共存及结束符，预算保持到 HTTP 发送结束。
    if (reserveMemory && !reserveMemory(static_cast<size_t>(capacity) * 2 + 2)) {
      sdkError = 0;
      err = "图片内存预算已满，请稍后重试";
      jpeg.clear();
      return false;
    }
    jpeg.resize(capacity);
    DWORD returned = 0;
    if (NET_DVR_CaptureJPEGPicture_NEW(userId_, channel, &params,
                                       jpeg.data(), capacity, &returned)) {
      if (returned < 2 || returned > capacity ||
          static_cast<unsigned char>(jpeg[0]) != 0xff ||
          static_cast<unsigned char>(jpeg[1]) != 0xd8) {
        err = "设备返回的 JPEG 数据无效";
        jpeg.clear();
        return false;
      }
      jpeg.resize(returned);
      sdkError = 0;
      return true;
    }
    sdkError = NET_DVR_GetLastError();
    if (sdkError != NET_DVR_NOENOUGH_BUF) break;
  }
  jpeg.clear();
  err = "抓图失败: SDK错误(" + std::to_string(sdkError) + "): " +
        HikSdk::errorMessage(sdkError);
  return false;
}

bool NvrClient::findRecordFiles(int channel,
                                const NET_DVR_TIME &start,
                                const NET_DVR_TIME &stop,
                                std::vector<RecordFileInfo> &files,
                                std::string &err,
                                const std::function<bool()> &shouldContinue,
                                bool firstOnly) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  auto permitted = [&] {
    if (shouldContinue && !shouldContinue()) { err = "录像查询已取消或任务超时"; return false; }
    if (std::chrono::steady_clock::now() >= deadline) { err = "录像查询总耗时超过60秒"; return false; }
    return true;
  };
  if (!permitted()) return false;
  NET_DVR_FILECOND cond{};
  cond.lChannel = channel;
  cond.dwFileType = 0xff;  // 全部录像类型(仅定时录像为 0), 部分老设备不支持 0xff 时可改为 0
  cond.dwIsLocked = 0xff;  // 全部(含加锁文件)
  cond.struStartTime = start;
  cond.struStopTime = stop;

  const LONG findHandle = NET_DVR_FindFile_V30(userId_, &cond);
  if (findHandle < 0) {
    err = "查询录像文件失败, " + HikSdk::lastError();
    return false;
  }

  struct FindGuard {
    LONG handle;
    ~FindGuard() { NET_DVR_FindClose_V30(handle); }
  } guard{findHandle};
  while (true) {
    if (!permitted()) return false;
    NET_DVR_FINDDATA_V30 data{};
    const LONG r = NET_DVR_FindNextFile_V30(findHandle, &data);
    if (!permitted()) return false;
    if (r == NET_DVR_FILE_SUCCESS) {
      if (files.size() >= 10000) { err = "录像结果超过10000条，请缩小查询时间范围"; return false; }
      RecordFileInfo f;
      f.fileName = printable(takeString(data.sFileName, sizeof(data.sFileName)));
      f.startTime = data.struStartTime;
      f.stopTime = data.struStopTime;
      f.fileSize = data.dwFileSize;
      files.push_back(std::move(f));
      if (firstOnly) return true;
      continue;
    }
    if (r == NET_DVR_ISFINDING) {
      // 1002: 正在检索, 间隔 50ms 重试
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    if (r == NET_DVR_NOMOREFILE || r == NET_DVR_FILE_NOFIND) {
      break;  // 遍历结束
    }
    // NET_DVR_FILE_EXCEPTION(1004) / NET_DVR_FIND_TIMEOUT(1005) / 其他
    err = "查询录像文件异常(结果码 " + std::to_string(r) + "), " + HikSdk::lastError();
    return false;
  }
  return true;
}

NvrClient::DownloadResult NvrClient::downloadByTime(int channel,
                                                    const NET_DVR_TIME &start,
                                                    const NET_DVR_TIME &stop,
                                                    const std::string &savePath,
                                                    int pollIntervalMs,
                                                    const std::function<bool(int)> &onProgress,
                                                    std::string &err) {
  if (userId_ < 0) {
    err = "尚未登录设备";
    return DownloadResult::kFailed;
  }
  if (savePath.empty() || savePath.size() >= NET_SDK_MAX_FILE_PATH) {
    err = "保存路径为空或超过 " + std::to_string(NET_SDK_MAX_FILE_PATH) + " 字符限制";
    return DownloadResult::kFailed;
  }
  char pathBuf[NET_SDK_MAX_FILE_PATH] = {0};
  if (onProgress && !onProgress(0)) return DownloadResult::kCanceled;
  std::strncpy(pathBuf, savePath.c_str(), NET_SDK_MAX_FILE_PATH - 1);

  // 检查并预创建实际产物，而非只测试同目录中的另一个临时文件。
  // O_EXCL 避免覆盖已有文件或跟随符号链接；任务管理器负责清理分片。
  const int fd = ::open(pathBuf, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0) {
    const int code = errno;
    err = "创建下载文件失败: " + savePath + ", errno=" + std::to_string(code) +
          " (" + std::strerror(code) + "), uid=" + std::to_string(::geteuid());
    std::fprintf(stderr, "[download-file] %s\n", err.c_str());
    return DownloadResult::kFailed;
  }
  ::close(fd);
  std::fprintf(stderr, "[download-file] uid=%u path=%s created mode=0600\n",
               static_cast<unsigned>(::geteuid()), pathBuf);

  // 按时间下载: 与官方 consoleDemo 一致的标准流程
  //   GetFileByTime_V40(启动) -> PlayBackControl(PLAYSTART)(开始传输)
  //   -> 轮询 GetDownloadPos(0-100) -> StopGetFile
  NET_DVR_PLAYCOND cond{};
  cond.dwChannel = static_cast<DWORD>(channel);
  cond.struStartTime = start;
  cond.struStopTime = stop;

  const LONG handle = NET_DVR_GetFileByTime_V40(userId_, pathBuf, &cond);
  if (handle < 0) {
    err = "启动下载失败, " + HikSdk::lastError() + ", 保存路径: " + savePath;
    std::fprintf(stderr, "[download-file] %s\n", err.c_str());
    return DownloadResult::kFailed;
  }

  struct DownloadGuard {
    LONG handle;
    ~DownloadGuard() { NET_DVR_StopGetFile(handle); }
  } guard{handle};
  if (onProgress && !onProgress(0)) return DownloadResult::kCanceled;
  if (!NET_DVR_PlayBackControl(handle, NET_DVR_PLAYSTART, 0, nullptr)) {
    err = "开始下载传输失败, " + HikSdk::lastError();
    return DownloadResult::kFailed;
  }

  const auto interval = std::chrono::milliseconds(pollIntervalMs > 0 ? pollIntervalMs : 1000);
  while (true) {
    const int pos = NET_DVR_GetDownloadPos(handle);
    if (pos < 0 || pos > 100) {
      err = "下载中断(进度码 " + std::to_string(pos) + "), " + HikSdk::lastError();
      return DownloadResult::kFailed;
    }
    if (onProgress && !onProgress(pos)) {
      return DownloadResult::kCanceled;
    }
    if (pos == 100) {
      break;
    }
    std::this_thread::sleep_for(interval);
  }

  return DownloadResult::kOk;
}
