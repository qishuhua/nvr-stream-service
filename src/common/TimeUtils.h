#pragma once

#include "HCNetSDK.h"

#include <cstdint>
#include <string>

// 时间工具: 面向 NET_DVR_TIME 的解析/格式化
namespace timeutil {

// 解析时间字符串, 支持以下格式:
//   "2026-09-28 10:00:00" / "2026-09-28T10:00:00" / "2026/09/28 10:00:00"
//   "20260928100000"
// 时间语义为 NVR 设备本地时间(直接透传给设备)
bool parseDvrTime(const std::string &input, NET_DVR_TIME &out);

// "2026-09-28 10:00:00"
std::string formatDvrTime(const NET_DVR_TIME &t);

// "20260928100000" (用于生成文件名)
std::string compactDvrTime(const NET_DVR_TIME &t);

// 转为 unix 时间戳(仅用于先后/时长比较, 不关心时区)
int64_t dvrTimeToUnix(const NET_DVR_TIME &t);

// 毫秒时间戳 -> "YYYY-MM-DD HH:MM:SS"(本地时区), 0 返回空串
std::string msToDatetime(int64_t ms);

int64_t nowMs();

}  // namespace timeutil
