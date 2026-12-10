#include "mobile_recording_internal.h"

#import <AVFoundation/AVFoundation.h>
#import <ReplayKit/ReplayKit.h>

#if defined(HUXERUI_MOBILE_SCREEN_CAPTURE_KIT) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 270000
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#define HUXERUI_IOS_SCREEN_CAPTURE_KIT 1
#endif

#include <algorithm>
#include <atomic>

namespace {

using namespace huxerui::mobile_capture;
using huxerui::mobile_capture::detail::RecordingOperation;
using Result = RecordingResult<RecordingSummary>;
using Duration = std::chrono::microseconds;

std::string ErrorMessage(NSError* error, const char* fallback) {
  const char* description = error.localizedDescription.UTF8String;
  return description ? description : fallback;
}

Duration Microseconds(CMTime value) {
  if (!CMTIME_IS_NUMERIC(value)) return {};
  return Duration(CMTimeConvertScale(value, 1'000'000, kCMTimeRoundingMethod_Default).value);
}

} // namespace

@interface HUXMobileRecording : NSObject {
@protected
  std::shared_ptr<RecordingOperation> operation_;
  RecordingOptions options_;
  NSURL* destination_;
  NSURL* temporary_;
  BOOL completed_;
}
- (instancetype)initWithOperation:(std::shared_ptr<RecordingOperation>)operation
                      destination:(NSURL*)destination options:(RecordingOptions)options;
- (void)authorize;
- (void)begin;
- (void)requestStop;
- (void)fail:(RecordingErrorCode)code error:(NSError*)error message:(const char*)message;
- (void)publish:(Duration)duration reason:(RecordingEndReason)reason;
- (void)cleanup;
@end

@implementation HUXMobileRecording

- (instancetype)initWithOperation:(std::shared_ptr<RecordingOperation>)operation
                      destination:(NSURL*)destination options:(RecordingOptions)options {
  self = [super init];
  if (self) {
    operation_ = std::move(operation);
    options_ = options;
    destination_ = destination;
    NSString* filename = [NSString stringWithFormat:@".huxerui-%@.mp4", NSUUID.UUID.UUIDString];
    temporary_ = [destination.URLByDeletingLastPathComponent URLByAppendingPathComponent:filename];
  }
  return self;
}

- (void)authorize {
  if (!options_.microphone) {
    [self begin];
    return;
  }
  if (![NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"]) {
    [self fail:RecordingErrorCode::PermissionDenied error:nil message:"The app needs a microphone usage description."];
    return;
  }
  const auto permission = ^(BOOL granted) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->completed_) return;
      if (granted) [self begin];
      else [self fail:RecordingErrorCode::PermissionDenied error:nil message:"Microphone access was denied."];
    });
  };
  if (@available(iOS 17.0, *)) {
    [AVAudioApplication requestRecordPermissionWithCompletionHandler:permission];
  } else {
    [AVAudioSession.sharedInstance requestRecordPermission:permission];
  }
}

- (void)begin {}

- (void)requestStop {
  [self fail:RecordingErrorCode::Cancelled error:nil message:"Screen recording was cancelled before capture."];
}

- (void)cleanup {}

- (void)fail:(RecordingErrorCode)code error:(NSError*)error message:(const char*)message {
  if (completed_) return;
  completed_ = YES;
  [self cleanup];
  [NSFileManager.defaultManager removeItemAtURL:temporary_ error:nullptr];
  operation_->Finish(Result::Failure({code, ErrorMessage(error, message)}));
}

- (void)publish:(Duration)duration reason:(RecordingEndReason)reason {
  if (completed_) return;
  NSError* error = nil;
  if (duration <= Duration{}) {
    [self fail:RecordingErrorCode::CaptureFailed error:nil message:"No screen frames were recorded."];
    return;
  }
  // The staged file lives beside its destination. A move publishes only the completed MP4 and refuses overwrite.
  if (![NSFileManager.defaultManager moveItemAtURL:temporary_ toURL:destination_ error:&error]) {
    [self fail:RecordingErrorCode::OutputFailed error:error message:"Cannot publish the MP4 file."];
    return;
  }
  completed_ = YES;
  [self cleanup];
  operation_->Finish(Result::Success({duration, reason}));
}

@end

@interface HUXReplayRecording : HUXMobileRecording {
  dispatch_queue_t writer_queue_;
  AVAssetWriter* writer_;
  AVAssetWriterInput* video_;
  AVAssetWriterInput* application_audio_;
  AVAssetWriterInput* microphone_;
  CMVideoDimensions dimensions_;
  CMTime first_pts_;
  Duration duration_;
  Duration reported_;
  std::atomic<unsigned> queued_;
  BOOL starting_;
  BOOL stopping_;
  BOOL writer_stopping_;
}
- (void)writeSample:(CMSampleBufferRef)sample type:(RPSampleBufferType)type;
- (void)stopWithReason:(RecordingEndReason)reason;
@end

@implementation HUXReplayRecording

- (void)begin {
  if (!RPScreenRecorder.sharedRecorder.available) {
    [self fail:RecordingErrorCode::NotReady error:nil message:"ReplayKit is unavailable."];
    return;
  }
  writer_queue_ = dispatch_queue_create("org.huxerui.mobile-recording.replaykit", DISPATCH_QUEUE_SERIAL);
  first_pts_ = kCMTimeInvalid;
  queued_.store(0);
  operation_->Update(RecordingPhase::Starting);
  starting_ = YES;
  RPScreenRecorder* recorder = RPScreenRecorder.sharedRecorder;
  recorder.microphoneEnabled = options_.microphone;
  __weak HUXReplayRecording* weak = self;
  [recorder startCaptureWithHandler:^(CMSampleBufferRef sample, RPSampleBufferType type, NSError* error) {
    HUXReplayRecording* recording = weak;
    if (!recording) return;
    if (error) {
      dispatch_async(dispatch_get_main_queue(), ^{ [recording stopWithReason:RecordingEndReason::SystemStopped]; });
      return;
    }
    if (!sample || recording->queued_.fetch_add(1) >= 16) {
      if (sample) recording->queued_.fetch_sub(1);
      return;
    }
    CFRetain(sample);
    dispatch_async(recording->writer_queue_, ^{
      [recording writeSample:sample type:type];
      CFRelease(sample);
      recording->queued_.fetch_sub(1);
    });
  } completionHandler:^(NSError* error) {
    dispatch_async(dispatch_get_main_queue(), ^{
      HUXReplayRecording* recording = weak;
      if (!recording || recording->completed_) return;
      recording->starting_ = NO;
      if (error) {
        const bool cancelled = recording->stopping_ ||
            ([error.domain isEqualToString:RPRecordingErrorDomain] && error.code == RPRecordingErrorUserDeclined);
        [recording fail:(cancelled ? RecordingErrorCode::Cancelled : RecordingErrorCode::CaptureFailed)
                  error:error message:"ReplayKit could not start capture."];
      } else if (recording->stopping_) {
        recording->stopping_ = NO;
        [recording stopWithReason:RecordingEndReason::StopRequested];
      }
    });
  }];
}

- (AVAssetWriterInput*)makeAudioWithChannels:(NSInteger)channels {
  AVAssetWriterInput* input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio
      outputSettings:@{AVFormatIDKey: @(kAudioFormatMPEG4AAC), AVSampleRateKey: @48000,
                       AVNumberOfChannelsKey: @(channels), AVEncoderBitRateKey: @128000}];
  input.expectsMediaDataInRealTime = YES;
  return input;
}

- (BOOL)openWriterForSample:(CMSampleBufferRef)sample error:(NSError**)error {
  dimensions_ = CMVideoFormatDescriptionGetDimensions(CMSampleBufferGetFormatDescription(sample));
  if (dimensions_.width <= 0 || dimensions_.height <= 0) return NO;
  writer_ = [[AVAssetWriter alloc] initWithURL:temporary_ fileType:AVFileTypeMPEG4 error:error];
  if (!writer_) return NO;
  video_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
      outputSettings:@{AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey: @(dimensions_.width),
                       AVVideoHeightKey: @(dimensions_.height)}];
  video_.expectsMediaDataInRealTime = YES;
  if (![writer_ canAddInput:video_]) return NO;
  [writer_ addInput:video_];
  if (options_.playback_audio) {
    application_audio_ = [self makeAudioWithChannels:2];
    if (![writer_ canAddInput:application_audio_]) return NO;
    [writer_ addInput:application_audio_];
  }
  if (options_.microphone) {
    microphone_ = [self makeAudioWithChannels:1];
    if (![writer_ canAddInput:microphone_]) return NO;
    [writer_ addInput:microphone_];
  }
  if (![writer_ startWriting]) {
    if (error) *error = writer_.error;
    return NO;
  }
  first_pts_ = CMSampleBufferGetPresentationTimeStamp(sample);
  [writer_ startSessionAtSourceTime:first_pts_];
  return YES;
}

- (void)writeSample:(CMSampleBufferRef)sample type:(RPSampleBufferType)type {
  if (writer_stopping_ || !CMSampleBufferDataIsReady(sample)) return;
  const auto pts = CMSampleBufferGetPresentationTimeStamp(sample);
  if (!CMTIME_IS_NUMERIC(pts)) return;
  if (!writer_) {
    if (type != RPSampleBufferTypeVideo) return;
    NSError* error = nil;
    if (![self openWriterForSample:sample error:&error]) {
      writer_stopping_ = YES;
      [writer_ cancelWriting];
      dispatch_async(dispatch_get_main_queue(), ^{
        [RPScreenRecorder.sharedRecorder stopCaptureWithHandler:nil];
        [self fail:RecordingErrorCode::OutputFailed error:error message:"Cannot open the ReplayKit MP4 writer."];
      });
      return;
    }
  }
  if (CMTimeCompare(pts, first_pts_) < 0) return;

  AVAssetWriterInput* input = nil;
  switch (type) {
    case RPSampleBufferTypeVideo: {
      const auto size = CMVideoFormatDescriptionGetDimensions(CMSampleBufferGetFormatDescription(sample));
      if (size.width != dimensions_.width || size.height != dimensions_.height) {
        writer_stopping_ = YES;
        dispatch_async(dispatch_get_main_queue(), ^{ [self stopWithReason:RecordingEndReason::SourceGeometryChanged]; });
        return;
      }
      input = video_;
      break;
    }
    case RPSampleBufferTypeAudioApp: input = application_audio_; break;
    case RPSampleBufferTypeAudioMic: input = microphone_; break;
  }
  if (!input.readyForMoreMediaData) return;
  if (![input appendSampleBuffer:sample]) {
    writer_stopping_ = YES;
    NSError* error = writer_.error;
    [writer_ cancelWriting];
    dispatch_async(dispatch_get_main_queue(), ^{
      [RPScreenRecorder.sharedRecorder stopCaptureWithHandler:nil];
      [self fail:RecordingErrorCode::OutputFailed error:error message:"Cannot write a ReplayKit sample to the MP4."];
    });
    return;
  }
  if (type == RPSampleBufferTypeVideo) {
    auto sample_duration = Microseconds(CMSampleBufferGetDuration(sample));
    if (sample_duration <= Duration{}) sample_duration = Duration(33'333);
    duration_ = Microseconds(CMTimeSubtract(pts, first_pts_)) + sample_duration;
    if (reported_ == Duration{} || duration_ - reported_ >= Duration(250'000)) {
      const auto duration = reported_ = duration_;
      dispatch_async(dispatch_get_main_queue(), ^{ self->operation_->Update(RecordingPhase::Recording, duration); });
    }
  }
}

- (void)requestStop {
  if (!writer_queue_) {
    [super requestStop];
    return;
  }
  [self stopWithReason:RecordingEndReason::StopRequested];
}

- (void)stopWithReason:(RecordingEndReason)reason {
  if (completed_ || stopping_) return;
  stopping_ = YES;
  if (starting_) return;
  operation_->Update(RecordingPhase::Finalizing);
  [RPScreenRecorder.sharedRecorder stopCaptureWithHandler:^(NSError*) {
    dispatch_async(self->writer_queue_, ^{
      self->writer_stopping_ = YES;
      if (!self->writer_ || self->duration_ <= Duration{}) {
        [self->writer_ cancelWriting];
        dispatch_async(dispatch_get_main_queue(), ^{
          const auto code = reason == RecordingEndReason::StopRequested ? RecordingErrorCode::Cancelled
                                                                        : RecordingErrorCode::CaptureFailed;
          [self fail:code error:nil message:"ReplayKit stopped before a video frame was written."];
        });
        return;
      }
      [self->video_ markAsFinished];
      [self->application_audio_ markAsFinished];
      [self->microphone_ markAsFinished];
      [self->writer_ finishWritingWithCompletionHandler:^{
        dispatch_async(dispatch_get_main_queue(), ^{
          if (self->writer_.status == AVAssetWriterStatusCompleted) [self publish:self->duration_ reason:reason];
          else [self fail:RecordingErrorCode::OutputFailed error:self->writer_.error
                  message:"Cannot finalize the ReplayKit MP4 file."];
        });
      }];
    });
  }];
}

@end

#if defined(HUXERUI_IOS_SCREEN_CAPTURE_KIT)

API_AVAILABLE(ios(27.0))
@interface HUXScreenCaptureKitRecording : HUXMobileRecording
    <SCContentSharingPickerObserver, SCStreamDelegate, SCRecordingOutputDelegate> {
  SCContentSharingPicker* picker_;
  SCContentSharingPickerConfiguration* original_picker_configuration_;
  SCStream* stream_;
  SCRecordingOutput* output_;
  NSTimer* progress_;
  NSString* audio_category_;
  NSString* audio_mode_;
  AVAudioSessionCategoryOptions audio_options_;
  BOOL picker_was_active_;
  BOOL stop_requested_;
  BOOL recording_started_;
}
@end

@implementation HUXScreenCaptureKitRecording

- (void)begin {
  if (![NSBundle.mainBundle objectForInfoDictionaryKey:@"NSScreenCaptureUsageDescription"]) {
    [self fail:RecordingErrorCode::PermissionDenied error:nil message:"The app needs a screen capture usage description."];
    return;
  }
  picker_ = SCContentSharingPicker.sharedPicker;
  original_picker_configuration_ = picker_.defaultConfiguration;
  picker_was_active_ = picker_.active;
  SCContentSharingPickerConfiguration* config = [SCContentSharingPickerConfiguration new];
  config.showsMicrophoneControl = options_.microphone;
  picker_.defaultConfiguration = config;
  [picker_ addObserver:self];
  picker_.active = YES;
  if (options_.scope == CaptureScope::CurrentApplication) [picker_ presentPickerForCurrentApplication];
  else [picker_ present];
}

- (void)contentSharingPicker:(SCContentSharingPicker*)picker didCancelForStream:(SCStream*)stream {
  if (stream) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!self->stream_) [self fail:RecordingErrorCode::Cancelled error:nil message:"Screen selection was cancelled."];
  });
}

- (void)contentSharingPickerStartDidFailWithError:(NSError*)error {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!self->stream_) [self fail:RecordingErrorCode::NotReady error:error message:"Cannot present the screen picker."];
  });
}

- (void)contentSharingPicker:(SCContentSharingPicker*)picker didUpdateWithFilter:(SCContentFilter*)filter
                   forStream:(SCStream*)stream {
  if (stream) return;
  dispatch_async(dispatch_get_main_queue(), ^{ [self startFilter:filter]; });
}

- (void)startFilter:(SCContentFilter*)filter {
  if (completed_ || stream_) return;
  if (options_.microphone && !filter.microphoneEnabled) {
    [self fail:RecordingErrorCode::PermissionDenied error:nil message:"The microphone was disabled in the screen picker."];
    return;
  }
  operation_->Update(RecordingPhase::Starting);
  NSError* error = nil;
  if (options_.microphone && options_.scope == CaptureScope::SystemSelection) {
    AVAudioSession* session = AVAudioSession.sharedInstance;
    audio_category_ = session.category;
    audio_mode_ = session.mode;
    audio_options_ = session.categoryOptions;
    if (![session setCategory:AVAudioSessionCategoryPlayAndRecord
                       options:AVAudioSessionCategoryOptionMixWithOthers error:&error] ||
        ![session setActive:YES error:&error]) {
      [self fail:RecordingErrorCode::CaptureFailed error:error message:"Cannot activate the screen recording microphone."];
      return;
    }
  }
  SCStreamConfiguration* config = [SCStreamConfiguration new];
  config.capturesAudio = options_.playback_audio;
  config.captureMicrophone = options_.microphone;
  config.minimumFrameInterval = CMTimeMake(1, 30);
  const auto size = filter.contentRect.size;
  const double longest = std::max(size.width, size.height);
  if (longest > 0 && std::min(size.width, size.height) > 0) {
    const double scale = std::min(static_cast<double>(filter.pointPixelScale), 1920.0 / longest);
    config.width = std::max(2, static_cast<int>(size.width * scale) & ~1);
    config.height = std::max(2, static_cast<int>(size.height * scale) & ~1);
  }
  stream_ = [[SCStream alloc] initWithFilter:filter configuration:config delegate:self];
  SCRecordingOutputConfiguration* file = [SCRecordingOutputConfiguration new];
  file.outputURL = temporary_;
  file.outputFileType = AVFileTypeMPEG4;
  file.videoCodecType = AVVideoCodecTypeH264;
  output_ = [[SCRecordingOutput alloc] initWithConfiguration:file delegate:self];
  if (![stream_ addRecordingOutput:output_ error:&error]) {
    [self fail:RecordingErrorCode::OutputFailed error:error message:"Cannot attach the ScreenCaptureKit MP4 output."];
    return;
  }
  [stream_ startCaptureWithCompletionHandler:^(NSError* failure) {
    if (failure) dispatch_async(dispatch_get_main_queue(), ^{
      [self fail:RecordingErrorCode::CaptureFailed error:failure message:"ScreenCaptureKit could not start capture."];
    });
  }];
}

- (void)requestStop {
  if (!stream_) {
    [super requestStop];
    return;
  }
  stop_requested_ = YES;
  if (!recording_started_) return;
  operation_->Update(RecordingPhase::Finalizing, Microseconds(output_.recordedDuration));
  NSError* error = nil;
  if (![stream_ removeRecordingOutput:output_ error:&error]) {
    [self fail:RecordingErrorCode::OutputFailed error:error message:"Cannot stop the ScreenCaptureKit MP4 output."];
  }
}

- (void)recordingOutputDidStartRecording:(SCRecordingOutput*)output {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self->completed_) return;
    self->recording_started_ = YES;
    if (self->stop_requested_) {
      [self requestStop];
      return;
    }
    self->operation_->Update(RecordingPhase::Recording);
    __weak HUXScreenCaptureKitRecording* weak = self;
    self->progress_ = [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(NSTimer*) {
      HUXScreenCaptureKitRecording* recording = weak;
      if (recording) recording->operation_->Update(RecordingPhase::Recording,
          Microseconds(recording->output_.recordedDuration));
    }];
  });
}

- (void)recordingOutputDidFinishRecording:(SCRecordingOutput*)output {
  dispatch_async(dispatch_get_main_queue(), ^{
    const auto reason = self->stop_requested_ ? RecordingEndReason::StopRequested : RecordingEndReason::SystemStopped;
    [self publish:Microseconds(output.recordedDuration) reason:reason];
  });
}

- (void)recordingOutput:(SCRecordingOutput*)output didFailWithError:(NSError*)error {
  dispatch_async(dispatch_get_main_queue(), ^{
    [self fail:RecordingErrorCode::OutputFailed error:error message:"The ScreenCaptureKit MP4 output failed."];
  });
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!self->recording_started_) {
      [self fail:RecordingErrorCode::CaptureFailed error:error message:"ScreenCaptureKit stopped before recording."];
    } else {
      self->operation_->Update(RecordingPhase::Finalizing, Microseconds(self->output_.recordedDuration));
      // The recording output delegate owns file finalization after an operating-system stop.
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (!self->completed_) [self fail:RecordingErrorCode::CaptureFailed error:error
                message:"ScreenCaptureKit stopped before finalizing the file."];
      });
    }
  });
}

- (void)cleanup {
  [progress_ invalidate];
  progress_ = nil;
  [picker_ removeObserver:self];
  if (original_picker_configuration_) picker_.defaultConfiguration = original_picker_configuration_;
  picker_.active = picker_was_active_;
  [stream_ stopCaptureWithCompletionHandler:nil];
  if (audio_category_) {
    [AVAudioSession.sharedInstance setCategory:audio_category_ mode:audio_mode_ options:audio_options_ error:nullptr];
  }
}

@end

#endif

namespace huxerui::mobile_capture {

RecordingCapabilities QueryRecordingCapabilities(CaptureScope scope) {
#if defined(HUXERUI_IOS_SCREEN_CAPTURE_KIT)
  if (@available(iOS 27.0, *)) {
    if (scope == CaptureScope::SystemSelection || scope == CaptureScope::CurrentApplication)
      return {true, true, true};
    return {};
  }
#endif
  if (scope == CaptureScope::CurrentApplication) return {true, true, true};
  return {};
}

void Install(ApplicationContext&) {}

void detail::StartPlatformRecording(const std::shared_ptr<RecordingOperation>& operation,
                                    const WindowHandle&, const File& destination, RecordingOptions options) {
  const auto path = destination.Path();
  NSString* name = [[NSString alloc] initWithBytes:path.data() length:path.size() encoding:NSUTF8StringEncoding];
  if (!name.length) {
    operation->Finish(RecordingResult<RecordingSummary>::Failure(
        {RecordingErrorCode::InvalidArgument, "The recording needs a local file path."}));
    return;
  }
  NSURL* url = [NSURL fileURLWithPath:name];
  HUXMobileRecording* recording = nil;
#if defined(HUXERUI_IOS_SCREEN_CAPTURE_KIT)
  if (@available(iOS 27.0, *))
    recording = [[HUXScreenCaptureKitRecording alloc] initWithOperation:operation destination:url options:options];
#endif
  if (!recording)
    recording = [[HUXReplayRecording alloc] initWithOperation:operation destination:url options:options];
  operation->SetStop([recording] { [recording requestStop]; });
  [recording authorize];
}

} // namespace huxerui::mobile_capture
