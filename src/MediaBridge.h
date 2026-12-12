#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct MediaCaptureRequest {
  std::string host, username, password, time;
  int port = 8000, channel = 1, streamType = 0, timeoutMs = 15000, jpegQuality = 1;
};
struct MediaCaptureResult {
  int status = 500;
  std::string code, message, osd;
  std::vector<uint8_t> jpeg;
  uint32_t frame = 0, width = 0, height = 0;
  int64_t elapsedMs = 0;
};
MediaCaptureResult captureHistory(const MediaCaptureRequest &request);

#include <functional>
struct MediaDownloadRequest {
  std::string host, username, password, start, end;
  int port = 8000, channel = 1, streamType = 0, timeoutMs = 14400000;
  int maxDownloadSeconds = 7200;
  std::string scratchDir;
  std::FILE *output = nullptr;
};
struct MediaDownloadResult {
  int status = 500;
  std::string code, message;
  uint64_t bytes = 0;
  std::string firstOsd, lastOsd, codec;
  int64_t durationMs = 0, elapsedMs = 0;
  uint64_t frames = 0;
  uint32_t width = 0, height = 0;
};
MediaDownloadResult downloadMp4(const MediaDownloadRequest &, const std::function<bool()> &);
