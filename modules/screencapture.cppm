// Hand-maintained module interface (`cpp_modules_gen = false`).
//
// Exports both `huxerui::desktop_capture` (`<huxerui/desktop_capture.h>`) and
// `huxerui::mobile_capture` (`<huxerui/mobile_recording.h>`). Optional desktop
// recording (`<huxerui/desktop_recording.h>`) depends on HuxerUI::Media and
// HuxerUI::AudioCapture and is excluded from the default interface.

module;

#include <typeinfo>
#include <huxerui/desktop_capture.h>
#include <huxerui/mobile_recording.h>

export module huxerui.screencapture;

export import huxerui;

export namespace huxerui::desktop_capture {
    using huxerui::desktop_capture::CaptureBackend;
    using huxerui::desktop_capture::CaptureCapabilities;
    using huxerui::desktop_capture::CaptureErrorCode;
    using huxerui::desktop_capture::CapturePreviewSnapshot;
    using huxerui::desktop_capture::CaptureRegion;
    using huxerui::desktop_capture::CaptureSessionOptions;
    using huxerui::desktop_capture::CaptureSessionState;
    using huxerui::desktop_capture::CaptureSessionStatus;
    using huxerui::desktop_capture::CaptureSource;
    using huxerui::desktop_capture::CaptureSourceKind;
    using huxerui::desktop_capture::CapturedFrame;
    using huxerui::desktop_capture::DesktopCaptureSession;
    using huxerui::desktop_capture::DesktopWindowPlacement;
    using huxerui::desktop_capture::EnumerateSources;
    using huxerui::desktop_capture::LocateWindow;
    using huxerui::desktop_capture::NativeWindowId;
    using huxerui::desktop_capture::PixelRect;
    using huxerui::desktop_capture::QueryCapabilities;
}

export namespace huxerui::mobile_capture {
    using huxerui::mobile_capture::CaptureScope;
    using huxerui::mobile_capture::Install;
    using huxerui::mobile_capture::MobileRecorder;
    using huxerui::mobile_capture::QueryRecordingCapabilities;
    using huxerui::mobile_capture::RecordingCapabilities;
    using huxerui::mobile_capture::RecordingEndReason;
    using huxerui::mobile_capture::RecordingError;
    using huxerui::mobile_capture::RecordingErrorCode;
    using huxerui::mobile_capture::RecordingOptions;
    using huxerui::mobile_capture::RecordingPhase;
    using huxerui::mobile_capture::RecordingResult;
    using huxerui::mobile_capture::RecordingStatus;
    using huxerui::mobile_capture::RecordingSummary;
}
