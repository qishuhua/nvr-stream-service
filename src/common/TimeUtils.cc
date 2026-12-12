#include "common/TimeUtils.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace timeutil {

namespace {

// Howard Hinnant 的 days_from_civil 算法(公历, 免去时区库依赖)
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);            // [0, 399]
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;  // [0, 365]
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // [0, 146096]
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool validDate(int y, int mo, int d, int h, int mi, int s) {
  if (y < 1970 || y > 2100) return false;
  if (mo < 1 || mo > 12) return false;
  static constexpr int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  const bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
  if (d < 1 || d > days[mo - 1] + (mo == 2 && leap ? 1 : 0)) return false;
  if (h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) return false;
  return true;
}

std::string trim(const std::string &s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

}  // namespace

bool parseDvrTime(const std::string &input, NET_DVR_TIME &out) {
  const std::string s = trim(input);
  if (s.empty()) return false;
  // Fixed-width formats only; sscanf otherwise accepts trailing text and short fields.
  if (s.size() != 14 && s.size() != 19) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s.size() == 19) {
      if (i == 4 || i == 7) {
        if ((s[4] != '-' && s[4] != '/') || s[i] != s[4]) return false;
        continue;
      }
      if (i == 10) { if (s[i] != ' ' && s[i] != 'T') return false; continue; }
      if (i == 13 || i == 16) { if (s[i] != ':') return false; continue; }
    }
    if (s[i] < '0' || s[i] > '9') return false;
  }

  int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
  bool parsed = false;

  if (sscanf(s.c_str(), "%4d-%2d-%2d %2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) == 6 ||
      sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) == 6 ||
      sscanf(s.c_str(), "%4d/%2d/%2d %2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) == 6) {
    parsed = true;
  } else if (s.size() == 14 && s.find_first_not_of("0123456789") == std::string::npos) {
    // 紧凑格式: YYYYMMDDHHMMSS
    y = std::stoi(s.substr(0, 4));
    mo = std::stoi(s.substr(4, 2));
    d = std::stoi(s.substr(6, 2));
    h = std::stoi(s.substr(8, 2));
    mi = std::stoi(s.substr(10, 2));
    se = std::stoi(s.substr(12, 2));
    parsed = true;
  }
  if (!parsed || !validDate(y, mo, d, h, mi, se)) return false;

  out = NET_DVR_TIME{};
  out.dwYear = static_cast<DWORD>(y);
  out.dwMonth = static_cast<DWORD>(mo);
  out.dwDay = static_cast<DWORD>(d);
  out.dwHour = static_cast<DWORD>(h);
  out.dwMinute = static_cast<DWORD>(mi);
  out.dwSecond = static_cast<DWORD>(se);
  return true;
}

std::string formatDvrTime(const NET_DVR_TIME &t) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
           t.dwYear, t.dwMonth, t.dwDay, t.dwHour, t.dwMinute, t.dwSecond);
  return buf;
}

std::string compactDvrTime(const NET_DVR_TIME &t) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%04u%02u%02u%02u%02u%02u",
           t.dwYear, t.dwMonth, t.dwDay, t.dwHour, t.dwMinute, t.dwSecond);
  return buf;
}

int64_t dvrTimeToUnix(const NET_DVR_TIME &t) {
  const int64_t days = daysFromCivil(t.dwYear, t.dwMonth, t.dwDay);
  return days * 86400 + t.dwHour * 3600 + t.dwMinute * 60 + t.dwSecond;
}

std::string msToDatetime(int64_t ms) {
  if (ms <= 0) return "";
  const time_t sec = static_cast<time_t>(ms / 1000);
  struct tm tmv {};
  localtime_r(&sec, &tmv);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
  return buf;
}

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

}  // namespace timeutil
