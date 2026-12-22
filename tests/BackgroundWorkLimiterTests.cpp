#include "../Source/Audio/BackgroundWorkLimiter.h"
#include "TestAssert.h"

#include <atomic>
#include <future>

int main() {
  using Slot = BackgroundWorkLimiter::Slot;
  using namespace std::chrono_literals;

  static_assert(AnalysisLimits::forHardware(8192, 8).hostJobs == 1);
  static_assert(AnalysisLimits::forHardware(16384, 8).hostJobs == 2);
  static_assert(AnalysisLimits::forHardware(32768, 16).hostJobs == 3);

  BackgroundWorkLimiter limiter(1);
  std::atomic<bool> cancelled{false};
  std::future<bool> next;
  {
    const Slot running(limiter, [] { return false; });
    CHECK(static_cast<bool>(running));

    std::promise<void> checked;
    auto entered = checked.get_future();
    auto abandoned = std::async(std::launch::async, [&] {
      bool firstCheck = true;
      const Slot waiting(limiter, [&] {
        if (firstCheck) {
          checked.set_value();
          firstCheck = false;
        }
        return cancelled.load();
      });
      return static_cast<bool>(waiting);
    });
    CHECK(entered.wait_for(2s) == std::future_status::ready);
    CHECK(abandoned.wait_for(0s) == std::future_status::timeout);
    cancelled.store(true);
    CHECK(abandoned.wait_for(2s) == std::future_status::ready);
    CHECK(!abandoned.get());

    next = std::async(std::launch::async, [&] {
      const Slot waiting(limiter, [] { return false; });
      return static_cast<bool>(waiting);
    });
    CHECK(next.wait_for(0s) == std::future_status::timeout);
  }
  CHECK(next.wait_for(2s) == std::future_status::ready);
  CHECK(next.get());
}
