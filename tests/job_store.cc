#include "common/JobStore.h"

#include <sqlite3.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char *message) {
  if (!condition) throw std::runtime_error(message);
}
}

int main() {
  char pattern[] = "/tmp/nvr-job-store-XXXXXX";
  const char *temp = ::mkdtemp(pattern);
  if (!temp) return 1;
  struct TempDir {
    std::filesystem::path path;
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
  } tmp{temp};
  try {
    {
      JobStore db(tmp.path);
      bool secondDenied = false;
      try { JobStore other(tmp.path); }
      catch (const std::runtime_error &) { secondDenied = true; }
      require(secondDenied, "exclusive application lock");

      db.apply({{"plan_run", "r1", "queued"}, {"download", "d1", "completed"}});
      sqlite3 *raw = nullptr;
      const int rc = sqlite3_open_v2((tmp.path / "tasks.sqlite3").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
      require(rc == SQLITE_OK, "open fixture");
      const int trigger = sqlite3_exec(raw,
          "CREATE TRIGGER fail_insert BEFORE INSERT ON job_state WHEN NEW.id='fail' "
          "BEGIN SELECT RAISE(ABORT, 'fixture failure'); END; "
          "CREATE TRIGGER fail_artifact BEFORE INSERT ON download_artifacts WHEN NEW.id='file-fail' "
          "BEGIN SELECT RAISE(ABORT, 'artifact fixture failure'); END", nullptr, nullptr, nullptr);
      sqlite3_close(raw);
      require(trigger == SQLITE_OK, "create transaction failure fixture");

      bool rolledBack = false;
      try { db.apply({{"plan_run", "r1", "running"}, {"plan_record", "fail", "unused"}}); }
      catch (const std::runtime_error &) { rolledBack = true; }
      require(rolledBack && db.read("plan_run").at(0).second == "queued" && db.read("plan_record").empty(),
              "row and per-run update roll back together");
      db.apply({{"plan_run", "r1", "running"}, {"plan_record", "p1", "saved"}});
      bool artifactFailed = false;
      try { db.apply({{"download", "d1", "changed"}, {"artifact", "file-fail", "unused"}}); }
      catch (const std::runtime_error &) { artifactFailed = true; }
      require(artifactFailed && db.read("download").at(0).second == "completed" && db.read("artifact").empty(),
              "download and file records roll back across both tables");
    }
    {
      JobStore db(tmp.path);
      require(db.read("plan_run").at(0).second == "running", "state survives reopen");
      require(db.read("plan_record").at(0).second == "saved", "record survives reopen");
      db.apply({{"download", "d1", std::nullopt}});
      require(db.read("download").empty(), "deleted row stays deleted");
    }
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
  return 0;
}
