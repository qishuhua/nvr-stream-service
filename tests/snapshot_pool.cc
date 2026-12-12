#include "common/BoundedThreadPool.h"
#include <atomic>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>

int main() {
  using namespace std::chrono_literals;
  BoundedThreadPool pool;
  if (pool.submit([] {})) return 1;
  if (!pool.start(2, 2)) return 2;
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::mutex mutex;
  std::condition_variable entered;
  std::set<std::thread::id> ids;
  int running = 0;
  std::atomic<int> finished{0};
  auto blocked = [&] {
    {
      std::lock_guard<std::mutex> lock(mutex);
      ids.insert(std::this_thread::get_id());
      ++running;
    }
    entered.notify_all();
    gate.wait();
    ++finished;
  };
  if (!pool.submit(blocked) || !pool.submit(blocked)) {
    release.set_value(); return 3;
  }
  bool parallel;
  {
    std::unique_lock<std::mutex> lock(mutex);
    parallel = entered.wait_for(lock, 5s, [&] { return running == 2; });
  }
  if (!parallel) { release.set_value(); return 4; }
  auto queued = [&] {
    std::lock_guard<std::mutex> lock(mutex);
    ids.insert(std::this_thread::get_id());
    ++finished;
  };
  const bool queuedBoth = pool.submit(queued) && pool.submit(queued);
  const bool overflowRejected = !pool.submit([] {});
  auto stopped = std::async(std::launch::async, [&] { pool.stop(); });
  const bool waitsForRunning = stopped.wait_for(50ms) == std::future_status::timeout;
  release.set_value();
  stopped.get();
  if (!queuedBoth || !overflowRejected || !waitsForRunning) return 5;
  if (finished != 4 || ids.size() != 2 || pool.submit([] {})) return 6;
  // A throwing job must not kill a worker or prevent subsequent jobs.
  if (!pool.start(1, 2)) return 7;
  std::promise<void> survived;
  if (!pool.submit([] { throw std::runtime_error("test"); }) ||
      !pool.submit([&] { survived.set_value(); })) return 8;
  if (survived.get_future().wait_for(5s) != std::future_status::ready) return 9;
  pool.stop();
  pool.stop();
  std::cout << "PASS: parallel execution, bounded queue, worker reuse, shutdown drains queue, exceptions\n";
}
