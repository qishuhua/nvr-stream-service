# ---------- 阶段 1/2: 构建 ----------
# 编译工具链、-dev 头文件全部留在本阶段, 不进入最终镜像。
FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

# 软件源: 阿里云镜像对本机大体积 deb 传输极不稳定(2026-09 实测反复连接超时),
# 改用华为云镜像(实测 ~2.5MB/s); Retries/Timeout: 偶发失败自动重试, 避免构建直接失败。
RUN sed -i \
        -e 's|http://archive.ubuntu.com/ubuntu/|http://mirrors.huaweicloud.com/ubuntu/|g' \
        -e 's|http://security.ubuntu.com/ubuntu/|http://mirrors.huaweicloud.com/ubuntu/|g' \
        /etc/apt/sources.list.d/ubuntu.sources

RUN apt-get update \
        -o Acquire::Retries=8 -o Acquire::http::Timeout=30 \
    && apt-get install -y --no-install-recommends \
        -o Acquire::Retries=8 -o Acquire::http::Timeout=30 \
        build-essential cmake ninja-build pkg-config \
        libdrogon-dev libjsoncpp-dev libssl-dev uuid-dev zlib1g-dev \
        libbrotli-dev libpq-dev libsqlite3-dev default-libmysqlclient-dev libhiredis-dev \
        libyaml-cpp-dev libspdlog-dev nlohmann-json3-dev libcurl4-openssl-dev libavcodec-dev libavutil-dev libswscale-dev libavformat-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /build
COPY CMakeLists.txt ./
COPY src ./src
COPY third_party ./third_party

# Noble 的 Drogon CMake 配置需要显式指定 MySQL 库路径。
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DMYSQL_LIBRARIES=/usr/lib/x86_64-linux-gnu/libmysqlclient.so \
        -DMYSQL_INCLUDE_DIRS=/usr/include/mysql \
    && cmake --build build --parallel \
    && install -D build/nvr-download-service /out/bin/nvr-download-service

# ---------- 阶段 2/2: 运行 ----------
# 仅包含: 编译产物 + 运行期动态库 + 配置/网页/海康 SDK + 少量运维工具。
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN sed -i \
        -e 's|http://archive.ubuntu.com/ubuntu/|http://mirrors.huaweicloud.com/ubuntu/|g' \
        -e 's|http://security.ubuntu.com/ubuntu/|http://mirrors.huaweicloud.com/ubuntu/|g' \
        /etc/apt/sources.list.d/ubuntu.sources

# libdrogon1t64 为 drogon 运行时库, 其依赖会传递带上 libtrantor/libssl3t64/
# libjsoncpp25/libuuid/libbrotli/libpq/libmariadb/libsqlite3/libhiredis/
# libyaml-cpp/zlib 等全部运行库, 不含头文件与编译工具。
# gosu 供入口脚本降权; strace 供 NVR_TRACE_FILE_ERRORS=1 排障; tzdata 支撑 TZ 时区。
RUN apt-get update \
        -o Acquire::Retries=8 -o Acquire::http::Timeout=30 \
    && apt-get install -y --no-install-recommends \
        -o Acquire::Retries=8 -o Acquire::http::Timeout=30 \
        ca-certificates tzdata gosu strace libdrogon1t64 libsqlite3-0 libspdlog1.12 libcurl4t64 libavcodec60 libavutil58 libswscale7 libavformat60 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --uid 10001 nvr

WORKDIR /opt/nvr-service

# 编译产物 + 配置、网页与海康 SDK 动态库（含 HCNetSDKCom 组件目录）。
COPY --from=builder /out/bin/nvr-download-service /opt/nvr-service/bin/nvr-download-service
COPY config ./config
COPY web ./web
COPY third_party/include/ ./sdklib/
COPY docker-entrypoint.sh /usr/local/bin/nvr-entrypoint
RUN sed -i 's/\r$//' /usr/local/bin/nvr-entrypoint \
    && chmod 755 /usr/local/bin/nvr-entrypoint

# 防线: 运行镜像内二进制的动态库必须全部可解析(海康 SDK 库经 RPATH 指向 ../sdklib),
# 缺库时让构建直接失败, 而不是留到运行期才报错。
RUN ldd /opt/nvr-service/bin/nvr-download-service | tee /tmp/nvr-ldd.txt \
    && ! grep -q 'not found' /tmp/nvr-ldd.txt \
    && rm -f /tmp/nvr-ldd.txt

ENV LD_LIBRARY_PATH=/opt/nvr-service/sdklib \
    NVR_SDK_LIB_DIR=/opt/nvr-service/sdklib \
    NVR_OUTPUT_DIR=/data/download \
    NVR_PLAN_DIR=/data/plans \
    NVR_SDK_LOG_DIR=/data/log/sdk \
    NVR_WEB_ROOT=/opt/nvr-service/web \
    TZ=Asia/Shanghai

RUN mkdir -p /data/download /data/log/sdk \
    && chown -R nvr:nvr /data /opt/nvr-service

# 启动时修复宿主机挂载目录权限，入口脚本随后降权为 nvr。
USER root
VOLUME ["/data"]
EXPOSE 8300

ENTRYPOINT ["/usr/local/bin/nvr-entrypoint"]
CMD ["-c", "/opt/nvr-service/config/config.json"]
