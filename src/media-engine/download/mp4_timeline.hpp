#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/error.hpp"

namespace hkmedia {

struct Mp4PacketTime {
    int64_t dts_ms;
    int64_t duration_ms;
};

// 仅处理 I/P 帧：SDK 媒体 PTS 必须按输入顺序严格递增，DTS 与 PTS 相同。
inline std::vector<Mp4PacketTime> build_mp4_timeline(const std::vector<int64_t>& pts) {
    if (pts.empty()) return {};
    for (size_t i = 1; i < pts.size(); ++i) {
        if (pts[i] <= pts[i - 1])
            throw CaptureError(502, "invalid_timestamps",
                               "SDK 视频帧媒体时间戳重复或回退，无法封装 MP4");
    }

    std::vector<Mp4PacketTime> timeline;
    timeline.reserve(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) {
        // 最后一帧沿用前一个显示间隔；单帧录像按 25fps 给出可见时长。
        const int64_t duration = i + 1 < pts.size()
            ? pts[i + 1] - pts[i]
            : (i > 0 ? pts[i] - pts[i - 1] : 40);
        timeline.push_back({pts[i], duration});
    }
    return timeline;
}

} // 命名空间 hkmedia
