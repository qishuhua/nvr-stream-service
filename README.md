# 海康 NVR 媒体管理服务

基于 [Drogon](https://github.com/an-tao/drogon)、海康 HCNetSDK 和 FFmpeg 的 C++ 服务，专用于海康 HCNetSDK 设备，提供通道管理、截图、录像查询与下载，以及按计划保存图片和视频。

- **截图**：即时抓图，或从录像回放提取指定时刻的 JPEG。
- **录像**：按时间查询、下载；通过固定间隔和单段时长配置视频保存计划。
- **存储**：执行记录及文件保存在本地，计划产物可上传 OSS/S3。
- **部署**：Ubuntu 24.04 / Linux x86_64，使用 Docker Compose。

## 快速开始

打开主页即可管理，无需登录。项目自带 Compose 将 8300 端口发布到宿主机所有网络接口；远程使用请先配置访问控制和 TLS。中心管理平台的基础模块只监听本机，并通过网关访问。设备用户名与密码仅用于连接 NVR。

前置条件：`third_party/` 下已放置海康设备网络 SDK（Linux x64 版）：

```
third_party/
├── lib/       # 头文件: HCNetSDK.h 等
├── include/   # 动态库: libhcnetsdk.so, libHCCore.so, libssl.so.3, HCNetSDKCom/ 等
├── doc/  demo/  动态库加载说明.txt
```

> 该布局与官方 SDK 解包后一致（lib 目录放头文件、include 目录放 so），无需改动，直接构建即可。

```bash
# 构建并启动（构建时通过 apt 安装 Drogon 及编译依赖）
docker compose up -d --build

# 健康检查
curl http://127.0.0.1:8300/nvr/health
```

容器启动时会自动创建录像及 SDK 日志目录，并设置为容器内 `nvr` 用户可写，再降权启动服务。使用默认挂载配置无需在宿主机手动执行 `chown` 或 `chmod`；更新部署时执行 `docker compose up -d --build` 即可。启动时还会检查目录实际写入能力，失败会在容器日志中输出具体路径。

排障时可临时启用 `NVR_TRACE_FILE_ERRORS=1`（默认 `0` 关闭），将失败的文件打开系统调用输出到容器日志，便于定位 SDK 报错中的真实路径（也会包含动态库查找时正常的 `ENOENT`）。不记录网络数据或文件内容。注意：启用时整个服务运行在 `strace` 下，每次系统调用都有跟踪开销，问题排除后务必设回 `0`。

默认 Compose 使用 `nvr-download-data`、`nvr-plan-data`、`nvr-log-data` 分别保存下载录像、计划数据和日志。重建容器不会清除卷。`docker compose down -v` 会删除持久卷及其中的数据。

## Docker 镜像构建与分发

在项目根目录执行，构建 Linux amd64 镜像（需要 Docker BuildKit、网络和上述海康 SDK 文件）：

```bash
docker build --platform linux/amd64 -t nvr-stream-service:latest .
```

将镜像打包为归档，以便上传至中心管理平台使用的 OSS 基础镜像目录：

```bash
docker save -o nvr-stream-service.tar nvr-stream-service:latest
```

在目标主机手动导入并启动项目自带的 Compose：

```bash
docker load -i nvr-stream-service.tar
docker compose up -d
docker compose ps
curl http://127.0.0.1:8300/nvr/health
```

中心管理平台部署时，先将归档上传到适用的 OSS 基础镜像目录并同步到中心，再发布基础模块及网关配置。该方式由平台管理容器，不需要在中心额外运行上面的 `docker compose up`。构建或更新镜像后需要重新打包并同步。

## 设备、截图计划与 OSS 管理

打开服务主页 `/`（经网关访问 `/nvr/`）即可进入管理页。
添加设备只需填写海康设备地址、SDK 端口（默认 8000）和登录凭据。点「读取设备」可先预览名称、类型、型号和通道；保存时由服务再次读取，不需要填写设备名称、品牌或通道号。设备详情只展示设备发现的通道号、名称和状态。
进入「截图计划」选择 NVR，再逐个勾选或全选已配置通道。通道列表默认折叠，展开后可在列表内滚动。截图计划支持实时固定间隔、
每天指定时刻，也可从录像回放按区间间隔或指定时间点取帧。回放按 NVR 本地时间定位，邻近目标共用回放流。
计划可选上传到 HTTPS OSS/S3，失败时保留本地 JPEG 并标记上传失败。

设备、计划、任务与执行记录存于 `./data/plans/tasks.sqlite3`。Compose 将数据库保存在独立 `nvr-plan-data` 卷的 `/data/plans`，无需启动数据库服务。
实时录像下载进度保存在内存；任务状态、截图张数、视频段数及结果信息写入数据库。JPEG 和 MP4 仍保存在文件系统，可按计划上传 OSS/S3。
每个实例使用独立的本地数据卷，并确保服务用户可写。数据库含已配置的设备与 OSS 凭证，请保护数据卷和备份。
服务重启后，已完成的记录和仍在保留期内的文件可继续访问；尚未完成的任务标记为「已中断」，不自动补跑。
管理页「执行记录」列出最近 200 次计划执行及成功、失败数量（`GET /manage/runs`）。

**设备与通道 API**（也可加 `/nvr` 前缀）：

- `POST /manage/inspect`：传 `host`、可选 `port`、`username`、`password`，只读设备信息，不保存。
- `POST /manage/devices`：使用相同参数保存设备。设备名称、类型、型号和通道由 SDK 查询；不为设备设置默认通道。
- `GET /manage/devices/{id}/info`：返回当前名称、类型、型号和通道详情。「全选已配置通道」会在每次执行时重新读取该 NVR 的已配置通道，不包含未配置槽位。
- `GET /manage/devices/{id}/channels`：直接返回通道数组；也可用 `POST /manage/discover` 临时查询通道数组。
- 通道详情包含 `channel`、`name`、`name_source`、`configured`、`online`、`status`、`kind`，以及设备提供时的 `status_code`。展示应优先使用 `status`；设备未返回连接状态时显示 `unknown`，不等同于离线。

### 视频保存计划

在管理页选择「视频保存计划」，选择一个海康通道，填写固定间隔和单段时长（1–300 秒，不能大于间隔）。
- **实时**：按北京时间触发，经 HCNetSDK 实时 ES 预览取流，从收到的首个关键帧开始保存；排队超过 8 秒的时间槽记为错过，不顺延录制。服务离线期间不补录。
- **录像回放**：按 NVR 本地时钟从范围起点按间隔取完整片段，每次最多 64 段；末尾容不下完整片段时不单独保存。实际起止时间以 SDK 帧 OSD 为准，可能与请求时间稍有偏差。
- 定时视频与手工录像使用相同的 FFmpeg 封装。本实现不转码、没有音轨，不支持没有已验证 DTS 的 B 帧；不足时长的片段记为失败，不交付半成品。
- 视频先保存本地，再按计划选择是否上传 OSS/S3。上传失败保留完整本地 MP4 并标记失败。单片段输入最大 512 MiB，本地计划视频在 200 条记录、4 GiB 上限内回收最早文件；不删除 OSS 对象。

`POST /manage/plans` 最小回放视频计划示例：

```json
{"name":"定时录像","media_type":"video","mode":"history","targets":[{"device_id":"替换为设备ID","channels":[33]}],"duration_seconds":30,"history_start":"2026-12-12T09:00:00","history_end":"2026-12-12T09:30:00","history_interval_seconds":300,"enabled":true,"upload":false}
```

## 网页使用

支持经 Nginx 的 `/nvr/` 子路径访问，页面和接口统一使用这一入口：

```nginx
location = /nvr {
    absolute_redirect off;
    return 301 /nvr/;
}
location ^~ /nvr/ {
    proxy_pass http://127.0.0.1:8300;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_set_header Host $http_host;
    proxy_set_header X-Forwarded-Prefix "";
    proxy_connect_timeout 3s;
    proxy_read_timeout 3700s;
    proxy_next_upstream off;
    proxy_buffering off;
}
```

网页只用一个首页：直连打开 `/`，走上述网关打开 `/nvr/`。录像、截图、下载任务和文件清理都在首页切换标签，不需要另外记网页路径。代理保留完整路径时，管理 API 用 `/nvr/manage/`，下载文件链接形如 `/nvr/download/{taskId}/file`。

### 网页录像与单次截图

进入「录像与截图」，选择 NVR，再点击具体通道行的「录像查询与下载」。设备与通道已锁定，起止时间用日历选日期、滚轮选时分秒。可查询录像列表后下载某一段，也可直接提交所选时间范围。录像下载完成后可在当前窗口保存 MP4，关闭窗口也不影响后台任务。

同一通道行的「单次截图」可直接抓实时画面，或选录像机本地时间取回放截图。可当场预览、下载 JPEG，也可在「执行记录」里查看。回放结果显示实际取帧时间。
管理 API 使用 `POST /nvr/manage/capture`，传 `device_id`、`channel`，回放另传 `time`，成功返回 JPEG。

主界面「下载任务与文件」标签用于查看已提交任务，以及下载或删除服务器上的文件，不需要重复填写设备信息。

如果这一段在服务器上已有匹配的下载副本，录像列表会显示「删除本地副本」；只清理本地文件，不删除 NVR 上的录像。

页面使用：

- `POST /nvr/manage/devices/{id}/channels/{channel}/records/search`
- `POST /nvr/manage/devices/{id}/channels/{channel}/download`

请求体为 `{"startTime":"2026-12-12T10:00:00","endTime":"2026-12-12T10:30:00"}`，按录像机本地时间解释。服务端从已保存设备取连接信息，按 URL 通道查询或发起异步下载，不要求调用者提供设备凭据。

## 接口文档

下文为 `/nvr/` 业务 API。管理接口使用 `/manage/` 或 `/nvr/manage/`。

### 录像回放截图与下载

`POST /nvr/snapshots/history` 请求为 JSON：

```json
{"ip":"192.168.1.64","port":8000,"username":"admin","password":"设备密码","channel":33,"time":"2026-11-19 10:00:05.500","stream_type":0}
```

时间按设备本地时间解释；服务从目标时间前 5 秒至后 3 秒的录像中选择设备时间最接近的帧，响应为 JPEG，`X-Capture-Osd-Time` 表示实际匹配的设备时间。回放截图使用独立工作队列，默认 2 个工作线程、16 个等待名额，队列满返回 503。

`POST /nvr/records/search` 和 `POST /nvr/download`、`POST /nvr/download/sync` 是配套的录像查询与下载接口。下载请求直接填写开始和结束时间即可，默认使用海康回放流封装 MP4；录像时间跨度最多两小时。服务不设置录像文件大小上限，回放裸流在输出目录使用临时文件，MP4 直接写入任务文件，实际容量受磁盘空间和系统资源约束。封装不重编码，不支持缺少可靠 DTS 的 B 帧。可显式传 `mode: "native"` 使用 SDK 原生下载，同样受两小时时间跨度限制。

MP4 下载支持 `stream_type`（0 主码流、1 子码流、2 三码流）和 `timeout_ms`（1000–14400000，执行超时，不含排队）。任务详情 `media` 返回实际首末 OSD、时长、帧数、分辨率和耗时；获取文件时这些信息也放在 `X-Download-*` 响应头。同步等待超时按录像服务约定返回 202，任务继续执行。回放及封装期间进度不反映实时百分比，结束后更新为 100%。取消或超时在 SDK 同步调用返回后、回放处理及封装循环中检查。

`POST /nvr/snapshots` 可选 `jpeg_quality`（0–2，默认 0）、`picture_size`（0–255，默认 255）与 `timeout_ms`（1000–60000，包含排队）；回放截图支持 `jpeg_quality`、`stream_type` 和 `timeout_ms`（从工作线程开始执行时计时）。回放截图返回 `X-Capture-*` 响应头。

网页支持查询录像、按时间范围下载 MP4，以及预览实时与回放截图。回放截图的 SDK 会话独立于实时截图缓存。

### 实时截图

直调 `POST /nvr/snapshots` 只返回当前画面的 JPEG，不保存到服务端、不创建录像下载任务。使用已保存的设备单次抓图，请在「录像与截图」选定通道。

`POST /nvr/snapshots`，仅接受 JSON：

```json
{"ip":"192.168.1.64","port":8000,"username":"admin","password":"设备密码","channel":33}
```

`ip`、`username`、`channel` 必填；`port` 默认 8000，`password` 省略时为空字符串。通道使用 SDK 通道号，抓取当前码流分辨率、最好画质；设备需支持 JPEG 抓图。

网页点击「实时截图」后先在「截图预览」区域显示图片，附设备、通道、分辨率和接收时间；点击「下载图片」保存当前预览的 JPEG，重复下载不会重新抓图。重新截图成功会更新预览，失败则保留上一张并明确提示。截图无需填写时间段。

成功返回 `200`、`Content-Type: image/jpeg`、`Content-Disposition: attachment; filename="snapshot_ch33_<Unix毫秒时间戳>.jpg"` 和 `Cache-Control: no-store`，响应体为 JPEG。失败沿用 `{code,msg,data}` JSON：参数错误 400、设备登录或抓图失败 502（`data.sdkError` 为 SDK 错误码；返回数据异常时为 0）、内部处理异常 500、等待队列已满或正在关闭 503。

抓图采用**有界工作线程池和按设备公平调度**：默认 32 个 SDK 工作线程，同设备 FIFO 串行，不同设备并行。设备完成一个请求后回到就绪队列尾部，不独占线程，也不让工作线程阻塞等待设备锁。请统一使用同一地址访问设备，域名大小写会归一化，但 IP/域名别名不会自动识别为同一设备。

相同凭据复用登录，凭据变化时先登出再登录；默认缓存 128 台设备的会话，空闲 300 秒后登出。缓存容量不是可接入设备数上限，超出后仍可请求，只是可能需要重新登录。临时执行中的会话槽位最多另占工作线程数。登出期间新请求继续等待该设备，不会并行使用正在登出的句柄。连接失效后销毁会话并退避 5 秒；通道错误/不支持抓图不会触发反复登录。

全局等待队列 1024 个、每台等待队列 64 个（均不含执行中）；队列或图片内存额度不足返回 503。默认排队截止时间 180 秒、请求总截止时间 240 秒，独立线程到期返回 504，回调仅执行一次。总截止时间包含排队、登录和抓图，不包含 JPEG 网络传输完成时间。在途 SDK 超时回包后仍占用工作线程和设备执行名额，直到实际返回，迟到结果丢弃。等待任务过期同时释放无用调度记录，避免阻塞设备造成无界积压。

图片保持直接 HTTP JPEG 回传，采用流式发送，额度持续到发送完成、中断或响应销毁。图片内存预算默认 512 MiB，按缓冲区上限的两倍保守预留以覆盖扩容时同时占用的两块缓冲；单张 SDK 缓冲从 1 MiB 倍增至配置上限（`NVR_SNAPSHOT_MAX_IMAGE_MIB`，默认 16，最多 64 MiB）。预算不包含线程栈、SDK 内部及网络层缓冲。高并发下遇到预算不足可稍后重试，不会无限积累待发送图片。

配置环境变量优先，越界值限制到边界，Compose 可在 `.env` 设置后重建容器。关闭抓图服务时拒绝新请求，尚未回包的请求返回 503；在途 SDK 返回后由工作线程并行清理会话，join 后再清理 SDK。客户端断开不会主动取消 SDK；发送中断时会释放图片额度。

`GET /nvr/health` 的 `data.snapshots` 提供线程、设备、排队、执行、已逾期未归还名额、会话、图片预算及累计成功/失败/超时/拒绝计数。具体字段、调用方并发建议和真机验收见 [千路抓图实施设计](docs/snapshot-100nvr-design.md)。

以下为录像接口文档。

录像下载使用独立固定线程池；`POST /nvr/download/sync` 仅注册完成通知和截止时间，统一由一个通知线程处理，不为每个 HTTP 请求创建等待线程。等待超时仍返回 202 和任务信息，后台下载继续；任务完成返回文件，取消或失败返回统一 JSON 响应，服务关闭时等待中的同步请求返回 503。完成、超时、关闭竞争时每个请求只回调一次。

`POST /nvr/records/search` 使用独立有界线程池，默认 4 个线程和 64 个等待名额，分别由 `NVR_RECORD_SEARCH_MAX_CONCURRENCY`（1-64）和 `NVR_RECORD_SEARCH_MAX_QUEUED`（1-1024）配置。队列满或服务关闭返回 503 和 `Retry-After: 1`；排队时 HTTP 保持等待，客户端断开不会取消 SDK 查询。下载、查询、抓图互不共用工作线程；不同 NVR 可以并行。关闭时下载任务取消、查询完成已接收请求，抓图按上述规则关闭，所有线程退出后才清理 SDK。

抓图回归验证：配置 CMake 时添加 `-DNVR_BUILD_TESTS=ON`，构建后运行 `ctest --test-dir <构建目录> --output-on-failure`；SDK 调用由模拟实现替代，不访问设备。通道绑定的网页测试由端到端脚本执行，也可用 `node tests/recording_web.cjs` 检查网页入口。

统一响应格式：`{"code":0,"msg":"ok","data":{...}}`，`code != 0` 表示失败（与 HTTP 状态码一致）。

公共请求字段（支持 JSON、表单及 URL 参数）：

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| ip | string | 是 | NVR 地址，如 `192.168.1.64` |
| port | int | 否 | SDK 端口，默认 `8000` |
| username | string | 是 | 登录用户名，如 `admin` |
| password | string | 是 | 登录密码 |
| channel | int | 是 | 通道号（见下方"通道号说明"） |
| startTime | string | 是 | 开始时间（见下方"时间格式"） |
| endTime | string | 是 | 结束时间 |

### 1. 提交异步下载任务

```bash
curl -X POST http://127.0.0.1:8300/nvr/download \
  -H 'Content-Type: application/json' \
  -d '{
    "ip": "192.168.1.64",
    "port": 8000,
    "username": "admin",
    "password": "Admin123",
    "channel": 1,
    "startTime": "2026-09-28 10:00:00",
    "endTime": "2026-09-28 10:30:00"
  }'
```

响应：

```json
{
  "code": 0, "msg": "ok",
  "data": {
    "taskId": "5f3a2b8c-....",
    "status": "QUEUED",
    "progress": 0,
    "stage": "排队中",
    "fileName": "192.168.1.64_ch1_20260928100000_20260928103000_5f3a2b8c.mp4",
    ...
  }
}
```

### 2. 查询任务状态

`GET /nvr/download` 可查询最近 50 条下载任务。

```bash
curl http://127.0.0.1:8300/nvr/download/{taskId}
```

`status` 取值：`QUEUED`（排队）→ `RUNNING`（执行中，含 `progress` 0-100、`downloadedBytes`）→ `COMPLETED` / `FAILED` / `CANCELED` / `INTERRUPTED`（服务重启时未完成）。

重复提交防护：如已有**排队/执行中**的任务与本次请求的 `ip`、`port`、`channel`、时间段、`mode`、`stream_type` 完全一致（时间段按解析后的时间比较，与入参格式无关），不新建任务，直接返回原任务信息并附带 `"duplicate": true`；任务进入终态（完成/失败/取消）后可重新提交。`/nvr/download/sync` 复用同一规则，多个等待方共享同一任务。网页「按时间下载录像」按钮在请求期间禁用，双保险防连点。

### 3. 获取录像文件

```bash
# 完成后可通过 fileUrl 直接下载(也可挂载卷直接取文件)
curl -OJ http://127.0.0.1:8300/nvr/download/{taskId}/file
```

任务未完成返回 409；文件超过 TTL 被清理返回 410。

### 4. 同步下载（等待完成直接回传文件）

```bash
curl -X POST http://127.0.0.1:8300/nvr/download/sync \
  -H 'Content-Type: application/json' \
  -d '{ ..., "timeoutSeconds": 600 }' \
  -o video.mp4
```

- 下载完成：HTTP 200，body 即录像文件；
- 超过 `timeoutSeconds`（1-3600，默认 300）仍未完成：HTTP 202 + 任务信息，可凭 `taskId` 继续轮询/取文件；
- 失败/取消：HTTP 500 + 原因。

适合小片段录像；大文件建议用异步接口。

### 5. 取消任务

```bash
curl -X DELETE http://127.0.0.1:8300/nvr/download/{taskId}
```

排队中的任务立即取消；执行中的任务在登录返回后、录像查询循环和下载进度轮询点检查取消，中止后删除分片文件。取消不能强行中断正在执行的同步 SDK 调用。任务总超时从工作线程开始执行时计时，包含登录、预查询和下载；SDK 返回后检查截止时间。

原生下载的录像预查询找到一条即结束；MP4 下载直接发起按时间回放。列表查询总耗时预算为 60 秒，最多返回 10000 条，超过则报错，请缩小时间范围；该预算同样在 SDK 调用前后检查。

录像目录应由单个服务实例独占。启动时及每 30 秒扫描符合服务命名规则、超过保留时间的遗留录像及 `.part` 文件（按文件修改时间判断），跳过符号链接、其他命名文件及正在使用的文件。清理失败会重试。

### 6. 查询时段内录像（不下载）

```bash
curl -X POST http://127.0.0.1:8300/nvr/records/search \
  -H 'Content-Type: application/json' \
  -d '{ "ip": "192.168.1.64", "username": "admin", "password": "Admin123",
        "channel": 1, "startTime": "2026-09-28 00:00:00", "endTime": "2026-09-28 23:59:59" }'
```

### 7. 健康检查

```bash
curl http://127.0.0.1:8300/nvr/health
```

## 使用说明

### 时间格式

`startTime`/`endTime` 为 **NVR 设备本地时间**（SDK 直接透传），支持：

- `2026-09-28 10:00:00`
- `2026-09-28T10:00:00`
- `20260928100000`

### 通道号说明

通道号与 NVR 设备端"通道管理"中的编号一致：

- 数字（IP）通道一般从 `1` 开始（部分老款 NVR 的 IP 通道从 `33` 开始）；
- 若下载报"通道号不合法"或查不到录像，请在 NVR Web 端核对通道号后调整。

### 产物文件格式

仅显式指定 `mode: native` 时下载文件由 `NET_DVR_GetFileByTime_V40` 生成，通常为 MP4（新型号）或 PS 流（老型号）。若得到的 PS 文件需要转成 MP4，可用 ffmpeg 无损转封装：

```bash
ffmpeg -i input.mp4 -c copy output.mp4
```

### 文件保留策略

同步和异步下载共用服务器录像文件。文件元数据写入 SQLite 的 `download_artifacts` 表，MP4 保存在下载目录。完成后可从任务详情读取 `artifactId`，同步响应还返回 `X-Artifact-Id`。同一设备地址和端口、凭据、通道、起止时间、码流及下载格式匹配时，如果文件仍完整、可读且未过期，则直接复用。同步响应标记 `X-Artifact-Reused: true`，异步响应标记 `reused: true`。只做精确匹配，不按已有文件切片。

| 接口 | 用途 |
|---|---|
| `GET /nvr/artifacts?limit=50&offset=0` | 查询服务器录像文件，返回产物 ID、大小、到期时间和下载地址 |
| `GET /nvr/artifacts/{id}` | 查询一个产物 |
| `GET /nvr/artifacts/{id}/file` | 下载产物 |
| `DELETE /nvr/artifacts/{id}` | 清理服务器文件，重复调用安全，成功返回 204 |

服务器下载录像在完成后保留 **7 天**，到期自动删除；也受保留数量上限约束。删除立即取消复用和新下载；已有下载结束后，由后台清理文件。下载任务记录按自身保留策略清理；删除文件不取消任务、不删除 OSS，也不影响截图和视频保存计划。网页「服务器录像文件」可下载或删除文件；「移出列表」只隐藏任务条目。

## 配置说明

`config/config.json` 为基础配置，环境变量（`NVR_*`）优先级更高；容器内默认输出目录 `/data/download`（挂载卷）。

| 配置项 | 环境变量 | 默认值 | 说明 |
|---|---|---|---|
| http.port | NVR_LISTEN_PORT | 8300 | 监听端口 |
| http.threads | NVR_THREADS | 4 | drogon IO 线程数 |
| http.logLevel | NVR_LOG_LEVEL | INFO | TRACE/DEBUG/INFO/WARN/ERROR |
| http.webRoot | NVR_WEB_ROOT | ./web | 内置网页目录 |
| sdk.libDir | NVR_SDK_LIB_DIR | ./sdklib | SDK 动态库目录(含 HCNetSDKCom) |
| sdk.logDir | NVR_SDK_LOG_DIR | ./log/sdk | SDK 自身日志目录 |
| sdk.logLevel | NVR_SDK_LOG_LEVEL | 3 | SDK 日志级别 0-3 |
| sdk.connectTimeoutMs | NVR_CONNECT_TIMEOUT_MS | 5000 | 连接设备超时 |
| sdk.recvTimeoutMs | NVR_RECV_TIMEOUT_MS | 10000 | SDK 接收超时，规整到 3000-60000 ms；不是请求的硬截止时间 |
| download.outputDir | NVR_OUTPUT_DIR | ./download | 录像输出目录 |
| download.maxConcurrency | NVR_MAX_CONCURRENCY | 2 | 最大并发下载数 |
| snapshot.maxQueued | NVR_SNAPSHOT_MAX_QUEUED | 1024 | 全局抓图等待数，1-65536 |
| snapshot.workers | NVR_SNAPSHOT_WORKERS | 32 | SDK 工作线程数，1-128 |
| snapshot.maxCachedDevices | NVR_SNAPSHOT_MAX_CACHED_DEVICES | 128 | 设备会话缓存容量，1-1024；不是设备准入上限 |
| snapshot.requestTimeoutSeconds | NVR_SNAPSHOT_REQUEST_TIMEOUT_SECONDS | 240 | 从接收到产生响应结果的总截止时间，1-3600 秒 |
| snapshot.perDeviceQueued | NVR_SNAPSHOT_PER_DEVICE_QUEUED | 64 | 每台设备等待数，1-1024 |
| snapshot.idleSeconds | NVR_SNAPSHOT_IDLE_SECONDS | 300 | 空闲会话/设备记录回收时间，1-86400 秒 |
| snapshot.queueTimeoutSeconds | NVR_SNAPSHOT_QUEUE_TIMEOUT_SECONDS | 180 | 独立线程处理排队截止时间，1-3600 秒 |
| 单张截图缓冲上限 | NVR_SNAPSHOT_MAX_IMAGE_MIB | 16 | 单张 JPEG 缓冲上限（1-64 MiB，实际按 2 倍递增）；图片预算仍单独限制总内存 |
| snapshot.imageMemoryMiB | NVR_SNAPSHOT_IMAGE_MEMORY_MIB | 512 | SDK/待发送图片额度，16-8192 MiB |
| recordSearch.maxConcurrency | NVR_RECORD_SEARCH_MAX_CONCURRENCY | 4 | 固定录像查询线程数，范围 1-64 |
| recordSearch.maxQueued | NVR_RECORD_SEARCH_MAX_QUEUED | 64 | 录像查询等待队列上限（不含执行中），范围 1-1024 |
| download.maxPendingTasks | NVR_MAX_PENDING_TASKS | 100 | 排队+执行中任务上限 |
| download.pollIntervalMs | NVR_POLL_INTERVAL_MS | 1000 | 进度轮询间隔 |
| download.precheck | - | true | 下载前预查该时段是否有录像 |
| download.taskTtlSeconds | NVR_TASK_TTL_SECONDS | 86400 | 已完成任务记录保留时长（不控制服务器录像文件） |
| download.maxDownloadSeconds | NVR_MAX_DOWNLOAD_SECONDS | 14400 | 执行总超时，含登录/预查询/下载，0 不限制；在 SDK 返回后检查 |
| download.maxRangeHours | NVR_MAX_RANGE_HOURS | 0 | 可设置更严格的单次时间跨度上限（0 表示仅使用固定的两小时上限） |

## 目录结构

```
├── CMakeLists.txt          # 构建脚本(系统 Drogon 包 + 海康SDK导入库)
├── Dockerfile              # 两阶段构建: builder 编译, runtime 仅装运行库(libdrogon1t64)+工具
├── docker-compose.yml
├── config/config.json      # 服务配置
├── web/                   # 管理页和静态资源
├── src/
│   ├── main.cc             # 入口: 配置加载/SDK初始化/服务启动
│   ├── common/             # 基础设施
│   │   ├── AppConfig.*     # 配置(json + 环境变量)
│   │   ├── TimeUtils.*     # 时间解析/格式化
│   │   ├── ApiResponse.h   # 统一响应格式
│   │   ├── PublicPath.h    # /nvr 代理前缀处理
│   │   └── BoundedThreadPool.h  # 有界 FIFO 线程池
│   ├── sdk/                # 海康 SDK 封装
│   │   ├── HikSdk.*        # SDK 全局生命周期/错误码
│   │   └── NvrClient.*     # 单NVR会话: 登录/查录像/按时间下载/抓图
│   ├── task/               # 录像下载域
│   │   ├── DownloadTask.h  # 任务数据结构
│   │   ├── TaskManager.*   # 任务队列/工作线程/进度/取消
│   │   ├── TaskRegistry.*  # 任务记录存储 + TTL/超量/孤儿清理线程
│   │   ├── TaskWaitList.*  # 同步等待的单通知线程(终态/超时/关闭)
│   │   └── OrphanCleanup.h # 孤儿文件清理
│   ├── snapshot/           # 实时抓图域
│   │   └── SnapshotService.*  # 抓图调度(设备公平队列/会话缓存/内存预算)
│   ├── web/                # HTTP 响应缓存控制
│   ├── media-engine/       # 录像回放、FFmpeg、计划调度与 OSS/S3
│   └── controller/         # HTTP 接口层
│       ├── DownloadController.*      # /nvr/download 系列任务接口
│       ├── SnapshotController.*      # /nvr/snapshots 抓图接口
│       ├── RecordSearchController.*  # /nvr/records/search 录像查询
│       ├── HealthController.*        # /nvr/health 健康检查
│       └── RequestParsers.h          # 公共参数解析/任务JSON
└── third_party/            # 海康设备网络SDK(Linux x64)
```

## 常见问题

**Q: 构建时安装 Drogon 失败？**
Dockerfile 使用华为云 Ubuntu 软件源（阿里云镜像在本机拉取大体积 deb 频繁超时），通过 apt 安装 libdrogon-dev，构建容器内无需 git。请检查软件源网络连通性，必要时修改 Dockerfile 中的软件源地址。

**Q: 启动报"未找到 libhcnetsdk.so"或 NET_DVR_Init 失败？**
按 `third_party/动态库加载说明.txt` 排查：`third_party/include/` 下必须完整包含 `libhcnetsdk.so`、`libHCCore.so`、`libssl.so.3`、`libcrypto.so.3` 及 `HCNetSDKCom/` 组件目录。容器内已设置 `LD_LIBRARY_PATH=/opt/nvr-service/sdklib`。

**Q: 登录失败？**
响应中的 `msg` 带 SDK 错误码：`1` 用户名/密码错误；`7` 连接失败（检查 IP/端口 8000 是否可达、SDK 服务是否启用）；完整错误码见 `third_party/doc/设备网络SDK使用手册.chm`。

**Q: 提示"该时间段内没有录像文件"？**
确认 NVR 上该通道该时段确实有录像；注意通道号规则（部分 NVR 的 IP 通道从 33 开始）；先用 `/nvr/records/search` 查询确认。

## 安全注意

- 页面与 API 无内置登录，不要直接暴露到公网；远程访问由网关配置访问控制和 TLS；
- 请求中的 NVR 密码为明文传输（依赖网络层保护），任务查询接口不回显密码；
- 建议为 NVR 创建只读/低权限下载专用账号。

## 代理回归测试

在具备 Dockerfile 中 Drogon、HCNetSDK 等构建依赖的 Linux 环境，配置 CMake 时添加 `-DNVR_BUILD_TESTS=ON`，构建 `nvr-task-response-test` 后运行 `ctest --test-dir <构建目录> --output-on-failure`。测试使用内存中的模拟任务，验证完成任务的 `fileUrl`、Cookie 路径和非法前缀处理，不连接设备。

`tests/web_auth.py` 验证免登录页面和接口访问；直连设置 `TEST_PORT=8300`、`TEST_PREFIX=/nvr`，代理设置 `TEST_PORT=8080`、`TEST_PREFIX=/nvr`。运行 `python tests/web_auth.py`。代理可使用 `tests/nginx-prefix.conf`；请对独立测试实例运行。

## HTTP 端到端测试

模拟 SDK 的 HTTP 端到端验证涵盖同步/异步下载、管理主页、设备与通道、回放截图和实时和回放视频计划：
```bash
python3 tests/recordings_http.py build/nvr-download-service third_party/lib third_party/include
```
需要 g++、ffmpeg（libx264/libx265）、ffprobe。上线前需要使用实际 NVR 和 OSS 验收。
