#include "controller/RequestParsers.h"
#include "sdk/NvrClient.h"
#include "task/OrphanCleanup.h"
#include "task/TaskManager.h"
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
std::atomic<int> nextCalls{0}, closes{0}, downloads{0};
std::atomic<bool> searching{false};
}
extern "C" LONG NET_DVR_Login_V40(LPNET_DVR_USER_LOGIN_INFO, LPNET_DVR_DEVICEINFO_V40) { return 1; }
extern "C" BOOL NET_DVR_Logout(LONG) { return TRUE; }
extern "C" LONG NET_DVR_FindFile_V30(LONG, NET_DVR_FILECOND *) { return 1; }
extern "C" LONG NET_DVR_FindNextFile_V30(LONG, NET_DVR_FINDDATA_V30 *) {
  ++nextCalls;
  return searching ? NET_DVR_ISFINDING : NET_DVR_FILE_SUCCESS;
}
extern "C" BOOL NET_DVR_FindClose_V30(LONG) { ++closes; return TRUE; }
extern "C" LONG NET_DVR_GetFileByTime_V40(LONG, char *, NET_DVR_PLAYCOND *) { ++downloads; return -1; }
extern "C" DWORD NET_DVR_GetLastError() { return 1; }

int main() {
  const auto directory = "/tmp/nvr-safety-" + std::to_string(getpid());
  auto &manager = TaskManager::instance();
  struct Cleanup { TaskManager &m; std::string path; ~Cleanup() { m.stop(); fs::remove_all(path); } } cleanup{manager, directory};
  try {
    auto request = [](const std::string &field) {
      auto req = drogon::HttpRequest::newHttpRequest();
      req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
      req->setBody("{\"ip\":\"127.0.0.1\",\"username\":\"test\",\"startTime\":\"2026-10-01 01:00:00\",\"endTime\":\"2026-10-01 01:01:00\"," + field + "}");
      return req;
    };
    for (const auto &field : {"\"channel\":4294967297", "\"channel\":\"33oops\"", "\"channel\":1.9",
         "\"port\":4294975296", "\"channel\":18446744073709551615", "\"channel\":null", "\"channel\":\"\"",
         "\"timeoutSeconds\":4294967297"})
      require(!nvr::parseDownloadReq(request(field), true).valid, "invalid numeric input accepted");
    require(nvr::parseDownloadReq(request("\"channel\":\"33\""), true).valid, "valid string integer rejected");
    NET_DVR_TIME time{};
    for (const auto &value : {"2026-02-31 12:00:00", "2026-10-01 01:00:00garbage", "2026-02-29 00:00:00", "2026-04-31 00:00:00"})
      require(!timeutil::parseDvrTime(value, time), "invalid date accepted");
    require(timeutil::parseDvrTime("2024-02-29 12:00:00", time), "leap day rejected");

    fs::create_directories(directory);
    const std::string old = "127.0.0.1_ch33_20261001010000_20261001010100_abcdef12.mp4";
    const std::string active = "127.0.0.1_ch34_20261001010000_20261001010100_abcdef12.mp4.part";
    const std::string oldUuid = "127.0.0.1_ch36_20261001010000_20261001010100_abcdef12-aaaa-bbbb-cccc-0123456789ab.mp4";
    const std::string fresh = "127.0.0.1_ch35_20261001010000_20261001010100_abcdef12.mp4";
    for (const auto &name : {old, old + ".part", oldUuid, active, fresh, std::string("unrelated.mp4")}) {
      std::ofstream(directory + "/" + name) << "test";
      fs::last_write_time(directory + "/" + name, fs::file_time_type::clock::now() - std::chrono::hours(name==fresh?144:192));
    }
    cleanOrphanFiles(directory, ArtifactCatalog::retentionSeconds, {active}, [](const auto &) { throw std::runtime_error("cleanup failed"); });
    require(!fs::exists(directory + "/" + old) && !fs::exists(directory + "/" + old + ".part") && !fs::exists(directory + "/" + oldUuid), "orphan files retained");
    require(fs::exists(directory + "/" + active) && fs::exists(directory + "/" + fresh) && fs::exists(directory + "/unrelated.mp4"), "protected files deleted");

    NvrClient client("127.0.0.1", 8000, "test", "");
    std::string error;
    require(client.login(error), "mock login");
    std::vector<RecordFileInfo> files;
    require(client.findRecordFiles(33, time, time, files, error, {}, true) && files.size() == 1 && nextCalls == 1 && closes == 1,
            "precheck must stop at first match and close handle");
    files.clear();
    require(!client.findRecordFiles(33, time, time, files, error) && files.size() == 10000 && closes == 2, "result cap and handle cleanup");
    files.clear();
    int checks = 0;
    require(!client.findRecordFiles(33, time, time, files, error, [&] { return ++checks < 3; }) && closes == 3,
            "query cancellation and handle cleanup");

    AppConfig cfg;
    cfg.outputDir = directory;
    cfg.maxConcurrency = 1;
    cfg.maxDownloadSeconds = 1;
    cfg.taskTtlSeconds = 60;
    searching = true;
    require(manager.start(cfg), "manager start");
    require(!fs::exists(directory + "/" + active) && fs::exists(directory + "/" + fresh),
            "startup must clean expired untracked files and retain recent files");
    auto submit = [&] { return manager.submit("127.0.0.1", 8000, "test", "", 33,
        "2026-10-01 01:00:00", "2026-10-01 01:01:00", "native").task; };
    auto wait = [&](const auto &task) {
      auto promise = std::make_shared<std::promise<TaskManager::WaitResult>>();
      auto future = promise->get_future();
      manager.waitTerminalAsync(task, 5000, [promise](auto value) { promise->set_value(value); });
      require(future.wait_for(std::chrono::seconds(6)) == std::future_status::ready && future.get() == TaskManager::WaitResult::kTerminal, "task completion");
    };
    const int before = nextCalls;
    auto canceled = submit();
    require(canceled != nullptr, "cancel submit");
    for (int i = 0; nextCalls == before && i < 1000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(nextCalls > before, "query entered");
    manager.cancel(canceled->taskId);
    wait(canceled);
    require(canceled->status == TaskStatus::kCanceled && downloads == 0, "precheck cancellation must not download");
    // 重复提交防护: 第一个任务仍阻塞在预查询(searching)时, 相同参数 —— 时间段用
    // 另一种合法格式, 去重按解析后的时间比较 —— 复用原任务并置 duplicate;
    // 不同时间段仍新建。随后全部取消, 不影响后续用例。
    auto dupA = submit();
    require(dupA != nullptr, "duplicate base submit");
    const int beforeDup = nextCalls;
    for (int i = 0; nextCalls == beforeDup && i < 1000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(nextCalls > beforeDup, "duplicate base query entered");
    auto dupB = manager.submit("127.0.0.1", 8000, "test", "", 33,
        "20261001010000", "20261001010100", "native");
    require(dupB.task && dupB.duplicate && dupB.task == dupA, "active duplicate task reused");
    auto other = manager.submit("127.0.0.1", 8000, "test", "", 33,
        "2026-10-01 01:00:00", "2026-10-01 01:02:00", "native");
    require(other.task && !other.duplicate, "different window creates new task");
    manager.cancel(dupA->taskId);
    manager.cancel(other.task->taskId);
    wait(dupA);
    wait(other.task);
    auto timed = submit();
    require(timed != nullptr, "timeout submit");
    wait(timed);
    require(timed->status == TaskStatus::kFailed && downloads == 0 && timed->error.find("总耗时") != std::string::npos,
            "task timeout must include precheck");
    std::cout << "PASS: strict inputs, orphan cleanup, bounded queries, cancellation and total task timeout\n";
  } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
