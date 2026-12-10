#include "recording_audio.h"

#include <huxerui/media_container.h>

#include <algorithm>
#include <array>
#include <functional>
#include <type_traits>
#include <utility>

namespace huxerui::desktop_capture {
namespace {

using namespace std::chrono;
using namespace std::chrono_literals;
using namespace media;
using detail::CaptureTime;
using detail::recording_sample_rate;

constexpr std::uint32_t video_timescale = 1'000'000;
constexpr AudioFormat recording_audio_format{recording_sample_rate, AudioSampleFormat::S16,
                                            AudioPacking::Interleaved, AudioChannelLayout::Stereo};
constexpr auto audio_buffer_delay = 150ms;

template <class T, class E> T Require(Result<T, E> result, RecordingErrorCode code) {
  if (!result.Succeeded()) throw RecordingError{code, result.Error().message};
  if constexpr (!std::is_void_v<T>) return std::move(result).Value();
}

RecordingError MicrophoneError(const audio::CaptureError& error) {
  using Code = audio::CaptureErrorCode;
  auto code = RecordingErrorCode::AudioInputFailed;
  switch (error.code) {
    case Code::PermissionRequired:
    case Code::PermissionDenied: code = RecordingErrorCode::PermissionDenied; break;
    case Code::ReaderInUse: code = RecordingErrorCode::Busy; break;
    case Code::NotReady: code = RecordingErrorCode::NotReady; break;
    case Code::Unavailable: code = RecordingErrorCode::Unsupported; break;
    default: break;
  }
  return {code, error.message};
}

struct Track {
  std::optional<MediaTrack> format;
  std::optional<ContainerPacket> packet;
  std::optional<AudioEncodeSummary> audio_summary;
  bool eos = false;
  bool ended = false;

  template <class Encoder> bool Read(Encoder& encoder, std::uint32_t id) {
    if (packet || eos) return false;
    const auto output = Require(encoder.TryRead(), RecordingErrorCode::EncodingFailed);
    if (!output) return false;
    std::visit([&](const auto& event) {
      using Event = std::decay_t<decltype(event)>;
      if constexpr (std::is_same_v<Event, VideoEncodeFormat>) {
        // The H.264 decoder applies its own crop for macroblock padding.
        format = MediaTrack{.id = id, .kind = TrackKind::Video, .timescale = video_timescale,
            .descriptions = {{.codec = event.codec, .framing = PacketFraming::LengthPrefixedNals,
                              .initialization_data = event.initialization_data, .coded_width = event.visible.width,
                              .coded_height = event.visible.height}}};
      } else if constexpr (std::is_same_v<Event, AudioEncodeFormat>) {
        format = MediaTrack{.id = id, .kind = TrackKind::Audio, .timescale = event.sample_rate,
            .descriptions = {{.codec = CodecId::Aac, .framing = PacketFraming::CodecPacket,
                              .initialization_data = event.initialization_data, .sample_rate = event.sample_rate,
                              .channel_count = recording_audio_format.ChannelCount()}}};
      } else if constexpr (std::is_same_v<Event, EncodedPacket>) {
        packet = ContainerPacket{.track_id = id, .data = event.data, .pts = event.pts,
                                 .dts = event.dts.value_or(event.pts), .duration = event.duration,
                                 .sync_sample = event.key_frame};
      } else if constexpr (std::is_same_v<Event, AudioEncodeSummary>) {
        audio_summary = event;
      } else {
        eos = true;
      }
    }, *output);
    return true;
  }
};

class RecordingMuxer {
public:
  RecordingMuxer(File destination, bool audio) : destination_(std::move(destination)), has_audio_(audio) {}

  bool Write() {
    const std::array tracks{&video, &audio};
    const auto active = std::span(tracks).first(has_audio_ ? 2 : 1);
    if (!muxer_) {
      for (auto* track : active) {
        if (!track->packet || !track->format) {
          if (track->eos) throw RecordingError{RecordingErrorCode::EncodingFailed, "A track ended without samples."};
          return false;
        }
      }
      const std::array formats{*video.format, audio.format.value_or(MediaTrack{})};
      auto stream = Require(destination_.OpenRandomAccess(FileAccessMode::WriteOnly, FileOpenMode::CreateNew),
                            RecordingErrorCode::OutputFailed);
      muxer_.emplace(Require(MediaMuxer::Open(std::move(stream), ContainerFormat::Mp4,
                                            std::span(formats).first(active.size())),
                             RecordingErrorCode::OutputFailed));
    }
    bool progress = false;
    for (auto* track : active) {
      if (track->packet && !Require(muxer_->TryWrite(*track->packet), RecordingErrorCode::OutputFailed)) {
        if (track == &video) {
          const auto& packet = *track->packet;
          duration = microseconds(packet.pts->ticks + packet.duration->ticks);
        }
        track->packet.reset();
        progress = true;
      }
      if (track->eos && !track->packet && !track->ended) {
        if (track->audio_summary) {
          Require(muxer_->EndTrack(track->format->id, track->audio_summary->priming_samples,
                                  track->audio_summary->padding_samples), RecordingErrorCode::OutputFailed);
        } else {
          Require(muxer_->EndTrack(track->format->id), RecordingErrorCode::OutputFailed);
        }
        track->ended = true;
        progress = true;
      }
    }
    if (std::ranges::all_of(active, [](const auto* track) { return track->ended; })) {
      Require(muxer_->Finish(), RecordingErrorCode::OutputFailed);
      finished = true;
    }
    return progress;
  }

  Track video;
  Track audio;
  microseconds duration{};
  bool finished = false;

private:
  File destination_;
  bool has_audio_;
  std::optional<MediaMuxer> muxer_;
};

} // namespace

struct DesktopRecorder::Impl {
  explicit Impl(std::shared_ptr<DesktopCaptureSession> session) : capture(std::move(session)) {}

  void RequestStop(std::optional<std::uint64_t> recording = std::nullopt) {
    std::scoped_lock lock(mutex);
    if ((!recording || *recording == generation) && status.phase != RecordingPhase::Idle && !cutoff) {
      cutoff = steady_clock::now();
    }
  }

  std::optional<CaptureTime> Cutoff() const {
    std::scoped_lock lock(mutex);
    return cutoff;
  }

  void Publish(RecordingPhase phase, microseconds duration = {}) {
    std::scoped_lock lock(mutex);
    status = {phase, duration};
  }

  RecordingSummary Run(File destination, const RecordingOptions& options,
                       std::optional<audio::AudioReader> microphone, const CapturedFrame& initial) {
    const bool has_audio = microphone.has_value() || options.system_audio.has_value();
    if (has_audio && !initial.capture_time) {
      throw RecordingError{RecordingErrorCode::ClockUnavailable, "The video source has no compatible capture clock."};
    }
    auto bitmap = initial.ReadBitmap(options.region);
    if (!bitmap) throw RecordingError{RecordingErrorCode::InvalidArgument, "The recording region is empty."};
    const auto region_width = static_cast<int>(bitmap->PixelWidth());
    const auto region_height = static_cast<int>(bitmap->PixelHeight());
    auto picture = detail::ConvertRecordingFrame(*bitmap);
    const auto width = initial.pixels.PixelWidth();
    const auto height = initial.pixels.PixelHeight();
    auto last_revision = initial.revision;
    std::optional<CapturedFrame> next_picture;
    std::optional<CapturedFrame> future_picture;
    VideoEncoderConfig video_config{.input = picture.format, .frame_rate_numerator = options.frame_rate,
                                    .key_frame_interval = options.frame_rate * 2};
#if defined(_WIN32)
    // Media Foundation can request more output scratch than an NV12 frame. Budget for two bytes per
    // pixel of the macroblock-aligned picture and preserve the default number of packet reservations.
    const auto aligned_width = (static_cast<std::size_t>(picture.format.width) + 15) & ~std::size_t{15};
    const auto aligned_height = (static_cast<std::size_t>(picture.format.height) + 15) & ~std::size_t{15};
    video_config.max_packet_bytes = std::max(video_config.max_packet_bytes, aligned_width * aligned_height * 2);
    video_config.limits.output_bytes = video_config.max_packet_bytes * video_config.limits.output_items;
#endif
    auto video = Require(VideoEncoder::Create(video_config), RecordingErrorCode::EncodingFailed);
    std::optional<AudioEncoder> audio;
    if (has_audio) {
      audio.emplace(Require(AudioEncoder::Create({.input = recording_audio_format}), RecordingErrorCode::EncodingFailed));
    }
    detail::RecordingAudio pcm(std::move(microphone), options.system_audio.has_value());
    const auto ready_deadline = steady_clock::now() + 3s;
    while (!pcm.Ready()) {
      pcm.Poll();
      if (Cutoff() || steady_clock::now() >= ready_deadline) {
        throw RecordingError{RecordingErrorCode::NotReady, "Recording stopped before microphone PCM was available."};
      }
      std::this_thread::sleep_for(2ms);
    }
    if (Cutoff()) throw RecordingError{RecordingErrorCode::NotReady, "Recording stopped during startup."};

    RecordingMuxer muxer(std::move(destination), has_audio);
    Publish(RecordingPhase::Recording);
    const auto origin = steady_clock::now();
    auto last_progress = origin;
    auto reason = RecordingEndReason::StopRequested;
    std::optional<CaptureTime> end;
    std::int64_t video_index = 0;
    std::int64_t audio_index = 0;
    bool video_sealed = false;
    bool audio_sealed = !audio;

    while (!muxer.finished) {
      const auto now = steady_clock::now();
      const auto video_start = video_index * video_timescale / options.frame_rate;
      const auto video_next = (video_index + 1) * video_timescale / options.frame_rate;
      const auto sample_time = origin + microseconds(video_start);
      if (future_picture && *future_picture->capture_time <= sample_time) {
        next_picture = std::exchange(future_picture, std::nullopt);
      }
      if (!end) {
        end = Cutoff();
        if (!end && capture->GetStatus().state != CaptureSessionState::Capturing) {
          end = now;
          reason = RecordingEndReason::SourceEnded;
        }
        if (!end) {
          if (auto frame = capture->LatestFrame(); frame && frame->revision != last_revision) {
            if (has_audio && !frame->capture_time) {
              throw RecordingError{RecordingErrorCode::ClockUnavailable, "The video source lost its capture clock."};
            }
            const auto crop = frame->PixelsFor(options.region);
            if (frame->pixels.PixelWidth() != width || frame->pixels.PixelHeight() != height ||
                !crop || crop->width != region_width || crop->height != region_height) {
              end = std::clamp(frame->capture_time.value_or(now), sample_time, now);
              reason = RecordingEndReason::SourceGeometryChanged;
            } else {
              last_revision = frame->revision;
              if (!frame->capture_time || *frame->capture_time <= sample_time) next_picture = std::move(frame);
              else future_picture = std::move(frame);
            }
          }
        }
      }
      const auto elapsed = std::max<std::int64_t>(1, duration_cast<microseconds>(end.value_or(now) - origin).count());
      bool progress = muxer.video.Read(video, 1);
      if (audio) progress |= muxer.audio.Read(*audio, 2);
      progress |= muxer.Write();

      // Sample on a fixed-rate timeline. The last retained picture covers ticks with no new content.
      if (!video_sealed && (video_next <= elapsed || (end && video_start < elapsed))) {
        if (next_picture) {
          picture = detail::ConvertRecordingFrame(*next_picture->ReadBitmap(options.region));
          next_picture.reset();
        }
        picture.pts = {video_start, video_timescale};
        picture.duration = MediaTimestamp{std::min(video_next, elapsed) - video_start, video_timescale};
        if (Require(video.TrySubmit(picture), RecordingErrorCode::EncodingFailed) == SubmitStatus::Accepted) {
          ++video_index;
          progress = true;
        }
      } else if (!video_sealed && end) {
        Require(video.Finish(), RecordingErrorCode::EncodingFailed);
        video_sealed = true;
        progress = true;
      }

      if (!audio_sealed) {
        pcm.Poll();
        const auto audio_ready_time = std::min(end.value_or(now), now - audio_buffer_delay);
        const auto available = duration_cast<microseconds>(audio_ready_time - origin).count() *
            recording_sample_rate / video_timescale;
        const auto due = available - audio_index;
        const bool final_pcm = end && audio_ready_time == *end;
        if (due >= 480 || (due > 0 && final_pcm)) {
          const auto count = static_cast<std::uint32_t>(std::min<std::int64_t>(due, 480));
          auto samples = std::make_shared<std::vector<std::int16_t>>(pcm.Mix(origin, audio_index, count));
          const AudioFrame block{recording_audio_format, {audio_index, recording_sample_rate}, count,
              {BufferReference(std::as_bytes(std::span(*samples)), samples)}};
          if (Require(audio->TrySubmit(block), RecordingErrorCode::EncodingFailed) == SubmitStatus::Accepted) {
            audio_index += count;
            progress = true;
          }
        } else if (final_pcm && due <= 0) {
          Require(audio->Finish(), RecordingErrorCode::EncodingFailed);
          audio_sealed = true;
          progress = true;
        }
      }
      Publish(end ? RecordingPhase::Finalizing : RecordingPhase::Recording, muxer.duration);
      if (progress) last_progress = now;
      if (now - last_progress > 8s || (!end && elapsed - video_start > 2'000'000)) {
        throw RecordingError{RecordingErrorCode::EncodingFailed, "The recorder could not keep up with the media timeline."};
      }
      if (!progress) std::this_thread::sleep_for(2ms);
    }
    return {muxer.duration, reason};
  }

  const std::shared_ptr<DesktopCaptureSession> capture;
  mutable std::mutex mutex;
  RecordingStatus status;
  std::optional<CaptureTime> cutoff;
  std::uint64_t generation = 0;
  bool closed = false;
};

std::vector<SystemAudioScope> QuerySystemAudioScopes(const DesktopCaptureSession& capture) {
  if (capture.GetStatus().state == CaptureSessionState::Capturing && detail::SupportsDefaultOutputAudio()) {
    return {SystemAudioScope::DefaultOutputDevice};
  }
  return {};
}

DesktopRecorder::DesktopRecorder(std::shared_ptr<DesktopCaptureSession> capture)
    : impl_(std::make_shared<Impl>(std::move(capture))) {}

DesktopRecorder::~DesktopRecorder() {
  {
    std::scoped_lock lock(impl_->mutex);
    impl_->closed = true;
  }
  impl_->RequestStop();
}

Task<RecordingResult<RecordingSummary>> DesktopRecorder::RecordAsync(File destination, RecordingOptions options) {
  return AwaitCallback<RecordingResult<RecordingSummary>>(
      [impl = impl_, destination = std::move(destination), options = std::move(options)](auto complete) mutable
          -> std::function<void()> {
    using Result = RecordingResult<RecordingSummary>;
    auto initial = impl->capture ? impl->capture->LatestFrame() : std::nullopt;
    if (!initial || impl->capture->GetStatus().state != CaptureSessionState::Capturing) {
      complete.Complete(Result::Failure({RecordingErrorCode::NotReady, "Start desktop capture before recording."}));
      return {};
    }
    if (options.frame_rate < 1 || options.frame_rate > 60) {
      complete.Complete(Result::Failure({RecordingErrorCode::InvalidArgument, "Choose a frame rate from 1 to 60."}));
      return {};
    }
    if (options.system_audio && options.system_audio != SystemAudioScope::DefaultOutputDevice) {
      complete.Complete(Result::Failure({RecordingErrorCode::Unsupported, "Audio scoped to this source is unavailable."}));
      return {};
    }
    std::optional<RecordingError> rejected;
    std::uint64_t generation = 0;
    {
      std::scoped_lock lock(impl->mutex);
      if (impl->closed) {
        rejected = RecordingError{RecordingErrorCode::NotReady, "The desktop recorder has closed."};
      } else if (impl->status.phase != RecordingPhase::Idle) {
        rejected = RecordingError{RecordingErrorCode::Busy, "A desktop recording is already in progress."};
      } else {
        impl->status = {RecordingPhase::Starting, {}};
        impl->cutoff.reset();
        generation = ++impl->generation;
      }
    }
    if (rejected) {
      complete.Complete(Result::Failure(std::move(*rejected)));
      return {};
    }
    try {
      std::optional<audio::AudioReader> microphone;
      if (options.microphone) {
        auto reader = options.microphone->OpenReader();
        if (!reader.Succeeded()) throw MicrophoneError(reader.Error());
        microphone.emplace(std::move(reader).Value());
        options.microphone.reset();
      }
      // Keep the worker alive through finalization when its calling task or recorder is released.
      std::thread([impl, destination = std::move(destination), options = std::move(options),
                   microphone = std::move(microphone), initial = std::move(*initial), complete]() mutable {
        const auto result = [&]() -> Result {
          try {
            return Result::Success(impl->Run(std::move(destination), options, std::move(microphone), initial));
          } catch (const RecordingError& error) {
            return Result::Failure(error);
          } catch (const std::exception& error) {
            return Result::Failure({RecordingErrorCode::EncodingFailed, error.what()});
          }
        }();
        impl->Publish(RecordingPhase::Idle, result.Succeeded() ? result.Value().duration : microseconds{});
        complete.Complete(result);
      }).detach();
      return [impl, generation] { impl->RequestStop(generation); };
    } catch (const RecordingError& error) {
      impl->Publish(RecordingPhase::Idle);
      complete.Complete(Result::Failure(error));
    } catch (const std::exception& error) {
      impl->Publish(RecordingPhase::Idle);
      complete.Complete(Result::Failure({RecordingErrorCode::NotReady, error.what()}));
    }
    return {};
  });
}

void DesktopRecorder::RequestStop() { impl_->RequestStop(); }

RecordingStatus DesktopRecorder::GetStatus() const {
  std::scoped_lock lock(impl_->mutex);
  return impl_->status;
}

} // namespace huxerui::desktop_capture
