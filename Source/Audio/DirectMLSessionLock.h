#pragma once

#include <mutex>

// Creating several DirectML sessions together can fail inside the driver.
inline std::mutex &getDirectMLModelLoadMutex()
{
  static std::mutex mutex;
  return mutex;
}
