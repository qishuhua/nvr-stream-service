// Exercise actual task scheduling and HTTP callbacks, with no device access.
#include "controller/DownloadController.h"
#include "task/TaskManager.h"
#include <cstdio>
#include <future>
#include <filesystem>
#include <fstream>
#include "common/JobStore.h"
#include "common/TimeUtils.h"
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
std::mutex deviceMutex;
std::condition_variable deviceWake;
bool releaseDevice = false;
int loginCount = 0;
void release() {
  { std::lock_guard<std::mutex> lock(deviceMutex); releaseDevice = true; }
  deviceWake.notify_all();
}
void require(bool condition, const char *message) {
  if (!condition) throw std::runtime_error(message);
}
template<class T> T result(std::future<T> &future) {
  require(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "callback timeout");
  return future.get();
}
}
extern "C" LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO, LPNET_DVR_DEVICEINFO_V40) {
  std::unique_lock<std::mutex> lock(deviceMutex);
  ++loginCount;
  deviceWake.notify_all();
  deviceWake.wait(lock, [] { return releaseDevice; });
  return -1;
}
extern "C" DWORD NET_DVR_GetLastError() { return 1; }

int main() {
  auto &manager = TaskManager::instance();
  AppConfig cfg;
  cfg.outputDir = "/tmp/nvr-async-test-" + std::to_string(getpid());
  cfg.maxConcurrency = 1;
  cfg.precheck = 0;
  struct Cleanup {
    TaskManager &manager;
    ~Cleanup() { release(); manager.stop(); }
  } cleanup{manager};
  try {
    require(manager.start(cfg), "manager start");
    // 服务端会对"进行中的相同任务"(同设备+通道+时间段)去重复用,
    // 需要独立任务的用例各自使用不同结束时间。
    auto submit = [&](const std::string &end = "2026-10-01 01:01:00") {
      return manager.submit("127.0.0.1", 8000, "test", "", 33,
                            "2026-10-01 01:00:00", end);
    };
    auto wait = [&](const std::shared_ptr<DownloadTask> &task, int milliseconds) {
      auto promise = std::make_shared<std::promise<TaskManager::WaitResult>>();
      auto future = promise->get_future();
      manager.waitTerminalAsync(task, milliseconds, [promise](auto status) { promise->set_value(status); });
      return future;
    };
    // HTTP timeout must return 202 without canceling the actual download.
    DownloadController controller;
    auto req = drogon::HttpRequest::newHttpRequest();
    req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    req->setBody(R"({"ip":"127.0.0.1","username":"test","channel":33,"startTime":"2026-10-01 01:00:00","endTime":"2026-10-01 01:01:00","timeoutSeconds":1})");
    std::promise<drogon::HttpResponsePtr> responsePromise;
    auto responseFuture = responsePromise.get_future();
    std::atomic<int> responses{0};
    controller.createTaskSync(req, [&](const auto &response) {
      if (++responses == 1) responsePromise.set_value(response);
    });
    auto response = result(responseFuture);
    require(response->statusCode() == 202, "HTTP timeout status");
    auto task = manager.get((*response->getJsonObject())["data"]["taskId"].asString());
    require(task && task->status == TaskStatus::kRunning && !task->cancelRequested, "timeout leaves download running");
    auto otherCredentials = manager.submit("127.0.0.1", 8000, "test", "different", 33,
                            "2026-10-01 01:00:00", "2026-10-01 01:01:00");
    require(otherCredentials.task && !otherCredentials.duplicate, "never share tasks across device credentials");
    require(manager.cancel(otherCredentials.task->taskId) == TaskManager::CancelResult::kCanceled,
            "cancel different credential test job");
    // Queued cancel must notify promptly and never execute that task.
    auto queued = submit("2026-10-01 01:02:00").task;
    require(queued != nullptr, "queued submit");
    auto canceled = wait(queued, 1000);
    require(manager.cancel(queued->taskId) == TaskManager::CancelResult::kCanceled, "cancel queued");
    require(result(canceled) == TaskManager::WaitResult::kTerminal, "cancel notification");
    auto alreadyDone = wait(queued, 1000);
    require(result(alreadyDone) == TaskManager::WaitResult::kTerminal, "register after terminal");
    auto failed = wait(task, 3000);
    release();
    require(result(failed) == TaskManager::WaitResult::kTerminal && task->status == TaskStatus::kFailed, "failure notification");
    require(responses == 1, "timeout and completion double response");
    { std::lock_guard<std::mutex> lock(deviceMutex); require(loginCount == 1, "canceled task executed"); }
    // Fast completion vs immediate deadline: exactly one callback for every request.
    std::atomic<int> callbackCount{0};
    std::vector<std::future<TaskManager::WaitResult>> races;
    for (int i = 0; i < 40; ++i) {
      char end[32];
      std::snprintf(end, sizeof(end), "2026-10-01 01:%02d:00", i + 1);
      auto raceTask = submit(end).task;
      require(raceTask != nullptr, "race submit");
      auto promise = std::make_shared<std::promise<TaskManager::WaitResult>>();
      races.push_back(promise->get_future());
      manager.waitTerminalAsync(raceTask, 0, [&, promise](auto status) {
        ++callbackCount;
        promise->set_value(status);
      });
    }
    for (auto &race : races) result(race);
    // Drain preceding downloads before blocking a new device call.
    for (int i = 0; manager.activeCount() && i < 500; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    require(manager.activeCount() == 0 && callbackCount == 40, "race callback count");
    int previousLogins;
    { std::lock_guard<std::mutex> lock(deviceMutex); releaseDevice = false; previousLogins = loginCount; }
    auto running = submit().task;
    {
      std::unique_lock<std::mutex> lock(deviceMutex);
      require(deviceWake.wait_for(lock, std::chrono::seconds(5), [&] { return loginCount > previousLogins; }), "device start");
    }
    auto shuttingDown = wait(running, 10000);
    auto stopFuture = std::async(std::launch::async, [&] { manager.stop(); });
    const auto stoppedStatus = result(shuttingDown);
    const auto rejected = submit();
    release();
    stopFuture.get();
    require(stoppedStatus == TaskManager::WaitResult::kStopped, "shutdown notification");
    require(!rejected.task && rejected.httpStatus == 503, "submit during shutdown");
    require(callbackCount == 40 && responses == 1, "late duplicate callback");
    {
      namespace fs=std::filesystem;
      const auto root=fs::path(cfg.outputDir)/"artifact-fixture";
      fs::create_directories(root);
      struct CleanupFixture { fs::path root; ~CleanupFixture(){std::error_code ec;fs::remove_all(root,ec);} } artifactCleanup{root};
      auto store=std::make_shared<JobStore>(root/"db");
      const auto out=root/"output";fs::create_directories(out);
      ArtifactCatalog catalog(store,out,3600,10);
      DownloadTask completed;
      completed.taskId=completed.artifactId="artifact-test";
      completed.ip="192.0.2.10";completed.username="test";completed.password="fixture-key";
      completed.fileName="sample.mp4";completed.downloadedBytes=7;
      completed.finishedMs=timeutil::nowMs();
      completed.artifactFingerprint=catalog.fingerprint(completed);
      std::ofstream(out/completed.fileName) << "mp4test";
      catalog.save(completed,nvr_state::encodeTask(completed,TaskStatus::kCompleted));
      auto stream=catalog.acquire(completed.artifactId);
      require(stream && catalog.reuse(completed.artifactFingerprint),"completed file reusable");
      require(catalog.remove(completed.artifactId),"mark file deleted");
      require(!catalog.acquire(completed.artifactId) && !catalog.reuse(completed.artifactFingerprint),
              "new readers cannot reach deleted file");
      catalog.sweep();
      require(fs::exists(out/completed.fileName),"active stream defers file removal");
      char buf[8]{};
      require(stream->read(buf,7)==7 && std::string(buf)=="mp4test","active stream survives deletion");
      stream.reset();catalog.sweep();
      require(!fs::exists(out/completed.fileName) && store->read("artifact").empty(),"deferred cleanup persists");

      completed.taskId=completed.artifactId="expired-test";completed.fileName="expired.mp4";
      completed.finishedMs=timeutil::nowMs()-3610000;
      std::ofstream(out/completed.fileName) << "mp4test";
      catalog.save(completed,nvr_state::encodeTask(completed,TaskStatus::kCompleted));
      require(!catalog.reuse(completed.artifactFingerprint),"expired file is not reused even before cleanup");
      catalog.sweep();
      require(!fs::exists(out/completed.fileName),"expired file removed");
    }
    std::cout << "PASS: HTTP timeout, cancellation, terminal registration, completion/deadline race, shutdown\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
