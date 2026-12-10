package org.huxerui.lib.screencapture;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionManager;
import android.os.Build;

import org.huxerui.HuxerUIActivityResultLauncher;
import org.huxerui.HuxerUIPlatformChannel;
import org.huxerui.HuxerUIPlatformModule;
import org.huxerui.HuxerUIView;
import org.huxerui.PlatformPayload;

import java.io.File;
import java.util.HashMap;
import java.util.Map;

/** Presents MediaProjection consent through the originating window and keeps recording work in a service. */
public final class MobileRecordingModule implements HuxerUIPlatformModule {
    private static final String ERROR = "screen-capture/";

    public static final class Factory implements WindowFactory {
        @Override public HuxerUIPlatformModule create(HuxerUIView window, PlatformPayload options,
                                                       HuxerUIPlatformChannel.Events events) {
            return new MobileRecordingModule(window, events);
        }
    }

    private final Context context;
    private final HuxerUIActivityResultLauncher launcher;
    private final HuxerUIPlatformChannel.Events events;
    private HuxerUIPlatformChannel.Cancellation picker;
    private HuxerUIPlatformChannel.Result completion;
    private ProjectionService.Job recording;

    private MobileRecordingModule(HuxerUIView window, HuxerUIPlatformChannel.Events events) {
        context = window.getContext().getApplicationContext();
        launcher = window.getActivityResultLauncher();
        this.events = events;
    }

    @Override public HuxerUIPlatformChannel.Cancellation invoke(String method, PlatformPayload arguments,
                                                                 HuxerUIPlatformChannel.Result result) {
        if (method.equals("stop")) {
            stop();
            result.complete(PlatformPayload.nullValue());
            return null;
        }
        if (!method.equals("record") || Build.VERSION.SDK_INT < 29) {
            result.fail(ERROR + "unsupported", "Mobile recording requires Android 10 or later.",
                        PlatformPayload.nullValue());
            return null;
        }
        if (completion != null) {
            result.fail(ERROR + "busy", "A mobile recording is already in progress.", PlatformPayload.nullValue());
            return null;
        }
        completion = result;
        boolean microphone = arguments.requireField("microphone").requireBoolean();
        boolean playback = arguments.requireField("playbackAudio").requireBoolean();
        File destination = new File(arguments.requireField("path").requireString());
        if ((microphone || playback) && context.checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            finish("permission", "Allow audio recording before requesting a recording with audio.");
            return null;
        }
        MediaProjectionManager manager = context.getSystemService(MediaProjectionManager.class);
        if (manager == null || launcher == null) {
            finish("not-ready", "The Android screen recording picker is unavailable.");
            return null;
        }
        picker = launcher.launch(manager.createScreenCaptureIntent(), new HuxerUIActivityResultLauncher.Callback() {
            @Override public void onResult(int code, Intent data) {
                picker = null;
                if (completion == null) return;
                if (code != Activity.RESULT_OK || data == null) {
                    finish("cancelled", "Screen recording authorization was cancelled.");
                    return;
                }
                events.emit("starting");
                recording = new ProjectionService.Job(data, destination, microphone, playback,
                        new ProjectionService.Listener() {
                    @Override public void progress(long durationUs) {
                        events.emit("recorded-duration", PlatformPayload.int64(durationUs));
                    }
                    @Override public void finalizing() { events.emit("finalizing"); }
                    @Override public void completed(long durationUs, String reason) {
                        Map<String, PlatformPayload> summary = new HashMap<>();
                        summary.put("durationUs", PlatformPayload.int64(durationUs));
                        summary.put("reason", PlatformPayload.string(reason));
                        HuxerUIPlatformChannel.Result response = completion;
                        recording = null;
                        completion = null;
                        if (response != null) response.complete(PlatformPayload.object(summary));
                    }
                    @Override public void failed(String code, String message) { finish(code, message); }
                });
                try {
                    if (!ProjectionService.start(context, recording)) {
                        finish("busy", "A mobile recording is already in progress.");
                    }
                } catch (SecurityException error) {
                    finish("permission", "Android denied the screen recording service.");
                } catch (RuntimeException error) {
                    finish("not-ready", "Cannot start screen recording while the app is inactive.");
                }
            }

            @Override public void onFailure(RuntimeException error) {
                picker = null;
                finish("not-ready", "Cannot present the Android screen recording picker.");
            }
        });
        return this::stop;
    }

    private void stop() {
        if (picker != null) {
            picker.cancel();
            picker = null;
            finish("cancelled", "Screen recording authorization was cancelled.");
        } else if (recording != null) {
            recording.requestStop("requested");
        }
    }

    private void finish(String code, String message) {
        HuxerUIPlatformChannel.Result response = completion;
        recording = null;
        completion = null;
        if (response != null) response.fail(ERROR + code, message, PlatformPayload.nullValue());
    }

    @Override public void dispose() {
        stop();
        events.close();
    }
}
