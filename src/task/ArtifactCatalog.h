#pragma once

#include "task/DownloadTask.h"
#include "common/JobStore.h"
#include <array>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <set>

namespace nvr_state {
std::string encodeTask(const DownloadTask &, TaskStatus);
std::shared_ptr<DownloadTask> decodeTask(const std::string &id, const std::string &payload);
}

class ArtifactCatalog {
 public:
  static constexpr int retentionSeconds=7*24*60*60;
  struct Entry {
    std::shared_ptr<DownloadTask> task;  // Immutable, always a completed snapshot.
    std::string fingerprint;
    int64_t expiresMs = 0;
    bool deleted = false;
    std::atomic<unsigned> readers{0};
  };
  struct Lease {
    ~Lease();
    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;
    std::shared_ptr<const DownloadTask> task() const { return entry_->task; }
    size_t read(char *buffer, size_t size);
    uint64_t remaining() const { return remaining_; }

   private:
    friend class ArtifactCatalog;
    Lease(std::shared_ptr<Entry>, int fd, uint64_t size);
    std::shared_ptr<Entry> entry_;
    int fd_;
    uint64_t remaining_;
  };

  ArtifactCatalog(std::shared_ptr<JobStore> db, std::filesystem::path outputDir,
                  int64_t ttlSeconds, size_t maxEntries);
  void save(const DownloadTask &, std::string payload);
  std::string fingerprint(const DownloadTask &) const;
  std::shared_ptr<DownloadTask> reuse(const std::string &fingerprint);
  std::shared_ptr<DownloadTask> taskFor(const std::string &id,int64_t *expiresMs=nullptr);
  std::vector<std::shared_ptr<const Entry>> list(size_t limit,size_t offset=0);
  std::vector<std::shared_ptr<const Entry>> matching(const DownloadTask &connection);
  std::shared_ptr<Lease> acquire(const std::string &id);
  bool remove(const std::string &id);
  void sweep();
  void protect(std::set<std::string> &names);

 private:
  bool available(const Entry &, int64_t now) const;
  void retire(Entry &);
  void purgeDeleted();
  std::shared_ptr<JobStore> store_;
  std::filesystem::path output_;
  int64_t ttlMs_;
  size_t maxEntries_;
  std::array<unsigned char,32> key_{};
  std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<Entry>> entries_;
};
