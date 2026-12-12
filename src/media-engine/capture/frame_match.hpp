#pragma once
#include <cstdint>

namespace hkmedia {
// 前后帧各一，单位为 NVR 日历毫秒。等距取较早帧；0 表示缺帧。
inline int choose_frame(int64_t target, int64_t previous, int64_t next) {
    const bool before = previous && previous <= target && target - previous <= 5000;
    const bool after = next && next >= target && next - target <= 3000;
    if (before && (!after || target - previous <= next - target)) return -1;
    if (after) return 1;
    return 0;
}
} // namespace hkmedia
