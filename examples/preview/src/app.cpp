#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/desktop_capture.h>
#include <huxerui/huxerui.h>
#include <huxerui/qrcode.h>

#if defined(HUXERUI_DESKTOP_CAPTURE_PREVIEW_RECORDING)
#include <huxerui/desktop_recording.h>
#endif

#include "qr_capture.h"

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace capture = huxerui::desktop_capture;

constexpr Size preview_size{624, 320};
constexpr Size viewfinder_size{288, 512};
constexpr float aperture_side = 224;
constexpr Rect aperture{(viewfinder_size.width - aperture_side) / 2, (viewfinder_size.height - aperture_side) / 2,
                        aperture_side, aperture_side};

struct SourceList {
  capture::CaptureCapabilities caps;
  std::vector<capture::CaptureSource> entries;
};

struct Model {
  std::shared_ptr<capture::DesktopCaptureSession> session;
  std::optional<WindowHandle> background;
  std::optional<capture::CaptureRegion> scan_region;
  std::uintptr_t followed_display = 0;
  std::uint64_t session_generation = 0;
};

struct QrScanResult {
  std::string text;
  bool copied = false;

  bool operator==(const QrScanResult&) const = default;
};

struct QrScanStamp {
  std::uint64_t generation;
  capture::CaptureRegion region;
  std::uint64_t revision;

  bool operator==(const QrScanStamp&) const = default;
};

const capture::CaptureSource* DisplayFor(const std::vector<capture::CaptureSource>& sources, Rect area) {
  const capture::CaptureSource* best = nullptr;
  float max_overlap = 0;
  for (const auto& source : sources) {
    if (source.kind == capture::CaptureSourceKind::Display && source.desktop_bounds) {
      const auto overlap = source.desktop_bounds->Intersection(area);
      if (const float overlap_area = overlap.width * overlap.height; overlap_area > max_overlap) {
        best = &source;
        max_overlap = overlap_area;
      }
    }
  }
  return best;
}

Rect FitPreview(const std::shared_ptr<ExternalTexture>& texture) {
  if (!texture) {
    return {};
  }
  const auto source = texture->IntrinsicSize();
  const float scale = std::min(preview_size.width / source.width, preview_size.height / source.height);
  const Size fitted{source.width * scale, source.height * scale};
  return {(preview_size.width - fitted.width) / 2, (preview_size.height - fitted.height) / 2,
          fitted.width, fitted.height};
}

std::optional<Rect> DragSelection(const DragEvent& drag, Rect image) {
  // A drag starts within the displayed frame and its endpoint is clamped at the frame edges.
  if (image.IsEmpty() || !image.Contains(drag.origin)) {
    return std::nullopt;
  }
  const auto normalize = [image](Point point) {
    return Point{std::clamp((point.x - image.x) / image.width, 0.0F, 1.0F),
                 std::clamp((point.y - image.y) / image.height, 0.0F, 1.0F)};
  };
  const auto from = normalize(drag.origin);
  const auto to = normalize(drag.position);
  const auto [left, right] = std::minmax(from.x, to.x);
  const auto [top, bottom] = std::minmax(from.y, to.y);
  const Rect area{left, top, right - left, bottom - top};
  return area.IsEmpty() ? std::nullopt : std::optional{area};
}

void DrawCorners(PaintContext& paint, Rect area, Color ink, float length, float width) {
  const StrokeStyle line{.width = width};
  for (const float x : {area.x, area.x + area.width}) {
    const float dx = x == area.x ? length : -length;
    for (const float y : {area.y, area.y + area.height}) {
      const float dy = y == area.y ? length : -length;
      paint.DrawLine({x, y}, {x + dx, y}, ink, line);
      paint.DrawLine({x, y}, {x, y + dy}, ink, line);
    }
  }
}

View Viewfinder(State<std::shared_ptr<ExternalTexture>> texture, State<std::string> status,
                State<QrScanResult> scan, std::function<void()> copy, std::function<void()> close) {
  const Color text = Color::Rgb(239, 239, 253);
  const Color secondary = Color::Rgb(184, 190, 224);
  const std::shared_ptr<ExternalTexture>& image = texture;
  const QrScanResult& result = scan;
  const bool found = !result.text.empty();
  const std::string& session_status = status;
  return Stack {
    Canvas([](PaintContext& paint, Size size) {
      // Leave the exact rectangle passed to the capture session unpainted.
      const Color shade = Color::Rgb(23, 25, 42, 0.64F);
      const float right = aperture.x + aperture.width;
      const float bottom = aperture.y + aperture.height;
      paint.DrawRect({0, 0, size.width, aperture.y}, shade);
      paint.DrawRect({0, bottom, size.width, size.height - bottom}, shade);
      paint.DrawRect({0, aperture.y, aperture.x, aperture.height}, shade);
      paint.DrawRect({right, aperture.y, size.width - right, aperture.height}, shade);

      constexpr float marker_outset = 3;
      const Rect marks{aperture.x - marker_outset, aperture.y - marker_outset,
                       aperture.width + 2 * marker_outset, aperture.height + 2 * marker_outset};
      DrawCorners(paint, marks, Color::Rgb(23, 25, 42), 22, 4);
      DrawCorners(paint, marks, Color::Rgb(183, 193, 255), 22, 2);
    }),
    Column {
      Row {
        Text("QR scanner", TextRole::Label).With(Foreground(text), Grow()),
        Text("Drag to aim", TextRole::Label).With(Foreground(secondary)),
      }.With(Frame{.height = 48.0F}, Padding(EdgeInsets::Symmetric(14, 0)),
             CrossAlign(CrossAxisAlignment::Center), WindowDragRegion{}),
      Spacer(),
      Column {
        Text(found ? "Last QR result" : "Aim at a QR code", TextRole::Label).With(Foreground(text)),
        Text(found ? result.text : (image ? "Scanning the opening" : session_status), TextRole::Label)
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Foreground(secondary)),
        Row {
          Spacer(),
          Button(result.copied ? "Copied" : "Copy").OnClick(std::move(copy)).With(Enabled(found)),
          Button("Close").OnClick(std::move(close)),
        }.With(Spacing(8)),
      }.With(Padding(14), Spacing(6), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Frame{.width = viewfinder_size.width, .height = viewfinder_size.height},
         Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch), CornerRadius(14), ClipChildren());
}

[[huxerui::composable]] View BackgroundWindow() {
  static const auto sample = qrcode::Encode("HuxerUI desktop scan");
  const auto alternate = UseState(false);
  return Column {
    Button("Change background").OnClick([alternate] { alternate = !alternate; }),
    Stack {
      qrcode::QRCode(sample).With(Frame{.width = 176.0F, .height = 176.0F}, Semantics{.label = "Sample QR code"}),
    }.With(Grow(), Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
  }.With(Grow(), Padding(12), CrossAlign(CrossAxisAlignment::Stretch),
         Background(alternate ? Color::Rgb(0, 70, 200) : Color::Rgb(20, 150, 30)));
}

std::string StatusText(const capture::CaptureSessionStatus& status) {
  switch (status.state) {
    case capture::CaptureSessionState::Starting: return "Waiting for the first frame";
    case capture::CaptureSessionState::Capturing: return "Capturing";
    case capture::CaptureSessionState::Stopped: return "Stopped";
    case capture::CaptureSessionState::Failed: return status.message;
  }
  return {};
}

std::string ReadBitmap(const capture::DesktopCaptureSession* session, capture::CaptureRegion region) {
  const auto frame = session ? session->LatestFrame() : std::nullopt;
  if (const auto bitmap = frame ? frame->ReadBitmap(region) : std::nullopt) {
    return std::to_string(bitmap->PixelWidth()) + " × " + std::to_string(bitmap->PixelHeight()) + " px";
  }
  return "No pixels in selection";
}

#if defined(HUXERUI_DESKTOP_CAPTURE_PREVIEW_RECORDING)
[[huxerui::composable]] View RecordingControls(std::shared_ptr<capture::DesktopCaptureSession> session,
                                               capture::CaptureRegion region, bool ready) {
  const auto app = UseApplication();
  const auto tasks = UseTaskScope();
  const auto picker = UseService<FilePicker>();
  const auto use_microphone = UseState(false);
  const auto use_system_audio = UseState(false);
  const auto system_audio_available = UseState(false);
  const auto authorizing = UseState(false);
  const auto saving = UseState(false);
  const auto recorder = UseState(std::shared_ptr<capture::DesktopRecorder>{});
  const auto output = UseState(std::optional<File>{});
  const auto message = UseState(std::string{});
  const auto microphone = audio::UseAudioCapture({.active = use_microphone});
  const auto microphone_status = microphone.Status();
  const std::shared_ptr<capture::DesktopRecorder>& current = recorder;
  const std::optional<File>& last_file = output;
  const std::string& feedback = message;
  const bool microphone_enabled = use_microphone;
  const bool busy = current || authorizing || saving;
  const bool can_start = ready && !busy &&
      (!microphone_enabled || microphone_status.state == audio::SessionState::Running);

  Lifecycle([=]() -> std::function<void()> {
    system_audio_available = false;
    if (!session || !ready) return [] {};
    const auto query = tasks.Launch([=]() -> Task<void> {
      const auto scopes = co_await RunWorker([session] { return capture::QuerySystemAudioScopes(*session); });
      system_audio_available = std::ranges::find(scopes, capture::SystemAudioScope::DefaultOutputDevice) != scopes.end();
    });
    return [query] { query.Cancel(); };
  }, session, ready);

  return Column {
    Row {
      Checkbox("Microphone", use_microphone).OnChanged([=](bool enabled) {
        if (!enabled) {
          use_microphone = false;
          return;
        }
#if defined(__linux__)
        use_microphone = true;
#else
        authorizing = true;
        tasks.Launch([=]() -> Task<void> {
          auto permission = co_await app.CheckPermissionAsync(Permission::Microphone);
          if (permission != PermissionStatus::Granted) {
            permission = co_await app.RequestPermissionAsync(Permission::Microphone);
          }
          authorizing = false;
          use_microphone = permission == PermissionStatus::Granted;
          if (permission != PermissionStatus::Granted) message = std::string("Microphone access was denied");
        });
#endif
      }).With(Enabled(!busy)),
      Checkbox("System audio", system_audio_available && use_system_audio)
          .OnChanged([use_system_audio](bool enabled) { use_system_audio = enabled; })
          .With(Enabled(!busy && system_audio_available)),
      current ? Button("Finish recording").OnClick([current, message] {
        current->RequestStop();
        message = std::string("Finalizing MP4");
      }) : Button("Record MP4").OnClick([=] {
        if (!session) return;
        const auto active = std::make_shared<capture::DesktopRecorder>(session);
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        const auto file = app.Directories().temporary_directory.Child("desktop-recording-" + std::to_string(stamp) + ".mp4");
        capture::RecordingOptions options{.region = region};
        if (use_microphone) options.microphone = microphone;
        if (system_audio_available && use_system_audio) {
          options.system_audio = capture::SystemAudioScope::DefaultOutputDevice;
        }
        recorder = active;
        message = std::string("Recording");
        tasks.Launch([active, file, options = std::move(options), recorder, output, message]() mutable -> Task<void> {
          const auto result = co_await active->RecordAsync(file, std::move(options));
          recorder = std::shared_ptr<capture::DesktopRecorder>{};
          if (result.Succeeded()) {
            const std::optional<File> previous = output;
            output = file;
            message = std::string("Recording ready to save");
            if (previous) (void)co_await previous->DeleteAsync();
          } else {
            message = result.Error().message;
          }
        });
      }).With(Enabled(can_start)),
      Button("Save MP4").OnClick([=] {
        const std::optional<File> file = output;
        if (!file) return;
        saving = true;
        tasks.Launch([=]() -> Task<void> {
          if ((co_await picker->SaveFileAsync(*file, {.suggested_name = "desktop-recording.mp4"})).saved) {
            message = std::string("Recording saved");
            output = std::optional<File>{};
            (void)co_await file->DeleteAsync();
          }
          saving = false;
        });
      }).With(Enabled(last_file && !busy && picker->CanSaveFiles())),
    }.With(Spacing(8), CrossAlign(CrossAxisAlignment::Center)),
    Text(microphone_enabled && microphone_status.error && !current ? microphone_status.error->message : feedback,
         TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis),
  }.With(Spacing(4));
}
#endif

[[huxerui::composable]] View Preview() {
  const std::shared_ptr<Model> model = UseState(std::make_shared<Model>());
  const auto sources = UseState(SourceList{});
  const auto selected = UseState(std::size_t{0});
  const auto viewfinder = UseState(std::optional<WindowHandle>{});
  const auto texture = UseState(std::shared_ptr<ExternalTexture>{});
  const auto message = UseState(std::string("Choose a capture source"));
  const auto readback = UseState(std::string{});
  const auto qr = UseState(QrScanResult{});
  const auto selection = UseState(Rect{});
  const auto current = UseWindow();
  const auto application = UseApplication();
  const auto tasks = UseTaskScope();
  const auto clipboard = application.Clipboard();

  const auto copy_qr = [qr, clipboard] {
    QrScanResult result = qr;
    if (!result.text.empty()) {
      try {
        result.copied = clipboard->WriteText(result.text);
        qr = std::move(result);
      } catch (const std::invalid_argument&) {
        // Some QR payloads cannot be represented as plain clipboard text.
      }
    }
  };
  const auto refresh = [sources, selected] {
    selected = 0;
    sources = SourceList{capture::QueryCapabilities(), capture::EnumerateSources()};
  };
  const auto stop = [=] {
    const std::optional<WindowHandle> window = viewfinder;
    if (model->session) model->session->Stop();
    model->session.reset();
    ++model->session_generation;
    model->scan_region.reset();
    model->followed_display = 0;
    viewfinder = std::optional<WindowHandle>{};
    texture = std::shared_ptr<ExternalTexture>{};
    selection = Rect{};
    readback = std::string{};
    qr = QrScanResult{};
    message = std::string("Stopped");
    if (window && window->IsOpen()) {
      window->Close();
    }
  };
  const auto follow = [=](const WindowHandle& window) -> std::optional<Rect> {
    // Map the opening rather than the entire client area so the toolbar stays outside the sampled region.
    const auto placement = capture::LocateWindow(window);
    const auto area = placement ? placement->ToDesktop(aperture) : Rect{};
    const auto display = DisplayFor(sources->entries, area);
    if (!placement || !display) {
      model->scan_region.reset();
      if (model->session) {
        model->session->SetRegion(capture::CaptureRegion::InDesktop(area));
      }
      texture = std::shared_ptr<ExternalTexture>{};
      message = std::string("Move the viewfinder onto a display");
      return std::nullopt;
    }
    const auto region = capture::CaptureRegion::InDesktop(area);
    model->scan_region = region;
    if (display->id != model->followed_display) {
      if (model->session) model->session->Stop();
      model->session.reset();
      ++model->session_generation;
      model->followed_display = display->id;
      texture = std::shared_ptr<ExternalTexture>{};
      readback = std::string{};
      if (const auto own = capture::LocateWindow(current)) {
        try {
          model->session = capture::DesktopCaptureSession::Start(*display, {
              .region = region, .preview = true, .exclude = {placement->window, own->window},
          });
        } catch (const std::exception& error) {
          message = std::string(error.what());
        }
      } else {
        message = std::string("The preview window could not be located for exclusion");
      }
    } else if (model->session) {
      model->session->SetRegion(region);
    }
    return area;
  };
  const auto open_viewfinder = [=] {
    if (const std::optional<WindowHandle>& window = viewfinder; window && window->IsOpen()) {
      window->Activate();
      return;
    }
    stop();
    try {
      viewfinder = application.OpenWindow([=] {
        return Viewfinder(texture, message, qr, copy_qr, stop);
      }, {
          .title = "Desktop QR Scanner",
          .initial_size = viewfinder_size,
          .content_mode = WindowContentMode::EdgeToEdge,
          .chrome_mode = WindowChromeMode::None,
          .transparent_background = true,
          .always_on_top = true,
          .resizable = false,
      });
      message = std::string("Opening QR scanner");
    } catch (const std::exception& error) {
      message = std::string(error.what());
    }
  };
  const auto start_source = [=] {
    stop();
    const auto& entries = sources->entries;
    if (entries.empty()) {
      return;
    }
    const auto& source = entries[selected];
    capture::CaptureSessionOptions options{.preview = true};
    if (sources->caps.exclude_own_windows && source.kind == capture::CaptureSourceKind::Display) {
      if (const auto placement = capture::LocateWindow(current)) {
        options.exclude.push_back(placement->window);
      }
    }
    try {
      model->session = capture::DesktopCaptureSession::Start(source, std::move(options));
      message = std::string("Waiting for the first frame");
    } catch (const std::exception& error) {
      message = std::string(error.what());
    }
  };

  Lifecycle([=] {
    refresh();
    const auto poll = tasks.Launch([=]() -> Task<void> {
      while (true) {
        co_await Delay(25ms);
        if (const std::optional<WindowHandle>& window = viewfinder; window) {
          if (!window->IsOpen()) {
            stop();
          } else if (!follow(*window)) {
            continue;
          }
        }
        if (model->session) {
          const auto snapshot = model->session->Preview();
          texture = snapshot.texture;
          auto status = StatusText(model->session->GetStatus());
          if (snapshot.texture) {
            status += "  ·  Preview revision " + std::to_string(snapshot.revision);
          }
          message = std::move(status);
        }
      }
    });
    const auto scan = tasks.Launch([model, qr]() -> Task<void> {
      std::optional<QrScanStamp> previous;
      while (true) {
        co_await Delay(100ms);
        if (!model->session || !model->scan_region) {
          continue;
        }
        const auto region = *model->scan_region;
        const bool follows_desktop = region.space == capture::CaptureRegion::CoordinateSpace::Desktop;
        const auto preview = follows_desktop ? model->session->Preview() : capture::CapturePreviewSnapshot{};
        // Read the frame after the preview so it cannot predate the preview revision used for deduplication.
        const auto frame = model->session->LatestFrame();
        if (!frame) {
          continue;
        }
        auto revision = frame->revision;
        if (follows_desktop) {
          // The worker may still be publishing the last position during a drag. Wait for the current crop.
          const auto pixels = frame->PixelsFor(region);
          if (!pixels || preview.crop != pixels) {
            continue;
          }
          revision = preview.revision;
        }
        const QrScanStamp stamp{model->session_generation, region, revision};
        if (previous == stamp) {
          continue;
        }
        previous = stamp;
        try {
          auto text = co_await RunWorker(desktop_capture_preview::ReadQr, *frame, region);
          if (model->session_generation == stamp.generation && model->scan_region == stamp.region &&
              text && *text != qr->text) {
            qr = QrScanResult{std::move(*text)};
          }
        } catch (const std::exception&) {
          // A failed decode leaves the session and its last successful result usable.
        }
      }
    });
    return [poll, scan, model, viewfinder] {
      scan.Cancel();
      poll.Cancel();
      if (model->session) model->session->Stop();
      model->session.reset();
      const std::optional<WindowHandle>& window = viewfinder;
      if (window && window->IsOpen()) {
        window->Close();
      }
      if (model->background && model->background->IsOpen()) {
        model->background->Close();
      }
    };
  });

  const auto& entries = sources->entries;
  const auto& caps = sources->caps;
  const auto window_support = application.WindowSupport();
  const bool can_follow = caps.displays && caps.desktop_coordinates && caps.exclude_own_windows &&
      window_support.transparent_background && window_support.always_on_top;
  const auto open_background = [model, application] {
    if (!model->background || !model->background->IsOpen()) {
      model->background = application.OpenWindow(BackgroundWindow, {
          .title = "Capture test background", .initial_size = {490, 350},
      });
    } else {
      model->background->Activate();
    }
  };

  const std::optional<WindowHandle>& window = viewfinder;
  const bool following = window.has_value();
  const std::shared_ptr<ExternalTexture>& image = texture;
  const Rect image_bounds = FitPreview(image);
  const Rect selected_area = selection;
  const std::string& status = message;
  const std::string& result = readback;
  const QrScanResult& scan_result = qr;

  View chooser;
  if (!caps.system_picker && !entries.empty()) {
    chooser = Select(entries, selected, [](const capture::CaptureSource& source) {
      return Text(source.name).LineLimit(1).Overflow(TextOverflow::Ellipsis);
    }).OnChanged([selected](std::size_t index) { selected = index; }).With(Frame{.width = 220.0F});
  }

  return Column {
    Row {
      Text("Desktop Capture", TextRole::Title).With(Grow()),
      can_follow ? Button("Open QR scanner").OnClick(open_viewfinder) : View{},
      Button("Open test background").OnClick(open_background),
    }.With(Spacing(8), CrossAlign(CrossAxisAlignment::Center)),
    Row {
      std::move(chooser),
      Button(caps.system_picker ? "Choose source" : "Start source").OnClick(start_source)
          .With(Enabled(!entries.empty())),
      Button("Refresh").OnClick(refresh),
      Button("Stop").OnClick(stop).With(Enabled(following || model->session != nullptr)),
    }.With(Spacing(8), CrossAlign(CrossAxisAlignment::Center)),
    Stack {
      Canvas([image, image_bounds, selected_area](PaintContext& paint, Size) {
        if (image) {
          paint.DrawImage(image, image_bounds);
          if (!selected_area.IsEmpty()) {
            const Rect outline{image_bounds.x + selected_area.x * image_bounds.width,
                               image_bounds.y + selected_area.y * image_bounds.height,
                               selected_area.width * image_bounds.width, selected_area.height * image_bounds.height};
            paint.DrawRect(outline, Color::Rgb(158, 249, 210, 0.20F));
            DrawCorners(paint, outline, Color::Rgb(158, 249, 210),
                        std::min({12.0F, outline.width / 2, outline.height / 2}), 2);
          }
        }
      }).With(Frame{.width = preview_size.width, .height = preview_size.height}),
      image ? View{} : Text("No captured frame").With(Foreground(Color::Rgb(177, 198, 193))),
    }.With(Frame{.width = preview_size.width, .height = preview_size.height},
           Align(HorizontalAlignment::Center, VerticalAlignment::Center),
           Background(Color::Rgb(17, 27, 29)), CornerRadius(12), ClipChildren(), DragGesture{})
        .On<DragEvents::Changed>([=](const DragEvent& event) {
          if (!following && model->session) {
            if (const auto area = DragSelection(event, image_bounds)) {
              selection = *area;
              model->scan_region = capture::CaptureRegion::Normalized(*area);
              readback = std::string{};
            }
          }
        }),
    Text(status, TextRole::Label).LineLimit(2),
    Row {
      Text(following ? "The QR scanner is open." :
                       (scan_result.text.empty() ? "Drag inside the preview to scan a region." : scan_result.text))
          .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      Text(result, TextRole::Label),
      !following && !scan_result.text.empty()
          ? Button(scan_result.copied ? "Copied" : "Copy QR").OnClick(copy_qr)
          : View{},
      Button("Read Bitmap").OnClick([=] {
        if (const std::optional<WindowHandle>& window = viewfinder; window) {
          if (const auto area = follow(*window)) {
            readback = ReadBitmap(model->session.get(), capture::CaptureRegion::InDesktop(*area));
          }
          return;
        }
        const Rect area = selection;
        const auto region = area.IsEmpty() ? capture::CaptureRegion{} : capture::CaptureRegion::Normalized(area);
        readback = ReadBitmap(model->session.get(), region);
      }).With(Enabled(static_cast<bool>(image))),
    }.With(Spacing(10), CrossAlign(CrossAxisAlignment::Center)),
#if defined(HUXERUI_DESKTOP_CAPTURE_PREVIEW_RECORDING)
    RecordingControls(model->session, model->scan_region.value_or(capture::CaptureRegion{}),
                      static_cast<bool>(image)),
#endif
  }.With(Padding(EdgeInsets::Symmetric(24, 18)), Spacing(12), CrossAlign(CrossAxisAlignment::Stretch));
}

View App() {
  return Preview();
}

} // namespace

const Application application{
    App,
    {
#if defined(HUXERUI_DESKTOP_CAPTURE_PREVIEW_RECORDING)
        .window = {.title = "Lib-DesktopCapture Preview", .initial_size = {672, 620}, .resizable = false},
#else
        .window = {.title = "Lib-DesktopCapture Preview", .initial_size = {672, 540}, .resizable = false},
#endif
        .show_debug_overlay = false,
#if defined(HUXERUI_DESKTOP_CAPTURE_PREVIEW_RECORDING)
        .application_hooks = {audio::Install},
#endif
    }
};
