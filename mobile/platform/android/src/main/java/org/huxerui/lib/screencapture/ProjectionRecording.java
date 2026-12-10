package org.huxerui.lib.screencapture;

import android.content.Context;
import android.graphics.Point;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.media.MediaMuxer;
import android.media.MediaRecorder;
import android.media.projection.MediaProjection;
import android.os.Build;
import android.os.Handler;
import android.os.SystemClock;
import android.view.Surface;
import android.view.WindowManager;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;

/** Encodes a fixed-size projection surface and the requested audio inputs on one worker. */
final class ProjectionRecording implements AutoCloseable {
    private static final int FRAME_RATE = 30;
    private static final int SAMPLE_RATE = 48_000;
    private static final int AUDIO_BLOCK = SAMPLE_RATE / 100;
    private static final long FRAME_DURATION_US = 1_000_000L / FRAME_RATE;
    private static final long STALL_MS = 8_000;

    static final class Failure extends Exception {
        final String code;
        Failure(String code, String message) {
            super(message);
            this.code = code;
        }
    }

    private final Context context;
    private final ProjectionService.Job job;
    private final MediaProjection projection;
    private final Handler main;
    private final MediaProjection.Callback projectionCallback;
    private final MediaCodec.BufferInfo output = new MediaCodec.BufferInfo();
    private final Track video = new Track();
    private final Track audio = new Track();
    private final boolean hasAudio;
    private final short[] micSamples = new short[AUDIO_BLOCK];
    private final short[] playbackSamples = new short[AUDIO_BLOCK];
    private AudioRecord microphone;
    private AudioRecord playback;
    private VirtualDisplay display;
    private Surface surface;
    private MediaMuxer muxer;
    private boolean ownsDestination;
    private boolean muxerStarted;
    private boolean finalized;
    private long firstVideoUs = -1;
    private long firstVideoClockUs;
    private long durationUs;
    private long reportedUs = -250_000;
    private long audioFrames;
    private int micCount;
    private int playbackCount;

    ProjectionRecording(Context context, ProjectionService.Job job, MediaProjection projection, Handler main) {
        this.context = context;
        this.job = job;
        this.projection = projection;
        this.main = main;
        hasAudio = job.microphone || job.playback;
        projectionCallback = new MediaProjection.Callback() {
            @Override public void onStop() { job.requestStop("system"); }
        };
    }

    long run() throws Exception {
        if (job.stop.get() != null) throw new Failure("cancelled", "Screen recording was cancelled before capture.");
        openOutput();
        configure();
        long lastProgress = SystemClock.elapsedRealtime();
        long cutoffUs = 0;
        boolean stopping = false;
        while (!video.ended || (hasAudio && !audio.ended)) {
            boolean progress = drain(video);
            if (hasAudio) progress |= drain(audio);
            if (!stopping && job.stop.get() != null) {
                if (firstVideoUs < 0 && job.stop.get().equals("requested")) {
                    throw new Failure("cancelled", "Screen recording was stopped before the first video frame.");
                }
                main.post(job.listener::finalizing);
                cutoffUs = SystemClock.elapsedRealtimeNanos() / 1_000 - firstVideoClockUs;
                display.release();
                display = null;
                video.encoder.signalEndOfInputStream();
                stopping = true;
                progress = true;
            }
            if (hasAudio && !audio.inputEnded) progress |= submitAudio(stopping);
            if (!stopping && durationUs > 0) {
                long elapsedUs = SystemClock.elapsedRealtimeNanos() / 1_000 - firstVideoClockUs;
                long timelineUs = Math.max(durationUs, elapsedUs);
                if (timelineUs - reportedUs >= 250_000) {
                    main.post(() -> job.listener.progress(timelineUs));
                    reportedUs = timelineUs;
                }
            }
            if (progress) lastProgress = SystemClock.elapsedRealtime();
            else Thread.sleep(2);
            // A static source can leave the surface idle until a change or stop. Bound startup and draining.
            if ((stopping || !muxerStarted) && SystemClock.elapsedRealtime() - lastProgress > STALL_MS) {
                throw new Failure("capture", "The Android encoders did not produce output in time.");
            }
        }
        try {
            if (!muxerStarted || durationUs == 0) throw new Failure("capture", "No screen frames were recorded.");
            durationUs = Math.max(durationUs, cutoffUs);
            // An empty end sample holds the last picture until the stop time, even for a static screen.
            output.set(0, 0, durationUs, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
            muxer.writeSampleData(video.index, ByteBuffer.allocateDirect(1), output);
            muxer.stop();
            finalized = true;
        } catch (IllegalStateException error) {
            throw new Failure("output", "Cannot finalize the MP4 file.");
        }
        return durationUs;
    }

    private void openOutput() throws Failure {
        try {
            ownsDestination = job.destination.createNewFile();
            if (!ownsDestination) throw new Failure("output", "The recording destination already exists.");
            muxer = new MediaMuxer(job.destination.getAbsolutePath(), MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4);
        } catch (IOException | RuntimeException error) {
            throw new Failure("output", "Cannot open the MP4 destination.");
        }
    }

    private void configure() throws Exception {
        WindowManager window = context.getSystemService(WindowManager.class);
        Point size = new Point();
        if (Build.VERSION.SDK_INT >= 30) {
            Rect bounds = window.getMaximumWindowMetrics().getBounds();
            size.set(bounds.width(), bounds.height());
        } else {
            window.getDefaultDisplay().getRealSize(size);
        }
        double scale = Math.min(1.0, 1920.0 / Math.max(size.x, size.y));
        int width = Math.max(2, ((int) (size.x * scale)) & ~1);
        int height = Math.max(2, ((int) (size.y * scale)) & ~1);
        MediaFormat videoFormat = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height);
        videoFormat.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        videoFormat.setInteger(MediaFormat.KEY_BIT_RATE, 6_000_000);
        videoFormat.setInteger(MediaFormat.KEY_FRAME_RATE, FRAME_RATE);
        videoFormat.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2);
        videoFormat.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
        video.encoder = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC);
        video.encoder.configure(videoFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        surface = video.encoder.createInputSurface();
        video.encoder.start();
        video.started = true;

        if (hasAudio) {
            MediaFormat audioFormat = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, SAMPLE_RATE, 1);
            audioFormat.setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC);
            audioFormat.setInteger(MediaFormat.KEY_BIT_RATE, 128_000);
            audio.encoder = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC);
            audio.encoder.configure(audioFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            audio.encoder.start();
            audio.started = true;
            if (job.microphone) {
                microphone = input(false);
                microphone.startRecording();
                if (microphone.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) {
                    throw new Failure("capture", "Cannot start the microphone input.");
                }
            }
            if (job.playback) {
                playback = input(true);
                playback.startRecording();
                if (playback.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) {
                    throw new Failure("capture", "Cannot start the playback audio input.");
                }
            }
        }
        projection.registerCallback(projectionCallback, main);
        int density = context.getResources().getDisplayMetrics().densityDpi;
        // Android scales the selected content into the encoder surface. Keep that surface fixed so rotation
        // and app-window resize do not change the MP4 sample description.
        display = projection.createVirtualDisplay("HuxerUI screen recording", width, height, density,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, surface, null, null);
        if (display == null) throw new Failure("capture", "Cannot create the screen projection surface.");
    }

    private AudioRecord input(boolean isPlayback) throws Failure {
        AudioFormat format = new AudioFormat.Builder().setSampleRate(SAMPLE_RATE)
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).setChannelMask(AudioFormat.CHANNEL_IN_MONO).build();
        int minimum = AudioRecord.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT);
        AudioRecord.Builder builder = new AudioRecord.Builder().setAudioFormat(format)
                .setBufferSizeInBytes(Math.max(minimum, AUDIO_BLOCK * 2 * 8));
        if (isPlayback) {
            AudioPlaybackCaptureConfiguration configuration = new AudioPlaybackCaptureConfiguration.Builder(projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                    .build();
            builder.setAudioPlaybackCaptureConfig(configuration);
        } else {
            builder.setAudioSource(MediaRecorder.AudioSource.MIC);
        }
        AudioRecord input = builder.build();
        if (input.getState() == AudioRecord.STATE_INITIALIZED) return input;
        input.release();
        throw new Failure("capture", "Cannot configure the requested Android audio input.");
    }

    private int read(AudioRecord source, short[] samples, int count) throws Failure {
        if (source == null || count == samples.length) return count;
        int read = source.read(samples, count, samples.length - count, AudioRecord.READ_NON_BLOCKING);
        if (read < 0) throw new Failure("capture", "An Android audio input stopped producing PCM.");
        return count + read;
    }

    private boolean submitAudio(boolean stopping) throws Failure {
        if (!stopping) {
            micCount = read(microphone, micSamples, micCount);
            playbackCount = read(playback, playbackSamples, playbackCount);
            if (firstVideoUs < 0) {
                micCount = playbackCount = 0;
                return false;
            }
            if ((microphone != null && micCount < AUDIO_BLOCK) || (playback != null && playbackCount < AUDIO_BLOCK)) {
                return false;
            }
        }
        int buffer = audio.encoder.dequeueInputBuffer(0);
        if (buffer < 0) return false;
        long pts = audioFrames * 1_000_000L / SAMPLE_RATE;
        if (stopping) {
            audio.encoder.queueInputBuffer(buffer, 0, 0, pts, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
            audio.inputEnded = true;
            return true;
        }
        ByteBuffer pcm = audio.encoder.getInputBuffer(buffer);
        pcm.clear();
        pcm.order(ByteOrder.nativeOrder());
        if (pcm.remaining() < AUDIO_BLOCK * 2) throw new Failure("capture", "The AAC input buffer is too small.");
        // Both inputs are sampled at 48 kHz. Saturation keeps summed microphone and playback in S16 range.
        for (int i = 0; i < AUDIO_BLOCK; ++i) {
            int value = (microphone == null ? 0 : micSamples[i]) + (playback == null ? 0 : playbackSamples[i]);
            pcm.putShort((short) Math.max(Short.MIN_VALUE, Math.min(Short.MAX_VALUE, value)));
        }
        audio.encoder.queueInputBuffer(buffer, 0, AUDIO_BLOCK * 2, pts, 0);
        audioFrames += AUDIO_BLOCK;
        micCount = playbackCount = 0;
        return true;
    }

    private boolean drain(Track track) throws Failure {
        if (track.ended) return false;
        int index = track.encoder.dequeueOutputBuffer(output, 0);
        if (index == MediaCodec.INFO_TRY_AGAIN_LATER) return false;
        if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
            try {
                track.index = muxer.addTrack(track.encoder.getOutputFormat());
                if (!muxerStarted && video.index >= 0 && (!hasAudio || audio.index >= 0)) {
                    muxer.start();
                    muxerStarted = true;
                    flush(video);
                    flush(audio);
                }
            } catch (RuntimeException error) {
                throw new Failure("output", "Cannot configure the MP4 tracks.");
            }
        } else if (index >= 0) {
            try {
                if (output.size > 0 && (output.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                    if (track == video) {
                        if (firstVideoUs < 0) {
                            firstVideoUs = output.presentationTimeUs;
                            firstVideoClockUs = SystemClock.elapsedRealtimeNanos() / 1_000;
                        }
                        output.presentationTimeUs = Math.max(0, output.presentationTimeUs - firstVideoUs);
                    }
                    ByteBuffer bytes = track.encoder.getOutputBuffer(index);
                    if (muxerStarted) {
                        write(track, bytes, output);
                    } else {
                        track.keep(bytes, output);
                    }
                }
                track.ended = (output.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
            } finally {
                track.encoder.releaseOutputBuffer(index, false);
            }
        }
        return true;
    }

    private void flush(Track track) throws Failure {
        while (!track.waiting.isEmpty()) {
            Sample sample = track.waiting.removeFirst();
            write(track, sample.data, sample.info);
        }
        track.waitingBytes = 0;
    }

    private void write(Track track, ByteBuffer data, MediaCodec.BufferInfo info) throws Failure {
        try {
            muxer.writeSampleData(track.index, data, info);
        } catch (RuntimeException error) {
            throw new Failure("output", "Cannot write a sample to the MP4 file.");
        }
        if (track != video) return;
        durationUs = Math.max(durationUs, info.presentationTimeUs + FRAME_DURATION_US);
    }

    private static final class Sample {
        final ByteBuffer data;
        final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();

        Sample(ByteBuffer bytes, MediaCodec.BufferInfo original) {
            ByteBuffer view = bytes.duplicate();
            view.position(original.offset);
            view.limit(original.offset + original.size);
            data = ByteBuffer.allocateDirect(original.size);
            data.put(view).flip();
            info.set(0, original.size, original.presentationTimeUs, original.flags);
        }
    }

    private static final class Track {
        MediaCodec encoder;
        int index = -1;
        boolean started;
        boolean inputEnded;
        boolean ended;
        int waitingBytes;
        final ArrayDeque<Sample> waiting = new ArrayDeque<>();

        void keep(ByteBuffer data, MediaCodec.BufferInfo info) throws Failure {
            if (waitingBytes + (long) info.size > 8 * 1024 * 1024) {
                throw new Failure("capture", "The Android encoders did not establish both output tracks in time.");
            }
            waiting.addLast(new Sample(data, info));
            waitingBytes += info.size;
        }

        void close() {
            waiting.clear();
            if (encoder == null) return;
            if (started) release(encoder::stop);
            release(encoder::release);
        }
    }

    private static void release(Runnable action) {
        try {
            action.run();
        } catch (RuntimeException ignored) {
            // The platform may have invalidated the input before cleanup. Release the remaining resources.
        }
    }

    @Override public void close() {
        if (display != null) release(display::release);
        release(() -> projection.unregisterCallback(projectionCallback));
        release(projection::stop);
        if (microphone != null) release(microphone::release);
        if (playback != null) release(playback::release);
        video.close();
        audio.close();
        if (surface != null) release(surface::release);
        if (muxer != null) release(muxer::release);
        if (ownsDestination && !finalized) job.destination.delete();
    }
}
