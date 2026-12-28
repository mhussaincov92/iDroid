// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.gpuprobe;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

public final class GpuProbeActivity extends Activity {
    private static final String TAG = "iDroidGpuProbe";
    static { System.loadLibrary("idroidgpuprobe"); }

    private TextView output;
    private Button rerun;
    private SurfaceView surfaceView;
    private boolean firstRunStarted;
    private boolean running;

    private static native String nativeRun(
            Surface surface, android.content.res.AssetManager assets, String deviceInfo);

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(dp(12), dp(12), dp(12), dp(12));

        TextView heading = new TextView(this);
        heading.setText("iDroid GPU driver diagnostic");
        heading.setTextSize(20);
        heading.setFocusable(true);
        layout.addView(heading, new LinearLayout.LayoutParams(-1, -2));

        output = new TextView(this);
        output.setTextSize(14);
        output.setText("Waiting for the display surface. The first GPU test starts automatically.");
        output.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        output.setTextIsSelectable(true);
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.addView(output);
        layout.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1.0f));

        rerun = new Button(this);
        rerun.setText("Run GPU diagnostic again");
        rerun.setEnabled(false);
        rerun.setOnClickListener(view -> runDiagnostic());
        layout.addView(rerun, new LinearLayout.LayoutParams(-1, -2));

        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().setFormat(android.graphics.PixelFormat.RGBA_8888);
        surfaceView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) { }
            @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                if (!firstRunStarted) {
                    firstRunStarted = true;
                    runDiagnostic();
                }
            }
            @Override public void surfaceDestroyed(SurfaceHolder holder) { }
        });
        layout.addView(surfaceView, new LinearLayout.LayoutParams(-1, 0, 2.0f));
        setContentView(layout);
    }

    private int dp(int value) {
        return (int) (value * getResources().getDisplayMetrics().density + 0.5f);
    }

    private String deviceInfo() {
        String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : "unavailable";
        return String.format(Locale.ROOT,
                "Android device: manufacturer=%s model=%s device=%s hardware=%s soc=%s sdk=%d release=%s fingerprint=%s",
                Build.MANUFACTURER, Build.MODEL, Build.DEVICE, Build.HARDWARE, soc,
                Build.VERSION.SDK_INT, Build.VERSION.RELEASE, Build.FINGERPRINT);
    }

    private void runDiagnostic() {
        if (running || surfaceView == null || !surfaceView.getHolder().getSurface().isValid()) return;
        running = true;
        rerun.setEnabled(false);
        output.setText("GPU test running. It creates graphics pipelines, renders, submits work, presents frames, and recreates the Vulkan surface. Keep this screen open.");
        final Surface surface = surfaceView.getHolder().getSurface();
        final String build = deviceInfo();
        Log.i(TAG, build);
        new Thread(() -> {
            String result;
            try {
                result = nativeRun(surface, getAssets(), build);
            } catch (Throwable error) {
                result = "RESULT FAIL stage=Java/native bridge error=" + error;
                Log.e(TAG, result, error);
            }
            saveReport(result);
            final String display = result;
            runOnUiThread(() -> {
                output.setText(display);
                running = false;
                rerun.setEnabled(true);
            });
        }, "iDroid-GPU-probe").start();
    }

    private void saveReport(String report) {
        File directory = getExternalFilesDir("reports");
        if (directory == null) directory = getFilesDir();
        if (!directory.exists() && !directory.mkdirs()) {
            Log.w(TAG, "Could not create report directory: " + directory);
            return;
        }
        File file = new File(directory, "gpu-probe-report.txt");
        try (FileOutputStream stream = new FileOutputStream(file, false)) {
            stream.write(report.getBytes(StandardCharsets.UTF_8));
            Log.i(TAG, "Report saved: " + file.getAbsolutePath());
        } catch (Exception error) {
            Log.e(TAG, "Could not save report", error);
        }
    }
}
