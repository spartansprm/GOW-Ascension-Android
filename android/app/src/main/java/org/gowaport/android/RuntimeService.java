package org.gowaport.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.os.Process;

import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/**
 * Runs one recompiled title (the runtime self-test or the game) in the
 * ":runtime" process, through libgowa_jni.so. The process is ended when the
 * title returns: the runtime's global state is built for one boot, and a
 * title that calls sys_process_exit ends the process on its own anyway.
 */
public final class RuntimeService extends Service {
    static final String EXTRA_LIBRARY = "library";
    static final String EXTRA_ARGS = "args";
    static final String EXTRA_ENV = "env";
    static final String EXTRA_LOG = "log";
    static final String EXTRA_WORKDIR = "workdir";

    private static volatile boolean sRunning;

    private static native int nativeRun(String library, String[] args, String[] env,
                                        String logPath, String workDir);

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || sRunning) return START_NOT_STICKY;
        sRunning = true;
        final String library = intent.getStringExtra(EXTRA_LIBRARY);
        final String[] args = intent.getStringArrayExtra(EXTRA_ARGS);
        final String log = intent.getStringExtra(EXTRA_LOG);
        final StringBuilder discNote = new StringBuilder();
        final String[] env = DiscImage.resolveEnv(RuntimeService.this, intent.getStringArrayExtra(EXTRA_ENV), discNote);
        if (discNote.length() > 0) append(log, discNote.toString());
        final String workDir = intent.getStringExtra(EXTRA_WORKDIR);
        Thread t = new Thread(() -> {
            int rc;
            try {
                System.loadLibrary("gowa_jni");
                rc = nativeRun(library, args, env, log, workDir);
            } catch (Throwable e) {
                append(log, "[gowa] launcher failed: " + e + "\n");
                rc = -1000;
            }
            append(log, "[gowa] finished, result " + rc + "\n");
            stopSelf();
            Process.killProcess(Process.myPid());
        }, "gowa-runtime");
        t.start();
        return START_NOT_STICKY;
    }

    private static void append(String path, String text) {
        if (path == null) return;
        try (FileOutputStream out = new FileOutputStream(path, true)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
