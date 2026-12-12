#pragma once
// 录像下载请求与结果的数据模型，不依赖 HTTP、SDK 或 FFmpeg。

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "common/time_util.hpp"

namespace hkmedia {

struct DownloadRequest {
    std::FILE *output = nullptr;
    std::string scratch_dir;
    std::string host;
    int port = 8000;
    std::string username;
    std::string password;
    int channel = 1;
    int stream_type = 0;
    int live_seconds = 0; // nonzero: capture a live ES clip rather than a playback range
    int clip_seconds = 0; // clip bound for planned downloads only
    size_t max_es_bytes = 0; // 0 preserves the manual download API behavior
    NvrTime start_time, end_time;
    int64_t start_ms = 0, end_ms = 0;
    int timeout_ms = 120000;    // 整体截止时间（上限 600000）
    std::string endpoint() const {
        return host + ":" + std::to_string(port) + "/ch" + std::to_string(channel);
    }
};

struct DownloadResult {
    std::string codec;
    uint64_t mp4_bytes = 0;
    NvrTime first_osd, last_osd;      // 实际保存的首末帧 SDK 日历时间
    int64_t duration_ms = 0;          // 实际 MP4 播放时长，含末帧显示时长
    uint32_t width = 0, height = 0;
    uint64_t received_frames = 0;
    int64_t elapsed_ms = 0;
    size_t es_bytes = 0;              // 裸码流字节数（封装前）
};

} // 命名空间 hkmedia
