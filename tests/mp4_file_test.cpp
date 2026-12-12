#include "download/recording_download.hpp"
extern "C" {
#include <libavformat/avformat.h>
}
#include <cstdio>
#include <filesystem>
#include <unistd.h>
#include <stdexcept>
#include <vector>

extern "C" LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO, LPNET_DVR_DEVICEINFO_V40) { return 1; }
extern "C" BOOL NET_DVR_Logout(LONG) { return TRUE; }
namespace {
void (CALLBACK *playCallback)(LONG, NET_DVR_PACKET_INFO_EX *, void *) = nullptr;
void *playUser = nullptr;
std::vector<uint8_t> mockFrame;
}
extern "C" BOOL NET_DVR_GetDeviceConfig(LONG, DWORD, DWORD, LPVOID, DWORD, LPVOID status, LPVOID output, DWORD) {
  *static_cast<DWORD *>(status) = 0;
  static_cast<NET_DVR_MULTI_STREAM_COMPRESSIONCFG *>(output)->struStreamPara.byVideoEncType = 1;
  return TRUE;
}
extern "C" LONG NET_DVR_PlayBackByTime_V40(LONG, const NET_DVR_VOD_PARA *) { return 5; }
extern "C" BOOL NET_DVR_SetPlayBackESCallBack(LONG, void (CALLBACK *callback)(LONG, NET_DVR_PACKET_INFO_EX *, void *), void *user) {
  playCallback = callback; playUser = user; return TRUE;
}
extern "C" BOOL NET_DVR_PlayBackControl_V40(LONG, DWORD command, LPVOID, DWORD, LPVOID out, DWORD *length) {
  if (command == NET_DVR_PLAYSTART) {
    NET_DVR_PACKET_INFO_EX packet{};
    packet.dwPacketType = 1; packet.pPacketBuffer = mockFrame.data(); packet.dwPacketSize = mockFrame.size();
    packet.wWidth = 640; packet.wHeight = 480; packet.dwYear = 2026; packet.dwMonth = 11; packet.dwDay = 19;
    playCallback(5, &packet, playUser);
  } else if (command == NET_DVR_PLAYGETPOS) { *static_cast<DWORD *>(out) = 100; *length = sizeof(DWORD); }
  return TRUE;
}
extern "C" BOOL NET_DVR_StopPlayBack(LONG) { return TRUE; }


namespace hkmedia {
struct RecordingDownloadTestAccess {
  static uint64_t write(RecordingDownload &download, const std::vector<uint8_t> &data) {
    download.es_data_ = data.data(); download.es_size_ = data.size();
    download.width_ = 640; download.height_ = 480;
    download.frames_.push_back({0, data.size(), 0, true, {}});
    return download.remux_to_mp4(SdkVideoCodec::H264);
  }
};
}
int main() {
  const std::vector<uint8_t> frame = {
    0,0,0,1,0x67,0x42,0xc0,0x1e,0xda,0x02,0x80,0xb7,0xfe,0x05,0x01,0xed,0x00,0xf0,0x88,0x45,0x80,
    0,0,0,1,0x68,0xce,0x06,0xe2,0,0,0,1,0x65,0x88,0x84,0x00,0x01};
  mockFrame = frame;
  char directory[] = "/tmp/nvr-media-test-XXXXXX";
  if (!mkdtemp(directory)) return 5;
  std::FILE *spooled = std::tmpfile();
  if (!spooled) return 6;
  hkmedia::DownloadRequest fullRequest; fullRequest.host="test"; fullRequest.username="test";
  fullRequest.output=spooled; fullRequest.scratch_dir=directory;
  fullRequest.start_time = hkmedia::parse_nvr_time("2026-11-19 00:00:00");
  fullRequest.end_time = hkmedia::parse_nvr_time("2026-11-19 00:01:00");
  hkmedia::Config fullConfig; fullConfig.eof_quiet_ms = 0;
  hkmedia::LoginSession fullSession("test", 8000, "test", "", "test");
  hkmedia::RecordingDownload fullDownload(fullSession, fullRequest, fullConfig);
  const auto result = fullDownload.run();
  if (result.mp4_bytes == 0 || !std::filesystem::is_empty(directory)) return 7;
  std::fclose(spooled);
  std::FILE *canceledFile = std::tmpfile();
  if (!canceledFile) return 8;
  fullRequest.output = canceledFile;
  hkmedia::RecordingDownload canceled(fullSession, fullRequest, fullConfig);
  canceled.set_continue_check([] { return false; });
  bool canceledAsExpected = false;
  try { canceled.run(); } catch (const hkmedia::CaptureError &e) { canceledAsExpected = e.code == "canceled"; }
  std::fclose(canceledFile);
  if (!canceledAsExpected || !std::filesystem::is_empty(directory)) return 9;
  std::filesystem::remove(directory);
  std::FILE *file = std::tmpfile();
  if (!file) return 1;
  hkmedia::DownloadRequest request; request.host="test"; request.username="test"; request.output=file;
  hkmedia::Config config;
  hkmedia::LoginSession session("test", 8000, "test", "", "test");
  hkmedia::RecordingDownload download(session, request, config);
  const auto bytes = hkmedia::RecordingDownloadTestAccess::write(download, frame);
  if (bytes == 0 || std::fflush(file) != 0) return 2;
  const std::string path = "/proc/self/fd/" + std::to_string(fileno(file));
  AVFormatContext *input = nullptr;
  if (avformat_open_input(&input, path.c_str(), nullptr, nullptr) < 0) return 3;
  AVPacket *packet = av_packet_alloc();
  const bool ok = packet && av_read_frame(input, packet) == 0 && packet->size > 0;
  av_packet_free(&packet); avformat_close_input(&input); std::fclose(file);
  return ok ? 0 : 4;
}
