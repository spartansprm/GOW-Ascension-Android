package org.gowaport.android;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/**
 * Runs one title (the game, or a renderer test scene) with a picture: a
 * full-screen SurfaceView whose window the Vulkan renderer presents into.
 *
 * Lives in the ":runtime" process, like RuntimeService: the title is started
 * once, on its own thread, and the process ends when it returns (or when the
 * user leaves with Back), because the runtime's global state serves one boot.
 * The window can come and go meanwhile (home button, screen off): the
 * renderer drops its surface on surfaceDestroyed and keeps running.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback {
    static final String EXTRA_LIBRARY = RuntimeService.EXTRA_LIBRARY;
    static final String EXTRA_ARGS = RuntimeService.EXTRA_ARGS;
    static final String EXTRA_ENV = RuntimeService.EXTRA_ENV;
    static final String EXTRA_LOG = RuntimeService.EXTRA_LOG;
    static final String EXTRA_WORKDIR = RuntimeService.EXTRA_WORKDIR;

    static {
        System.loadLibrary("gowa_jni");
    }

    private static native int nativeRun(String library, String[] args, String[] env,
                                        String logPath, String workDir);
    private static native void nativeSetWindow(Object surface, int width, int height);
    private static native int nativeFrames();

    private static volatile boolean sStarted;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private TextView overlay;
    private volatile String result;
    private int lastFrames;
    private long lastTick;

    private final Runnable stats = new Runnable() {
        @Override
        public void run() {
            long now = System.nanoTime();
            int frames = nativeFrames();
            String fps = "";
            if (lastTick != 0) {
                double secs = (now - lastTick) / 1e9;
                fps = String.format(java.util.Locale.ROOT, "  %.1f fps", (frames - lastFrames) / secs);
            }
            lastTick = now;
            lastFrames = frames;
            String r = result;
            overlay.setText(r != null ? r : ("frames " + frames + fps));
            handler.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        root.addView(view, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        overlay = new TextView(this);
        overlay.setTextColor(Color.YELLOW);
        overlay.setTextSize(12);
        overlay.setShadowLayer(2f, 1f, 1f, Color.BLACK);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.START);
        int pad = (int) (8 * getResources().getDisplayMetrics().density);
        overlay.setPadding(pad, pad, pad, pad);
        root.addView(overlay, lp);
        setContentView(root);
        hideSystemBars(root);

        if (!sStarted) {
            sStarted = true;
            startTitle(getIntent());
        }
    }

    private void hideSystemBars(View root) {
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.systemBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            root.setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    private void startTitle(Intent intent) {
        final String library = intent.getStringExtra(EXTRA_LIBRARY);
        final String[] args = intent.getStringArrayExtra(EXTRA_ARGS);
        final String log = intent.getStringExtra(EXTRA_LOG);
        final StringBuilder discNote = new StringBuilder();
        final String[] env = DiscImage.resolveEnv(GameActivity.this, intent.getStringArrayExtra(EXTRA_ENV), discNote);
        if (discNote.length() > 0) append(log, discNote.toString());
        final String workDir = intent.getStringExtra(EXTRA_WORKDIR);
        Thread t = new Thread(() -> {
            int rc;
            try {
                rc = nativeRun(library, args, env, log, workDir);
            } catch (Throwable e) {
                append(log, "[gowa] launcher failed: " + e + "\n");
                rc = -1000;
            }
            append(log, "[gowa] finished, result " + rc + "\n");
            result = "finished, result " + rc + " (frames " + nativeFrames() + ")";
            // Leave the last state readable for a moment, then end the process.
            handler.postDelayed(() -> {
                finishAndRemoveTask();
                Process.killProcess(Process.myPid());
            }, 4000);
        }, "gowa-title");
        t.start();
    }

    @Override
    protected void onResume() {
        super.onResume();
        handler.post(stats);
    }

    @Override
    protected void onPause() {
        handler.removeCallbacks(stats);
        super.onPause();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        nativeSetWindow(holder.getSurface(), width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeSetWindow(null, 0, 0);
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        // The title cannot be stopped from outside and restarted in this
        // process: leaving ends it.
        finishAndRemoveTask();
        Process.killProcess(Process.myPid());
    }

    private static void append(String path, String text) {
        if (path == null) return;
        try (FileOutputStream out = new FileOutputStream(path, true)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }
}
