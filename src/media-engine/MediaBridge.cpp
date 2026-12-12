#include "../MediaBridge.h"
#include "capture/history_capture.hpp"
#include "download/recording_download.hpp"
#include "common/error.hpp"
#include "common/time_util.hpp"
#include <chrono>
#include <algorithm>

MediaCaptureResult captureHistory(const MediaCaptureRequest &input) {
  MediaCaptureResult out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(input.timeoutMs);
  try {
    hkmedia::CaptureRequest request;
    request.host = input.host;
    request.port = input.port;
    request.username = input.username;
    request.password = input.password;
    request.channel = input.channel;
    request.stream_type = input.streamType;
    request.timeout_ms = input.timeoutMs;
    request.jpeg_quality = input.jpegQuality;
    request.history = true;
    try {
      request.query_time = hkmedia::parse_nvr_time(input.time);
      request.query_ms = hkmedia::nvr_time_to_ms(request.query_time);
    } catch (const std::exception &) {
      throw hkmedia::CaptureError(400, "invalid_param", "历史时间格式无效");
    }
    const hkmedia::Config config;
    hkmedia::LoginSession session(request.host, request.port, request.username, request.password, request.endpoint());
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) throw hkmedia::CaptureError(504, "capture_timeout", "截图超时");
    request.timeout_ms = static_cast<int>(remaining);
    hkmedia::HistoryCapture capture(session, request, config);
    auto result = capture.run();
    out.status = 200;
    out.jpeg = std::move(result.jpeg);
    out.osd = result.matched_osd.iso_text();
    out.frame = result.frame_no;
    out.width = result.width;
    out.height = result.height;
    out.elapsedMs = result.elapsed_ms;
  } catch (const hkmedia::CaptureError &e) {
    out.status = e.http_status;
    out.code = e.code;
    out.message = e.what();
  } catch (const std::exception &) {
    out.status = 500;
    out.code = "internal_error";
    out.message = "历史截图处理失败";
  }
  return out;
}

MediaDownloadResult downloadMp4(const MediaDownloadRequest &input, const std::function<bool()> &check) {
  MediaDownloadResult out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(input.timeoutMs);
  try {
    hkmedia::DownloadRequest request;
    request.host = input.host; request.port = input.port; request.username = input.username;
    request.password = input.password; request.channel = input.channel; request.stream_type = input.streamType;
    request.timeout_ms = input.timeoutMs;
    request.start_time = hkmedia::parse_nvr_time(input.start);
    request.end_time = hkmedia::parse_nvr_time(input.end);
    request.start_ms = hkmedia::nvr_time_to_ms(request.start_time);
    request.end_ms = hkmedia::nvr_time_to_ms(request.end_time);
    if (request.end_ms <= request.start_ms || request.end_ms - request.start_ms > static_cast<int64_t>(input.maxDownloadSeconds) * 1000 ||
        request.start_time.millisecond || request.end_time.millisecond)
      throw hkmedia::CaptureError(400, "invalid_param", "MP4 下载时段须为秒精度且不超过配置的上限");
    if (!check()) throw hkmedia::CaptureError(499, "canceled", "下载已取消");
    hkmedia::LoginSession session(request.host, request.port, request.username, request.password, request.endpoint());
    if (!check()) throw hkmedia::CaptureError(499, "canceled", "下载已取消");
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) throw hkmedia::CaptureError(504, "download_timeout", "下载超时");
    request.timeout_ms = static_cast<int>(remaining);
    hkmedia::Config config;
    request.scratch_dir = input.scratchDir;
    request.output = input.output;
    hkmedia::RecordingDownload download(session, request, config);
    download.set_continue_check([&] { return check() && std::chrono::steady_clock::now() < deadline; });
    auto result = download.run();
    if (!check()) throw hkmedia::CaptureError(499, "canceled", "下载已取消");
    out.status = 200; out.bytes = result.mp4_bytes; out.codec = std::move(result.codec);
    out.firstOsd = result.first_osd.iso_text(); out.lastOsd = result.last_osd.iso_text();
    out.durationMs = result.duration_ms; out.elapsedMs = result.elapsed_ms;
    out.frames = result.received_frames; out.width = result.width; out.height = result.height;
  } catch (const hkmedia::CaptureError &e) {
    if (e.code == "canceled" && check() && std::chrono::steady_clock::now() >= deadline) { out.status = 504; out.code = "download_timeout"; out.message = "下载超时"; return out; }
    out.status = e.http_status; out.code = e.code; out.message = e.what();
  } catch (const std::exception &) {
    out.status = 500; out.code = "internal_error"; out.message = "MP4 下载处理失败";
  }
  return out;
}
