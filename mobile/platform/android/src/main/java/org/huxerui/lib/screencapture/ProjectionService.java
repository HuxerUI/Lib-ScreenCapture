package org.huxerui.lib.screencapture;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import java.io.File;
import java.util.concurrent.atomic.AtomicReference;

/** Owns the user-visible foreground lifetime required for MediaProjection. */
public final class ProjectionService extends Service {
    private static final String CHANNEL = "huxerui_screen_recording";
    private static final String STOP = "org.huxerui.lib.screencapture.STOP";
    private static final int NOTIFICATION = 73501;
    private static Job active;
    private final Handler main = new Handler(Looper.getMainLooper());
    private Job job;

    interface Listener {
        void progress(long durationUs);
        void finalizing();
        void completed(long durationUs, String reason);
        void failed(String code, String message);
    }

    static final class Job {
        final Intent consent;
        final File destination;
        final boolean microphone;
        final boolean playback;
        final Listener listener;
        final AtomicReference<String> stop = new AtomicReference<>();

        Job(Intent consent, File destination, boolean microphone, boolean playback, Listener listener) {
            this.consent = consent;
            this.destination = destination;
            this.microphone = microphone;
            this.playback = playback;
            this.listener = listener;
        }

        void requestStop(String reason) { stop.compareAndSet(null, reason); }
    }

    static boolean start(Context context, Job request) {
        if (active != null) return false;
        active = request;
        try {
            context.startForegroundService(new Intent(context, ProjectionService.class));
            return true;
        } catch (RuntimeException error) {
            active = null;
            throw error;
        }
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && STOP.equals(intent.getAction())) {
            if (job != null) job.requestStop("system");
            return START_NOT_STICKY;
        }
        if (job != null) return START_NOT_STICKY;
        job = active;
        if (job == null) {
            stopSelf();
            return START_NOT_STICKY;
        }
        final Job request = job;
        try {
            int type = ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION;
            if (request.microphone && Build.VERSION.SDK_INT >= 30) {
                type |= ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE;
            }
            startForeground(NOTIFICATION, notification(), type);
            if (request.stop.get() != null) {
                finish(request, "cancelled", "Screen recording was cancelled before it started.", 0, "");
            } else {
                MediaProjectionManager manager = getSystemService(MediaProjectionManager.class);
                MediaProjection projection = manager.getMediaProjection(Activity.RESULT_OK, request.consent);
                if (projection == null) {
                    finish(request, "permission", "Android rejected screen recording authorization.", 0, "");
                } else {
                    new Thread(() -> record(request, projection), "HuxerUI screen recording").start();
                }
            }
        } catch (SecurityException error) {
            finish(request, "permission", "Android denied screen or microphone capture.", 0, "");
        } catch (RuntimeException error) {
            finish(request, "capture", "Cannot open the Android screen recording service.", 0, "");
        }
        return START_NOT_STICKY;
    }

    private Notification notification() {
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, "Screen recording",
                NotificationManager.IMPORTANCE_LOW));
        Intent stopIntent = new Intent(this, ProjectionService.class).setAction(STOP);
        PendingIntent stop = PendingIntent.getService(this, 0, stopIntent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        return new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.presence_video_online)
                .setContentTitle("Recording the screen")
                .setOngoing(true)
                .addAction(new Notification.Action.Builder(
                        android.graphics.drawable.Icon.createWithResource(this, android.R.drawable.ic_media_pause),
                        "Stop", stop).build())
                .build();
    }

    private void record(Job request, MediaProjection projection) {
        long duration;
        try (ProjectionRecording recording = new ProjectionRecording(this, request, projection, main)) {
            duration = recording.run();
        } catch (ProjectionRecording.Failure error) {
            main.post(() -> finish(request, error.code, error.getMessage(), 0, ""));
            return;
        } catch (SecurityException error) {
            main.post(() -> finish(request, "permission", "Android denied screen or audio capture.", 0, ""));
            return;
        } catch (Exception error) {
            String message = "Screen recording failed: " + error.getMessage();
            main.post(() -> finish(request, "capture", message, 0, ""));
            return;
        }
        String reason = request.stop.get();
        main.post(() -> finish(request, null, null, duration, reason == null ? "system" : reason));
    }

    private void finish(Job request, String code, String message, long duration, String reason) {
        if (active != request) return;
        active = null;
        job = null;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
        if (code == null) request.listener.completed(duration, reason);
        else request.listener.failed(code, message);
    }

    @Override public void onDestroy() {
        if (job != null) job.requestStop("system");
        super.onDestroy();
    }
}
