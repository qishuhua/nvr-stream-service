// Used only by recordings_http.py via LD_PRELOAD; no device or network I/O.
#include <HCNetSDK.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
using Callback = void (CALLBACK *)(LONG, NET_DVR_PACKET_INFO_EX *, void *);
thread_local Callback callback = nullptr;
thread_local void *opaque = nullptr;
thread_local int channel = 0;
}

extern "C" {
BOOL NET_DVR_Init() { return TRUE; }
BOOL NET_DVR_Cleanup() { return TRUE; }
BOOL NET_DVR_SetSDKInitCfg(NET_SDK_INIT_CFG_TYPE, void *const) { return TRUE; }
BOOL NET_DVR_SetConnectTime(DWORD, DWORD) { return TRUE; }
BOOL NET_DVR_SetReconnect(DWORD, BOOL) { return TRUE; }
BOOL NET_DVR_SetRecvTimeOut(DWORD) { return TRUE; }
BOOL NET_DVR_SetLogToFile(DWORD, char *, BOOL) { return TRUE; }
LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO, LPNET_DVR_DEVICEINFO_V40 info) {
  if(info){*info={}; info->struDeviceV30.byIPChanNum=4; info->struDeviceV30.byStartDChan=33;
           info->struDeviceV30.wDevType=2201; info->byCharEncodeType=2;}
  return 1;
}
BOOL NET_DVR_CaptureJPEGPicture_NEW(LONG,LONG captureChannel,LPNET_DVR_JPEGPARA,char* buffer,DWORD size,LPDWORD written) {
  if(captureChannel==37) ::sleep(30);
  const char* directory=std::getenv("NVR_TEST_ES_DIR");
  if(!directory)return FALSE;
  std::ifstream img(std::string(directory)+"/frame.jpg",std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>(img),{}};
  if(bytes.empty()||bytes.size()>size)return FALSE;
  std::memcpy(buffer,bytes.data(),bytes.size());*written=static_cast<DWORD>(bytes.size());return TRUE;
}
thread_local bool found=false;
LONG NET_DVR_FindFile_V30(LONG,LPNET_DVR_FILECOND) { found=false;return 7; }
LONG NET_DVR_FindNextFile_V30(LONG,NET_DVR_FINDDATA_V30* data) {
  if(found)return NET_DVR_NOMOREFILE;
  found=true;*data={};
  data->struStartTime={2026,10,1,1,0,0};data->struStopTime={2026,10,1,1,0,3};
  data->dwFileSize=2048;return NET_DVR_FILE_SUCCESS;
}
BOOL NET_DVR_FindClose_V30(LONG){return TRUE;}
BOOL NET_DVR_Logout(LONG) { return TRUE; }
DWORD NET_DVR_GetLastError() { return 0; }

BOOL NET_DVR_GetDVRConfig(LONG, DWORD command, LONG id, LPVOID out, DWORD size, LPDWORD returned) {
  if(returned) *returned=size;
  if(command==NET_DVR_GET_DEVICECFG_V40 && size==sizeof(NET_DVR_DEVICECFG_V40)){
    auto *cfg=static_cast<NET_DVR_DEVICECFG_V40*>(out);
    const char label[]="\xb2\xe2\xca\xd4\xc2\xbc\xcf\xf1\xbb\xfa";
    std::memcpy(cfg->sDVRName,label,sizeof(label));std::memcpy(cfg->byDevTypeName,"DS-TEST",8);
    cfg->wDevType=2201;cfg->wDevClass=101;return TRUE;
  }
  if(command==NET_DVR_GET_IPPARACFG_V40 && id==0 && size==sizeof(NET_DVR_IPPARACFG_V40)){
    auto *cfg=static_cast<NET_DVR_IPPARACFG_V40*>(out);cfg->dwStartDChan=33;
    for(int i=0;i<4;++i){
      auto &mode=cfg->struStreamMode[i];
      mode.byGetStreamType=i==1?1:0;
      mode.uGetStream.struChanInfo.byIPID=i==2?0:i+1;
      mode.uGetStream.struChanInfo.byEnable=i==0||i==3;
    }
    return TRUE;
  }
  if(command==NET_DVR_GET_DIGITAL_CHANNEL_STATE && size==sizeof(NET_DVR_DIGITAL_CHANNEL_STATE)){
    auto *cfg=static_cast<NET_DVR_DIGITAL_CHANNEL_STATE*>(out);
    cfg->byDigitalChanState[0]=NET_SDK_DC_STATUS_CONNECTED;
    cfg->byDigitalChanState[1]=NET_SDK_DC_STATUS_CONNECTING;
    cfg->byDigitalChanState[3]=NET_SDK_DC_STATUS_CONNECTED;
    return TRUE;
  }
  if(command==NET_DVR_GET_PICCFG_V40 && size==sizeof(NET_DVR_PICCFG_V40)){
    auto *cfg=static_cast<NET_DVR_PICCFG_V40*>(out);
    const char label[]="\xb6\xab\xc3\xc5\xc8\xeb\xbf\xda";
    if(id!=33)return FALSE;
    std::memcpy(cfg->sChanName,label,sizeof(label));return TRUE;
  }
  return FALSE;
}
BOOL NET_DVR_GetDeviceConfig(LONG, DWORD command, DWORD, LPVOID input, DWORD,
                            LPVOID status, LPVOID output, DWORD) {
  if (command != NET_DVR_GET_MULTI_STREAM_COMPRESSIONCFG) return FALSE;
  auto *cond = static_cast<NET_DVR_MULTI_STREAM_COMPRESSIONCFG_COND *>(input);
  static_cast<NET_DVR_MULTI_STREAM_COMPRESSIONCFG *>(output)->struStreamPara.byVideoEncType =
      cond->struStreamInfo.dwChannel == 34 ? 10 : 1;
  *static_cast<DWORD *>(status) = 0;
  return TRUE;
}
LONG NET_DVR_PlayBackByTime_V40(LONG, const NET_DVR_VOD_PARA *request) {
  channel = static_cast<int>(request->struIDInfo.dwChannel);
  return channel;
}
BOOL NET_DVR_SetPlayBackESCallBack(LONG, Callback cb, void *context) {
  callback = cb;
  opaque = context;
  return TRUE;
}
BOOL NET_DVR_StopPlayBack(LONG) { return TRUE; }

BOOL NET_DVR_PlayBackControl_V40(LONG handle, DWORD command, LPVOID, DWORD,
                                LPVOID output, DWORD *outputBytes) {
  if (command == NET_DVR_PLAYGETPOS) {
    if (!output || !outputBytes || *outputBytes < sizeof(DWORD)) return FALSE;
    *static_cast<DWORD *>(output) = 100;
    *outputBytes = sizeof(DWORD);
  }
  if (command != NET_DVR_PLAYSTART) return TRUE;
  if(channel==37) ::sleep(30);
  const char *directory = std::getenv("NVR_TEST_ES_DIR");
  if (!directory || !callback) return FALSE;
  const std::string base = std::string(directory) + (channel == 34 ? "/hevc" : channel == 36 ? "/long" : "/h264");
  std::ifstream stream(base + ".es", std::ios::binary);
  std::ifstream index(base + ".index");
  unsigned offset, size, key, count = 0;
  while (index >> offset >> size >> key) {
    std::vector<BYTE> bytes(size);
    if (!stream.seekg(offset).read(reinterpret_cast<char *>(bytes.data()), size)) return FALSE;
    NET_DVR_PACKET_INFO_EX packet{};
    packet.dwPacketType = (channel == 35 && count == 1) ? 2 : (key ? 1 : 3);
    packet.dwYear = 2026; packet.dwMonth = 10; packet.dwDay = 1; packet.dwHour = 1;
    packet.dwSecond = count * 40 / 1000;
    packet.dwMillisecond = count * 40 % 1000;
    packet.dwTimeStamp = count * 40;
    packet.dwFrameNum = count++;
    packet.dwPacketSize = static_cast<DWORD>(bytes.size());
    packet.pPacketBuffer = bytes.data();
    packet.wWidth = 96; packet.wHeight = 64;
    callback(handle, &packet, opaque);
  }
  return count ? TRUE : FALSE;
}
LONG NET_DVR_RealPlay_V40(LONG,LPNET_DVR_PREVIEWINFO preview,REALDATACALLBACK,void*) {
  channel=preview->lChannel;
  return channel;
}
BOOL NET_DVR_SetESRealPlayCallBack(LONG handle,Callback cb,void* context) {
  callback=cb;opaque=context;
  return NET_DVR_PlayBackControl_V40(handle,NET_DVR_PLAYSTART,nullptr,0,nullptr,nullptr);
}
BOOL NET_DVR_StopRealPlay(LONG) { return TRUE; }
}
