#include <huxerui/huxerui.h>
#include <huxerui/mobile_recording.h>

using namespace huxerui;
using namespace std::chrono_literals;
namespace capture = huxerui::mobile_capture;

View App() {
  const auto application = UseApplication();
  const auto window = UseWindow();
  const auto tasks = UseTaskScope();
  const auto picker = UseService<FilePicker>();
  const std::shared_ptr<capture::MobileRecorder> recorder = UseState(std::make_shared<capture::MobileRecorder>());
  const auto system = capture::QueryRecordingCapabilities(capture::CaptureScope::SystemSelection);
  const auto in_app = capture::QueryRecordingCapabilities(capture::CaptureScope::CurrentApplication);
  const auto current_app = UseState(!system.available && in_app.available);
  const auto microphone = UseState(false);
  const auto playback = UseState(false);
  const auto pending = UseState(false);
  const auto saving = UseState(false);
  const auto output = UseState(std::optional<File>{});
  const auto status = UseState(capture::RecordingStatus{});
  const auto message = UseState(std::string{});
  const auto color = UseState(false);

  Lifecycle([=] {
    const auto poll = tasks.Launch([=]() -> Task<void> {
      while (true) {
        co_await Delay(250ms);
        const auto next = recorder->GetStatus();
        if (next.phase != status->phase || next.recorded_duration != status->recorded_duration) status = next;
      }
    });
    return [poll, recorder] {
      recorder->RequestStop();
      poll.Cancel();
    };
  }, recorder);

  const auto scope = current_app ? capture::CaptureScope::CurrentApplication : capture::CaptureScope::SystemSelection;
  const auto caps = capture::QueryRecordingCapabilities(scope);
  const bool busy = pending || saving;
  const std::optional<File>& completed = output;
  const std::string& feedback = message;
  const auto start = [=] {
    const capture::RecordingOptions options{.scope = scope, .microphone = caps.microphone && microphone,
                                           .playback_audio = caps.playback_audio && playback};
    pending = true;
    message = std::string{};
    tasks.Launch([=]() -> Task<void> {
#if defined(__ANDROID__)
      if (options.microphone || options.playback_audio) {
        auto permission = co_await application.CheckPermissionAsync(Permission::Microphone);
        if (permission != PermissionStatus::Granted)
          permission = co_await application.RequestPermissionAsync(Permission::Microphone);
        if (permission != PermissionStatus::Granted) {
          message = std::string("Audio recording permission was denied");
          pending = false;
          co_return;
        }
      }
#endif
      const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
      const auto file = application.Directories().temporary_directory.Child("screen-recording-" + std::to_string(stamp) + ".mp4");
      const auto result = co_await recorder->RecordAsync(window, file, options);
      pending = false;
      if (result.Succeeded()) {
        const std::optional<File> previous = output;
        output = file;
        message = std::string("Recording ready to save");
        if (previous) (void)co_await previous->DeleteAsync();
      } else {
        message = result.Error().message;
      }
    });
  };

  return Column {
    Text("Mobile Screen Recording", TextRole::Title),
    Checkbox("Record current app only", current_app)
        .OnChanged([current_app](bool checked) { current_app = checked; })
        .With(Enabled(!busy && system.available && in_app.available)),
    Checkbox("Microphone", microphone && caps.microphone)
        .OnChanged([microphone](bool checked) { microphone = checked; })
        .With(Enabled(!busy && caps.microphone)),
    Checkbox("Playback audio", playback && caps.playback_audio)
        .OnChanged([playback](bool checked) { playback = checked; })
        .With(Enabled(!busy && caps.playback_audio)),
    Row {
      pending ? Button("Stop").OnClick([recorder] { recorder->RequestStop(); })
                          .With(Enabled(status->phase != capture::RecordingPhase::Finalizing &&
                                        status->phase != capture::RecordingPhase::Idle))
              : Button("Record MP4").OnClick(start).With(Enabled(!busy && caps.available)),
      Button("Save MP4").OnClick([=] {
        const std::optional<File> file = output;
        if (!file) return;
        saving = true;
        tasks.Launch([=]() -> Task<void> {
          if ((co_await picker->SaveFileAsync(*file, {.suggested_name = "screen-recording.mp4"})).saved) {
            message = std::string("Recording saved");
            output = std::optional<File>{};
            (void)co_await file->DeleteAsync();
          }
          saving = false;
        });
      }).With(Enabled(!busy && completed && picker->CanSaveFiles())),
    }.With(Spacing(12)),
    Text(status->phase == capture::RecordingPhase::Recording
             ? std::to_string(std::chrono::duration_cast<std::chrono::seconds>(status->recorded_duration).count()) + " s"
             : status->phase == capture::RecordingPhase::Finalizing ? "Finalizing MP4"
             : !caps.available ? "This recording scope is unavailable" : feedback),
    Column {
      Button("Change background").OnClick([color] { color = !color; }),
    }.With(Grow(), Padding(12), Background(color ? Color::Rgb(0, 70, 200) : Color::Rgb(20, 150, 30))),
  }.With(Padding(20), Spacing(14));
}

const Application application{App, {.window = {.title = "Mobile Screen Recording"},
                                     .application_hooks = {capture::Install}}};
