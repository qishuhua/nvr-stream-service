#include "snapshot/SnapshotService.h"
#include "HCNetSDK.h"
#include <atomic>
#include <cstring>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>

namespace {
std::mutex mockMutex;
std::condition_variable mockWake;
bool gateOpen = false;
bool holdLogout = false, logoutEntered = false;
int nextId = 0, active = 0, peak = 0, logins = 0, logouts = 0;
bool overlap = false;
std::atomic<bool> bufferTooSmall{false};
std::map<LONG, std::string> addresses;
std::map<std::string, int> activeByDevice;
std::map<std::string, std::set<std::thread::id>> threadIds;
std::vector<std::string> captureOrder;
void openGate() {
  { std::lock_guard<std::mutex> lock(mockMutex); gateOpen = true; holdLogout = false; }
  mockWake.notify_all();
}
void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
template<class T> T get(std::future<T> &future) {
  require(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready, "future timeout");
  return future.get();
}
std::future<SnapshotService::Result> submit(SnapshotService &service, std::string ip,
                                           std::string user = "test") {
  auto promise = std::make_shared<std::promise<SnapshotService::Result>>();
  auto future = promise->get_future();
  require(service.submit({std::move(ip), std::move(user), "", 8000, 33,
      [promise](auto r) { promise->set_value(std::move(r)); }}), "submit rejected");
  return future;
}
}

extern "C" LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO info, LPNET_DVR_DEVICEINFO_V40) {
  std::lock_guard<std::mutex> lock(mockMutex);
  const LONG id = ++nextId;
  addresses[id] = info->sDeviceAddress;
  ++logins;
  return id;
}
extern "C" BOOL NET_DVR_Logout_V30(LONG id) {
  std::unique_lock<std::mutex> lock(mockMutex);
  if (holdLogout) {
    logoutEntered = true;
    mockWake.notify_all();
    mockWake.wait(lock, [] { return !holdLogout; });
  }
  addresses.erase(id);
  ++logouts;
  mockWake.notify_all();
  return TRUE;
}
extern "C" DWORD NET_DVR_GetLastError() { return bufferTooSmall ? NET_DVR_NOENOUGH_BUF : 7; }
extern "C" BOOL NET_DVR_CaptureJPEGPicture_NEW(LONG id, LONG,
    LPNET_DVR_JPEGPARA, char *buffer, DWORD, LPDWORD returned) {
  std::unique_lock<std::mutex> lock(mockMutex);
  const auto ip = addresses.at(id);
  captureOrder.push_back(ip);
  threadIds[ip].insert(std::this_thread::get_id());
  overlap |= ++activeByDevice[ip] > 1;
  peak = std::max(peak, ++active);
  mockWake.notify_all();
  mockWake.wait(lock, [] { return gateOpen; });
  --activeByDevice[ip];
  --active;
  if (bufferTooSmall) return FALSE;
  const char jpeg[] = {'\xff', '\xd8', '\0', '\xff', '\xd9'};
  std::memcpy(buffer, jpeg, sizeof(jpeg));
  *returned = sizeof(jpeg);
  return TRUE;
}

int main() {
  SnapshotService service;
  struct Cleanup { SnapshotService &s; ~Cleanup() { openGate(); s.stop(); } } cleanup{service};
  try {
    SnapshotService::Config cfg;
    cfg.idleSeconds = 1;
    require(service.start(cfg), "start");
    std::mutex resultsMutex;
    std::condition_variable resultsWake;
    int completed = 0, errors = 0;
    std::atomic<int> rejected{0};
    // 100 endpoints and 1000 requests share a bounded pool and reuse device sessions.
    std::vector<std::thread> producers;
    for (int producer = 0; producer < 10; ++producer) {
      producers.emplace_back([&] {
        for (int device = 0; device < 100; ++device) {
          if (!service.submit({"mock-" + std::to_string(device), "test", "", 8000, 33,
                [&](auto r) {
                  std::lock_guard<std::mutex> lock(resultsMutex);
                  errors += r.status != 200 || r.jpeg.size() != 5;
                  ++completed;
                  resultsWake.notify_all();
                }})) ++rejected;
        }
      });
    }
    for (auto &producer : producers) producer.join();
    bool allParallel;
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      allParallel = mockWake.wait_for(lock, std::chrono::seconds(10), [&] { return active == cfg.workers; });
    }
    openGate();
    require(allParallel && rejected == 0, "workers must be utilized without exceeding their bound");
    {
      std::unique_lock<std::mutex> lock(resultsMutex);
      require(resultsWake.wait_for(lock, std::chrono::seconds(10), [&] { return completed == 1000; }), "1000 request completion");
      require(errors == 0, "bulk errors");
    }
    {
      std::lock_guard<std::mutex> lock(mockMutex);
      require(logins == 100 && !overlap && peak == cfg.workers, "session reuse / isolation / worker cap");
      std::set<std::thread::id> used;
      for (const auto &entry : threadIds) used.insert(entry.second.begin(), entry.second.end());
      require(used.size() <= static_cast<size_t>(cfg.workers), "unbounded thread creation");
    }
    auto changed = submit(service, "mock-0", "new-account");
    require(get(changed).status == 200, "credential replacement");
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return logouts == logins; }), "idle logout");
    }
    auto recreated = submit(service, "mock-0");
    require(get(recreated).status == 200, "recreate idle worker");
    service.stop();

    // Request arrives while idle logout is blocked: it must not create a second worker.
    require(service.start(cfg), "retirement restart");
    auto idle = submit(service, "retiring-device");
    require(get(idle).status == 200, "idle capture");
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      holdLogout = true;
      logoutEntered = false;
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return logoutEntered; }), "idle logout entered");
    }
    auto duringLogout = submit(service, "retiring-device");
    const bool stillWaiting = duringLogout.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout;
    openGate();
    require(get(duringLogout).status == 200 && stillWaiting, "enqueue during retirement");
    {
      std::lock_guard<std::mutex> lock(mockMutex);
      require(!overlap, "retirement created overlapping SDK calls");
    }
    service.stop();

    // Device-local queue bound and queue expiry while another SDK call is blocked.
    cfg.perDeviceQueued = 1;
    cfg.queueTimeoutSeconds = 1;
    require(service.start(cfg), "restart");
    { std::lock_guard<std::mutex> lock(mockMutex); gateOpen = false; }
    auto first = submit(service, "queue-device");
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return active == 1; }), "first running");
    }
    auto second = submit(service, "queue-device");
    require(!service.submit({"queue-device", "test", "", 8000, 33, [](auto) {}}), "per-device queue cap");
    auto otherDevice = submit(service, "other-device");
    require(get(second).status == 504, "queue must expire while SDK is still blocked");
    require(first.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout,
            "SDK must remain blocked during independent queue expiry");
    auto replacement = submit(service, "queue-device");
    openGate();
    require(get(first).status == 200 && get(replacement).status == 200, "expired queue capacity released");
    require(get(otherDevice).status == 200, "new device must not be blocked by another device's full queue");
    service.stop();

    // Slow receiver keeps its budget. Completion of SDK alone must not release it.
    cfg.imageMemoryBytes = 2 * 1024 * 1024 + 2;
    require(service.start(cfg), "memory restart");
    auto retainedFuture = submit(service, "memory-device");
    auto retained = get(retainedFuture);
    require(retained.status == 200, "first image budget");
    auto denied = submit(service, "memory-device");
    require(get(denied).status == 503, "retained response must consume budget");
    retained = {};
    auto restored = submit(service, "memory-device");
    require(get(restored).status == 200, "budget recovery");
    service.stop();

    // Stop must reject new work, cancel queued work and wait for the current SDK call.
    cfg.imageMemoryBytes = 16 * 1024 * 1024;
    cfg.queueTimeoutSeconds = 120;
    cfg.perDeviceQueued = 4;
    require(service.start(cfg), "shutdown restart");
    { std::lock_guard<std::mutex> lock(mockMutex); gateOpen = false; }
    auto inFlight = submit(service, "closing-device");
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return active == 1; }), "shutdown SDK start");
    }
    auto queued = submit(service, "closing-device");
    auto stopped = std::async(std::launch::async, [&] { service.stop(); });
    const bool waitsForSdk = stopped.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    const bool rejectedDuringStop = !service.submit({"closing-device", "test", "", 8000, 33, [](auto) {}});
    const auto queuedStatus = get(queued).status;
    openGate();
    stopped.get();
    require(waitsForSdk && rejectedDuringStop, "shutdown admission / SDK join");
    require(get(inFlight).status == 503 && queuedStatus == 503, "shutdown callback status");
    require(!service.submit({"stopped", "test", "", 8000, 33, [](auto) {}}), "submit after stop");
    // A hot device goes to the tail after each job, so a cold device is not starved.
    cfg.imageMemoryBytes = 512ULL * 1024 * 1024;
    cfg.workers = 1;
    cfg.perDeviceQueued = 64;
    require(service.start(cfg), "fairness restart");
    { std::lock_guard<std::mutex> lock(mockMutex); gateOpen = false; captureOrder.clear(); }
    auto hot = submit(service, "hot");
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return active == 1; }), "hot request started");
    }
    std::vector<std::future<SnapshotService::Result>> backlog;
    for (int i = 0; i < 20; ++i) backlog.push_back(submit(service, "hot"));
    auto cold = submit(service, "cold");
    openGate();
    require(get(hot).status == 200 && get(cold).status == 200, "fairness results");
    for (auto &future : backlog) require(get(future).status == 200, "hot backlog");
    { std::lock_guard<std::mutex> lock(mockMutex); require(captureOrder.size() == 22 && captureOrder[1] == "cold", "cold device starvation"); }
    service.stop();

    // HTTP deadlines do not release occupied SDK workers; repeated expired waves
    // must release all their queue entries and device metadata, however.
    cfg.workers = 2;
    cfg.queueTimeoutSeconds = 1;
    cfg.requestTimeoutSeconds = 1;
    cfg.maxQueued = 4;
    require(service.start(cfg), "deadline restart");
    size_t capturesBefore;
    { std::lock_guard<std::mutex> lock(mockMutex); gateOpen = false; capturesBefore = captureOrder.size(); }
    bufferTooSmall = true;
    std::atomic<int> replies{0};
    std::vector<std::future<SnapshotService::Result>> blocked;
    for (int i = 0; i < 2; ++i) {
      auto promise = std::make_shared<std::promise<SnapshotService::Result>>();
      blocked.push_back(promise->get_future());
      require(service.submit({"blocked-" + std::to_string(i), "test", "", 8000, 33,
        [promise, &replies](auto result) { ++replies; promise->set_value(std::move(result)); }}), "blocked submit");
    }
    {
      std::unique_lock<std::mutex> lock(mockMutex);
      require(mockWake.wait_for(lock, std::chrono::seconds(5), [] { return active == 2; }), "two SDK calls started");
    }
    for (auto &future : blocked) require(get(future).status == 504, "in-flight deadline");
    for (int wave = 0; wave < 2; ++wave) {
      std::vector<std::future<SnapshotService::Result>> waiting;
      for (int i = 0; i < 4; ++i) waiting.push_back(submit(service, "waiting-" + std::to_string(wave * 4 + i)));
      require(!service.submit({"overflow", "test", "", 8000, 33, [](auto) {}}), "global admission bound");
      for (auto &future : waiting) require(get(future).status == 504, "queued deadline with occupied workers");
      const auto stats = service.stats();
      require(stats.executing == 2 && stats.overdue == 2 && stats.queued == 0 && stats.devices == 2,
              "deadline must retain SDK slots but release expired device metadata");
    }
    openGate();
    service.stop();
    require(replies == 2, "late SDK completion sent duplicate response");
    bufferTooSmall = false;
    { std::lock_guard<std::mutex> lock(mockMutex); require(captureOrder.size() == capturesBefore + 2, "expired capture started buffer-growth SDK retries"); }

    // More devices than the cache capacity remain admissible; idle retention is bounded.
    cfg.workers = 2;
    cfg.maxCachedDevices = 2;
    cfg.maxQueued = 1024;
    cfg.queueTimeoutSeconds = 120;
    cfg.requestTimeoutSeconds = 180;
    cfg.idleSeconds = 300;
    require(service.start(cfg), "cache restart");
    for (int i = 0; i < 12; ++i) {
      auto future = submit(service, "cache-" + std::to_string(i));
      require(get(future).status == 200, "cache capacity must not reject a new device");
    }
    for (int i = 0; i < 500 && (service.stats().devices > 2 || service.stats().executing); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    require(service.stats().devices <= 2 && service.stats().sessions <= 2, "bounded idle retention");
    service.stop();
    std::cout << "PASS: 100 NVRs / 1000 requests, bounded workers, session reuse, fairness, idle/cache eviction, queue and total deadlines, memory budget, shutdown\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
