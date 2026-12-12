#include "common/JobStore.h"

#include <sqlite3.h>
#include <cstdlib>
#include <stdexcept>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {
void check(sqlite3 *db, int code) {
  if (code != SQLITE_OK)
    throw std::runtime_error("任务数据库: " + std::string(db ? sqlite3_errmsg(db) : sqlite3_errstr(code)));
}

void exec(sqlite3 *db, const char *sql) {
  check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

struct Statement {
  sqlite3 *db;
  sqlite3_stmt *stmt = nullptr;
  Statement(sqlite3 *db, const char *sql) : db(db) {
    check(db, sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr));
  }
  ~Statement() { sqlite3_finalize(stmt); }
  void bind(int index, const std::string &text) {
    check(db, sqlite3_bind_text64(stmt, index, text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
  }
  void write() {
    const auto rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) check(db, rc);
    check(db, sqlite3_reset(stmt));
    check(db, sqlite3_clear_bindings(stmt));
  }
  std::string column(int index) {
    const auto *ptr = sqlite3_column_text(stmt, index);
    if (!ptr) throw std::runtime_error("任务数据库字段为空");
    return {reinterpret_cast<const char *>(ptr), static_cast<size_t>(sqlite3_column_bytes(stmt, index))};
  }
};
}

fs::path JobStore::defaultDirectory() {
  const auto *value = std::getenv("NVR_PLAN_DIR");
  return value && *value ? value : "./data/plans";
}

JobStore::JobStore(fs::path directory) : directory_(std::move(directory)) {
  try {
    fs::create_directories(directory_);
    fs::permissions(directory_, fs::perms::owner_all, fs::perm_options::replace);
    processLock_ = ::open((directory_ / ".state.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (processLock_ < 0 || ::flock(processLock_, LOCK_EX | LOCK_NB) != 0)
      throw std::runtime_error("任务数据卷已经被其他实例使用或无法加锁");
    const auto path = directory_ / "tasks.sqlite3";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error("无法打开任务数据库文件");
    struct stat metadata {};
    const bool usable = ::fstat(fd, &metadata) == 0 && S_ISREG(metadata.st_mode) &&
                        ::fchmod(fd, S_IRUSR | S_IWUSR) == 0;
    ::close(fd);
    if (!usable) throw std::runtime_error("无法保护任务数据库文件");
    const auto rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr);
    check(db_, rc);
    check(db_, sqlite3_busy_timeout(db_, 1000));
    exec(db_, "PRAGMA synchronous=FULL");
    exec(db_, "CREATE TABLE IF NOT EXISTS job_state ("
              "kind TEXT NOT NULL, id TEXT NOT NULL, payload TEXT NOT NULL, PRIMARY KEY(kind,id))");
    exec(db_, "CREATE TABLE IF NOT EXISTS download_artifacts ("
              "id TEXT NOT NULL PRIMARY KEY, payload TEXT NOT NULL)");
  } catch (...) {
    if (db_) sqlite3_close(db_);
    if (processLock_ >= 0) ::close(processLock_);
    throw;
  }
}

JobStore::~JobStore() {
  sqlite3_close(db_);
  ::close(processLock_);
}

std::vector<std::pair<std::string, std::string>> JobStore::read(const std::string &kind) {
  std::lock_guard<std::mutex> guard(mutex_);
  const bool artifact=kind=="artifact";
  Statement stmt(db_,artifact ? "SELECT id,payload FROM download_artifacts ORDER BY rowid"
                              : "SELECT id,payload FROM job_state WHERE kind=? ORDER BY rowid");
  if (!artifact) stmt.bind(1,kind);
  std::vector<std::pair<std::string, std::string>> result;
  int rc;
  while ((rc = sqlite3_step(stmt.stmt)) == SQLITE_ROW)
    result.emplace_back(stmt.column(0), stmt.column(1));
  if (rc != SQLITE_DONE) check(db_, rc);
  return result;
}

void JobStore::apply(const std::vector<Change> &changes) {
  if (changes.empty()) return;
  std::lock_guard<std::mutex> guard(mutex_);
  Statement upsert(db_, "INSERT INTO job_state(kind,id,payload) VALUES (?,?,?) "
                        "ON CONFLICT(kind,id) DO UPDATE SET payload=excluded.payload");
  Statement remove(db_, "DELETE FROM job_state WHERE kind=? AND id=?");
  Statement saveArtifact(db_, "INSERT INTO download_artifacts(id,payload) VALUES (?,?) "
                              "ON CONFLICT(id) DO UPDATE SET payload=excluded.payload");
  Statement removeArtifact(db_, "DELETE FROM download_artifacts WHERE id=?");
  exec(db_, "BEGIN IMMEDIATE");
  try {
    for (const auto &change : changes) {
      const bool artifact=change.kind=="artifact";
      auto &stmt=artifact ? (change.payload ? saveArtifact : removeArtifact)
                          : (change.payload ? upsert : remove);
      int index=1;
      if (!artifact) stmt.bind(index++,change.kind);
      stmt.bind(index++,change.id);
      if (change.payload) stmt.bind(index,*change.payload);
      stmt.write();
    }
    exec(db_, "COMMIT");
  } catch (...) {
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
}
