#pragma once

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

// One connection serializes short transactions for both execution domains.
class JobStore {
 public:
  struct Change {
    std::string kind;
    std::string id;
    std::optional<std::string> payload;  // null means delete
  };

  explicit JobStore(std::filesystem::path directory);
  ~JobStore();
  JobStore(const JobStore &) = delete;
  JobStore &operator=(const JobStore &) = delete;

  const std::filesystem::path &directory() const { return directory_; }
  std::vector<std::pair<std::string, std::string>> read(const std::string &kind);
  void apply(const std::vector<Change> &changes);
  static std::filesystem::path defaultDirectory();

 private:
  std::filesystem::path directory_;
  std::mutex mutex_;
  sqlite3 *db_ = nullptr;
  int processLock_ = -1;
};
