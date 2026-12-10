#include "mobile_recording_internal.h"

#include <huxerui/android/platform_registry.h>
#include <huxerui/app.h>

#include <android/api-level.h>

namespace huxerui::mobile_capture {
namespace {

constexpr auto module_name = "screen-capture/mobile-recording";
using Result = RecordingResult<RecordingSummary>;

RecordingError DecodeError(const PlatformError& error) {
  auto code = RecordingErrorCode::CaptureFailed;
  if (error.code == "screen-capture/unsupported") code = RecordingErrorCode::Unsupported;
  if (error.code == "screen-capture/busy") code = RecordingErrorCode::Busy;
  if (error.code == "screen-capture/cancelled") code = RecordingErrorCode::Cancelled;
  if (error.code == "screen-capture/permission") code = RecordingErrorCode::PermissionDenied;
  if (error.code == "screen-capture/output") code = RecordingErrorCode::OutputFailed;
  if (error.code == "screen-capture/not-ready" || error.code == "huxerui/closed") code = RecordingErrorCode::NotReady;
  return {code, error.message};
}

} // namespace

RecordingCapabilities QueryRecordingCapabilities(CaptureScope scope) {
  const bool available = scope == CaptureScope::SystemSelection && android_get_device_api_level() >= 29;
  return {available, available, available};
}

void Install(ApplicationContext& context) {
  android::JavaWindowPlatformModuleFactory<PlatformChannel> factory;
  factory.class_name = "org.huxerui.lib.screencapture.MobileRecordingModule$Factory";
  factory.create = [](PlatformChannel channel) { return channel; };
  context.RegisterPlatformModule<PlatformChannel>(module_name, std::move(factory));
}

void detail::StartPlatformRecording(const std::shared_ptr<RecordingOperation>& operation,
                                    const WindowHandle&, const File& destination, RecordingOptions options) {
  auto channel = OpenPlatformModule<PlatformChannel>(module_name);
  const std::weak_ptr weak = operation;
  channel.On("starting", [weak](const PlatformPayload&) {
    if (const auto state = weak.lock()) state->Update(RecordingPhase::Starting);
  });
  channel.On("recorded-duration", [weak](const PlatformPayload& value) {
    if (const auto state = weak.lock())
      state->Update(RecordingPhase::Recording, std::chrono::microseconds(value.AsInteger()));
  });
  channel.On("finalizing", [weak](const PlatformPayload&) {
    if (const auto state = weak.lock()) state->Update(RecordingPhase::Finalizing);
  });
  operation->SetStop([channel] { channel.Invoke("stop", {}, [](auto) {}); });
  channel.Invoke("record", PlatformPayload::Object{{"path", destination.Path()}, {"microphone", options.microphone},
      {"playbackAudio", options.playback_audio}}, [weak](PlatformResult<PlatformPayload> reply) {
    const auto state = weak.lock();
    if (!state) return;
    if (const auto* error = std::get_if<PlatformError>(&reply)) {
      state->Finish(Result::Failure(DecodeError(*error)));
      return;
    }
    try {
      const auto& fields = std::get<PlatformPayload>(reply).AsObject();
      const auto reason = fields.at("reason").AsString();
      auto end = RecordingEndReason::StopRequested;
      if (reason == "system") end = RecordingEndReason::SystemStopped;
      if (reason == "geometry") end = RecordingEndReason::SourceGeometryChanged;
      state->Finish(Result::Success({std::chrono::microseconds(fields.at("durationUs").AsInteger()), end}));
    } catch (const std::exception& error) {
      state->Finish(Result::Failure({RecordingErrorCode::CaptureFailed, error.what()}));
    }
  });
}

} // namespace huxerui::mobile_capture
