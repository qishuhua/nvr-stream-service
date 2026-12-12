#pragma once
#include <algorithm>
#include <vector>
#include <string>
#include <stdexcept>
#include "common/time_util.hpp"

namespace hkmedia::plan {
constexpr int64_t day_ms = 86400000;
constexpr int64_t beijing_ms = 8 * 3600000;
constexpr int max_points = 300;
constexpr int64_t max_history_span = 24 * 3600000LL;
inline int64_t parse_local(const std::string& text) {
    if (text.size() != 19) throw std::invalid_argument("使用 YYYY-MM-DDTHH:MM:SS");
    const auto t = parse_nvr_time(text);
    const auto ms = nvr_time_to_ms(t);
    const auto roundtrip = ms_to_nvr_time(ms).iso_text().substr(0, 19);
    auto canonical = text;
    canonical[10] = 'T';
    if (roundtrip != canonical) throw std::invalid_argument("无效的日期或时间");
    return ms;
}
inline int seconds_of_day(std::string text) {
    if (text.size() == 5) text += ":00";
    if (text.size() != 8) throw std::invalid_argument("时刻使用 HH:MM[:SS]");
    return static_cast<int>(parse_local("2000-01-01T"+text) % day_ms / 1000);
}
inline std::vector<int64_t> history_points(int64_t begin, int64_t end, int interval) {
    if (begin > end || end - begin > max_history_span || interval < 1 || interval > 86400)
        throw std::invalid_argument("历史区间最长 24 小时，间隔 1–86400 秒");
    const auto step = 1000LL * interval;
    if ((end - begin) / step >= max_points)
        throw std::invalid_argument("每通道最多 300 个历史时间点");
    std::vector<int64_t> out;
    for (auto p = begin; p <= end; p += step) out.push_back(p);
    return out;
}
struct LiveRule {
    int interval = 300;
    std::vector<int> times;
    int start = 0, end = 0;
    std::string first, last;
    bool eligible(int64_t wall) const {
        const auto date = ms_to_nvr_time(wall).iso_text().substr(0, 10);
        if ((!first.empty() && date < first) || (!last.empty() && date > last)) return false;
        const int tod = static_cast<int>((wall % day_ms) / 1000);
        return !times.empty() || start == end ||
               (start < end ? tod >= start && tod < end : tod >= start || tod < end);
    }
    int64_t slot(int64_t wall) const {
        if (!eligible(wall)) return -1;
        const auto day = wall - wall % day_ms;
        const int tod = static_cast<int>((wall - day) / 1000);
        if (!times.empty()) {
            for (auto it = times.rbegin(); it != times.rend(); ++it)
                if (*it <= tod && tod - *it < 60) return day + *it * 1000LL;
            return -1;
        }
        int64_t open = 0;
        if (start != end) {
            open = day + start * 1000LL;
            if (tod < start) open -= day_ms;
        }
        return std::max<int64_t>(open, wall / (interval * 1000LL) * (interval * 1000LL));
    }
};
} // namespace hkmedia::plan
