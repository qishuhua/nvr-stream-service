#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <regex>
#include <set>
#include <string>

// Only files matching our generated names, directly in the output directory.
// A dedicated output directory must not be shared between running service instances.
inline void cleanOrphanFiles(const std::string &directory, int ttlSeconds,
    const std::set<std::string> &protectedNames,
    const std::function<void(const std::string &)> &report) {
  namespace fs = std::filesystem;
  static const std::regex owned(
      R"(^[A-Za-z0-9_.-]+_ch[0-9]+_[0-9]{14}_[0-9]{14}_[A-Fa-f0-9]{8}(?:-[A-Fa-f0-9]{4}-[A-Fa-f0-9]{4}-[A-Fa-f0-9]{4}-[A-Fa-f0-9]{12})?\.mp4(\.part)?$)");
  const auto cutoff = fs::file_time_type::clock::now() - std::chrono::seconds(ttlSeconds);
  std::error_code ec;
  fs::directory_iterator it(directory, ec), end;
  if (ec) { report("无法扫描录像目录: " + ec.message()); return; }
  for (; it != end; it.increment(ec)) {
    if (ec) break;
    const auto &entry = *it;
    const auto name = entry.path().filename().string();
    if (protectedNames.count(name) || !std::regex_match(name, owned)) continue;
    auto status = entry.symlink_status(ec);
    if (ec || !fs::is_regular_file(status)) { ec.clear(); continue; }
    const auto modified = entry.last_write_time(ec);
    if (ec) { report("读取录像时间失败: " + entry.path().string()); ec.clear(); continue; }
    if (modified > cutoff) continue;
    fs::remove(entry.path(), ec);
    if (ec) { report("清理遗留录像失败: " + entry.path().string() + ": " + ec.message()); ec.clear(); }
  }
  if (ec) report("扫描录像目录失败: " + ec.message());
}
