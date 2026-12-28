package com.gaengine.app;

import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.AssetManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.DisplayMetrics;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;

import androidx.activity.result.ActivityResultLauncher;
import androidx.activity.result.contract.ActivityResultContracts;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.view.WindowCompat;
import androidx.core.view.WindowInsetsCompat;
import androidx.core.view.WindowInsetsControllerCompat;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public class MainActivity extends AppCompatActivity implements SurfaceHolder.Callback2 {

    static {
        System.loadLibrary("gaengine_native");
    }

    private static final int TOUCH_DOWN = 0;
    private static final int TOUCH_MOVE = 1;
    private static final int TOUCH_UP = 2;
    private static final int TOUCH_CANCEL = 3;

    private static final int CHARACTER_SHORT_EDGE = 1080;
    private SurfaceView surfaceView;
    private int surfaceWidth;
    private int surfaceHeight;
    private ActivityResultLauncher<String[]> openDocumentLauncher;
    private ExecutorService adbMessageExecutor;
    private AdbMessageReceiver adbMessageReceiver;
    private boolean adbReceiverRegistered = false;

    private native void nativeOnCreate(
            AssetManager assetManager,
            String internalDataPath,
            String cachePath,
            float density,
            int dpi,
            String agentMode,
            String agentSocketName,
            String demo);

    private native void nativeOnDestroy();

    private native void nativeOnResume();

    private native void nativeOnPause();

    private native void nativeSurfaceCreated(Surface surface);

    private native void nativeSurfaceChanged(Surface surface, int width, int height);

    private native void nativeSurfaceDestroyed();

    private native void nativeOnTouch(int action, int pointerId, float x, float y);

    private native void nativeOpenModel(String localPath);

    private native String nativeSendAdbMessage(String command, String payload, int timeoutMs);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        openDocumentLauncher = registerForActivityResult(
                new ActivityResultContracts.OpenDocument(),
                this::handlePickedDocument);

        Intent launchIntent = getIntent();
        String agentMode = "dev";
        String agentSocket = "";
        String demo = "";
        if (launchIntent != null) {
            String extraDemo = launchIntent.getStringExtra("demo");
            if (extraDemo != null) {
                demo = extraDemo.trim();
            }
            String extraMode = launchIntent.getStringExtra("agent_mode");
            if (extraMode != null && !extraMode.trim().isEmpty()) {
                agentMode = extraMode.trim();
            }
            String extraSocket = launchIntent.getStringExtra("agent_socket");
            if (extraSocket != null && !extraSocket.trim().isEmpty()) {
                agentSocket = extraSocket.trim();
            }
        }

        DisplayMetrics dm = getResources().getDisplayMetrics();
        nativeOnCreate(
                getAssets(),
                getFilesDir().getAbsolutePath(),
                getCacheDir().getAbsolutePath(),
                dm.density,
                dm.densityDpi,
                agentMode,
                agentSocket,
                demo);

        surfaceView = new SurfaceView(this);
        if (getPackageName().equals("com.gaengine.character")) {
            // Recompute the buffer aspect when the usable display area changes.
            surfaceView.addOnLayoutChangeListener((v, l, t, r, b, oldL, oldT, oldR, oldB) -> {
                int width = r - l;
                int height = b - t;
                if (width <= 0 || height <= 0) return;
                float scale = CHARACTER_SHORT_EDGE / (float) Math.min(width, height);
                surfaceView.getHolder().setFixedSize(Math.round(width * scale), Math.round(height * scale));
            });
        }
        surfaceView.getHolder().addCallback(this);
        FrameLayout root = new FrameLayout(this);
        root.addView(
                surfaceView,
                new FrameLayout.LayoutParams(
                        FrameLayout.LayoutParams.MATCH_PARENT,
                        FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);
        applyFullscreen();

        // CharacterSample uses its dedicated local Agent socket only.
        if (getPackageName().equals("com.gaengine.character")) {
            return;
        }
        adbMessageExecutor = Executors.newSingleThreadExecutor(r -> {
            Thread t = new Thread(r, "GaEngineAdbMsg");
            t.setDaemon(true);
            return t;
        });
        adbMessageReceiver = new AdbMessageReceiver(adbMessageExecutor, this::nativeSendAdbMessage);
        IntentFilter adbFilter = new IntentFilter(AdbMessageReceiver.ACTION_ADB_MESSAGE);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            registerReceiver(adbMessageReceiver, adbFilter, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(adbMessageReceiver, adbFilter);
        }
        adbReceiverRegistered = true;
    }

    private void applyFullscreen() {
        Window window = getWindow();
        if (window == null) {
            return;
        }
        WindowCompat.setDecorFitsSystemWindows(window, false);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = window.getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            window.setAttributes(lp);
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.setStatusBarContrastEnforced(false);
            window.setNavigationBarContrastEnforced(false);
        }
        WindowInsetsControllerCompat controller =
                WindowCompat.getInsetsController(window, window.getDecorView());
        if (controller != null) {
            controller.setSystemBarsBehavior(
                    WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            controller.hide(WindowInsetsCompat.Type.systemBars());
        }
    }

    public void openFbxFilePicker() {
        runOnUiThread(() -> {
            if (openDocumentLauncher != null) {
                openDocumentLauncher.launch(new String[]{"*/*"});
            }
        });
    }

    public void requestFinishFromNative() {
        runOnUiThread(this::finish);
    }

    private void handlePickedDocument(Uri uri) {
        if (uri == null) {
            return;
        }
        new Thread(() -> {
            String fileName = queryDisplayName(uri);
            if (fileName == null || fileName.isEmpty()) {
                fileName = "picked.fbx";
            }
            File outDir = new File(getCacheDir(), "opened");
            if (!outDir.exists() && !outDir.mkdirs()) {
                return;
            }
            File dest = new File(outDir, new File(fileName).getName());
            try (InputStream in = getContentResolver().openInputStream(uri);
                 FileOutputStream out = new FileOutputStream(dest)) {
                if (in == null) {
                    return;
                }
                byte[] buffer = new byte[64 * 1024];
                int read;
                while ((read = in.read(buffer)) > 0) {
                    out.write(buffer, 0, read);
                }
                out.flush();
                nativeOpenModel(dest.getAbsolutePath());
            } catch (Exception ignored) {
            }
        }).start();
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor cursor = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                int idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) {
                    return cursor.getString(idx);
                }
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    @Override
    protected void onResume() {
        super.onResume();
        applyFullscreen();
        nativeOnResume();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyFullscreen();
        }
    }

    @Override
    protected void onPause() {
        nativeOnPause();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        if (adbReceiverRegistered && adbMessageReceiver != null) {
            try {
                unregisterReceiver(adbMessageReceiver);
            } catch (IllegalArgumentException ignored) {
            }
            adbReceiverRegistered = false;
        }
        if (adbMessageExecutor != null) {
            adbMessageExecutor.shutdownNow();
            adbMessageExecutor = null;
        }
        nativeOnDestroy();
        super.onDestroy();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        nativeSurfaceCreated(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (width > 0 && height > 0) {
            surfaceWidth = width;
            surfaceHeight = height;
            nativeSurfaceChanged(holder.getSurface(), width, height);
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceWidth = surfaceHeight = 0;
        nativeSurfaceDestroyed();
    }

    @Override
    public void surfaceRedrawNeeded(SurfaceHolder holder) {
    }

    private void forwardTouch(int action, MotionEvent event, int index) {
        int w = surfaceView.getWidth();
        int h = surfaceView.getHeight();
        float x = event.getX(index);
        float y = event.getY(index);
        if (surfaceWidth > 0 && surfaceHeight > 0 && w > 0 && h > 0) {
            x *= (float) surfaceWidth / w;
            y *= (float) surfaceHeight / h;
        }
        nativeOnTouch(action, event.getPointerId(index), x, y);
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int actionMasked = event.getActionMasked();
        switch (actionMasked) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final int idx = event.getActionIndex();
                forwardTouch(TOUCH_DOWN, event, idx);
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                final int count = event.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    forwardTouch(TOUCH_MOVE, event, i);
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                final int idx = event.getActionIndex();
                forwardTouch(TOUCH_UP, event, idx);
                return true;
            }
            case MotionEvent.ACTION_CANCEL: {
                final int count = event.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    forwardTouch(TOUCH_CANCEL, event, i);
                }
                return true;
            }
            default:
                return super.onTouchEvent(event);
        }
    }
}
