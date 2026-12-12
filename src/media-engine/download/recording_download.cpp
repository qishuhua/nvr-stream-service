#include "download/recording_download.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "common/app_log.hpp"
#include "common/error.hpp"
#include "media/ff_util.hpp"
#include "download/mp4_timeline.hpp"
#include "sdk/channel_query.hpp"
#include "sdk/es_log.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/rational.h>
}

namespace hkmedia {

namespace {

constexpr DWORD kPacketTypeI = 1, kPacketTypeB = 2, kPacketTypeP = 3;

void check_ffmpeg(int ret, const std::string& what) {
    if (ret < 0) throw std::runtime_error(what + ": " + ff_error(ret));
}

// 封装器使用可定位文件，回写 MP4 索引时保留随机访问能力。
// FFmpeg 7 made AVIO write buffers const. Match the installed signature.
#if LIBAVFORMAT_VERSION_MAJOR >= 61
int file_write(void* opaque, const uint8_t* data, int size) {
#else
int file_write(void* opaque, uint8_t* data, int size) {
#endif
    auto* file = static_cast<std::FILE*>(opaque);
    if (size <= 0) return size;
    const size_t written = std::fwrite(data, 1, static_cast<size_t>(size), file);
    return written == static_cast<size_t>(size) ? size : AVERROR(errno ? errno : EIO);
}
int64_t file_seek(void* opaque, int64_t offset, int whence) {
    auto* file = static_cast<std::FILE*>(opaque);
    if (whence == AVSEEK_SIZE) {
        const off_t current = ftello(file);
        if (current < 0 || fseeko(file, 0, SEEK_END) != 0) return AVERROR(errno);
        const off_t size = ftello(file);
        if (size < 0 || fseeko(file, current, SEEK_SET) != 0) return AVERROR(errno);
        return size;
    }
    const int origin = whence & ~AVSEEK_FORCE;
    if (origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END) return AVERROR(EINVAL);
    if (fseeko(file, static_cast<off_t>(offset), origin) != 0) return AVERROR(errno);
    const off_t position = ftello(file);
    return position < 0 ? AVERROR(errno) : position;
}

} // namespace

RecordingDownload::RecordingDownload(LoginSession& session, const DownloadRequest& req,
                                     const Config& cfg)
    : session_(session),
      req_(req),
      cfg_(cfg),
      log_name_("download/" + req.endpoint()),
      request_id_(current_request_id()),
      queue_(cfg.queue_high_bytes * 2) {}

// ---------------------------------------------------------------------------
// SDK 交互
// ---------------------------------------------------------------------------

void RecordingDownload::open_playback() {
    NET_DVR_VOD_PARA vod{};
    vod.dwSize = sizeof(vod);
    vod.struIDInfo.dwSize = sizeof(vod.struIDInfo);
    vod.struIDInfo.dwChannel = static_cast<DWORD>(req_.channel);
    // SDK 按时间回放接口按秒接收请求起止时间。
    const NvrTime& begin = req_.start_time;
    vod.struBeginTime.dwYear = begin.year;
    vod.struBeginTime.dwMonth = begin.month;
    vod.struBeginTime.dwDay = begin.day;
    vod.struBeginTime.dwHour = begin.hour;
    vod.struBeginTime.dwMinute = begin.minute;
    vod.struBeginTime.dwSecond = begin.second;
    const NvrTime& end = req_.end_time;
    vod.struEndTime.dwYear = end.year;
    vod.struEndTime.dwMonth = end.month;
    vod.struEndTime.dwDay = end.day;
    vod.struEndTime.dwHour = end.hour;
    vod.struEndTime.dwMinute = end.minute;
    vod.struEndTime.dwSecond = end.second;
    vod.byStreamType = static_cast<BYTE>(req_.stream_type);
    vod.byDrawFrame = 0;  // 完整帧率下载
    vod.hWnd = 0;

    const int64_t opened_ms = steady_ms();
    log_info(log_name_, "playback.open.start user_id=" + std::to_string(session_.user_id()) +
                          " requested_begin=" + req_.start_time.text() +
                          " requested_end=" + req_.end_time.text() + " sdk_begin=" + begin.text() +
                          " sdk_end=" + end.text() + " stream_type=" +
                          std::to_string(req_.stream_type) + " draw_frame=0");
    play_handle_ = NET_DVR_PlayBackByTime_V40(session_.user_id(), &vod);
    if (play_handle_ < 0) {
        const DWORD err = NET_DVR_GetLastError();
        const bool network = err == NET_DVR_NETWORK_FAIL_CONNECT ||
                             err == NET_DVR_NETWORK_SEND_ERROR ||
                             err == NET_DVR_NETWORK_RECV_TIMEOUT;
        if (network)
            throw CaptureError(502, "playback_open_failed",
                               "启动回放失败（网络） " + req_.endpoint() +
                                   "，SDK 错误码 " + std::to_string(err));
        throw CaptureError(404, "no_recording",
                           "该时间段没有可回放的录像 " + req_.endpoint() + " @ " +
                               req_.start_time.text() + " ~ " + req_.end_time.text() +
                               "，SDK 错误码 " + std::to_string(err));
    }
    log_info(log_name_, "playback.open.complete play_handle=" + std::to_string(play_handle_) +
                          " elapsed_ms=" + std::to_string(steady_ms() - opened_ms));
    if (!NET_DVR_SetPlayBackESCallBack(play_handle_, &RecordingDownload::es_callback, this))
        throw CaptureError(502, "playback_open_failed",
                           "SetPlayBackESCallBack 失败，SDK 错误码 " +
                               std::to_string(NET_DVR_GetLastError()));
    // 注册回调后必须显式 PLAYSTART 设备才开始推流（hk_video_test 已验证）；
    // V40 版本要求携带 4 字节文件偏移，0 = 从头开始。
    DWORD start_offset = 0;
    log_info(log_name_, "playback.start play_handle=" + std::to_string(play_handle_) +
                          " es_callback=registered start_offset=0");
    if (!NET_DVR_PlayBackControl_V40(play_handle_, NET_DVR_PLAYSTART,
                                     &start_offset, sizeof(start_offset),
                                     nullptr, nullptr))
        throw CaptureError(502, "playback_open_failed",
                           "PLAYSTART 失败，SDK 错误码 " +
                               std::to_string(NET_DVR_GetLastError()));
    log_info(log_name_, "playback.started play_handle=" + std::to_string(play_handle_));
}

void RecordingDownload::open_live() {
    NET_DVR_PREVIEWINFO preview{};
    preview.lChannel=static_cast<LONG>(req_.channel);
    preview.dwStreamType=static_cast<DWORD>(req_.stream_type);
    preview.dwLinkMode=0; // TCP
    preview.bBlocked=FALSE;
    play_handle_=NET_DVR_RealPlay_V40(session_.user_id(),&preview,nullptr,nullptr);
    if(play_handle_<0 || !NET_DVR_SetESRealPlayCallBack(play_handle_,&RecordingDownload::es_callback,this))
        throw CaptureError(502,"preview_open_failed","开始 SDK 实时取流失败，SDK 错误码 "+std::to_string(NET_DVR_GetLastError()));
}

bool RecordingDownload::playback_control(DWORD code, const char* what) {
    if (!NET_DVR_PlayBackControl_V40(play_handle_, code, nullptr, 0, nullptr, nullptr)) {
        log_warn(log_name_, std::string("回放控制失败 ") + what + " SDK=" +
                     std::to_string(NET_DVR_GetLastError()));
        return false;
    }
    log_info(log_name_, std::string("playback.control operation=") + what +
                          " play_handle=" + std::to_string(play_handle_) +
                          " queue_bytes=" + std::to_string(queue_.bytes()));
    return true;
}

void RecordingDownload::control_tick(int64_t now) {
    DWORD progress = 0;
    DWORD length = sizeof(progress);
    if (NET_DVR_PlayBackControl_V40(play_handle_, NET_DVR_PLAYGETPOS, nullptr, 0,
                                    &progress, &length) &&
        length == sizeof(progress)) {
        if (progress != last_progress_) {
            log_info(log_name_, "playback.progress value=" + std::to_string(progress) +
                                  " received_frames=" + std::to_string(rx_frames_.load()) +
                                  " queue_bytes=" + std::to_string(queue_.bytes()));
            last_progress_ = progress;
        }
        if (progress == 200)
            throw CaptureError(502, "playback_error",
                               "NVR 回放进度上报错误(200) " + req_.endpoint());
        if (progress == 100) eof_seen_ = true;
    }
    if (now >= next_keepalive_ms_) {
        NET_DVR_PlayBackControl_V40(play_handle_, NET_DVR_KEEPALIVE, nullptr, 0, nullptr,
                                    nullptr);
        next_keepalive_ms_ = now + 2000;
    }
    if (eof_seen_ && now - last_rx_ms_.load(std::memory_order_relaxed) > cfg_.eof_quiet_ms)
        queue_.close();
}

void RecordingDownload::report_failure(const std::string& reason) {
    if (!callback_failed_.exchange(true)) {
        std::lock_guard<std::mutex> lock(failure_mu_);
        failure_reason_ = reason;
    }
    queue_.close();
    log_error(log_name_, reason);
}

bool RecordingDownload::take_failure(std::string& reason) {
    if (!callback_failed_.load()) return false;
    std::lock_guard<std::mutex> lock(failure_mu_);
    reason = failure_reason_;
    return true;
}

void CALLBACK RecordingDownload::es_callback(LONG, NET_DVR_PACKET_INFO_EX* info,
                                             void* opaque) noexcept {
    auto* self = static_cast<RecordingDownload*>(opaque);
    if (!self || !info || self->done_.load(std::memory_order_relaxed)) return;
    RequestLogScope request_scope(self->request_id_);
    const DWORD type = info->dwPacketType;
    if (type != kPacketTypeI && type != kPacketTypeB && type != kPacketTypeP) return;
    try {
        if (!info->pPacketBuffer || info->dwPacketSize == 0) {
            self->report_failure("SDK 返回了空的 ES 视频帧");
            return;
        }
        EsPacket packet;
        packet.bytes.assign(info->pPacketBuffer,
                            info->pPacketBuffer + info->dwPacketSize);
        packet.packet_type = type;
        packet.packet_mode = info->dwPacketMode;
        packet.width = info->wWidth;
        packet.height = info->wHeight;
        packet.pts = (static_cast<uint64_t>(info->dwTimeStampHigh) << 32) |
                     static_cast<uint64_t>(info->dwTimeStamp);
        packet.osd.year = info->dwYear;
        packet.osd.month = info->dwMonth;
        packet.osd.day = info->dwDay;
        packet.osd.hour = info->dwHour;
        packet.osd.minute = info->dwMinute;
        packet.osd.second = info->dwSecond;
        packet.osd.millisecond = info->dwMillisecond;
        packet.osd_ms = nvr_time_to_ms(packet.osd);
        packet.frame_no = info->dwFrameNum;
        log_es_packet(self->log_name_, self->play_handle_, packet, self->rx_frames_.load() == 0);
        const PushStatus pushed = self->queue_.try_push(std::move(packet));
        if (pushed == PushStatus::Full) {
            self->report_failure(
                "回放 ES 缓冲溢出 queue_bytes=" + std::to_string(self->queue_.bytes()));
            return;
        }
        if (pushed == PushStatus::Closed) return;
        self->rx_frames_.fetch_add(1, std::memory_order_relaxed);
        self->last_rx_ms_.store(steady_ms(), std::memory_order_relaxed);
    } catch (const std::exception& e) {
        try {
            self->report_failure(std::string("ES 回调异常: ") + e.what());
        } catch (...) {
        }
    } catch (...) {
        try {
            self->report_failure("ES 回调异常: 未知");
        } catch (...) {
        }
    }
}

// ---------------------------------------------------------------------------
// 参数集提取：扫描 annexb 码流，收集 SPS/PPS（HEVC: VPS/SPS/PPS），保留原始
// start code 拼接。凑齐即止；扫完整个缓冲仍缺 → 空。
// ---------------------------------------------------------------------------

std::vector<uint8_t> RecordingDownload::extract_parameter_sets(SdkVideoCodec codec) const {
    std::vector<uint8_t> sps, pps, vps, out;
    bool have_sps = false, have_pps = false, have_vps = false;
    const uint8_t* data = es_data_;
    const size_t size = es_size_;
    size_t i = 0;
    while (i + 3 < size) {
        // 定位 start code（00 00 01，兼容前置 00）
        if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1) {
            ++i;
            continue;
        }
        const uint8_t* nal = data + i + 3;
        const size_t nal_begin = i + 3;
        // 找下一个 start code（或末尾）确定本 NAL 长度
        size_t j = nal_begin;
        while (j + 3 <= size &&
               !(data[j] == 0 && data[j + 1] == 0 && data[j + 2] == 1))
            ++j;
        size_t nal_end = j;
        while (nal_end > nal_begin && data[nal_end - 1] == 0) --nal_end;  // 去 trailing zero
        if (nal_end > nal_begin) {
            const uint8_t header = nal[0];
            const uint32_t nal_type = codec == SdkVideoCodec::HEVC
                                          ? ((header >> 1) & 0x3F)
                                          : (header & 0x1F);
            const size_t len = nal_end - nal_begin;
            const auto append = [&](std::vector<uint8_t>& dst) {
                const uint8_t start4[] = {0, 0, 0, 1};
                dst.insert(dst.end(), start4, start4 + 4);
                dst.insert(dst.end(), nal, nal + len);
            };
            if (codec == SdkVideoCodec::HEVC) {
                if (nal_type == 32 && !have_vps) { append(vps); have_vps = true; }
                if (nal_type == 33 && !have_sps) { append(sps); have_sps = true; }
                if (nal_type == 34 && !have_pps) { append(pps); have_pps = true; }
            } else {
                if (nal_type == 7 && !have_sps) { append(sps); have_sps = true; }
                if (nal_type == 8 && !have_pps) { append(pps); have_pps = true; }
            }
        }
        i = j;
        const bool complete = codec == SdkVideoCodec::HEVC
                                  ? (have_vps && have_sps && have_pps)
                                  : (have_sps && have_pps);
        if (complete) break;
    }
    if (codec == SdkVideoCodec::HEVC) {
        if (!(have_vps && have_sps && have_pps)) return {};
        out.insert(out.end(), vps.begin(), vps.end());
        out.insert(out.end(), sps.begin(), sps.end());
        out.insert(out.end(), pps.begin(), pps.end());
    } else {
        if (!(have_sps && have_pps)) return {};
        out.insert(out.end(), sps.begin(), sps.end());
        out.insert(out.end(), pps.begin(), pps.end());
    }
    return out;
}

// ---------------------------------------------------------------------------
// annexb → mp4（纯 remux）
// ---------------------------------------------------------------------------

uint64_t RecordingDownload::remux_to_mp4(SdkVideoCodec codec) const {
    const int64_t remux_started_ms = steady_ms();
    log_info(log_name_, "mp4.remux.start codec=" + std::string(sdk_codec_name(codec)) +
                          " frames=" + std::to_string(frames_.size()) +
                          " es_bytes=" + std::to_string(es_size_) +
                          " width=" + std::to_string(width_) + " height=" + std::to_string(height_) +
                          " duration_ms=" + std::to_string(playback_duration_ms_));
    const std::vector<uint8_t> extradata = extract_parameter_sets(codec);
    if (extradata.empty())
        throw CaptureError(502, "remux_failed",
                           "未能从码流提取参数集（SPS/PPS" +
                               std::string(codec == SdkVideoCodec::HEVC ? "/VPS" : "") +
                               "），无法封装 MP4");
    log_info(log_name_, "mp4.parameter_sets bytes=" + std::to_string(extradata.size()) +
                          " codec_tag=" + (codec == SdkVideoCodec::HEVC ? "hvc1" : "avc1"));

    std::vector<int64_t> pts;
    pts.reserve(frames_.size());
    for (const FrameRef& frame : frames_) pts.push_back(frame.pts_ms);
    const auto timeline = build_mp4_timeline(pts);

    struct FmtDestroy {
        void operator()(AVFormatContext* ctx) const noexcept {
            avformat_free_context(ctx);
        }
    };
    std::unique_ptr<AVFormatContext, FmtDestroy> out;
    {
        AVFormatContext* raw = nullptr;
        check_ffmpeg(avformat_alloc_output_context2(&raw, nullptr, "mp4", nullptr),
                     "avformat_alloc_output_context2(mp4)");
        out.reset(raw);
    }
    AVStream* stream = avformat_new_stream(out.get(), nullptr);
    if (!stream) throw std::bad_alloc();
    stream->id = 0;
    stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream->codecpar->codec_id =
        codec == SdkVideoCodec::HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    // 沿用参考写入器的 Apple 播放兼容标记，HEVC 参数集写入 hvcC。
    stream->codecpar->codec_tag =
        codec == SdkVideoCodec::HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
    stream->codecpar->width = static_cast<int>(width_);
    stream->codecpar->height = static_cast<int>(height_);
    stream->codecpar->format = AV_PIX_FMT_YUV420P;
    // annexb 形式的 extradata：mp4 muxer 写 avcC/hvcC box 时自动转换，
    // 同时把 annexb packet 重写为长度前缀格式（与 ffmpeg -c copy 相同路径）。
    // FFmpeg 解析参数集时允许向后读取，末尾必须补齐零填充。
    stream->codecpar->extradata = static_cast<uint8_t*>(
        av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    stream->codecpar->extradata_size = static_cast<int>(extradata.size());
    if (!stream->codecpar->extradata) throw std::bad_alloc();
    std::memcpy(stream->codecpar->extradata, extradata.data(), extradata.size());
    stream->time_base = AVRational{1, 1000};

    if (!req_.output) throw CaptureError(500, "remux_failed", "MP4 输出文件不可用");
    struct AvioDestroy {
        void operator()(AVIOContext* pb) const noexcept {
            if (!pb) return;
            // FFmpeg 可能替换缓冲区，释放时必须取上下文中的当前指针。
            av_freep(&pb->buffer);
            avio_context_free(&pb);
        }
    };
    // 写回调仍依赖 AVIO 的内部缓冲，空指针会在 avio_w8 等写入函数中崩溃。
    constexpr int io_buffer_size = 32 * 1024;
    auto* io_buffer = static_cast<uint8_t*>(av_malloc(io_buffer_size));
    if (!io_buffer) throw std::bad_alloc();
    std::unique_ptr<AVIOContext, AvioDestroy> pb(
        avio_alloc_context(io_buffer, io_buffer_size, 1, req_.output, nullptr, &file_write,
                           &file_seek));
    if (!pb) {
        av_free(io_buffer);
        throw std::bad_alloc();
    }
    out->pb = pb.get();
    out->flags |= AVFMT_FLAG_CUSTOM_IO;
    // 从接收到的首个 I 帧开始播放，不通过编辑列表裁剪。
    check_ffmpeg(av_opt_set(out->priv_data, "use_editlist", "0", 0), "关闭 MP4 编辑列表");

    struct PacketDestroy {
        void operator()(AVPacket* pkt) const noexcept { av_packet_free(&pkt); }
    };
    std::unique_ptr<AVPacket, PacketDestroy> pkt(av_packet_alloc());
    if (!pkt) throw std::bad_alloc();

    check_ffmpeg(avformat_write_header(out.get(), nullptr), "avformat_write_header(mp4)");
    log_info(log_name_, "mp4.header_written time_base=" + std::to_string(stream->time_base.num) +
                          "/" + std::to_string(stream->time_base.den) + " edit_list=0");
    for (size_t i = 0; i < frames_.size(); ++i) {
        if (continue_check_ && !continue_check_()) throw CaptureError(499, "canceled", "下载已取消或超时");
        const FrameRef& f = frames_[i];
        check_ffmpeg(av_new_packet(pkt.get(), static_cast<int>(f.size)), "av_new_packet");
        std::memcpy(pkt->data, es_data_ + f.offset, f.size);
        pkt->stream_index = 0;
        pkt->pos = -1;
        // OSD 日历时间可能校时回跳；封装使用 SDK 媒体 PTS 和显式 DTS。
        pkt->pts = av_rescale_q(f.pts_ms, AVRational{1, 1000}, stream->time_base);
        pkt->dts = av_rescale_q(timeline[i].dts_ms, AVRational{1, 1000}, stream->time_base);
        pkt->duration = av_rescale_q(timeline[i].duration_ms, AVRational{1, 1000},
                                    stream->time_base);
        if (f.key) pkt->flags |= AV_PKT_FLAG_KEY;
        const int ret = av_interleaved_write_frame(out.get(), pkt.get());
        av_packet_unref(pkt.get());  // interleaved 可能保留引用，unref 归还
        check_ffmpeg(ret, "av_interleaved_write_frame(mp4)");
    }
    check_ffmpeg(av_write_trailer(out.get()), "av_write_trailer(mp4)");
    avio_flush(pb.get());
    check_ffmpeg(pb->error, "avio_flush(mp4)");
    if (std::fflush(req_.output) != 0) throw CaptureError(500, "remux_failed", "写入 MP4 文件失败");
    const auto outputBytes = file_seek(req_.output, 0, AVSEEK_SIZE);
    if (outputBytes < 0) throw CaptureError(500, "remux_failed", "读取 MP4 文件大小失败");
    log_info(log_name_, "mp4.remux.complete mp4_bytes=" + std::to_string(outputBytes) +
                          " elapsed_ms=" + std::to_string(steady_ms() - remux_started_ms));
    return static_cast<uint64_t>(outputBytes);
}

// ---------------------------------------------------------------------------
// 主流程
// ---------------------------------------------------------------------------

DownloadResult RecordingDownload::run() {
    const int64_t started_ms = steady_ms();
    std::string scratch = req_.scratch_dir + "/.nvr-es-XXXXXX";
    std::vector<char> path(scratch.begin(), scratch.end());
    path.push_back('\0');
    const int scratchFd = mkstemp(path.data());
    if (scratchFd < 0) throw CaptureError(500, "scratch_failed", "创建录像临时文件失败");
    if (unlink(path.data()) != 0) { close(scratchFd); throw CaptureError(500, "scratch_failed", "清理录像临时文件失败"); }
    std::FILE *rawScratch = fdopen(scratchFd, "w+b");
    if (!rawScratch) { close(scratchFd); throw CaptureError(500, "scratch_failed", "打开录像临时文件失败"); }
    std::unique_ptr<std::FILE, decltype(&std::fclose)> scratchFile(rawScratch, &std::fclose);
    const int64_t deadline_ms = started_ms + req_.timeout_ms;
    next_keepalive_ms_ = started_ms + 2000;
    last_rx_ms_.store(started_ms, std::memory_order_relaxed);

    // 1) 编码类型（决定 mux 的 codec_id 与参数集类型）
    const SdkVideoCodec codec =
        query_channel_codec(session_.user_id(), req_.channel, req_.stream_type, log_name_)
            .codec;

    // 2) 启动按时间回放；RAII 保证先停回放再注销登录
    struct PlaybackGuard {
        RecordingDownload& self;
        ~PlaybackGuard() {
            self.done_.store(true, std::memory_order_relaxed);
            if (self.play_handle_ >= 0) {
                const bool ok = self.req_.live_seconds > 0 ? NET_DVR_StopRealPlay(self.play_handle_) :
                                NET_DVR_StopPlayBack(self.play_handle_);
                const DWORD error = ok ? 0 : NET_DVR_GetLastError();
                log_info(self.log_name_, "playback.stop play_handle=" + std::to_string(self.play_handle_) +
                    " success=" + std::to_string(ok) + " sdk_error=" + std::to_string(error));
            }
        }
    } playback_guard{*this};
    const bool live=req_.live_seconds>0;
    const int64_t clip_ms=static_cast<int64_t>(req_.clip_seconds)*1000;
    if(live) open_live(); else open_playback();

    // 3) 拉流：回调深拷贝入队 → 消费线程拼接 annexb + 记录每帧 pts
    EsPacket in;
    int64_t previous_osd_ms = INT64_MIN;
    while (true) {
        if (continue_check_ && !continue_check_())
            throw CaptureError(499, "canceled", "下载已取消或超时");
        const int64_t now = steady_ms();
        if (now >= deadline_ms)
            throw CaptureError(504, "download_timeout",
                               "下载超时（未在 " + std::to_string(req_.timeout_ms) +
                                   "ms 内完成） " + req_.endpoint() + " @ " +
                                   req_.start_time.text() + " ~ " + req_.end_time.text() +
                                   "（已收 " + std::to_string(es_size_ / 1024) + "KiB " +
                                   std::to_string(rx_frames_.load()) + " 帧）");
        std::string failure;
        if (take_failure(failure)) throw CaptureError(500, "internal_error", failure);

        const int64_t wait_until = std::min<int64_t>(deadline_ms, now + 200);
        const PopStatus popped = queue_.pop_wait(in, wait_until);
        if (popped == PopStatus::Timeout) {
            if(!live) control_tick(steady_ms());
            else if(!frames_.empty() && now-last_rx_ms_.load(std::memory_order_relaxed)>5000)
                throw CaptureError(504,"preview_stalled","实时流中断，未保存不完整的片段");
            if (rx_frames_.load(std::memory_order_relaxed) == 0 &&
                steady_ms() - started_ms > cfg_.playback_start_idle_ms)
                throw CaptureError(504, "playback_no_data",
                                   "回放启动后未收到任何视频数据 " + req_.endpoint() +
                                       "（该时段可能无录像）");
            continue;
        }
        if (popped == PopStatus::Closed) break;  // EOF：数据到齐
        if (previous_osd_ms != INT64_MIN && in.osd_ms < previous_osd_ms)
            log_warn(log_name_, "es.osd_rollback frame_no=" + std::to_string(in.frame_no) +
                " previous_osd=" + ms_to_nvr_time(previous_osd_ms).iso_text() +
                " osd=" + in.osd.iso_text() + " delta_ms=" + std::to_string(in.osd_ms - previous_osd_ms) +
                " sdk_pts=" + std::to_string(in.pts));
        previous_osd_ms = in.osd_ms;

        // 高水位暂停 / 低水位恢复（内存保护）
        const size_t queued = queue_.bytes();
        if (!live && !paused_ && queued >= cfg_.queue_high_bytes) {
            if (playback_control(NET_DVR_PLAYPAUSE, "PAUSE")) paused_ = true;
        } else if (!live && paused_ && queued <= cfg_.queue_low_bytes) {
            if (playback_control(NET_DVR_PLAYRESTART, "RESUME")) paused_ = false;
        }

        if (in.packet_mode == 1)
            throw CaptureError(502, "unsupported_stream",
                               "SDK ES 包为 FU-A 分片模式（packet_mode=1），当前不支持");
        if (in.packet_type == kPacketTypeB)
            throw CaptureError(501, "unsupported_stream",
                               "录像下载暂不支持缺少已验证 DTS 的 ES B 帧");
        // MP4 从首个关键帧开始，保证片段可以独立解码。
        if (frames_.empty() && in.packet_type != kPacketTypeI) continue;


        if (first_osd_ms_ == INT64_MIN) {
            first_osd_ms_ = in.osd_ms;
            first_pts_ = in.pts;
            first_osd_ = in.osd;
        }
        last_osd_ = in.osd;
        if (in.width > width_) width_ = in.width;
        if (in.height > height_) height_ = in.height;
        const int64_t pts_ms = in.pts >= first_pts_
            ? static_cast<int64_t>(in.pts - first_pts_)
            : -static_cast<int64_t>(first_pts_ - in.pts);
        if(clip_ms>0 && pts_ms>=clip_ms) break;
        if(req_.max_es_bytes>0 && in.bytes.size()>req_.max_es_bytes-es_size_)
            throw CaptureError(507,"storage_limit","录像超过单片段存储上限");
        frames_.push_back(FrameRef{es_size_, in.bytes.size(), pts_ms,
                                   in.packet_type == kPacketTypeI, in.osd});
        if (std::fwrite(in.bytes.data(), 1, in.bytes.size(), scratchFile.get()) != in.bytes.size())
            throw CaptureError(500, "scratch_failed", "写入录像临时文件失败");
        es_size_ += in.bytes.size();
        in = EsPacket{};
    }

    if (frames_.empty())
        throw CaptureError(404, "no_recording",
                           "回放窗口内未收到任何视频帧 " + req_.endpoint() + " @ " +
                               req_.start_time.text() + " ~ " + req_.end_time.text());

    // 4) 按接收顺序保存首个 I 帧及其后的全部视频帧，直到回放结束。
    std::vector<int64_t> pts;
    pts.reserve(frames_.size());
    for (const auto& frame : frames_) pts.push_back(frame.pts_ms);
    const auto timeline = build_mp4_timeline(pts);
    playback_duration_ms_ = frames_.back().pts_ms + timeline.back().duration_ms;
    if(clip_ms>0 && playback_duration_ms_ < clip_ms - 250)
        throw CaptureError(504,"clip_short","录像时长不足，未保存片段");
    log_info(log_name_, "download.received saved_frames=" + std::to_string(frames_.size()) +
        " callback_frames=" + std::to_string(rx_frames_.load()) +
        " es_bytes=" + std::to_string(es_size_) + " first_osd=" + first_osd_.iso_text() +
        " last_osd=" + last_osd_.iso_text() + " duration_ms=" + std::to_string(playback_duration_ms_));

    if(live) {
        done_.store(true,std::memory_order_relaxed);
        if(!NET_DVR_StopRealPlay(play_handle_))
            throw CaptureError(502,"preview_stop_failed","停止实时会话失败，未保存片段");
        play_handle_=-1;
    }
    // 5) 映射临时码流并直接封装到任务文件，不按录像大小分配内存。
    if (std::fflush(scratchFile.get()) != 0) throw CaptureError(500, "scratch_failed", "刷新录像临时文件失败");
    void* mapping = mmap(nullptr, es_size_, PROT_READ, MAP_PRIVATE, fileno(scratchFile.get()), 0);
    if (mapping == MAP_FAILED) throw CaptureError(500, "scratch_failed", "映射录像临时文件失败");
    struct MappingGuard { void* address; size_t length; ~MappingGuard() { munmap(address, length); } } mapped{mapping, es_size_};
    es_data_ = static_cast<const uint8_t*>(mapping);
    const uint64_t mp4_bytes = remux_to_mp4(codec);

    DownloadResult result;
    result.codec = sdk_codec_name(codec);
    result.mp4_bytes = mp4_bytes;
    result.first_osd = first_osd_;
    result.last_osd = last_osd_;
    result.duration_ms = playback_duration_ms_;
    result.width = width_;
    result.height = height_;
    result.received_frames = frames_.size();
    result.es_bytes = es_size_;
    result.elapsed_ms = steady_ms() - started_ms;
    log_info(log_name_, "录像下载完成 " + req_.endpoint() + " @ " +
                            req_.start_time.text() + " ~ " + req_.end_time.text() +
                            " → OSD " + first_osd_.text() + " ~ " + last_osd_.text() +
                            " frames=" + std::to_string(result.received_frames) + " " +
                            "duration_ms=" + std::to_string(result.duration_ms) +
                            " " +
                            std::to_string(width_) + "x" + std::to_string(height_) +
                            " es=" + std::to_string(result.es_bytes) + "B" +
                            " mp4=" + std::to_string(result.mp4_bytes) + "B" +
                            " elapsed=" + std::to_string(result.elapsed_ms) + "ms");
    return result;
}

} // namespace hkmedia
