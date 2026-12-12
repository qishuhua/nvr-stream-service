#include "download/mp4_timeline.hpp"

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void check_timeline(const std::vector<int64_t>& pts,
                    const std::vector<int64_t>& expected_dts) {
    const auto times = hkmedia::build_mp4_timeline(pts);
    require(times.size() == pts.size(), "帧数不应改变");
    for (size_t i = 0; i < times.size(); ++i) {
        require(times[i].dts_ms == expected_dts[i], "DTS 与预期不符");
        require(times[i].dts_ms <= pts[i], "解码时间不能晚于显示时间");
        require(times[i].duration_ms > 0, "帧时长必须为正");
        if (i) require(times[i].dts_ms > times[i - 1].dts_ms, "DTS 必须严格递增");
    }
}

} // 匿名命名空间

int main() {
    // 覆盖普通 I/P 帧、毫秒级可变帧间隔、重复时间戳和回退时间戳。
    check_timeline({}, {});
    check_timeline({0}, {0});
    check_timeline({0, 40, 81, 121}, {0, 40, 81, 121});
    const auto times = hkmedia::build_mp4_timeline({0, 40, 81, 121});
    require(times[1].duration_ms == 41, "帧时长应取相邻媒体时间的差值");
    require(times.back().duration_ms == 40, "末帧应保留可播放时长");
    for (const auto& invalid : std::vector<std::vector<int64_t>>{{0, 40, 40}, {0, 120, 40, 80}}) {
        bool rejected = false;
        try {
            hkmedia::build_mp4_timeline(invalid);
        } catch (const hkmedia::CaptureError& e) {
            rejected = e.http_status == 502 && e.code == "invalid_timestamps";
        }
        require(rejected, "重复或回退的媒体时间戳应返回明确错误");
    }
    std::cout << "MP4 时间轴回归测试通过\n";
}
