#pragma once

#include <huxerui/mobile_recording.h>

#include <functional>

namespace huxerui::mobile_capture::detail {

/// Retains one operation through authorization and finalization. All transitions run on the application thread.
class RecordingOperation final {
public:
  explicit RecordingOperation(CallbackCompletion<RecordingResult<RecordingSummary>> completion);

  void SetStop(std::function<void()> stop);
  void RequestStop();
  void Update(RecordingPhase phase, std::chrono::microseconds duration = {});
  void Finish(RecordingResult<RecordingSummary> result);
  RecordingStatus Status() const { return status_; }

private:
  CallbackCompletion<RecordingResult<RecordingSummary>> completion_;
  RecordingStatus status_{RecordingPhase::Authorizing, {}};
  std::function<void()> stop_;
  bool stop_requested_ = false;
};

void StartPlatformRecording(const std::shared_ptr<RecordingOperation>& operation,
                            const WindowHandle& window, const File& destination, RecordingOptions options);

} // namespace huxerui::mobile_capture::detail
