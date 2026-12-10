#include "recording_audio.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace huxerui::desktop_capture::detail {
namespace {

TimedPcm ReadBlock(const audio::CapturedAudio& captured) {
  const auto& frame = captured.frame;
  const auto channels = frame.format.ChannelCount();
  if (frame.format.sample_format != media::AudioSampleFormat::S16 ||
      frame.format.packing != media::AudioPacking::Interleaved || channels == 0 || channels > 2 ||
      frame.format.sample_rate == 0 || frame.planes.size() != 1) {
    throw RecordingError{RecordingErrorCode::Unsupported, "Recording requires interleaved mono or stereo microphone PCM."};
  }
#if defined(_WIN32)
  constexpr auto host_clock = audio::CaptureClock::QueryPerformanceCounter;
#elif defined(__APPLE__)
  constexpr auto host_clock = audio::CaptureClock::CoreMediaHostTime;
#else
  constexpr auto host_clock = audio::CaptureClock::Monotonic;
#endif
  const auto pts = frame.pts.Rescale(1'000'000'000);
  const auto time = pts && captured.clock == host_clock
      ? MapHostTime(std::chrono::nanoseconds(pts->ticks)) : std::nullopt;
  if (!time) {
    throw RecordingError{RecordingErrorCode::ClockUnavailable, "The microphone has no compatible capture clock."};
  }
  TimedPcm block{*time, frame.format.sample_rate, channels, std::vector<std::int16_t>(frame.sample_count * channels)};
  const auto bytes = frame.planes.front().AsBytes();
  if (bytes.size() < block.samples.size() * sizeof(std::int16_t)) {
    throw RecordingError{RecordingErrorCode::AudioInputFailed, "The microphone returned incomplete PCM."};
  }
  std::memcpy(block.samples.data(), bytes.data(), block.samples.size() * sizeof(std::int16_t));
  return block;
}

void MixInput(std::deque<TimedPcm>& blocks, CaptureTime origin, std::int64_t first, std::vector<int>& output) {
  const auto start_frame = [origin](const TimedPcm& block) {
    return std::chrono::duration<double>(block.first_sample - origin).count() * recording_sample_rate;
  };
  const auto end_frame = [&](const TimedPcm& block) {
    return start_frame(block) + static_cast<double>(block.samples.size() / block.channels) *
        recording_sample_rate / block.sample_rate;
  };
  // Trim expired PCM and sample both inputs on the same 48 kHz grid.
  while (!blocks.empty() && end_frame(blocks.front()) <= first) blocks.pop_front();
  auto block = blocks.begin();
  for (std::size_t index = 0; index < output.size() / 2 && block != blocks.end(); ++index) {
    const auto frame = first + static_cast<std::int64_t>(index);
    while (block != blocks.end() && frame >= end_frame(*block)) ++block;
    if (block == blocks.end()) break;
    const double position = (frame - start_frame(*block)) * block->sample_rate / recording_sample_rate;
    if (position < 0 || block->samples.empty()) continue;
    const auto last = block->samples.size() / block->channels - 1;
    const auto before = std::min(static_cast<std::size_t>(position), last);
    const auto after = std::min(before + 1, last);
    const double fraction = position - std::floor(position);
    for (std::size_t channel = 0; channel < 2; ++channel) {
      const auto input = std::min(channel, static_cast<std::size_t>(block->channels - 1));
      const int low = block->samples[before * block->channels + input];
      const int high = block->samples[after * block->channels + input];
      output[index * 2 + channel] += static_cast<int>(std::lround(low + fraction * (high - low)));
    }
  }
}

} // namespace

RecordingAudio::RecordingAudio(std::optional<audio::AudioReader> microphone, bool system_audio)
    : microphone_(std::move(microphone)),
      system_audio_(system_audio ? OpenDefaultOutputAudio() : nullptr) {
  if (microphone_) {
    microphone_worker_ = std::jthread([this](std::stop_token stop) { ReadMicrophone(stop); });
  }
}

void RecordingAudio::ReadMicrophone(std::stop_token stop) {
  try {
    while (!stop.stop_requested()) {
      auto read = microphone_->Read(stop);
      if (stop.stop_requested()) break;
      if (!read.Succeeded()) throw RecordingError{RecordingErrorCode::AudioInputFailed, read.Error().message};
      if (!read.Value()) throw RecordingError{RecordingErrorCode::AudioInputFailed, "Microphone capture ended."};
      auto block = ReadBlock(*read.Value());
      std::scoped_lock lock(microphone_mutex_);
      if (microphone_queue_.size() == 512) {
        throw RecordingError{RecordingErrorCode::AudioInputFailed, "The microphone recording queue overflowed."};
      }
      microphone_queue_.push_back(std::move(block));
    }
  } catch (const RecordingError& error) {
    std::scoped_lock lock(microphone_mutex_);
    microphone_error_ = error;
  } catch (const std::exception& error) {
    std::scoped_lock lock(microphone_mutex_);
    microphone_error_ = RecordingError{RecordingErrorCode::AudioInputFailed, error.what()};
  }
}

void RecordingAudio::Poll() {
  {
    std::scoped_lock lock(microphone_mutex_);
    if (microphone_error_) throw *microphone_error_;
    while (!microphone_queue_.empty()) {
      microphone_blocks_.push_back(std::move(microphone_queue_.front()));
      microphone_queue_.pop_front();
      microphone_ready_ = true;
    }
  }
  if (system_audio_) {
    while (auto packet = system_audio_->Poll()) {
      system_blocks_.push_back(std::move(*packet));
    }
  }
  if (microphone_blocks_.size() > 512 || system_blocks_.size() > 512) {
    throw RecordingError{RecordingErrorCode::AudioInputFailed, "Audio could not be written at the capture rate."};
  }
}

bool RecordingAudio::Ready() const { return !microphone_ || microphone_ready_; }

std::vector<std::int16_t> RecordingAudio::Mix(CaptureTime origin, std::int64_t first, std::uint32_t count) {
  std::vector<int> mix(static_cast<std::size_t>(count) * 2);
  MixInput(microphone_blocks_, origin, first, mix);
  MixInput(system_blocks_, origin, first, mix);
  std::vector<std::int16_t> pcm(mix.size());
  std::transform(mix.begin(), mix.end(), pcm.begin(),
                 [](int sample) { return static_cast<std::int16_t>(std::clamp(sample, -32768, 32767)); });
  return pcm;
}

} // namespace huxerui::desktop_capture::detail
