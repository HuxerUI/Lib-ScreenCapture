#pragma once

#include <chrono>
#include <optional>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreMedia/CoreMedia.h>
#else
#include <ctime>
#endif

namespace huxerui::desktop_capture::detail {

using CaptureTime = std::chrono::steady_clock::time_point;

// Pair the platform host clock with steady_clock so timestamps share the recorder's clock domain.
inline std::optional<CaptureTime> MapHostTime(std::chrono::nanoseconds timestamp) {
  using namespace std::chrono;
  const auto before = steady_clock::now();
  nanoseconds host_now;
#if defined(_WIN32)
  LARGE_INTEGER ticks{}, frequency{};
  if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&ticks)) {
    return std::nullopt;
  }
  host_now = seconds(ticks.QuadPart / frequency.QuadPart) +
      nanoseconds((ticks.QuadPart % frequency.QuadPart) * 1'000'000'000 / frequency.QuadPart);
#elif defined(__APPLE__)
  const auto now = CMTimeConvertScale(CMClockGetTime(CMClockGetHostTimeClock()), 1'000'000'000,
                                      kCMTimeRoundingMethod_Default);
  if (!CMTIME_IS_NUMERIC(now)) {
    return std::nullopt;
  }
  host_now = nanoseconds(now.value);
#else
  timespec now{};
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return std::nullopt;
  }
  host_now = seconds(now.tv_sec) + nanoseconds(now.tv_nsec);
#endif
  return before + (steady_clock::now() - before) / 2 +
      duration_cast<steady_clock::duration>(timestamp - host_now);
}

} // namespace huxerui::desktop_capture::detail
