#pragma once

/// @file
/// @brief Records mobile screen content to a local MP4 file.

#include <chrono>
#include <memory>
#include <string>

#include <huxerui/file.h>
#include <huxerui/task.h>
#include <huxerui/window.h>

namespace huxerui {
class ApplicationContext;

namespace mobile_capture {

/// @brief Determines how the video source is selected.
enum class CaptureScope {
  SystemSelection,    ///< Use the system authorization flow and any source choices it offers.
  CurrentApplication, ///< Limit video capture to the calling application.
};

/// @brief Recording features supported for a scope before authorization.
struct RecordingCapabilities {
  /// Whether a recording can be requested in the queried scope.
  bool available = false;
  /// Whether microphone input can be requested in the queried scope.
  bool microphone = false;
  /// Whether eligible playback audio can be requested in the queried scope.
  bool playback_audio = false;
};

/// @brief Queries recording support without opening a picker or requesting permission.
/// @param scope Video source selection mode to check.
/// @return Features supported by the backend on the current OS version. Starting a recording still depends
/// on system authorization, and playback capture depends on the audio source's capture policy.
RecordingCapabilities QueryRecordingCapabilities(CaptureScope scope);

/// @brief Selects the recording scope and audio inputs.
struct RecordingOptions {
  /// Video source selection mode. Use QueryRecordingCapabilities() to check support for the requested inputs.
  CaptureScope scope = CaptureScope::SystemSelection;
  /// Request microphone capture with the user's permission.
  bool microphone = false;
  /// Request playback audio permitted by the system and the source application's capture policy.
  /// On Android, playback audio eligibility is evaluated independently of the selected video source.
  bool playback_audio = false;
};

/// @brief Lifecycle of one recording task.
enum class RecordingPhase {
  Idle,        ///< The recorder has no active operation.
  Authorizing, ///< Waiting for the system to authorize or select a source.
  Starting,    ///< Preparing the authorized source and output.
  Recording,   ///< Writing media to the file.
  Finalizing,  ///< Closing the output after capture has ended.
};

/// @brief Snapshot of the recording lifecycle and output duration.
struct RecordingStatus {
  RecordingPhase phase = RecordingPhase::Idle;
  /// Video duration reported so far, or zero before video output begins.
  std::chrono::microseconds recorded_duration{};
};

/// @brief Cause of a successfully finalized recording ending.
enum class RecordingEndReason {
  StopRequested,         ///< The application requested a stop.
  SystemStopped,         ///< The operating system ended capture, for example through its stop control.
  SourceGeometryChanged, ///< A size or orientation change prevented recording from continuing in the same file.
};

/// @brief Duration and end reason of a finalized MP4.
struct RecordingSummary {
  /// Final video duration.
  std::chrono::microseconds duration{};
  RecordingEndReason end_reason = RecordingEndReason::StopRequested;
};

/// @brief Failure categories for selection, capture, and export.
enum class RecordingErrorCode {
  InvalidArgument,  ///< An argument is invalid, such as an empty destination path.
  NotReady,         ///< The presenting window or recording backend is unavailable.
  Busy,             ///< Another mobile recording task is active, including during authorization or finalization.
  Unsupported,      ///< The requested scope or audio inputs are unsupported on the current system.
  Cancelled,        ///< Source selection was cancelled or a stop was requested before recording began.
  PermissionDenied, ///< A required permission is missing or the system denied access.
  CaptureFailed,    ///< The backend failed to capture or encode the requested media.
  OutputFailed,     ///< The destination could not be created or the MP4 could not be written or finalized.
};

/// @brief Failure reported by a recording task.
struct RecordingError {
  RecordingErrorCode code;
  /// Human-readable diagnostic for the failure.
  std::string message;
};

/// @brief Result of a mobile recording operation.
template <class T>
using RecordingResult = Result<T, RecordingError>;

/// @brief Records one system-authorized source at a time.
///
/// Construct, use, and release the recorder on the application thread. Only one mobile recording task per
/// application can be active, from authorization through finalization. Releasing the recorder requests a stop.
class MobileRecorder final {
public:
  MobileRecorder();
  ~MobileRecorder();

  MobileRecorder(const MobileRecorder&) = delete;
  MobileRecorder& operator=(const MobileRecorder&) = delete;

  /// @brief Requests authorization and records the authorized source to MP4.
  /// @param presenting_window Open window from which the task is launched to present system authorization.
  /// @param destination Unused local file path in an existing writable directory.
  /// @param options Requested scope and audio inputs. On Android, obtain microphone permission
  /// (`Permission::Microphone`, Android `RECORD_AUDIO`) before requesting either audio input.
  /// @return A lazy task that returns a summary after successful MP4 finalization. Cancelling the task
  /// requests a stop and suppresses delivery of its result.
  Task<RecordingResult<RecordingSummary>> RecordAsync(
      WindowHandle presenting_window, File destination, RecordingOptions options = {});

  /// @brief Requests a stop and returns immediately.
  ///
  /// Stopping while authorization is pending completes the task with RecordingErrorCode::Cancelled.
  /// Once capture is running, the task drains accepted media and completes after finalization.
  /// Calls while idle or finalizing have no effect.
  void RequestStop();

  /// @brief Returns the current recording status.
  ///
  /// On success, the idle status retains the finalized duration until another recording starts.
  /// If an active recording fails, it returns to idle with a duration of zero.
  RecordingStatus GetStatus() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Installs the mobile recording backend during application initialization.
///
/// Android requires this hook in AppOptions::application_hooks. On iOS the hook has no effect.
/// @param context Application context supplied to the hook.
void Install(ApplicationContext& context);

} // namespace mobile_capture
} // namespace huxerui
