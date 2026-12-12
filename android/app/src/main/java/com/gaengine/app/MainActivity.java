package com.gaengine.app;

import android.content.res.AssetManager;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;

import androidx.appcompat.app.AppCompatActivity;

public class MainActivity extends AppCompatActivity implements SurfaceHolder.Callback2 {

    static {
        System.loadLibrary("gaengine_native");
    }

    private static final int TOUCH_DOWN = 0;
    private static final int TOUCH_MOVE = 1;
    private static final int TOUCH_UP = 2;
    private static final int TOUCH_CANCEL = 3;

    private SurfaceView surfaceView;

    private native void nativeOnCreate(
            AssetManager assetManager,
            String internalDataPath,
            String cachePath,
            float density,
            int dpi);

    private native void nativeOnDestroy();

    private native void nativeOnResume();

    private native void nativeOnPause();

    private native void nativeSurfaceCreated(Surface surface);

    private native void nativeSurfaceChanged(Surface surface, int width, int height);

    private native void nativeSurfaceDestroyed();

    private native void nativeOnTouch(int action, int pointerId, float x, float y);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        DisplayMetrics dm = getResources().getDisplayMetrics();
        nativeOnCreate(
                getAssets(),
                getFilesDir().getAbsolutePath(),
                getCacheDir().getAbsolutePath(),
                dm.density,
                dm.densityDpi);

        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        FrameLayout root = new FrameLayout(this);
        root.addView(
                surfaceView,
                new FrameLayout.LayoutParams(
                        FrameLayout.LayoutParams.MATCH_PARENT,
                        FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        nativeOnResume();
    }

    @Override
    protected void onPause() {
        nativeOnPause();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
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
            nativeSurfaceChanged(holder.getSurface(), width, height);
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeSurfaceDestroyed();
    }

    @Override
    public void surfaceRedrawNeeded(SurfaceHolder holder) {
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int actionMasked = event.getActionMasked();
        switch (actionMasked) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final int idx = event.getActionIndex();
                nativeOnTouch(TOUCH_DOWN, event.getPointerId(idx), event.getX(idx), event.getY(idx));
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                final int count = event.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    nativeOnTouch(TOUCH_MOVE, event.getPointerId(i), event.getX(i), event.getY(i));
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                final int idx = event.getActionIndex();
                nativeOnTouch(TOUCH_UP, event.getPointerId(idx), event.getX(idx), event.getY(idx));
                return true;
            }
            case MotionEvent.ACTION_CANCEL: {
                final int count = event.getPointerCount();
                for (int i = 0; i < count; ++i) {
                    nativeOnTouch(TOUCH_CANCEL, event.getPointerId(i), event.getX(i), event.getY(i));
                }
                return true;
            }
            default:
                return super.onTouchEvent(event);
        }
    }
}
