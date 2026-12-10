#pragma once

/// @file
/// @brief Records a desktop capture session and optional audio sources to MP4.

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/audiocapture.h>
#include <huxerui/desktop_capture.h>
#include <huxerui/file.h>
#include <huxerui/task.h>

namespace huxerui::desktop_capture {

/// @brief Scope of the system audio requested for a recording.
enum class SystemAudioScope {
  DefaultOutputDevice, ///< Audio played through the default output device.
  SelectedSource,      ///< Audio scoped to the selected capture source.
};

/// @brief Reports system audio scopes available for a running capture session.
///
/// This query can block while the backend probes the default audio output.
/// @param capture Session with an established capture source.
/// @return Scopes supported by the active backend and audio configuration.
std::vector<SystemAudioScope> QuerySystemAudioScopes(const DesktopCaptureSession& capture);

/// @brief Video region, presentation rate, and audio inputs for one recording.
struct RecordingOptions {
  /// Region of the full source frame. The first frame establishes the output dimensions.
  /// Odd dimensions are rounded up by repeating the last row or column for H.264 chroma subsampling.
  CaptureRegion region{};
  /// Requested integer frame rate between 1 and 60. Static pictures retain their presentation time.
  std::uint32_t frame_rate = 30;
  /// Active microphone session with capture-timed, signed 16-bit interleaved mono or stereo PCM.
  /// The recorder opens a reader on the calling application thread and holds it through finalization.
  std::optional<audio::AudioCaptureSession> microphone;
  /// Requested system audio scope. An empty value disables system audio.
  std::optional<SystemAudioScope> system_audio;
};

/// @brief Progress of the current recording.
enum class RecordingPhase {
  Idle,       ///< No task owns the recorder.
  Starting,   ///< Opening the encoders and audio inputs.
  Recording,  ///< Sampling the capture session and writing the tracks.
  Finalizing, ///< Draining the encoders and completing the MP4.
};

/// @brief Snapshot of the current recording phase and recorded video duration.
struct RecordingStatus {
  RecordingPhase phase = RecordingPhase::Idle;
  /// Duration of the video accepted by the muxer. It can lag the capture timeline.
  std::chrono::microseconds recorded_duration{};
};

/// @brief Cause of a successfully finalized recording ending.
enum class RecordingEndReason {
  StopRequested,         ///< The application requested a cutoff.
  SourceEnded,           ///< The capture session stopped producing frames.
  SourceGeometryChanged, ///< The source size changed or the region no longer fits the output dimensions.
};

/// @brief Duration and end reason of a finalized MP4.
struct RecordingSummary {
  std::chrono::microseconds duration{};
  RecordingEndReason end_reason = RecordingEndReason::StopRequested;
};

/// @brief Recording errors suitable for programmatic handling.
enum class RecordingErrorCode {
  InvalidArgument,
  NotReady,
  Busy,
  Unsupported,
  PermissionDenied,
  ClockUnavailable,
  AudioInputFailed,
  EncodingFailed,
  OutputFailed,
};

/// @brief Failure reported by the recording task.
struct RecordingError {
  RecordingErrorCode code;
  std::string message;
};

/// @brief Result of a recording operation.
template <class T>
using RecordingResult = Result<T, RecordingError>;

/// @brief Records the retained frames of an existing desktop capture session.
///
/// The recorder retains the capture session. Start the recording task on the application thread.
/// A recorder accepts one recording at a time and can be reused after finalization.
class DesktopRecorder final {
public:
  explicit DesktopRecorder(std::shared_ptr<DesktopCaptureSession> capture);
  ~DesktopRecorder();

  DesktopRecorder(const DesktopRecorder&) = delete;
  DesktopRecorder& operator=(const DesktopRecorder&) = delete;

  /// @brief Records H.264 video and optional AAC audio to a new MP4 file.
  /// @param destination New file in a writable directory.
  /// @param options Recording region, rate, and requested audio sources.
  /// @return A lazy task that returns the summary after the file is finalized. On encoding or I/O
  /// failure after the file opens, the destination can contain incomplete output.
  /// Canceling the task requests finalization and suppresses delivery of its result.
  Task<RecordingResult<RecordingSummary>> RecordAsync(File destination, RecordingOptions options = {});

  /// @brief Requests a common cutoff for all tracks and returns immediately.
  ///
  /// The recording task drains accepted input and completes after finalizing the file.
  /// Repeated calls during finalization use the original cutoff.
  void RequestStop();

  /// @brief Returns the current recording status.
  ///
  /// On successful completion, the idle status retains the finalized duration until another recording starts.
  RecordingStatus GetStatus() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::desktop_capture
