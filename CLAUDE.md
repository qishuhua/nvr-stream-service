# CLAUDE.md

本文件为项目级开发指引，始终使用中文编写。

## 项目说明

NVR 媒体管理服务：Drogon（C++17）提供 HTTP 接口；通过 HCNetSDK（Linux x64）采集实时画面和录像回放，通过 FFmpeg 解码录像画面和封装 MP4。管理页提供设备、通道、截图与视频计划、OSS/S3 配置及执行记录。部署环境为 Ubuntu 24.04 + Docker。

## 关键命令

```bash
# 构建并启动（唯一推荐方式）
docker compose up -d --build

# 查看日志 / 重启
docker compose logs -f
docker compose restart

# 冒烟测试
curl http://127.0.0.1:8300/health
```

如需单独执行 cmake 调试（WSL/Linux 环境）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

## 目录与依赖约定（重要）

- `third_party/` 为海康设备网络 SDK 解包内容，**目录名与直觉相反**：
  - `third_party/lib/` → 头文件（HCNetSDK.h）
  - `third_party/include/` → 动态库（libhcnetsdk.so、HCNetSDKCom/ 等）
  - CMake 中通过 `HCNETSDK_HEADER_DIR` / `HCNETSDK_LIB_DIR` 引用，勿移动 SDK 文件。
- drogon 使用 Ubuntu 24.04 官方源 apt 包 `libdrogon-dev`（noble 版本 1.8.7），CMake 中
  `find_package(Drogon CONFIG REQUIRED)`；构建容器内**不需要 git、不拉取源码**。
  软件源用华为云镜像（阿里云镜像对本机大文件传输不稳定）。
- 修改接口行为时同步更新 `README.md` 的接口文档与配置表。

## 代码结构

源码按功能模块放在 `src/` 子目录，include 统一携带目录前缀（如 `#include "task/TaskManager.h"`，
include 根为 `src/`；海康 SDK 头 `HCNetSDK.h` 例外，仍为平铺引用）：

- `src/common/`：基础设施 —— `AppConfig.*`（配置 json + 环境变量）、`TimeUtils.*`（时间解析/格式化）、
  `ApiResponse.h`（统一响应格式）、`PublicPath.h`（/nvr 代理前缀处理）、
  `BoundedThreadPool.h`（有界 FIFO 线程池，关闭时完成已接收任务并 join）。
- `src/sdk/`：海康 SDK 封装 —— `HikSdk.*`（SDK 全局初始化 SetSDKInitCfg + NET_DVR_Init，错误码中文映射）、
  `NvrClient.*`（单 NVR 会话（RAII 登录/登出），下载流程与官方 consoleDemo 一致：
  `NET_DVR_GetFileByTime_V40` → `PlayBackControl(PLAYSTART)` → 轮询 `NET_DVR_GetDownloadPos` → `NET_DVR_StopGetFile`）。
- `src/task/`：录像下载域 —— `TaskManager.*`（任务提交/队列/固定工作线程执行/取消协调，公共 API 入口）、
  `TaskRegistry.*`（任务记录存储 + TTL/超量/孤儿清理线程）、`TaskWaitList.*`（同步下载的终态/超时/关闭等待，
  单通知线程，每登记仅回调一次）、`DownloadTask.h`（任务数据结构）、`OrphanCleanup.h`（孤儿文件清理）。
  下载先写 `.part` 再原子 rename，失败/取消即删分片；排队任务的取消/抢占通过状态原子 CAS 竞争决定，
  TaskManager 锁内可嵌套获取 Registry/WaitList 锁（反方向禁止）。
- `src/snapshot/`：`SnapshotService.*`：固定工作线程、设备 FIFO 公平轮转、同设备串行、会话缓存/回收；
  独立排队及总截止时间，超时不释放尚未结束的 SDK 名额；图片额度由流式响应持有至发送结束。
- `src/web/`：`WebAuth.*` 为 HTTP 响应统一设置禁止缓存。主页无需登录，远程访问限制由外部网关负责。
- `src/media-engine/`：录像回放取帧、FFmpeg MP4 封装、截图与视频计划及 OSS/S3 上传。
- `src/controller/`：HTTP 接口层（按接口域拆分）—— `DownloadController.*`（/download 系列，同步下载由
  TaskManager 的单个通知线程处理完成/超时，不为每个请求创建线程）、`SnapshotController.*`（/snapshots，
  持有 SnapshotService 实例及生命周期）、`RecordSearchController.*`（/records/search，持有独立有界线程池）、
  `HealthController.*`（/health）、`RequestParsers.h`（公共参数解析/任务 JSON，供各控制器与测试共用）。
- `web/index.html`：查询、下载及截图工具页，由 Drogon 托管（`http.webRoot` / `NVR_WEB_ROOT`）。
- `web/dashboard/`：设备与通道、计划、OSS/S3 及执行记录管理页。

## 开发注意事项

- HCNetSDK.h 为 GBK 编码，注释在终端显示乱码属正常，勿转码保存。
- `NET_SDK_MAX_FILE_PATH=256`：传给 SDK 的保存路径长度必须小于 256。
- 任务状态字段跨线程读写：`status/progress/downloadedBytes/cancelRequested` 为 atomic，
  其余字段必须持有 `DownloadTask::mtx` 访问。
- 提交代码前遵守用户级规则：先用 `git ai` 检查代码生成率，确认无误并经用户同意后才提交/推送。
