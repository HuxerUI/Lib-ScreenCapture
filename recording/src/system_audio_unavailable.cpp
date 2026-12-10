#include "recording_internal.h"

namespace huxerui::desktop_capture::detail {

bool SupportsDefaultOutputAudio() { return false; }

std::unique_ptr<SystemAudioInput> OpenDefaultOutputAudio() {
  throw RecordingError{RecordingErrorCode::Unsupported, "Default output audio is unavailable on this host."};
}

} // namespace huxerui::desktop_capture::detail
