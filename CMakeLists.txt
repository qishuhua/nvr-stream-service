cmake_minimum_required(VERSION 3.16)
project(nvr-download-service LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Iconv REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale libavformat)

# ---------------- 海康设备网络 SDK ----------------
# 注意: 本仓库 third_party 沿用官方 Linux SDK 解包后的目录布局(名称与直觉相反):
#   third_party/lib     -> 头文件 (HCNetSDK.h / DataType.h 等)
#   third_party/include -> 动态库 (libhcnetsdk.so, libHCCore.so, HCNetSDKCom/ 等)
set(HCNETSDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH "海康设备网络SDK根目录")
set(HCNETSDK_HEADER_DIR "${HCNETSDK_ROOT}/lib" CACHE PATH "海康SDK头文件目录")
set(HCNETSDK_LIB_DIR "${HCNETSDK_ROOT}/include" CACHE PATH "海康SDK动态库目录")

if(NOT EXISTS "${HCNETSDK_LIB_DIR}/libhcnetsdk.so")
  message(FATAL_ERROR
    "未找到 ${HCNETSDK_LIB_DIR}/libhcnetsdk.so\n"
    "请将海康[设备网络SDK]Linux x64 版本解压到 third_party/ 目录\n"
    "(头文件位于 third_party/lib, 动态库位于 third_party/include)")
endif()

add_library(hcnetsdk SHARED IMPORTED)
# IMPORTED_NO_SONAME: 海康的 libhcnetsdk.so 未内嵌 SONAME,
# 不设置该项时链接器会把构建期绝对路径写进 DT_NEEDED 导致运行时找不到库;
# 设置后仅记录文件名, 由运行期 LD_LIBRARY_PATH / RPATH(/opt/nvr-service/sdklib) 解析
set_target_properties(hcnetsdk PROPERTIES
  IMPORTED_LOCATION "${HCNETSDK_LIB_DIR}/libhcnetsdk.so"
  IMPORTED_NO_SONAME TRUE
  INTERFACE_INCLUDE_DIRECTORIES "${HCNETSDK_HEADER_DIR}")

# ---------------- drogon 框架 ----------------
find_package(Drogon CONFIG REQUIRED)

add_library(nvr-job-store STATIC src/common/JobStore.cc)
target_include_directories(nvr-job-store PUBLIC src)
target_link_libraries(nvr-job-store PUBLIC SQLite::SQLite3 Threads::Threads)

# 媒体模块与录像服务共用进程级海康 SDK。
add_library(nvr-media-engine STATIC
  src/media-engine/MediaBridge.cpp
  src/media-engine/capture/history_capture.cpp
  src/media-engine/download/recording_download.cpp
  src/media-engine/media/jpeg_encoder.cpp
  src/media-engine/capture/realtime_capture.cpp
  src/media-engine/plan/manager.cpp)
target_include_directories(nvr-media-engine PRIVATE src/media-engine)
target_link_libraries(nvr-media-engine PUBLIC nvr-job-store CURL::libcurl OpenSSL::Crypto nlohmann_json::nlohmann_json PkgConfig::FFMPEG spdlog::spdlog hcnetsdk Threads::Threads)

# ---------------- 本服务 ----------------
# 按模块分层: common(基础设施) / sdk(海康封装) / task(下载域) /
#             snapshot(抓图域) / web(网页与响应配置) / controller(HTTP 接口)
add_executable(nvr-download-service
  src/main.cc
  src/media-engine/plan/service.cpp
  src/common/AppConfig.cc
  src/common/TimeUtils.cc
  src/sdk/HikSdk.cc
  src/sdk/NvrClient.cc
  src/task/TaskManager.cc
  src/task/TaskRegistry.cc
  src/task/ArtifactCatalog.cc
  src/task/TaskWaitList.cc
  src/snapshot/SnapshotService.cc
  src/web/WebAuth.cc
  src/controller/DownloadController.cc
  src/controller/SnapshotController.cc
  src/controller/HistoryController.cc
  src/controller/RecordSearchController.cc
  src/controller/HealthController.cc)

target_include_directories(nvr-download-service PRIVATE src src/media-engine)

target_link_libraries(nvr-download-service PRIVATE
  Drogon::Drogon
  OpenSSL::Crypto
  Iconv::Iconv
  nvr-media-engine
  hcnetsdk
  Threads::Threads)

# jsoncpp 头文件传递(drogon 公开使用 Json::Value, 一般随 drogon 传递; 此处兜底保证)
if(TARGET jsoncpp)
  target_link_libraries(nvr-download-service PRIVATE jsoncpp)
elseif(TARGET jsoncpp_lib)
  target_link_libraries(nvr-download-service PRIVATE jsoncpp_lib)
endif()

# 运行期目录布局(见 Dockerfile):
#   /opt/nvr-service/bin/nvr-download-service
#   /opt/nvr-service/sdklib/*.so
set_target_properties(nvr-download-service PROPERTIES
  BUILD_RPATH "$ORIGIN/../sdklib"
  INSTALL_RPATH "$ORIGIN/../sdklib")

# Optional regression test uses fictional tasks only; no device access.
option(NVR_BUILD_TESTS "Build NVR proxy response tests" OFF)
if(NVR_BUILD_TESTS)
  enable_testing()
  add_executable(nvr-job-store-test tests/job_store.cc)
  target_link_libraries(nvr-job-store-test PRIVATE nvr-job-store)
  add_test(NAME nvr-job-store COMMAND nvr-job-store-test)
  add_executable(nvr-plan-timing-test tests/plan_timing_test.cpp)
  target_include_directories(nvr-plan-timing-test PRIVATE src/media-engine)
  add_test(NAME nvr-plan-timing COMMAND nvr-plan-timing-test)
  add_executable(nvr-mp4-file-test tests/mp4_file_test.cpp)
  target_include_directories(nvr-mp4-file-test PRIVATE src/media-engine)
  target_link_libraries(nvr-mp4-file-test PRIVATE nvr-media-engine)
  add_test(NAME nvr-mp4-file COMMAND nvr-mp4-file-test)
  add_executable(nvr-nearest-osd-test tests/nearest_osd_test.cpp)
  target_include_directories(nvr-nearest-osd-test PRIVATE src/media-engine)
  add_test(NAME nvr-nearest-osd COMMAND nvr-nearest-osd-test)
  add_executable(nvr-mp4-timeline-test tests/mp4_timeline_test.cpp)
  target_include_directories(nvr-mp4-timeline-test PRIVATE src/media-engine)
  add_test(NAME nvr-mp4-timeline COMMAND nvr-mp4-timeline-test)
  # 公共参数解析/任务 JSON 已抽到 controller/RequestParsers.h,
  # 测试通过 include 头文件访问, 无需再排除 controller 实现。
  get_target_property(nvr_test_sources nvr-download-service SOURCES)
  list(REMOVE_ITEM nvr_test_sources src/main.cc src/media-engine/plan/service.cpp)
  add_executable(nvr-service-safety-test tests/service_safety.cc ${nvr_test_sources})
  target_include_directories(nvr-service-safety-test PRIVATE src)
  target_link_libraries(nvr-service-safety-test PRIVATE Drogon::Drogon nvr-media-engine hcnetsdk Threads::Threads)
  add_test(NAME nvr-service-safety COMMAND nvr-service-safety-test)
  set_tests_properties(nvr-service-safety PROPERTIES TIMEOUT 20)
  add_executable(nvr-task-response-test tests/task_response.cc ${nvr_test_sources})
  target_include_directories(nvr-task-response-test PRIVATE src)
  target_link_libraries(nvr-task-response-test PRIVATE Drogon::Drogon nvr-media-engine hcnetsdk Threads::Threads)
  if(TARGET jsoncpp)
    target_link_libraries(nvr-task-response-test PRIVATE jsoncpp)
  elseif(TARGET jsoncpp_lib)
    target_link_libraries(nvr-task-response-test PRIVATE jsoncpp_lib)
  endif()
  add_test(NAME nvr-task-response COMMAND nvr-task-response-test)
  add_executable(nvr-snapshot-test tests/snapshot.cc ${nvr_test_sources})
  target_include_directories(nvr-snapshot-test PRIVATE src)
  target_link_libraries(nvr-snapshot-test PRIVATE Drogon::Drogon nvr-media-engine hcnetsdk Threads::Threads)
  add_test(NAME nvr-snapshot COMMAND nvr-snapshot-test)
  add_executable(nvr-snapshot-pool-test tests/snapshot_pool.cc)
  target_include_directories(nvr-snapshot-pool-test PRIVATE src)
  target_link_libraries(nvr-snapshot-pool-test PRIVATE Threads::Threads)
  add_test(NAME nvr-snapshot-pool COMMAND nvr-snapshot-pool-test)
  add_executable(nvr-task-async-test tests/task_async.cc ${nvr_test_sources})
  target_include_directories(nvr-task-async-test PRIVATE src)
  target_link_libraries(nvr-task-async-test PRIVATE Drogon::Drogon nvr-media-engine hcnetsdk Threads::Threads)
  add_test(NAME nvr-task-async COMMAND nvr-task-async-test)
  set_tests_properties(nvr-task-async PROPERTIES TIMEOUT 20)
  add_executable(nvr-snapshot-devices-test tests/snapshot_devices.cc ${nvr_test_sources})
  target_include_directories(nvr-snapshot-devices-test PRIVATE src)
  target_link_libraries(nvr-snapshot-devices-test PRIVATE Drogon::Drogon nvr-media-engine hcnetsdk Threads::Threads)
  add_test(NAME nvr-snapshot-devices COMMAND nvr-snapshot-devices-test)
  set_tests_properties(nvr-snapshot-devices PROPERTIES TIMEOUT 40)
endif()
