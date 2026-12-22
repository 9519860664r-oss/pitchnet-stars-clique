#pragma once

#include "AnalysisLimits.h"
#include <chrono>
#include <condition_variable>
#include <mutex>

// Shared by host analysis and asynchronous synthesis workers. Waiting is
// cancellable so closing a track does not wait for other tracks' work.
class BackgroundWorkLimiter {
public:
  explicit BackgroundWorkLimiter(int maxJobs) : limit(maxJobs) {}

  static BackgroundWorkLimiter &system() {
    static BackgroundWorkLimiter limiter(AnalysisLimits::system().hostJobs);
    return limiter;
  }

  class Slot {
  public:
    template <typename Cancelled>
    Slot(BackgroundWorkLimiter &limiter, Cancelled cancelled) {
      std::unique_lock<std::mutex> lock(limiter.mutex);
      while (limiter.active >= limiter.limit && !cancelled())
        limiter.available.wait_for(lock, std::chrono::milliseconds(25));
      if (!cancelled()) {
        ++limiter.active;
        owner = &limiter;
      }
    }

    ~Slot() {
      if (owner != nullptr) {
        {
          const std::lock_guard<std::mutex> lock(owner->mutex);
          --owner->active;
        }
        owner->available.notify_one();
      }
    }

    explicit operator bool() const { return owner != nullptr; }
    Slot(const Slot &) = delete;
    Slot &operator=(const Slot &) = delete;

  private:
    BackgroundWorkLimiter *owner = nullptr;
  };

private:
  const int limit;
  int active = 0;
  std::mutex mutex;
  std::condition_variable available;
};
