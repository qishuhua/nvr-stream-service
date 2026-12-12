#!/bin/sh
set -eu

# 挂载会覆盖镜像构建时的目录属主，因此必须在容器启动后初始化。
output_dir=${NVR_OUTPUT_DIR:-/data/download}
sdk_log_dir=${NVR_SDK_LOG_DIR:-/data/log/sdk}
plan_dir=${NVR_PLAN_DIR:-/data/plans}

if [ "$(id -u)" = 0 ]; then
    mkdir -p -- "$output_dir" "$sdk_log_dir" "$plan_dir"
    chown nvr:nvr -- "$output_dir" "$sdk_log_dir" "$plan_dir"
    chmod u+rwx -- "$output_dir" "$sdk_log_dir" "$plan_dir"
    # exec 保证服务接收 Docker 的停止信号。
    exec gosu nvr "$0" "$@"
fi

# 用实际运行用户检查写入能力，失败时直接指出具体目录。
echo "[nvr-entrypoint v2] UID=$(id -u) output=$output_dir sdk_log=$sdk_log_dir" >&2
for dir in "$output_dir" "$sdk_log_dir" "$plan_dir"; do
    if ! probe=$(mktemp "$dir/.nvr-write-test.XXXXXX"); then
        echo "无法写入目录: $dir (运行 UID=$(id -u))" >&2
        exit 1
    fi
    rm -- "$probe"
done

if [ "${NVR_TRACE_FILE_ERRORS:-0}" = 1 ]; then
    # 仅记录失败的文件打开，不跟踪网络、读写内容或登录参数。
    exec strace -f -qq -s 256 -e trace=open,openat,creat -e status=failed \
        /opt/nvr-service/bin/nvr-download-service "$@"
fi
exec /opt/nvr-service/bin/nvr-download-service "$@"
