#include "recording_internal.h"

#include <pulse/pulseaudio.h>

#include <cstring>
#include <thread>

namespace huxerui::desktop_capture::detail {
namespace {

using namespace std::chrono_literals;

class PulseConnection {
public:
  PulseConnection() : loop_(pa_mainloop_new(), pa_mainloop_free) {
    if (!loop_) Unavailable();
    context_.reset(pa_context_new(pa_mainloop_get_api(loop_.get()), "HuxerUI Desktop Recording"));
    if (!context_ || pa_context_connect(context_.get(), nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0) {
      Unavailable();
    }
    WaitFor([this] { return pa_context_get_state(context_.get()) == PA_CONTEXT_READY; });
    auto* operation = pa_context_get_sink_info_by_name(context_.get(), "@DEFAULT_SINK@",
        [](pa_context*, const pa_sink_info* sink, int end, void* data) {
          if (end == 0 && sink && sink->monitor_source_name) {
            static_cast<PulseConnection*>(data)->monitor_ = sink->monitor_source_name;
          }
        }, this);
    if (!operation) Unavailable();
    const std::unique_ptr<pa_operation, decltype(&pa_operation_unref)> query(operation, pa_operation_unref);
    WaitFor([&] { return pa_operation_get_state(query.get()) != PA_OPERATION_RUNNING; });
    if (monitor_.empty()) Unavailable();
  }

  pa_context* Context() const { return context_.get(); }
  const std::string& Monitor() const { return monitor_; }

  bool Iterate() {
    return pa_mainloop_iterate(loop_.get(), 0, nullptr) >= 0 &&
        PA_CONTEXT_IS_GOOD(pa_context_get_state(context_.get()));
  }

  template <class Ready> void WaitFor(Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + 750ms;
    while (!ready()) {
      if (!Iterate() || std::chrono::steady_clock::now() >= deadline) Unavailable();
      std::this_thread::sleep_for(2ms);
    }
  }

private:
  static void Unavailable() {
    throw RecordingError{RecordingErrorCode::Unsupported, "The default PulseAudio output monitor is unavailable."};
  }

  std::unique_ptr<pa_mainloop, decltype(&pa_mainloop_free)> loop_;
  std::unique_ptr<pa_context, decltype(&pa_context_unref)> context_{nullptr, pa_context_unref};
  std::string monitor_;
};

class PulseOutputAudio final : public SystemAudioInput {
public:
  PulseOutputAudio() : stream_(nullptr, pa_stream_unref) {
    const pa_sample_spec spec{PA_SAMPLE_S16NE, recording_sample_rate, 2};
    stream_.reset(pa_stream_new(connection_.Context(), "Desktop output", &spec, nullptr));
    const pa_buffer_attr attributes{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, recording_sample_rate * 4 / 100};
    if (!stream_ || pa_stream_connect_record(stream_.get(), connection_.Monitor().c_str(), &attributes,
          static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | PA_STREAM_AUTO_TIMING_UPDATE |
                                         PA_STREAM_INTERPOLATE_TIMING | PA_STREAM_DONT_MOVE)) < 0) {
      throw RecordingError{RecordingErrorCode::Unsupported, "Cannot open the PulseAudio output monitor."};
    }
    connection_.WaitFor([this] { return pa_stream_get_state(stream_.get()) == PA_STREAM_READY; });
  }

  std::optional<TimedPcm> Poll() override {
    if (!connection_.Iterate() || pa_stream_get_state(stream_.get()) != PA_STREAM_READY) {
      throw RecordingError{RecordingErrorCode::AudioInputFailed, "The PulseAudio output monitor disconnected."};
    }
    const auto readable = pa_stream_readable_size(stream_.get());
    if (readable == 0) return std::nullopt;
    pa_usec_t latency = 0;
    int negative = 0;
    if (pa_stream_get_latency(stream_.get(), &latency, &negative) < 0) return std::nullopt;
    const auto delay = std::chrono::microseconds(latency);
    const auto timestamp = std::chrono::steady_clock::now() + (negative ? delay : -delay);
    const void* data = nullptr;
    std::size_t bytes = 0;
    if (pa_stream_peek(stream_.get(), &data, &bytes) < 0) {
      throw RecordingError{RecordingErrorCode::AudioInputFailed, "Cannot read the PulseAudio output monitor."};
    }
    if (bytes == 0) return std::nullopt;
    struct Drop {
      pa_stream* stream;
      ~Drop() { pa_stream_drop(stream); }
    } drop{stream_.get()};
    TimedPcm block{timestamp, recording_sample_rate, 2, std::vector<std::int16_t>(bytes / sizeof(std::int16_t))};
    if (data) std::memcpy(block.samples.data(), data, block.samples.size() * sizeof(std::int16_t));
    return block;
  }

private:
  PulseConnection connection_;
  std::unique_ptr<pa_stream, decltype(&pa_stream_unref)> stream_;
};

} // namespace

bool SupportsDefaultOutputAudio() {
  try {
    const PulseConnection connection;
    return !connection.Monitor().empty();
  } catch (const RecordingError&) {
    return false;
  }
}

std::unique_ptr<SystemAudioInput> OpenDefaultOutputAudio() {
  return std::make_unique<PulseOutputAudio>();
}

} // namespace huxerui::desktop_capture::detail
