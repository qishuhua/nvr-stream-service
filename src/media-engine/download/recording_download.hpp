#pragma once
// 录像下载：
//   NET_DVR_PlayBackByTime_V40 按时间窗口拉回放流 → SDK ES 回调（帧级裸码流）
//   → 将 annexb 裸流写入临时文件并记录每帧 SDK 媒体相对毫秒
//   → FFmpeg mp4 muxer 直接封装（不重编码，纯 copy）
//   → 将 MP4 写入任务文件。
//
// 封装细节：
//   - extradata：从码流里提取 SPS/PPS（HEVC: VPS/SPS/PPS），以 annexb 形式交给
//     mov muxer（其内部自动转 avcC/hvcC）——与 `ffmpeg -i in.h264 -c copy out.mp4`
//     同一官方路径；
//   - pts：每帧 SDK 媒体时间戳相对首个 I 帧的毫秒数（timebase 1/1000）；
//   - dts：仅接收 I/P 帧，显式设为 pts；缺少可靠 DTS 的 B 帧返回不支持。

#include <HCNetSDK.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <functional>
#include <string>
#include <vector>

#include "config/config.hpp"
#include "model/download_types.hpp"
#include "sdk/es_queue.hpp"
#include "sdk/sdk_codec.hpp"
#include "sdk/sdk_env.hpp"
#include "common/time_util.hpp"

namespace hkmedia {

class RecordingDownload {
public:
    RecordingDownload(LoginSession& session, const DownloadRequest& req, const Config& cfg);

    // 阻塞直到窗口数据拉齐并封装完成 / 超时 / 失败。
    DownloadResult run();
    void set_continue_check(std::function<bool()> check) { continue_check_ = std::move(check); }

private:
    friend struct RecordingDownloadTestAccess;
    // 拉流阶段收集的帧索引（临时文件偏移、帧大小、时间戳和关键帧标记）
    struct FrameRef {
        size_t offset;
        size_t size;
        int64_t pts_ms;   // SDK 媒体时间戳，相对首帧
        bool key;
        NvrTime osd;
    };

    // ---- SDK 交互（与 HistoryCapture 同骨架）----
    void open_playback();
    void open_live();
    bool playback_control(DWORD code, const char* what);
    void control_tick(int64_t now);
    static void CALLBACK es_callback(LONG, NET_DVR_PACKET_INFO_EX*, void*) noexcept;
    void report_failure(const std::string& reason);
    bool take_failure(std::string& reason);

    // ---- 封装阶段 ----
    // 从裸码流提取参数集（annexb SPS+PPS / VPS+SPS+PPS）；找不到返回空。
    std::vector<uint8_t> extract_parameter_sets(SdkVideoCodec codec) const;
    // annexb 帧 + pts → mp4。纯 remux（无解码/编码），CPU 占用极低。
    uint64_t remux_to_mp4(SdkVideoCodec codec) const;

    std::function<bool()> continue_check_;
    LoginSession& session_;
    const DownloadRequest& req_;
    const Config& cfg_;
    const std::string log_name_;
    const std::string request_id_;

    LONG play_handle_ = -1;
    EsQueue queue_;

    // 回调线程 ↔ 消费线程共享状态
    std::atomic<bool> done_{false};
    std::atomic<bool> callback_failed_{false};
    std::mutex failure_mu_;
    std::string failure_reason_;
    std::atomic<int64_t> last_rx_ms_{0};
    std::atomic<uint64_t> rx_frames_{0};

    // 仅消费线程访问
    bool eof_seen_ = false;
    bool paused_ = false;
    DWORD last_progress_ = 0xffffffff;
    int64_t next_keepalive_ms_ = 0;
    const uint8_t *es_data_ = nullptr;
    size_t es_size_ = 0;
    std::vector<FrameRef> frames_;
    int64_t first_osd_ms_ = INT64_MIN;
    uint64_t first_pts_ = 0;
    int64_t playback_duration_ms_ = 0;
    NvrTime first_osd_{}, last_osd_{};
    uint32_t width_ = 0, height_ = 0;
};

} // namespace hkmedia
