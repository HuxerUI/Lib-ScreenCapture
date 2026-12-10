#include "mobile_recording_internal.h"

#include <algorithm>
#include <utility>

namespace huxerui::mobile_capture {
namespace {

using Result = RecordingResult<RecordingSummary>;
std::shared_ptr<detail::RecordingOperation> active_recording;

} // namespace

namespace detail {

RecordingOperation::RecordingOperation(CallbackCompletion<Result> completion) : completion_(std::move(completion)) {}

void RecordingOperation::SetStop(std::function<void()> stop) {
  if (status_.phase == RecordingPhase::Idle) return;
  stop_ = std::move(stop);
  if (stop_requested_) {
    const auto callback = stop_;
    callback();
  }
}

void RecordingOperation::RequestStop() {
  if (status_.phase == RecordingPhase::Idle || status_.phase == RecordingPhase::Finalizing || stop_requested_) return;
  stop_requested_ = true;
  const auto callback = stop_;
  if (callback) callback();
}

void RecordingOperation::Update(RecordingPhase phase, std::chrono::microseconds duration) {
  if (status_.phase == RecordingPhase::Idle || phase < status_.phase) return;
  status_ = {phase, std::max(status_.recorded_duration, duration)};
}

void RecordingOperation::Finish(Result result) {
  if (status_.phase == RecordingPhase::Idle) return;
  status_ = {RecordingPhase::Idle, result.Succeeded() ? result.Value().duration : std::chrono::microseconds{}};
  // Release the application-wide recording slot before completing the task. Keep the operation and
  // its stop callback alive until Complete() returns.
  auto stop = std::move(stop_);
  const auto operation = std::exchange(active_recording, {});
  completion_.Complete(std::move(result));
}

} // namespace detail

struct MobileRecorder::Impl {
  std::shared_ptr<detail::RecordingOperation> operation;
  bool closed = false;
};

MobileRecorder::MobileRecorder() : impl_(std::make_shared<Impl>()) {}

MobileRecorder::~MobileRecorder() {
  impl_->closed = true;
  RequestStop();
}

Task<Result> MobileRecorder::RecordAsync(WindowHandle presenting_window, File destination, RecordingOptions options) {
  return AwaitCallback<Result>(
      [state = impl_, window = std::move(presenting_window), destination = std::move(destination), options]
      (CallbackCompletion<Result> complete) -> std::function<void()> {
    if (state->closed || !window.IsOpen()) {
      complete.Complete(Result::Failure({RecordingErrorCode::NotReady, "The presenting window is unavailable."}));
      return {};
    }
    if (active_recording) {
      complete.Complete(Result::Failure({RecordingErrorCode::Busy, "A mobile recording is already in progress."}));
      return {};
    }
    const auto caps = QueryRecordingCapabilities(options.scope);
    if (!caps.available || (options.microphone && !caps.microphone) ||
        (options.playback_audio && !caps.playback_audio)) {
      complete.Complete(Result::Failure({RecordingErrorCode::Unsupported, "The requested recording options are unavailable."}));
      return {};
    }
    if (destination.Exists()) {
      complete.Complete(Result::Failure({RecordingErrorCode::OutputFailed, "The recording destination already exists."}));
      return {};
    }
    const auto operation = std::make_shared<detail::RecordingOperation>(std::move(complete));
    state->operation = active_recording = operation;
    try {
      detail::StartPlatformRecording(operation, window, destination, options);
    } catch (const std::exception& error) {
      operation->Finish(Result::Failure({RecordingErrorCode::NotReady, error.what()}));
    }
    return [operation] { operation->RequestStop(); };
  });
}

void MobileRecorder::RequestStop() {
  if (const auto operation = impl_->operation) operation->RequestStop();
}

RecordingStatus MobileRecorder::GetStatus() const {
  return impl_->operation ? impl_->operation->Status() : RecordingStatus{};
}

} // namespace huxerui::mobile_capture
