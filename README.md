# Lib-ScreenCapture

Lib-ScreenCapture is a C++20 HuxerUI library that captures displays and windows on Windows, macOS, and Linux
and records MP4 on desktop, Android, and iOS. A desktop capture session shares its latest frame between an
`ExternalTexture` preview, on-demand `Bitmap` reads, and desktop recording.
[HuxerUI SDK](https://github.com/HuxerUI/HuxerUI)

## Integration

Use CMake 3.20 or later and load the HuxerUI SDK with `find_package(HuxerUI CONFIG REQUIRED)`.
Choose the target for the feature you use.

| Feature | CMake target | Public header | C++ namespace |
| --- | --- | --- | --- |
| Desktop capture | `HuxerUI::DesktopCapture` | [`huxerui/desktop_capture.h`](include/huxerui/desktop_capture.h) | `huxerui::desktop_capture` |
| Desktop recording | `HuxerUI::DesktopRecording` | [`huxerui/desktop_recording.h`](include/huxerui/desktop_recording.h) | `huxerui::desktop_capture` |
| Mobile recording | `HuxerUI::MobileRecording` | [`huxerui/mobile_recording.h`](include/huxerui/mobile_recording.h) | `huxerui::mobile_capture` |

For desktop recording, use `set(HUXERUI_DESKTOP_CAPTURE_BUILD_RECORDING ON)` before the first call that adds the library.
`HuxerUI::DesktopRecording` links `HuxerUI::DesktopCapture` transitively.

After creating your application target, use one of the forms below. Replace `my_app` with your target name and
`HuxerUI::DesktopCapture` with the library target you need.

### Git tag

Replace `<release-tag>` with the plain name of a published Git tag that includes your chosen target.
[Git tags](https://github.com/HuxerUI/Lib-ScreenCapture/tags)

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::DesktopCapture
    URL "https://github.com/HuxerUI/Lib-ScreenCapture.git"
    TAG "<release-tag>"
)
```

### Git commit

Replace `<full-commit-sha>` with the full 40-character SHA of a commit that includes your chosen target.
[Commit history](https://github.com/HuxerUI/Lib-ScreenCapture/commits/main/)

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::DesktopCapture
    URL "https://github.com/HuxerUI/Lib-ScreenCapture.git"
    COMMIT "<full-commit-sha>"
)
```

### Local checkout

Use `PATH` to build against a local checkout, such as a library directory beside your application.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::DesktopCapture
    PATH "${CMAKE_CURRENT_SOURCE_DIR}/../Lib-ScreenCapture"
)
```

## Desktop capture

List sources with `EnumerateSources()` and pass the user's selection to `DesktopCaptureSession::Start()`.
On Wayland, the entry returned by enumeration opens the system source picker. In GTK applications, query
capabilities and enumerate sources on the application thread.

```cpp
#include <optional>

#include <huxerui/desktop_capture.h>
#include <huxerui/huxerui.h>

namespace capture = huxerui::desktop_capture;

const auto center_crop = capture::CaptureRegion::Normalized({0.25F, 0.25F, 0.5F, 0.5F});

auto StartCapture(const capture::CaptureSource& source) {
    return capture::DesktopCaptureSession::Start(source, {.region = center_crop, .preview = true});
}

huxerui::View MakePreview(const capture::DesktopCaptureSession& session) {
    if (const auto preview = session.Preview(); preview.texture) {
        return huxerui::Image(preview.texture).Fit(huxerui::ImageFit::Contain);
    }
    return huxerui::Spacer();
}

std::optional<huxerui::Bitmap> ReadCrop(const capture::DesktopCaptureSession& session) {
    if (const auto frame = session.LatestFrame()) {
        return frame->ReadBitmap(center_crop);
    }
    return std::nullopt;
}
```

Keep the session returned by `StartCapture()` alive while sampling. Capture starts asynchronously.
Read `GetStatus()` to track startup, picker cancellation, permission errors, and source loss. `Stop()`
joins the worker and releases capture resources. A retained `CapturedFrame` remains readable after the session stops.

### Frames and regions

`LatestFrame()` retains the latest full frame as immutable, top-down RGBA8 pixels at scale 1. Hold a single
`CapturedFrame` to read several regions from the same revision. A full-frame `ReadBitmap()` shares pixel storage,
and reading a smaller region copies the selected pixels. Filters and QR decoding run in the application.

`SetRegion()` changes the crop published to the preview. The preview revision advances when the crop moves,
its pixels change, or the crop is cleared. Rebind the `ExternalTexture` when its identity changes, such as when
the crop changes size or re-enters the frame. A live texture receives subsequent pixels at the same size.

| Region | Coordinates |
| --- | --- |
| `CaptureRegion{}` | Full source frame. |
| `CaptureRegion::InPixels()` | Pixels measured from the top left of the full frame. |
| `CaptureRegion::Normalized()` | Fractions of the full frame width and height. Map pointer positions relative to the fitted image when the preview has margins. |
| `CaptureRegion::InDesktop()` | Desktop coordinates supplied by the selected backend. Available when the frame carries desktop bounds. |

Region bounds are rounded outward and clipped to the captured frame. An empty intersection yields no crop.
A desktop region spanning displays is clipped to the selected display.

### Following a desktop window

Check `QueryCapabilities()` for desktop coordinates and window exclusion. On the application thread, call
`LocateWindow()` for an attached HuxerUI window. Use the returned `DesktopWindowPlacement::ToDesktop()` to
map the sampling rectangle from client DIPs to the backend's desktop coordinates. Query the placement again
as the window moves, resizes, or changes DPI. Pass the `NativeWindowId` of each owned window to omit through
`CaptureSessionOptions::exclude` when starting display capture.

### Platform support

| Platform | Capture sources | Desktop coordinates | Own-window exclusion from display capture |
| --- | --- | --- | --- |
| Windows 10 version 1903 or later | Displays and windows through Windows Graphics Capture. | Physical pixels with per-window DPI for client DIPs. | Windows 10 version 2004 or later, when the operating system accepts display affinity for the owned top-level window. The library restores the previous affinity on stop. |
| macOS 12.3 or later | Displays and windows through ScreenCaptureKit. Screen Recording permission is required. | Quartz points mapped to frame pixels. | Supported through the ScreenCaptureKit window filter. |
| Linux X11 | XRandR displays and XComposite windows. The root screen is used when XRandR monitor enumeration is unavailable. | X11 root pixels with the GDK surface scale for client DIPs. | Unavailable. Window capture isolates the selected window. |
| Linux Wayland | Displays or windows offered by the XDG Desktop Portal ScreenCast interface. | Use normalized coordinates or frame pixels. | Unavailable. |

Windows builds require a Windows SDK with C++/WinRT. macOS builds use ScreenCaptureKit from the host SDK.
Linux builds require GTK 4.14 or later and development packages for XCB, XCB RandR, XCB Composite, GIO, and
PipeWire 0.3. Wayland capture requires a running ScreenCast portal and a CPU-mappable PipeWire video stream
in BGRx, BGRA, RGBx, or RGBA format.

On Windows, the display affinity set for excluded windows also applies to other compatible capture tools
while the session is active.

## Desktop recording

`HuxerUI::DesktopRecording` uses Lib-Media for H.264, AAC, and MP4 output and Lib-AudioCapture for microphone input.
On Linux, install the libpulse development package and the GStreamer video plugins that provide
`x264enc` and `h264parse`. Recording audio also requires `avenc_aac` and `aacparse`.

Pass a shared, running `DesktopCaptureSession` to `DesktopRecorder` and launch `RecordAsync()` on the
application thread with a new output file. The recorder uses the specified region of the full frame and continues
the video timeline over still frames. It repeats the last row or column when the region has odd dimensions.
Call `RequestStop()` to request a common cutoff. Await the original task
to observe the result after the encoder and muxer finish.

Pass an active, authorized microphone session using capture-timed, signed 16-bit interleaved mono or stereo PCM.
Query `QuerySystemAudioScopes()` after capture starts to discover system audio. Windows supports the default
playback endpoint through WASAPI loopback.
On Linux, including Wayland, system audio uses the default output monitor exposed by the PulseAudio server or its
PipeWire compatibility service. The selected-source audio scope and macOS system audio are currently unavailable.
When both audio sources are selected, the recorder aligns them on the recording timeline and mixes them into
one stereo AAC track. The application owns microphone permission and recording controls.

## Mobile recording

Query `QueryRecordingCapabilities(scope)` before offering a capture scope or its audio inputs. Launch
`MobileRecorder::RecordAsync()` from the presenting window on the application thread, with a new local output
path. Call `RequestStop()` when the user finishes recording and await the original task for the finalized MP4.
Use `GetStatus()` for the current phase and recorded video duration.

| Platform | Backend | Capture scopes |
| --- | --- | --- |
| Android 10 or later | MediaProjection | `SystemSelection`. The system determines whether to offer the full display or a single app. |
| iOS and iPadOS 27 or later, built with the 27 SDK or later | ScreenCaptureKit | `SystemSelection`, `CurrentApplication` |
| Other supported iOS and iPadOS configurations | ReplayKit | `CurrentApplication` |

- **Android.** The library package provides the foreground service and manifest permissions. Add
  `huxerui::mobile_capture::Install` to `AppOptions::application_hooks`, and obtain `Permission::Microphone`
  (`RECORD_AUDIO`) before requesting either audio input. Android evaluates playback audio eligibility separately
  from video source selection and mixes the enabled inputs into one mono AAC track.
- **iOS and iPadOS.** Set `NSMicrophoneUsageDescription` when recording the microphone. With ScreenCaptureKit,
  also provide `NSScreenCaptureUsageDescription`. For background display capture, add `screen-capture` to
  `UIBackgroundModes` and include `audio` if recording the microphone in the background. ReplayKit writes the
  application's audio and the microphone as separate tracks when both inputs are enabled.

## Examples

### Desktop preview

Run the [desktop preview](examples/preview) with the HuxerUI CLI. Use the platform name for your host.

```sh
cd examples/preview
huxerui run windows
```

On supported desktops, choose **Open test background** and **Open QR scanner**. Move the transparent square
over the sample code. The main window displays the live crop and its revision. **Read Bitmap** reports the pixel
dimensions of that crop. The example follows the display containing the largest part of the sampling region.
On Wayland, open the system picker with **Choose source**. On X11, select a source and choose **Start source**.
Then draw a rectangle around the code in the fitted preview.
The example generates the sample and decodes the captured region with [Lib-QRCode](https://github.com/HuxerUI/Lib-QRCode).

The standalone preview also enables desktop recording. Start a capture, choose the available audio inputs, and select
**Record MP4**. Select **Finish recording** and **Save MP4** to export the finalized file. When building the preview
from the library root, enable `HUXERUI_DESKTOP_CAPTURE_BUILD_RECORDING` to include those controls.

### Mobile preview

The [mobile preview](examples/mobile_preview) includes Android and iOS host configuration. Run it from its example
directory.

```sh
cd examples/mobile_preview
huxerui run android
```

On macOS, list paired Apple devices with `huxerui devices ios` and run `huxerui run ios --device <id>`.

Choose a scope and audio inputs, then select **Record MP4**. Select **Change background** during recording to add a
visible change to the video. Select **Stop**, wait for finalization, and select **Save MP4**.

## Verification

### Desktop capture

Build the example and the Windows or Linux verification executable by running these commands from the library root.

```sh
cmake -S . -B build/verify -G Ninja \
    -DHUXERUI_HOME=/path/to/huxerui-sdk \
    -DHUXERUI_DESKTOP_CAPTURE_BUILD_EXAMPLE=ON \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build/verify
```

Run `build/verify/tests/desktop_capture_verify.exe` on Windows. On Linux, use an isolated display to run the X11 checks.

```sh
xvfb-run -a env GDK_BACKEND=x11 build/verify/tests/desktop_capture_verify
```

| Environment | Verification |
| --- | --- |
| Windows 11, build 26200 | Display and isolated window capture, stationary deduplication, moving crop, background-only updates, and pixel-verified exclusion with display affinity restored on stop. |
| Ubuntu 24.04, X11 under Xvfb | Display and isolated window capture, stationary deduplication, moving crop, background-only updates, and an unsupported result for display exclusions. The preview also scanned a sample code from a window and read back the selected Bitmap. |
| Ubuntu 24.04, headless Wayland on WSL | Portal-selected display, PipeWire frames, normalized crop, stationary deduplication, and background-only updates. The fixture used a preselected output and an SHM-enabled wlroots portal build. Interactive picker UI and window selection remain unverified. |
| macOS | ScreenCaptureKit build and runtime verification are pending. |

Mixed-DPI checks cover simulated scale factors of 1.25 and 2, negative origins, and clipping. Verification on a
physical mixed-DPI display setup is pending.

### Recording

- **Windows** verified H.264 and MP4 output with test frames at 2560 × 1600 and 3840 × 2160.
- **Linux X11** verified preview export with system audio and synthetic microphone mixing.
- **Android 16** verified recording and export from the preview on a physical device. The exported 864 × 1920 video
  ran for about 4.4 seconds and decoded successfully through the end. Both audio inputs were enabled and the file
  contained one mono AAC track.
- **macOS and Wayland** runtime verification is pending. **iOS and iPadOS** build and device verification are pending.

## License

Lib-ScreenCapture is distributed under the [MIT License](LICENSE).
