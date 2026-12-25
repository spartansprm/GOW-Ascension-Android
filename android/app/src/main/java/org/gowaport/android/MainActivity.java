package org.gowaport.android;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * Front end: the runtime self-test, the renderer check (ps3kit's host scenes
 * drawn by the Vulkan backend into GameActivity's window) and the game, when
 * a libgowa.so was packaged and the user's disc files are in place.
 */
public final class MainActivity extends Activity {
    private static final int LOG_TAIL_BYTES = 48 * 1024;
    private static final int PICK_ISO = 1, PICK_EBOOT = 2;
    private static final String PREF_ISO = "disc_iso_uri";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private TextView status;
    private TextView logView;
    private ScrollView logScroll;
    private Button bootButton;
    private Button bootHeadlessButton;
    private File currentLog;

    private final Runnable poll = new Runnable() {
        @Override
        public void run() {
            refreshLog();
            handler.postDelayed(this, 500);
        }
    };

    private File baseDir() {
        File d = getExternalFilesDir(null);
        return d != null ? d : getFilesDir();
    }

    private File discRoot() {
        return new File(baseDir(), "disc");
    }

    /* The decrypted EBOOT: imported into the app (needed with an ISO, whose
     * EBOOT.BIN is the encrypted one), else in the extracted disc folder. */
    private File importedElf() {
        return new File(baseDir(), "EBOOT.ELF");
    }

    private File ebootElf() {
        File imported = importedElf();
        return imported.isFile() ? imported : new File(discRoot(), "PS3_GAME/USRDIR/EBOOT.ELF");
    }

    private SharedPreferences prefs() {
        return getSharedPreferences("gowa", MODE_PRIVATE);
    }

    /* The chosen .iso, if its read permission is still held. */
    private Uri discIso() {
        String u = prefs().getString(PREF_ISO, null);
        if (u == null) return null;
        Uri uri = Uri.parse(u);
        for (android.content.UriPermission p : getContentResolver().getPersistedUriPermissions())
            if (p.getUri().equals(uri) && p.isReadPermission()) return uri;
        return null;
    }

    private boolean discExtracted() {
        return new File(discRoot(), "PS3_GAME/PARAM.SFO").isFile();
    }

    private File logsDir() {
        File d = new File(baseDir(), "logs");
        d.mkdirs();
        return d;
    }

    private boolean gameLibraryPresent() {
        return new File(getApplicationInfo().nativeLibraryDir, "libgowa.so").isFile();
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = (int) (12 * getResources().getDisplayMetrics().density);
        root.setPadding(pad, pad, pad, pad);

        status = new TextView(this);
        root.addView(status);

        Button selfTest = new Button(this);
        selfTest.setText("Runtime self-test");
        selfTest.setOnClickListener(v -> runSelfTest());
        root.addView(selfTest);

        Button scene = new Button(this);
        scene.setText("Vulkan renderer test (8 s)");
        scene.setOnClickListener(v -> runRendererTest());
        root.addView(scene);

        Button pickIso = new Button(this);
        pickIso.setText("Choose game ISO");
        pickIso.setOnClickListener(v -> pick(PICK_ISO));
        root.addView(pickIso);

        Button pickElf = new Button(this);
        pickElf.setText("Import EBOOT.ELF (decrypted)");
        pickElf.setOnClickListener(v -> pick(PICK_EBOOT));
        root.addView(pickElf);

        bootButton = new Button(this);
        bootButton.setText("Boot game (Vulkan window)");
        bootButton.setOnClickListener(v -> bootGame(true));
        root.addView(bootButton);

        bootHeadlessButton = new Button(this);
        bootHeadlessButton.setText("Boot game (headless, log only)");
        bootHeadlessButton.setOnClickListener(v -> bootGame(false));
        root.addView(bootHeadlessButton);

        logScroll = new ScrollView(this);
        logView = new TextView(this);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setTextSize(10);
        logView.setTextIsSelectable(true);
        logScroll.addView(logView);
        root.addView(logScroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateStatus();
        handler.post(poll);
    }

    @Override
    protected void onPause() {
        handler.removeCallbacks(poll);
        super.onPause();
    }

    private void updateStatus() {
        boolean lib = gameLibraryPresent();
        boolean eboot = ebootElf().isFile();
        Uri iso = discIso();
        boolean disc = iso != null || discExtracted();
        StringBuilder sb = new StringBuilder();
        sb.append("Game library (libgowa.so): ").append(lib ? "packaged" : "not in this APK").append('\n');
        sb.append("Disc: ").append(iso != null ? "ISO " + displayName(iso)
                : discExtracted() ? "extracted folder" : "not chosen").append('\n');
        sb.append("EBOOT.ELF: ").append(eboot ? "found" : "missing").append('\n');
        if (!disc) sb.append("Choose your game's .iso (it is read in place, nothing is extracted).\n");
        if (!eboot) sb.append("Import your decrypted EBOOT.ELF (the one the code was lifted from).\n");
        status.setText(sb.toString());
        bootButton.setEnabled(lib && eboot && disc);
        bootHeadlessButton.setEnabled(lib && eboot && disc);
    }

    private void pick(int what) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, what);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (request == PICK_ISO) {
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                logView.setText("This file cannot be kept open: " + e);
                return;
            }
            prefs().edit().putString(PREF_ISO, uri.toString()).apply();
        } else if (request == PICK_EBOOT) {
            File to = importedElf();
            File tmp = new File(to.getPath() + ".part");
            try (InputStream in = getContentResolver().openInputStream(uri);
                 OutputStream out = new FileOutputStream(tmp)) {
                byte[] head = new byte[4];
                int n = in.read(head);
                if (n != 4 || head[0] != 0x7F || head[1] != 'E' || head[2] != 'L' || head[3] != 'F') {
                    throw new IOException(n == 4 && head[0] == 'S' && head[1] == 'C' && head[2] == 'E'
                            ? "this is the encrypted EBOOT.BIN, not the decrypted EBOOT.ELF"
                            : "not an ELF file");
                }
                out.write(head);
                byte[] buf = new byte[65536];
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            } catch (IOException e) {
                tmp.delete();
                logView.setText("EBOOT.ELF not imported: " + e.getMessage());
                return;
            }
            if (!tmp.renameTo(to)) logView.setText("EBOOT.ELF not imported: cannot write " + to);
        }
        updateStatus();
    }

    private String displayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME},
                null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) {
        }
        return uri.getLastPathSegment();
    }

    private File newLog(String what) {
        String ts = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
        currentLog = new File(logsDir(), what + "-" + ts + ".log");
        return currentLog;
    }

    private void start(String library, String[] args, String[] env, File log) {
        Intent i = new Intent(this, RuntimeService.class);
        i.putExtra(RuntimeService.EXTRA_LIBRARY, library);
        i.putExtra(RuntimeService.EXTRA_ARGS, args);
        i.putExtra(RuntimeService.EXTRA_ENV, env);
        i.putExtra(RuntimeService.EXTRA_LOG, log.getAbsolutePath());
        i.putExtra(RuntimeService.EXTRA_WORKDIR, baseDir().getAbsolutePath());
        startService(i);
    }

    private void runSelfTest() {
        File elf = new File(getFilesDir(), "selftest/smoke.elf");
        try {
            copyAsset("selftest/smoke.elf", elf);
        } catch (IOException e) {
            logView.setText("Cannot unpack the self-test title: " + e);
            return;
        }
        File log = newLog("selftest");
        start("libps3smoke.so", new String[] {"ps3smoke", elf.getAbsolutePath()},
                new String[0], log);
    }

    private void startWithWindow(String library, String[] args, String[] env, File log) {
        Intent i = new Intent(this, GameActivity.class);
        i.putExtra(GameActivity.EXTRA_LIBRARY, library);
        i.putExtra(GameActivity.EXTRA_ARGS, args);
        i.putExtra(GameActivity.EXTRA_ENV, env);
        i.putExtra(GameActivity.EXTRA_LOG, log.getAbsolutePath());
        i.putExtra(GameActivity.EXTRA_WORKDIR, baseDir().getAbsolutePath());
        startActivity(i);
    }

    /* ps3kit's host harness on the Vulkan backend, its --shader scene: a
     * guest vertex/fragment program pair translated (HLSL -> SPIR-V, glslang)
     * and drawn on this device's GPU. The frame stays on screen for
     * PS3RECOMP_VK_HOLD seconds; the log ends in "... OK" when it was drawn
     * through the guest's programs. */
    private void runRendererTest() {
        File log = newLog("renderer");
        startWithWindow("libps3host.so", new String[] {"ps3host", "--shader"},
                new String[] {"PS3RECOMP_VK_HOLD=8", "PS3RECOMP_VK_GUEST_PROGRAMS=1",
                              "PS3RECOMP_VK_STATS=2"}, log);
    }

    /* Where the title's disc and its writable drives are. With an ISO the
     * disc is the image, mounted at DiscImage.MOUNT, and /dev_hdd0 and
     * /dev_hdd1 (saves, caches) are folders in the app's storage. */
    private java.util.List<String> discEnv() {
        java.util.List<String> env = new java.util.ArrayList<>();
        Uri iso = discIso();
        if (iso != null) {
            File hdd0 = new File(baseDir(), "dev_hdd0"), hdd1 = new File(baseDir(), "dev_hdd1");
            hdd0.mkdirs();
            hdd1.mkdirs();
            env.add(DiscImage.ENV_URI + iso);
            env.add("PS3_VFS_ISO_MOUNT=" + DiscImage.MOUNT);
            env.add("PS3_VFS_ROOT=" + DiscImage.MOUNT);
            env.add("PS3_HDD0_ROOT=" + hdd0.getAbsolutePath());
            env.add("PS3_HDD1_ROOT=" + hdd1.getAbsolutePath());
        } else {
            env.add("PS3_VFS_ROOT=" + discRoot().getAbsolutePath());
        }
        return env;
    }

    private void bootGame(boolean window) {
        File log = newLog(window ? "game" : "game-headless");
        String[] args = new String[] {"gowa", ebootElf().getAbsolutePath()};
        java.util.List<String> env = discEnv();
        if (window) {
            env.add("PS3RECOMP_VK_GUEST_PROGRAMS=1");
            env.add("PS3RECOMP_VK_STATS=5");
            startWithWindow("libgowa.so", args, env.toArray(new String[0]), log);
        } else {
            env.add("PS3_RSX_BACKEND=null");
            start("libgowa.so", args, env.toArray(new String[0]), log);
        }
    }

    private void copyAsset(String name, File to) throws IOException {
        to.getParentFile().mkdirs();
        try (InputStream in = getAssets().open(name); OutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
    }

    private void refreshLog() {
        if (currentLog == null || !currentLog.isFile()) return;
        try (RandomAccessFile f = new RandomAccessFile(currentLog, "r")) {
            long len = f.length();
            long from = Math.max(0, len - LOG_TAIL_BYTES);
            byte[] b = new byte[(int) (len - from)];
            f.seek(from);
            f.readFully(b);
            String text = new String(b, StandardCharsets.UTF_8);
            if (!text.contentEquals(logView.getText())) {
                logView.setText(text);
                logScroll.post(() -> logScroll.fullScroll(ScrollView.FOCUS_DOWN));
            }
        } catch (IOException ignored) {
        }
    }
}
