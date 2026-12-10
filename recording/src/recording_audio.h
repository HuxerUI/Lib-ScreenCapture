#pragma once

#include "recording_internal.h"

#include <deque>
#include <mutex>
#include <thread>

namespace huxerui::desktop_capture::detail {

// Collects the requested inputs and renders contiguous stereo PCM on the recording timeline.
class RecordingAudio {
public:
  RecordingAudio(std::optional<audio::AudioReader> microphone, bool system_audio);

  void Poll();
  bool Ready() const;
  std::vector<std::int16_t> Mix(CaptureTime origin, std::int64_t first, std::uint32_t count);

private:
  void ReadMicrophone(std::stop_token stop);

  std::optional<audio::AudioReader> microphone_;
  std::unique_ptr<SystemAudioInput> system_audio_;
  std::mutex microphone_mutex_;
  std::deque<TimedPcm> microphone_queue_;
  std::optional<RecordingError> microphone_error_;
  std::deque<TimedPcm> microphone_blocks_;
  std::deque<TimedPcm> system_blocks_;
  bool microphone_ready_ = false;
  std::jthread microphone_worker_;
};

} // namespace huxerui::desktop_capture::detail
