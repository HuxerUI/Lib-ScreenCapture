#include "recording_internal.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <cstring>

namespace huxerui::desktop_capture::detail {
namespace {

using Microsoft::WRL::ComPtr;

void CheckAudio(HRESULT result, RecordingErrorCode code, const char* message) {
  if (FAILED(result)) {
    throw RecordingError{result == E_ACCESSDENIED ? RecordingErrorCode::PermissionDenied : code, message};
  }
}

class AudioApartment {
public:
  AudioApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {
    if (result_ != RPC_E_CHANGED_MODE) {
      CheckAudio(result_, RecordingErrorCode::Unsupported, "Cannot initialize Windows audio.");
    }
  }
  ~AudioApartment() {
    if (SUCCEEDED(result_)) CoUninitialize();
  }

private:
  HRESULT result_;
};

ComPtr<IMMDevice> DefaultOutput() {
  ComPtr<IMMDeviceEnumerator> devices;
  CheckAudio(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(devices.GetAddressOf())),
             RecordingErrorCode::Unsupported, "Cannot enumerate Windows audio endpoints.");
  ComPtr<IMMDevice> output;
  CheckAudio(devices->GetDefaultAudioEndpoint(eRender, eConsole, output.GetAddressOf()),
             RecordingErrorCode::Unsupported, "No default Windows audio output is available.");
  return output;
}

class WindowsOutputAudio final : public SystemAudioInput {
public:
  WindowsOutputAudio() {
    const auto output = DefaultOutput();
    CheckAudio(output->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                reinterpret_cast<void**>(client_.GetAddressOf())),
               RecordingErrorCode::Unsupported, "Cannot open the default Windows audio output.");
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, recording_sample_rate, recording_sample_rate * 4, 4, 16, 0};
    CheckAudio(client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  0, 0, &format, nullptr),
               RecordingErrorCode::Unsupported, "The default Windows audio output cannot be captured.");
    CheckAudio(client_->GetService(IID_PPV_ARGS(reader_.GetAddressOf())),
               RecordingErrorCode::Unsupported, "Cannot obtain a Windows loopback audio reader.");
    CheckAudio(client_->Start(), RecordingErrorCode::AudioInputFailed, "Cannot start Windows loopback audio.");
  }

  ~WindowsOutputAudio() override { client_->Stop(); }

  std::optional<TimedPcm> Poll() override {
    UINT32 available = 0;
    CheckAudio(reader_->GetNextPacketSize(&available), RecordingErrorCode::AudioInputFailed,
               "The Windows audio output became unavailable.");
    if (available == 0) return std::nullopt;
    BYTE* data = nullptr;
    UINT32 frames = 0;
    DWORD flags = 0;
    UINT64 time = 0;
    CheckAudio(reader_->GetBuffer(&data, &frames, &flags, nullptr, &time), RecordingErrorCode::AudioInputFailed,
               "Cannot read Windows loopback audio.");
    if (frames == 0) return std::nullopt;
    struct Release {
      IAudioCaptureClient* reader;
      UINT32 frames;
      ~Release() { reader->ReleaseBuffer(frames); }
    } release{reader_.Get(), frames};
    const auto timestamp = MapHostTime(std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>(time));
    if (!timestamp || (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
      throw RecordingError{RecordingErrorCode::ClockUnavailable, "Windows loopback audio has no usable timestamp."};
    }
    TimedPcm block{*timestamp, recording_sample_rate, 2, std::vector<std::int16_t>(frames * 2ull)};
    if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
      std::memcpy(block.samples.data(), data, block.samples.size() * sizeof(std::int16_t));
    }
    return block;
  }

private:
  AudioApartment apartment_;
  ComPtr<IAudioClient> client_;
  ComPtr<IAudioCaptureClient> reader_;
};

} // namespace

bool SupportsDefaultOutputAudio() {
  try {
    const AudioApartment apartment;
    return static_cast<bool>(DefaultOutput());
  } catch (const RecordingError&) {
    return false;
  }
}

std::unique_ptr<SystemAudioInput> OpenDefaultOutputAudio() {
  return std::make_unique<WindowsOutputAudio>();
}

} // namespace huxerui::desktop_capture::detail
